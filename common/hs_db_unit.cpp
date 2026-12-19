/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#include "common/hs_db_unit.h"

#include "common/dbcore.h"
#include "common/eqemu_logsys.h"

#include "mysqld_error.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <mutex>
#include <set>
#include <unordered_set>
#include <vector>

namespace hs::db {

namespace {

thread_local DBcore*   t_current = nullptr;
thread_local Fence*    t_fence   = nullptr;
thread_local UnitStats t_stats;
thread_local std::set<std::string> t_touch_sites_logged; // catch-all character writes, logged once per call site

constexpr uint64 kSlowHoldUs = 250 * 1000; // a transaction held this long is logged (row locks block other zones)

// The process's poisoned characters (W5-5d; class H: one per process, shared by its zone threads under the mutex)
std::mutex                 g_poison_mutex;
std::unordered_set<uint32> g_poisoned;
std::atomic<size_t>        g_poisoned_count{0};

std::string Join(const std::vector<uint32>& ids)
{
	std::string s;
	for (auto id : ids) {
		if (!s.empty()) {
			s += ',';
		}
		s += std::to_string(id);
	}
	return s;
}

// A SELECT's locking clause: FOR UPDATE, FOR SHARE or LOCK IN SHARE MODE, as words outside quotes and comments.
bool HasLockingClause(std::string_view sql)
{
	std::vector<std::string> words; // the last four words, upper case
	const size_t             n = sql.size();
	size_t                   i = 0;
	auto locking = [&]() {
		const size_t k = words.size();
		if (k >= 2 && words[k - 2] == "FOR" && (words[k - 1] == "UPDATE" || words[k - 1] == "SHARE")) {
			return true;
		}
		return k >= 4 && words[k - 4] == "LOCK" && words[k - 3] == "IN" && words[k - 2] == "SHARE" &&
		       words[k - 1] == "MODE";
	};
	while (i < n) {
		const char c = sql[i];
		if (c == '\'' || c == '"' || c == '`') { // a quoted string or name; a doubled or escaped quote stays inside
			++i;
			while (i < n) {
				if (sql[i] == '\\' && c != '`') {
					i += 2;
					continue;
				}
				if (sql[i] == c) {
					if (i + 1 < n && sql[i + 1] == c) {
						i += 2;
						continue;
					}
					break;
				}
				++i;
			}
			++i;
			words.emplace_back(); // a quoted token breaks a keyword sequence
			if (words.size() > 4) {
				words.erase(words.begin());
			}
			continue;
		}
		if ((c == '-' && i + 1 < n && sql[i + 1] == '-') || c == '#') {
			const auto e = sql.find('\n', i);
			i            = e == std::string_view::npos ? n : e + 1;
			continue;
		}
		if (c == '/' && i + 1 < n && sql[i + 1] == '*') {
			const auto e = sql.find("*/", i + 2);
			i            = e == std::string_view::npos ? n : e + 2;
			continue;
		}
		if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
			std::string w;
			while (i < n && (std::isalnum(static_cast<unsigned char>(sql[i])) || sql[i] == '_' || sql[i] == '$')) {
				w += static_cast<char>(std::toupper(static_cast<unsigned char>(sql[i])));
				++i;
			}
			words.push_back(std::move(w));
			if (words.size() > 4) {
				words.erase(words.begin());
			}
			if (locking()) {
				return true;
			}
			continue;
		}
		if (!std::isspace(static_cast<unsigned char>(c))) {
			words.emplace_back(); // punctuation breaks a keyword sequence too
			if (words.size() > 4) {
				words.erase(words.begin());
			}
		}
		++i;
	}
	return false;
}

} // namespace

StatementKind ClassifyStatement(std::string_view sql)
{
	size_t i = 0;
	const size_t n = sql.size();
	for (;;) {
		while (i < n && std::isspace(static_cast<unsigned char>(sql[i]))) {
			++i;
		}
		if (i + 1 < n && sql[i] == '-' && sql[i + 1] == '-') {
			const auto e = sql.find('\n', i);
			i            = e == std::string_view::npos ? n : e + 1;
			continue;
		}
		if (i < n && sql[i] == '#') {
			const auto e = sql.find('\n', i);
			i            = e == std::string_view::npos ? n : e + 1;
			continue;
		}
		if (i + 1 < n && sql[i] == '/' && sql[i + 1] == '*') {
			const auto e = sql.find("*/", i + 2);
			i            = e == std::string_view::npos ? n : e + 2;
			continue;
		}
		break;
	}
	if (i < n && sql[i] == '(') { // (SELECT ...) UNION ...
		return HasLockingClause(sql.substr(i)) ? StatementKind::LockingRead : StatementKind::Read;
	}
	const size_t word_at = i;
	std::string  word;
	while (i < n && std::isalpha(static_cast<unsigned char>(sql[i])) && word.size() < 12) {
		word += static_cast<char>(std::toupper(static_cast<unsigned char>(sql[i])));
		++i;
	}
	static const char* const writes[] = {"INSERT", "UPDATE", "DELETE", "REPLACE", "CALL"};
	static const char* const ddl[]    = {"CREATE", "ALTER", "DROP", "TRUNCATE", "RENAME", "LOCK", "UNLOCK", "GRANT",
	                                     "REVOKE"};
	for (auto w : writes) {
		if (word == w) {
			return StatementKind::Write;
		}
	}
	for (auto w : ddl) {
		if (word == w) {
			return StatementKind::Ddl;
		}
	}
	if ((word == "SELECT" || word == "WITH") && HasLockingClause(sql.substr(word_at))) {
		return StatementKind::LockingRead;
	}
	return StatementKind::Read;
}

bool IsUnitFatalError(uint32 e)
{
	switch (e) {
		case CR_SERVER_GONE_ERROR:   // 2006
		case CR_SERVER_LOST:         // 2013
		case 2014:                   // CR_COMMANDS_OUT_OF_SYNC
		case ER_LOCK_WAIT_TIMEOUT:   // 1205
		case ER_LOCK_DEADLOCK:       // 1213
		case ER_QUERY_INTERRUPTED:   // 1317
		case ER_ERROR_DURING_COMMIT: // 1180
		case ER_OPTION_PREVENTS_STATEMENT: // 1290: read-only server, or a refusal of ours
			return true;
		default:
			return false;
	}
}

UnitStats& Stats() { return t_stats; }

std::string LogStatsSummary(int seconds)
{
	auto& s = t_stats;
	if (s.opened == 0 && s.catch_all_begun == 0 && s.ddl_refused == 0 && s.catch_all_touches == 0 &&
	    s.refused_writes == 0) {
		return {};
	}
	std::string line = fmt::format(
		"[units] last {}s: opened {}, began {}, committed {}, failed {}; catch-all began {}, failed {}; DDL refused {}; "
		"character writes outside an action unit {}; quest time inside begun units {} ms (max {} ms in [{}]); longest "
		"hold {} ms in [{}]; fence checks {}, rolled back by the fence {}; poisoned {}, writes refused {}",
		seconds, s.opened, s.begun, s.committed, s.failed, s.catch_all_begun, s.catch_all_failed, s.ddl_refused,
		s.catch_all_touches, s.quest_us_begun / 1000, s.quest_us_max / 1000, s.quest_us_max_label, s.hold_us_max / 1000,
		s.hold_us_max_label, s.fence_checks, s.fence_failed, s.poisoned, s.refused_writes);
	LogInfo("{}", line);
	s = UnitStats{};
	return line;
}

namespace {
// W5-5d (world-ha.md 6.5): a failed action unit (or segment) that wrote, or tried to, poisons its character
// participants loaded here; the zone (Fence::Poisoned) kicks them and writes the audit row.
std::vector<uint32> PoisonFailed(const UnitOutcome& o)
{
	std::vector<uint32> poisoned;
	Fence* fence = t_fence;
	if (!o.started || o.kind != UnitKind::Action || !o.failed || !(o.begun || o.attempted) || !fence ||
	    !fence->PoisonOn()) {
		return poisoned;
	}
	for (const uint32 cid : o.participants) {
		if (cid && fence->LoadedHere(cid)) {
			Poison(cid);
			poisoned.push_back(cid);
		}
	}
	t_stats.poisoned += poisoned.size();
	if (poisoned.empty() && o.corpse_owners.empty()) {
		return poisoned;
	}
	UnitOutcome copy = o;
	copy.poisoned    = poisoned;
	if (!poisoned.empty()) {
		LogError("[units] Unit [{}] failed ({}): characters [{}] poisoned: their writes are refused and they are kicked",
		         o.label, o.reason, Join(poisoned));
		fence->Poisoned(copy);
	}
	// the corpses the unit wrote, or whose owner it poisoned, no longer match their rows (a death's new corpse holds
	// items the rollback left in the inventory): the zone stops saving and looting them and reloads them from the DB
	fence->StaleCorpses(copy);
	return poisoned;
}
} // namespace

std::vector<uint32> ReportOutcome(const UnitOutcome& o)
{
	auto poisoned = PoisonFailed(o);
	if (!o.started || !o.begun) {
		return poisoned; // nothing was written: nothing to log or count but the open
	}
	auto& s = t_stats;
	s.fence_checks += o.fenced;
	if (o.fence_failed) {
		++s.fence_failed;
	}
	if (o.kind == UnitKind::CatchAll) {
		++s.catch_all_begun;
		if (o.failed) {
			++s.catch_all_failed;
			LogError("[units] The tick's catch-all unit failed ({}) and was rolled back ({} writes)", o.reason, o.writes);
		}
	}
	else {
		++s.begun;
		if (o.failed) {
			++s.failed;
			LogError("[units] Unit [{}] failed ({}) and was rolled back: {} writes, characters [{}]", o.label, o.reason,
			         o.writes, Join(o.participants));
		}
		else if (o.committed) {
			++s.committed;
		}
		s.quest_us_begun += o.quest_us;
		if (o.quest_us > s.quest_us_max) {
			s.quest_us_max       = o.quest_us;
			s.quest_us_max_label = o.label;
		}
	}
	if (o.hold_us > s.hold_us_max) {
		s.hold_us_max       = o.hold_us;
		s.hold_us_max_label = o.label;
	}
	if (o.hold_us >= kSlowHoldUs) {
		LogInfo("[units] Unit [{}] held its transaction {} ms ({} ms of it in quests), {} writes", o.label,
		        o.hold_us / 1000, o.quest_us / 1000, o.writes);
	}
	return poisoned;
}

DBcore* CurrentUnitDb() { return t_current; }

UnitScope::UnitScope(DBcore& db, std::string_view label, uint32 character_id, UnitKind kind, bool enabled)
{
	if (!enabled) {
		return;
	}
	db_    = &db;
	owner_ = db.UnitOpen(label, character_id, kind);
	if (owner_) {
		prev_     = t_current;
		t_current = &db;
	}
}

UnitScope::~UnitScope()
{
	if (owner_) {
		Close();
	}
}

UnitOutcome UnitScope::Close()
{
	if (!owner_) {
		return {};
	}
	owner_     = false;
	auto o     = db_->UnitClose();
	t_current  = prev_;
	o.poisoned = ReportOutcome(o);
	return o;
}

namespace {
// Touch and TouchCorpse: the catch-all log, then (in an action unit) the participant.
bool TouchImpl(uint32 character_id, const std::source_location& where, bool corpse, uint32 zone_id, uint32 instance_id)
{
	if (!character_id) {
		return true;
	}
	// W5-5d: a poisoned character's writes are refused everywhere, in a unit or not (world-ha.md 6.5)
	if (PoisonedHere(character_id)) {
		++t_stats.refused_writes;
		LogDebug("[units] Write for poisoned character [{}] refused at [{}:{}]", character_id, where.file_name(),
		         where.line());
		return false;
	}
	DBcore* db = t_current;
	if (!db) {
		return true; // no unit on this thread (UnitMode 0, or a write outside every dispatch point)
	}
	auto& u = db->Unit();
	if (!u.open || u.suspended) {
		return true;
	}
	if (std::find(u.refused.begin(), u.refused.end(), character_id) != u.refused.end()) {
		++t_stats.refused_writes; // a retired ghost's session (RefuseInUnit)
		return false;
	}
	if (corpse) {
		db->UnitAddZone(zone_id, instance_id); // the catch-all too: a corpse saved by the tick is the zone's write
		db->UnitNoteCorpse(character_id);      // W5-5d: a rollback leaves this corpse's memory unlike its row
	}
	if (u.kind == UnitKind::CatchAll) {
		++t_stats.catch_all_touches;
		const std::string site = fmt::format("{}:{}", where.file_name(), where.line());
		const bool        poison_on = t_fence && t_fence->PoisonOn();
		if (t_touch_sites_logged.insert(site).second) {
			LogError("[units] Character [{}] written with no action unit open (only the tick's catch-all) at [{}] in "
			         "[{}]; logged once per site{}", character_id, site, where.function_name(),
			         poison_on ? "; refused, and the catch-all rolled back (UnitMode 3)" : "");
		}
		if (poison_on) {
			// world-ha.md 6.2: in mode 3 the catch-all rolls back; the write is refused (nobody is poisoned)
			db->UnitFail(fmt::format("character {} written with no action unit open at {}", character_id, site));
			++t_stats.refused_writes;
			return false;
		}
		return true;
	}
	if (!corpse) {
		db->UnitAddParticipant(character_id);
	}
	return true;
}
} // namespace

bool Touch(uint32 character_id, std::source_location where)
{
	return TouchImpl(character_id, where, false, 0, 0);
}

bool TouchCorpse(uint32 character_id, uint32 zone_id, uint32 instance_id, std::source_location where)
{
	return TouchImpl(character_id, where, true, zone_id, instance_id);
}

void Poison(uint32 character_id)
{
	if (!character_id) {
		return;
	}
	std::lock_guard lock(g_poison_mutex);
	g_poisoned.insert(character_id);
	g_poisoned_count.store(g_poisoned.size(), std::memory_order_release);
}

bool IsPoisoned(uint32 character_id)
{
	std::lock_guard lock(g_poison_mutex);
	return g_poisoned.count(character_id) != 0;
}

void ClearPoison(uint32 character_id)
{
	if (!PoisonedCount()) {
		return;
	}
	std::lock_guard lock(g_poison_mutex);
	if (g_poisoned.erase(character_id)) {
		LogInfo("[units] Character [{}] is no longer poisoned (its session ended)", character_id);
	}
	g_poisoned_count.store(g_poisoned.size(), std::memory_order_release);
}

size_t PoisonedCount() { return g_poisoned_count.load(std::memory_order_acquire); }

namespace {
// This thread's open action unit (not the catch-all, not suspended), or nullptr.
DBcore* ActionUnitDb()
{
	DBcore* db = t_current;
	if (!db) {
		return nullptr;
	}
	const auto& u = db->Unit();
	return u.open && !u.suspended && u.kind == UnitKind::Action ? db : nullptr;
}
} // namespace

void RefuseInUnit(uint32 character_id)
{
	if (DBcore* db = ActionUnitDb()) {
		db->UnitRefuse(character_id);
	}
}

void NoteItem(uint32 character_id, int32 slot, uint32 item_id, int32 charges)
{
	if (DBcore* db = ActionUnitDb(); db && character_id) {
		db->UnitNoteItem(ItemNote{character_id, slot, item_id, charges});
	}
}

void NoteCoin(const CoinNote& coin)
{
	if (DBcore* db = ActionUnitDb(); db && coin.character_id) {
		db->UnitNoteCoin(coin);
	}
}

std::string PoisonAuditJson(const UnitOutcome& o)
{
	auto str = [](std::string_view v) {
		std::string out = "\"";
		for (unsigned char c : v) {
			if (c == '"' || c == '\\') {
				out += '\\';
				out += static_cast<char>(c);
			}
			else if (c < 0x20) {
				out += fmt::format("\\u{:04x}", c);
			}
			else {
				out += static_cast<char>(c);
			}
		}
		return out + "\"";
	};
	std::string j = fmt::format("{{\"unit\":{},\"reason\":{},\"characters\":[{}],\"items\":[", str(o.label),
	                            str(o.reason), Join(o.poisoned.empty() ? o.participants : o.poisoned));
	for (size_t i = 0; i < o.items.size(); ++i) {
		const auto& n = o.items[i];
		j += fmt::format("{}{{\"character\":{},\"slot\":{},\"item\":{},\"charges\":{}}}", i ? "," : "",
		                 n.character_id, n.slot, n.item_id, n.charges);
	}
	j += "],\"coin\":[";
	for (size_t i = 0; i < o.coins.size(); ++i) {
		const auto& c = o.coins[i];
		j += fmt::format(
			"{}{{\"character\":{},\"platinum\":{},\"gold\":{},\"silver\":{},\"copper\":{},\"platinum_bank\":{},"
			"\"gold_bank\":{},\"silver_bank\":{},\"copper_bank\":{},\"platinum_cursor\":{},\"gold_cursor\":{},"
			"\"silver_cursor\":{},\"copper_cursor\":{}}}",
			i ? "," : "", c.character_id, c.platinum, c.gold, c.silver, c.copper, c.platinum_bank, c.gold_bank,
			c.silver_bank, c.copper_bank, c.platinum_cursor, c.gold_cursor, c.silver_cursor, c.copper_cursor);
	}
	j += fmt::format("],\"notes_dropped\":{}}}", o.notes_dropped);
	return j;
}

void MarkFullSave(uint32 character_id)
{
	DBcore* db = t_current;
	if (!db || !character_id) {
		return;
	}
	auto& u = db->Unit();
	if (!u.open || u.suspended || u.kind != UnitKind::Action) {
		return;
	}
	db->UnitMarkFullSave(character_id);
}

void AddZoneParticipant(uint32 zone_id, uint32 instance_id)
{
	DBcore* db = t_current;
	if (!db) {
		return;
	}
	auto& u = db->Unit();
	if (!u.open || u.suspended) {
		return;
	}
	db->UnitAddZone(zone_id, instance_id);
}

// ---- the fence (W5-5c) ---------------------------------------------------------------------------------------------

void SetFence(Fence* fence) { t_fence = fence; }
Fence* CurrentFence() { return t_fence; }

std::string FenceHeldSql(std::string_view escaped_holder_id, uint64 epoch, uint32 character_id, uint64 token,
	bool full_save)
{
	return fmt::format(
		"UPDATE `hs_character_online` SET `updated_at` = NOW(3), `unit_seq` = `unit_seq` + 1{} "
		"WHERE `character_id` = {} AND `state` = 1 AND `holder_id` = '{}' AND `holder_epoch` = {} AND `lease_token` = {}",
		full_save ? ", `save_seq` = `save_seq` + 1" : "", character_id, escaped_holder_id, epoch, token);
}

std::string FenceSeqSql(uint32 character_id)
{
	return fmt::format(
		"SELECT `unit_seq`, `save_seq` FROM `hs_character_online` WHERE `character_id` = {}", character_id);
}

std::string FenceOfflineSql(uint32 character_id, uint32 holder_dead_s)
{
	// as the acquire's read (common/hs_lease.cpp): liveness from a scalar subquery, so only the lease row is locked
	return fmt::format(
		"SELECT c.`holder_id`, c.`holder_epoch`, c.`lease_token`, IFNULL((SELECT h.`epoch` = c.`holder_epoch` AND "
		"h.`heartbeat_at` > NOW(3) - INTERVAL {1} SECOND FROM `hs_holders` h WHERE h.`holder_id` = c.`holder_id`), 0) "
		"FROM `hs_character_online` c WHERE c.`character_id` = {0} AND c.`state` = 1 FOR UPDATE",
		character_id, holder_dead_s);
}

namespace {
uint64 U64(const FenceRow& row, size_t i)
{
	return i < row.size() && row[i] ? std::strtoull(row[i]->c_str(), nullptr, 10) : 0;
}
} // namespace

FenceResult RunFence(
	Fence& fence, FenceConnection& conn, const std::vector<uint32>& participants, const std::vector<uint32>& full_saves,
	const std::vector<std::pair<uint32, uint32>>& zones
)
{
	FenceResult r;
	auto fail = [&r](std::string why) {
		r.ok     = false;
		r.reason = std::move(why);
		r.seqs.clear();
		return r;
	};
	for (const uint32 cid : participants) {
		if (!cid) {
			continue;
		}
		const HeldLease h = fence.Held(cid);
		if (h.kind == HeldLease::Kind::NoLease) {
			continue;
		}
		std::vector<FenceRow> rows;
		++r.checked;
		if (h.kind == HeldLease::Kind::Held) {
			const bool full = std::find(full_saves.begin(), full_saves.end(), cid) != full_saves.end();
			uint64     affected = 0;
			if (const uint32 e = conn.Exec(FenceHeldSql(conn.Escape(h.holder_id), h.holder_epoch, cid, h.lease_token,
			                                            full), affected); e != 0) {
				return fail(fmt::format("the lease check of character {} failed (error {})", cid, e));
			}
			if (affected != 1) {
				return fail(fmt::format(
					"character {} is no longer held by this session (holder {} epoch {} token {:016x}): its lease moved "
					"or was taken", cid, h.holder_id, h.holder_epoch, h.lease_token));
			}
			if (const uint32 e = conn.Select(FenceSeqSql(cid), rows); e != 0) {
				return fail(fmt::format("the sequence read of character {} failed (error {})", cid, e));
			}
			if (rows.size() == 1) {
				r.seqs.push_back({cid, h.lease_token, U64(rows[0], 0), U64(rows[0], 1)});
			}
			continue;
		}
		// not loaded here: nobody else may have it loaded (world-ha.md 6.4); the locking read blocks an acquire too
		if (const uint32 e = conn.Select(FenceOfflineSql(cid, fence.HolderDeadS()), rows); e != 0) {
			return fail(fmt::format("the offline check of character {} failed (error {})", cid, e));
		}
		for (const auto& row : rows) {
			const std::string holder = row.size() > 0 && row[0] ? *row[0] : std::string();
			const uint64      epoch  = U64(row, 1);
			const uint64      token  = U64(row, 2);
			if (U64(row, 3) != 0 && !fence.OwnReleased(cid, holder, epoch, token)) {
				return fail(fmt::format(
					"character {} is not loaded here and is held live by holder {} epoch {}", cid, holder, epoch));
			}
		}
	}
	for (const auto& [zone_id, instance_id] : zones) {
		++r.checked;
		std::string why;
		if (!fence.CheckZone(conn, zone_id, instance_id, why)) {
			return fail(fmt::format("zone {} instance {}: {}", zone_id, instance_id, why));
		}
	}
	return r;
}

void FailCurrentUnit(std::string_view reason)
{
	if (DBcore* db = t_current) {
		db->UnitFail(reason);
	}
}

QuestTime::QuestTime()
{
	DBcore* db = t_current;
	if (!db) {
		return;
	}
	auto& u = db->Unit();
	if (!u.open || u.kind != UnitKind::Action || u.quest_depth++ > 0) {
		if (u.open && u.kind == UnitKind::Action) {
			db_ = db; // nested: only the depth is kept
		}
		return;
	}
	db_    = db;
	start_ = std::chrono::steady_clock::now();
}

QuestTime::~QuestTime()
{
	if (!db_) {
		return;
	}
	auto& u = db_->Unit();
	if (!u.open || u.quest_depth <= 0) {
		return; // the unit ended inside the event (it cannot from a scope, but be safe)
	}
	if (--u.quest_depth == 0) {
		u.quest_us += static_cast<uint64>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start_).count());
	}
}

OutsideUnit::OutsideUnit()
{
	DBcore* db = t_current;
	if (!db) {
		return;
	}
	auto& u = db->Unit();
	if (!u.open || u.suspended) {
		return;
	}
	db->UnitEndSegment();
	db->UnitSuspend(true);
	db_ = db;
}

OutsideUnit::~OutsideUnit()
{
	if (db_) {
		db_->UnitSuspend(false);
	}
}

} // namespace hs::db
