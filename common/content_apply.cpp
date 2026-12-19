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
#include "common/content_apply.h"
#include "common/hs_content_hold.h"

#include "common/content_aa.h"

#include "common/content_domains.h"
#include "common/content_publish.h"
#include "common/database.h"
#include "common/eqemu_logsys.h"
#include "common/strings.h"

#include "fmt/format.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <map>
#include <optional>
#include <set>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

namespace hs::content {

namespace {

std::mutex& SinkMutex()
{
	static std::mutex m;
	return m;
}

AuditSink& Sink()
{
	static AuditSink sink;
	return sink;
}

} // namespace

Changes ChangesSince(const State& journal, bool fresh, uint32 served_version)
{
	Changes c;
	c.fresh = fresh;
	for (const auto& [key, row] : journal.rows) {
		if (fresh) {
			if (row.deleted) {
				continue; // a full body carries no tombstones, and a fresh client holds nothing to delete
			}
			++c.added;
		}
		else if (row.version <= served_version) {
			continue;
		}
		else if (row.deleted) {
			++c.removed;
		}
		else {
			++c.changed;
		}
		c.keys.push_back(key);
		c.domains |= DomainBit(key.first);
	}
	return c;
}

const char* ApplyKindName(ApplyKind kind)
{
	switch (kind) {
	case ApplyKind::Apply: return "apply";
	case ApplyKind::Check: return "check";
	case ApplyKind::CheckAll: return "check all";
	case ApplyKind::Boot: return "boot";
	case ApplyKind::Undo: return "undo";
	case ApplyKind::Rollback: return "rollback";
	case ApplyKind::ImportApply: return "import-apply";
	case ApplyKind::Publish: return "publish";
	case ApplyKind::Adopt: return "adopt";
	}
	return "unknown";
}

void SetAuditSink(AuditSink sink)
{
	std::lock_guard<std::mutex> lock(SinkMutex());
	Sink() = std::move(sink);
}

AuditSink GetAuditSink()
{
	std::lock_guard<std::mutex> lock(SinkMutex());
	return Sink();
}

// SqlApplyStore

bool SqlApplyStore::EnsureTables(std::string& error)
{
	if (!Feed::EnsureTables(m_db)) {
		error = "hs_content_meta and hs_content_feed could not be created";
		return false;
	}
	return true;
}

uint64 SqlApplyStore::SessionId(std::string& error)
{
	auto r = m_db.QueryDatabase(std::string("SELECT CONNECTION_ID()"), false);
	if (!r.Success() || r.RowCount() != 1) {
		error = fmt::format("the connection's session could not be read: {}", r.ErrorMessage());
		return 0;
	}
	auto row = r.begin();
	return row[0] ? Strings::ToUnsignedBigInt(row[0]) : 0;
}

bool SqlApplyStore::CheckSession(std::string& error)
{
	if (!m_session) {
		return true; // nothing taken on this connection (a publish, in hs-control's transaction)
	}
	std::string why;
	const auto  now = SessionId(why);
	if (now == m_session) {
		return true;
	}
	error = now
		? "the connection to the content database was lost and opened again during the apply (its snapshot and "
		  "the publish lock went with the old session); nothing was applied, try again"
		: fmt::format("the connection to the content database was lost during the apply: {}", why);
	return false;
}

bool SqlApplyStore::BeginRead(std::string& error)
{
	// without the lock (an adopt) the session is taken here; a fresh one for every job
	if (!m_locked) {
		m_session = 0;
	}
	auto r = m_db.QueryDatabase(std::string("START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY"), false);
	if (!r.Success()) {
		error = fmt::format("the content could not be read in one snapshot: {}", r.ErrorMessage());
		return false;
	}
	if (!m_session) {
		m_session = SessionId(error);
		if (!m_session) {
			m_db.QueryDatabase(std::string("COMMIT"), false);
			return false;
		}
		return true;
	}
	// the lock's session must be the snapshot's (a reconnect between GET_LOCK and here dropped the lock)
	if (!CheckSession(error)) {
		m_db.QueryDatabase(std::string("COMMIT"), false);
		return false;
	}
	return true;
}

bool SqlApplyStore::SameSession(std::string& error)
{
	return CheckSession(error);
}

bool SqlApplyStore::ReadHold(std::string& held_by, std::string& error)
{
	std::vector<hs::content_hold::Hold> holds;
	if (!hs::content_hold::Read(m_db, holds, error)) {
		return false;
	}
	held_by = hs::content_hold::HeldMessage(holds);
	return true;
}

void SqlApplyStore::EndRead()
{
	m_db.QueryDatabase(std::string("COMMIT"), false);
}

bool SqlApplyStore::ReadJournal(State& journal, std::string& error)
{
	return Feed::ReadJournal(m_db, journal, error);
}

bool SqlApplyStore::ReadSource(Rows& rows, std::string& error)
{
	return Feed::ReadSource(m_db, rows, error);
}

bool SqlApplyStore::Begin(std::string& error)
{
	if (!m_db.TransactionBeginStrict().Success()) {
		error = "the journal's transaction could not start";
		return false;
	}
	// The meta row first, locked, before any consistent read makes the transaction's snapshot: an adopt (world's,
	// without the publish lock) notes its registry build in the same row (NoteRegistry), and under REPEATABLE READ
	// with innodb_snapshot_isolation (MariaDB 11.8's default) the journal's later write of that row fails with
	// "Record has changed since last read" if the adopt committed after the snapshot. Held, the adopt waits instead.
	auto meta = m_db.QueryDatabase(std::string("SELECT id FROM hs_content_meta WHERE id = 1 FOR UPDATE"), false);
	if (!meta.Success()) {
		m_db.TransactionRollbackStrict();
		error = fmt::format("hs_content_meta could not be locked: {}", meta.ErrorMessage());
		return false;
	}
	// DBcore opens a dropped connection again before START TRANSACTION without a word: the lock may be gone. Once the
	// strict transaction runs, a lost connection fails it, so checking here covers the rest up to the commit.
	if (!CheckSession(error)) {
		m_db.TransactionRollbackStrict();
		return false;
	}
	return true;
}

bool SqlApplyStore::Commit(std::string& error)
{
	if (m_db.TransactionStrictFailed()) {
		m_db.TransactionRollbackStrict();
		error = "the journal could not be written: a statement in the transaction failed";
		return false;
	}
	auto commit = m_db.TransactionCommitStrict();
	if (!commit.Success()) {
		m_db.TransactionRollbackStrict();
		error = fmt::format("the journal could not be committed: {}", commit.ErrorMessage());
		return false;
	}
	return true;
}

void SqlApplyStore::Rollback()
{
	m_db.TransactionRollbackStrict();
}

bool SqlApplyStore::WriteJournalBody(const State& next, const Changes& changes, std::string& error, ApplyContext* ctx)
{
	return Feed::WriteJournalBody(m_db, next, changes, error, ctx);
}

bool SqlApplyStore::MarkResend(const std::vector<RowKey>& keys, std::string& error)
{
	return Feed::MarkResend(m_db, keys, error);
}

int SqlApplyStore::Lock(uint32 timeout_seconds, std::string& error)
{
	m_locked  = false;
	m_session = 0;
	auto r    = m_db.QueryDatabase(
		fmt::format("SELECT GET_LOCK('{}', {}), CONNECTION_ID()", kPublishLock, timeout_seconds),
		false
	);
	if (!r.Success() || r.RowCount() != 1) {
		error = fmt::format("the publish lock could not be asked for: {}", r.ErrorMessage());
		return -1;
	}
	auto row = r.begin();
	if (!row[0]) {
		error = "the publish lock could not be taken (GET_LOCK returned NULL)";
		return -1;
	}
	if (Strings::ToInt(row[0]) != 1) {
		return 0;
	}
	m_locked  = true;
	m_session = row[1] ? Strings::ToUnsignedBigInt(row[1]) : 0;
	return 1;
}

void SqlApplyStore::Unlock()
{
	// on a new session (after a reconnect) this releases nothing, which is right: the old session's lock went with it
	m_db.QueryDatabase(fmt::format("SELECT RELEASE_LOCK('{}')", kPublishLock), false);
	m_locked  = false;
	m_session = 0;
}

void SqlApplyStore::Ping()
{
	m_db.ping();
}

bool SqlApplyStore::ReadServerRows(Rows& rows, std::string& error)
{
	return ReadServerHashes(m_db, rows, error);
}

int SqlApplyStore::ReadItemIds(std::vector<uint32>& ids, std::string& error)
{
	auto r = m_db.QueryDatabase(std::string("SELECT `id` FROM `items`"), false);
	if (!r.Success()) {
		error = fmt::format("items could not be read: {}", r.ErrorMessage());
		return -1;
	}
	ids.reserve(r.RowCount());
	for (auto row = r.begin(); row != r.end(); ++row) {
		if (row[0]) {
			ids.push_back(Strings::ToUnsignedInt(row[0]));
		}
	}
	return 1;
}

bool SqlApplyStore::ReadItems(
	const std::vector<uint32>& ids, const std::function<void(const ItemsRepository::Items&)>& each, std::string& error)
{
	constexpr size_t kBatch = 1000; // content-registry.md 5.1
	for (size_t at = 0; at < ids.size(); at += kBatch) {
		const auto end = std::min(ids.size(), at + kBatch);
		std::vector<std::string> list;
		list.reserve(end - at);
		for (size_t i = at; i < end; ++i) {
			list.push_back(std::to_string(ids[i]));
		}
		const auto rows = ItemsRepository::GetWhere(m_db, fmt::format("`id` IN ({})", Strings::Implode(",", list)));
		// the ids came from this snapshot: fewer rows is a failed read, not a delete
		if (rows.size() != end - at) {
			error = fmt::format("items could not be read ({} of {} rows in a batch)", rows.size(), end - at);
			return false;
		}
		for (const auto& row : rows) {
			each(row);
		}
	}
	return true;
}

bool SqlApplyStore::ReadReferences(uint8 domain, const std::vector<uint32>& ids, std::vector<Reference>& out, std::string& error)
{
	if (ids.empty()) {
		return true;
	}
	std::set<std::string> tables;
	{
		auto r = m_db.QueryDatabase(
			std::string("SELECT `TABLE_NAME` FROM information_schema.TABLES WHERE `TABLE_SCHEMA` = DATABASE()"), false
		);
		if (!r.Success()) {
			error = fmt::format("the content tables could not be listed: {}", r.ErrorMessage());
			return false;
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			if (row[0]) {
				tables.insert(row[0]);
			}
		}
	}

	const std::set<uint32> wanted(ids.begin(), ids.end());
	std::vector<std::string> list;
	for (const auto id : wanted) {
		list.push_back(std::to_string(id));
	}
	const auto in_list = Strings::Implode(",", list);

	for (const auto& src : ReferenceSources()) {
		if (src.domain != domain || !tables.count(src.table)) {
			continue;
		}
		auto r = m_db.QueryDatabase(ReferenceSql(src, in_list), false);
		if (!r.Success()) {
			error = fmt::format("{}.{} could not be read: {}", src.table, src.column, r.ErrorMessage());
			return false;
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			if (!row[0]) {
				continue;
			}
			for (const auto id : ListIds(row[0])) {
				if (wanted.count(id)) {
					out.push_back(Reference{domain, id, src.table});
				}
			}
		}
	}

	// AA rank effects whose effect holds a spell id (kSpellIdEffects: base1 is the base, base2 the limit)
	if (domain == kDomainSpells && tables.count("aa_rank_effects")) {
		auto r = m_db.QueryDatabase(AaRankEffectsSql(), false);
		if (!r.Success()) {
			error = fmt::format("aa_rank_effects could not be read: {}", r.ErrorMessage());
			return false;
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			const auto named = EffectSpellId(
				Strings::ToInt(row[0] ? row[0] : "0"), Strings::ToBigInt(row[1] ? row[1] : "0"),
				Strings::ToBigInt(row[2] ? row[2] : "0"), 0
			);
			if (named > 0 && wanted.count(static_cast<uint32>(named))) {
				out.push_back(Reference{domain, static_cast<uint32>(named), "aa_rank_effects"});
			}
		}
	}
	return true;
}

bool SqlApplyStore::ReadDamageShields(std::vector<std::pair<int32, uint8>>& out, std::string& error)
{
	auto r = m_db.QueryDatabase(std::string("SELECT `spellid`, `type` FROM `damageshieldtypes`"), false);
	if (!r.Success()) {
		error = fmt::format("damageshieldtypes could not be read: {}", r.ErrorMessage());
		return false;
	}
	out.reserve(r.RowCount());
	for (auto row = r.begin(); row != r.end(); ++row) {
		if (row[0]) {
			out.emplace_back(
				static_cast<int32>(Strings::ToInt(row[0])), static_cast<uint8>(Strings::ToUnsignedInt(row[1] ? row[1] : "0"))
			);
		}
	}
	return true;
}

bool SqlApplyStore::ReadAa(AaData& out, std::string& error)
{
	return ReadAaTables(m_db, out, error);
}

bool SqlApplyStore::WriteVersionRecord(const VersionRecord& v, bool fresh, std::string& error)
{
	for (const auto& sql : VersionSql(v, fresh, [&](const std::string& s) { return m_db.Escape(s); })) {
		auto r = m_db.QueryDatabase(sql, false);
		if (!r.Success()) {
			error = fmt::format("the version could not be recorded: {}", r.ErrorMessage());
			return false;
		}
	}
	return true;
}

bool SqlApplyStore::NoteRegistry(uint64 set, uint32 version, uint64 build, std::string& error)
{
	auto r = m_db.QueryDatabase(RegistryNoteSql(set, version, build), false);
	if (!r.Success()) {
		error = fmt::format("hs_content_meta.registry_version could not be written: {}", r.ErrorMessage());
		return false;
	}
	return true;
}

// History (slice R6)

bool SqlApplyStore::ReadHistoryFloor(uint32& floor, std::string& error)
{
	floor  = 0;
	auto r = m_db.QueryDatabase(std::string("SELECT history_from FROM hs_content_meta WHERE id = 1"), false);
	if (!r.Success()) {
		error = fmt::format("hs_content_meta.history_from could not be read: {}", r.ErrorMessage());
		return false;
	}
	if (r.RowCount()) {
		auto row = r.begin();
		floor    = row[0] ? Strings::ToUnsignedInt(row[0]) : 0;
	}
	return true;
}

bool SqlApplyStore::ReadSourceRows(
	uint8 domain, const std::vector<std::string>& keys, std::map<std::string, SourceRow>& out, std::string& error)
{
	const auto* t = FindHistoryTable(domain);
	if (!t) {
		error = fmt::format("domain {} has no table of its own", domain);
		return false;
	}
	const auto expr = domain == kDomainItems     ? ItemHashExpr()
		: domain == kDomainSpellServer             ? DamageShieldHashExpr()
		: AaDomain(domain)                         ? AaHashExpr(domain)
		                                           : std::string();
	return ReadHistoryRows(m_db, *t, keys, out, error, expr);
}

bool SqlApplyStore::ClearHistory(std::string& error)
{
	auto r = m_db.QueryDatabase(std::string("DELETE FROM hs_content_history"), false);
	if (!r.Success()) {
		error = fmt::format("hs_content_history could not be emptied: {}", r.ErrorMessage());
		return false;
	}
	return true;
}

bool SqlApplyStore::InsertHistory(const std::vector<HistoryEntry>& entries, std::string& error)
{
	constexpr size_t kStatementBytes = 2 * 1024 * 1024;
	std::vector<std::string> values;
	size_t                   bytes = 0;
	const auto               flush = [&]() {
		if (values.empty()) {
			return true;
		}
		auto r = m_db.QueryDatabase(
			fmt::format(
				"INSERT INTO hs_content_history (domain, row_key, version, op, row_data) VALUES {} "
				"ON DUPLICATE KEY UPDATE op = VALUES(op), row_data = VALUES(row_data)",
				Strings::Join(values, ",")
			),
			false
		);
		values.clear();
		bytes = 0;
		if (!r.Success()) {
			error = fmt::format("hs_content_history could not be written: {}", r.ErrorMessage());
			return false;
		}
		return true;
	};
	for (const auto& e : entries) {
		const auto packed = e.has_data ? PackHistory(e.data) : std::string();
		if (e.has_data && !e.data.empty() && packed.empty()) {
			error = fmt::format("the history of {} {} could not be compressed", e.domain, e.key);
			return false;
		}
		auto v = fmt::format(
			"({},'{}',{},{},{})",
			e.domain,
			m_db.Escape(e.key),
			e.version,
			e.op,
			e.has_data ? fmt::format("X'{}'", HistoryHex(packed)) : std::string("NULL")
		);
		bytes += v.size();
		values.push_back(std::move(v));
		if ((bytes >= kStatementBytes || values.size() >= kHistoryBatch) && !flush()) {
			return false;
		}
	}
	return flush();
}

bool SqlApplyStore::SetHistoryFloor(uint32 floor, std::string& error)
{
	auto r = m_db.QueryDatabase(fmt::format("UPDATE hs_content_meta SET history_from = {} WHERE id = 1", floor), false);
	if (!r.Success()) {
		error = fmt::format("hs_content_meta.history_from could not be written: {}", r.ErrorMessage());
		return false;
	}
	return true;
}

bool SqlApplyStore::ReadHistoryAt(
	uint8 domain, const std::vector<std::string>& keys, uint32 version, bool live_only,
	std::map<std::string, HistoryEntry>& out, std::string& error)
{
	for (size_t at = 0; at < keys.size(); at += kHistoryBatch) {
		std::vector<std::string> list;
		for (size_t i = at; i < std::min(keys.size(), at + kHistoryBatch); ++i) {
			list.push_back(fmt::format("'{}'", m_db.Escape(keys[i])));
		}
		auto r = m_db.QueryDatabase(
			fmt::format(
				"SELECT h.row_key, h.version, h.op, HEX(h.row_data), h.row_data IS NULL FROM hs_content_history h JOIN ("
				"SELECT row_key, MAX(version) AS v FROM hs_content_history WHERE domain = {} AND version <= {}{} AND "
				"row_key IN ({}) GROUP BY row_key) m ON h.domain = {} AND h.row_key = m.row_key AND h.version = m.v",
				domain,
				version,
				live_only ? " AND op = 1" : "",
				Strings::Implode(",", list),
				domain
			),
			false
		);
		if (!r.Success()) {
			error = fmt::format("hs_content_history could not be read: {}", r.ErrorMessage());
			return false;
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			HistoryEntry e;
			e.domain  = domain;
			e.key     = row[0] ? row[0] : "";
			e.version = Strings::ToUnsignedInt(row[1] ? row[1] : "0");
			e.op      = static_cast<uint8>(Strings::ToUnsignedInt(row[2] ? row[2] : "0"));
			e.has_data = !(row[4] && Strings::ToInt(row[4]) != 0);
			if (e.has_data) {
				std::string packed;
				if (!HistoryUnhex(row[3] ? row[3] : "", packed) || !UnpackHistory(packed, e.data, error)) {
					error = fmt::format("the history of {} {} at version {} is damaged: {}", domain, e.key, e.version, error);
					return false;
				}
			}
			out[e.key] = std::move(e);
		}
	}
	return true;
}

bool SqlApplyStore::RestoreRow(uint8 domain, const std::string& key, const std::string* json, std::string& error)
{
	const auto* t = FindHistoryTable(domain);
	if (!t) {
		error = fmt::format("domain {} has no table of its own", domain);
		return false;
	}
	return RestoreHistoryRow(m_db, *t, key, json, error);
}

bool SqlApplyStore::PruneHistory(uint32 days, int64 now, uint32& floor, size_t& removed, std::string& error)
{
	removed = 0;
	if (days == 0 || floor == 0) { // keep everything, or no baseline yet (nothing may move the floor but it)
		return true;
	}
	std::vector<std::pair<uint32, int64>> versions;
	{
		auto r = m_db.QueryDatabase(std::string("SELECT version, UNIX_TIMESTAMP(applied_at) FROM hs_content_versions"), false);
		if (!r.Success()) {
			error = fmt::format("hs_content_versions could not be read: {}", r.ErrorMessage());
			return false;
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			versions.emplace_back(
				Strings::ToUnsignedInt(row[0] ? row[0] : "0"), Strings::ToBigInt(row[1] ? row[1] : "0")
			);
		}
	}
	const uint32 cut = RetentionCut(versions, now ? now : static_cast<int64>(std::time(nullptr)), days);
	if (cut == 0 || cut <= floor) {
		return true;
	}
	std::vector<HistoryMark> marks;
	{
		auto r = m_db.QueryDatabase(
			fmt::format(
				"SELECT h.domain, h.row_key, h.version, h.op FROM hs_content_history h JOIN (SELECT domain, row_key FROM "
				"hs_content_history WHERE version <= {} GROUP BY domain, row_key HAVING COUNT(*) > 1) k ON "
				"h.domain = k.domain AND h.row_key = k.row_key WHERE h.version <= {}",
				cut,
				cut
			),
			false
		);
		if (!r.Success()) {
			error = fmt::format("hs_content_history could not be read for retention: {}", r.ErrorMessage());
			return false;
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			HistoryMark m;
			m.key     = RowKey{static_cast<uint8>(Strings::ToUnsignedInt(row[0] ? row[0] : "0")), row[1] ? row[1] : ""};
			m.version = Strings::ToUnsignedInt(row[2] ? row[2] : "0");
			m.op      = static_cast<uint8>(Strings::ToUnsignedInt(row[3] ? row[3] : "0"));
			marks.push_back(std::move(m));
		}
	}
	const auto doomed = RetentionDeletes(marks, cut);
	for (size_t at = 0; at < doomed.size(); at += kHistoryBatch) {
		std::vector<std::string> list;
		for (size_t i = at; i < std::min(doomed.size(), at + kHistoryBatch); ++i) {
			const auto& m = doomed[i];
			list.push_back(fmt::format("({},'{}',{})", m.key.first, m_db.Escape(m.key.second), m.version));
		}
		auto r = m_db.QueryDatabase(
			fmt::format(
				"DELETE FROM hs_content_history WHERE (domain, row_key, version) IN ({})", Strings::Implode(",", list)
			),
			false
		);
		if (!r.Success()) {
			error = fmt::format("hs_content_history could not be pruned: {}", r.ErrorMessage());
			return false;
		}
	}
	removed = doomed.size();
	if (!SetHistoryFloor(cut, error)) {
		return false;
	}
	floor = cut;
	return true;
}

bool SqlApplyStore::ReadKeyHistory(uint8 domain, const std::string& key, std::vector<KeyHistoryLine>& out, std::string& error)
{
	auto r = m_db.QueryDatabase(
		fmt::format(
			"SELECT h.version, h.op, v.version IS NOT NULL, IFNULL(v.applied_by, ''), IFNULL(v.applied_at, ''), "
			"IFNULL(v.kind, 0), IFNULL(v.rollback_to, 0), IFNULL(v.note, '') FROM hs_content_history h LEFT JOIN "
			"hs_content_versions v ON v.version = h.version WHERE h.domain = {} AND h.row_key = '{}' "
			"ORDER BY h.version DESC LIMIT {}",
			domain,
			m_db.Escape(key),
			kKeyHistoryShown
		),
		false
	);
	if (!r.Success()) {
		error = fmt::format("hs_content_history could not be read: {}", r.ErrorMessage());
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		KeyHistoryLine l;
		l.version     = Strings::ToUnsignedInt(row[0] ? row[0] : "0");
		l.op          = static_cast<uint8>(Strings::ToUnsignedInt(row[1] ? row[1] : "0"));
		l.known       = row[2] && Strings::ToInt(row[2]) != 0;
		l.applied_by  = row[3] ? row[3] : "";
		l.applied_at  = row[4] ? row[4] : "";
		l.kind        = static_cast<uint8>(Strings::ToUnsignedInt(row[5] ? row[5] : "0"));
		l.rollback_to = Strings::ToUnsignedInt(row[6] ? row[6] : "0");
		l.note        = row[7] ? row[7] : "";
		out.push_back(std::move(l));
	}
	return true;
}

namespace {

// hs_content_versions.kind (step4-plan.md "Migrations and tables")
uint8 VersionKind(ApplyKind k)
{
	switch (k) {
	case ApplyKind::Boot: return 2;
	case ApplyKind::Undo: return 3;
	case ApplyKind::Rollback: return 4;
	case ApplyKind::ImportApply: return 5;
	case ApplyKind::Publish: return 6;
	default: return 1;
	}
}

// The registry's part of one run (slice R3c): the segments it builds and what it read for them.
struct RegistryJob {
	bool                             build      = false; // segments to write
	uint64                           build_hash = 0;
	Pin                              prev;               // what they lie over; null: a full build
	std::unordered_set<uint32>       item_ids;           // items to read and build
	std::map<uint32, EQ::ItemData>   items;              // built records
	std::unordered_map<int32, uint8> shields;
	std::optional<AaData>            aa;                 // the AA rows of the version (a full build, or AAs changed)
	std::optional<AaData>            aa_tables;          // the AA tables as read in the snapshot (read once)
	// Slice R6: rows whose tables hold another edit, built from history instead (boot, adopt, selective apply), and
	// the records of retired ids a full build has no older segments for.
	std::map<RowKey, HistoryEntry>               held;
	std::map<uint32, EQ::ItemData>               retired_items;
	std::map<uint32, SPDat_Spell_Struct>         retired_spells;
};

// Which segments `target` plays by (content-registry.md 7.4). The published ones of the newest version at or below
// `committed` (a version whose journal is committed: a manifest is only written after the commit) when no row of
// domains 2, 16 or 17 in `view` changed after it and they map; else, when the tables match `target` (can_build),
// segments built for target.version over that version (or from scratch when it does not map); else, for an adopt
// (allow_stale), that version, stale; else none at all: a boot never labels the tables' content version with item or
// spell data of an older one.
void PlanRegistry(
	const ApplyInput& in, const State& target, const State& view, uint32 committed, bool can_build, bool allow_stale,
	RegistryJob& job, RegistryOutcome& out)
{
	job = RegistryJob{};
	out = RegistryOutcome{};
	if (in.registry_root.empty() || !KeepsRegistry(in.kind)) {
		return;
	}
	out.kept       = true;
	job.build_hash = BuildHash(in.rules);
	out.set_id     = target.set_id;
	out.build_hash = job.build_hash;
	if (target.set_id == 0 || target.version == 0) {
		out.note = "nothing has been applied, so there is no content version to build segments for";
		return;
	}

	uint32     have  = 0;
	const bool found = FindPublished(in.registry_root, target.set_id, job.build_hash, committed, have);

	// the published version, mapped (or the one served, already mapped); null with the reason when it does not map
	std::string unmapped;
	const auto  map_have = [&]() -> Pin {
		const auto& served = in.registry_served;
		if (served && served->SetId() == target.set_id && served->BuildHash() == job.build_hash &&
			served->Number() == have) {
			return served;
		}
		return LoadPublished(in.registry_root, target.set_id, have, job.build_hash, unmapped);
	};

	Pin  have_pin;
	bool have_mapped = false; // map_have ran
	if (found && !RegistryChangedAfter(view, have)) {
		have_pin    = map_have();
		have_mapped = true;
		if (have_pin) {
			out.ready   = true;
			out.reused  = true;
			out.version = have;
			out.note    = fmt::format("segments of version {} reused", have);
			return;
		}
		// a manifest whose segments do not map (a file gone or damaged): build them again when the tables allow
	}
	if (!can_build) {
		if (found && allow_stale && (!have_mapped || have_pin)) {
			out.ready   = true;
			out.stale   = true;
			out.version = have;
			out.note    = fmt::format(
				"segments of version {}: item and spell rows changed since then were edited again and wait for an apply",
				have
			);
		}
		else {
			out.note = fmt::format(
				"content version {} has no segments for build {}", target.version, Hex16(job.build_hash)
			);
			if (found && have_mapped && !have_pin) {
				out.note += fmt::format(" (version {} does not map: {})", have, unmapped);
			}
			else if (found) {
				out.note += fmt::format(" (the newest published, version {}, predates item or spell edits)", have);
			}
		}
		return;
	}

	job.build   = true;
	out.version = target.version;
	if (found) {
		job.prev = have_mapped ? have_pin : map_have();
		if (!job.prev) {
			out.note = fmt::format("version {} could not be mapped ({}): new bases", have, unmapped);
		}
	}
	out.full = !job.prev;
	for (const auto id : RegistryItemIds(target, job.prev ? job.prev->Number() : 0)) {
		job.item_ids.insert(id);
	}
}

// Inside the read snapshot: the item rows a build needs that CheckRegistry did not read, the damage shields `target`
// holds live (a row the version does not hold, new and left out of a selection or of a restored state, is not its
// data; held ones come from history after), and for a full build the AA tables.
bool ReadRegistry(ApplyStore& store, const ApplyInput& in, const State& target, RegistryJob& job, std::string& error)
{
	if (!job.build) {
		return true;
	}
	std::vector<uint32> missing;
	for (const auto id : job.item_ids) {
		if (!job.items.count(id)) {
			missing.push_back(id);
		}
	}
	std::sort(missing.begin(), missing.end());
	std::vector<Problem> problems;
	if (!store.ReadItems(
			missing,
			[&](const ItemsRepository::Items& row) {
				EQ::ItemData rec{};
				BuildItem(row, in.rules, Strictness::kLegacy, rec, problems);
				job.items[static_cast<uint32>(row.id)] = rec;
			},
			error)) {
		return false;
	}
	std::vector<std::pair<int32, uint8>> shields;
	if (!store.ReadDamageShields(shields, error)) {
		return false;
	}
	const bool journaled = target.set_id != 0 && target.version != 0;
	for (const auto& [id, type] : shields) {
		if (journaled) {
			const auto st = target.rows.find(RowKey{kDomainSpellServer, std::to_string(id)});
			if (st == target.rows.end() || st->second.deleted) {
				continue;
			}
		}
		job.shields[id] = type;
	}
	// the AA file (slice R5): built from the rows the version holds when there is no older one or an AA row changed
	// since it; otherwise the older version's is written again
	if (!job.prev || AaChangedAfter(target, job.prev->Number())) {
		if (!job.aa_tables) {
			AaData tables;
			if (!store.ReadAa(tables, error)) {
				return false;
			}
			job.aa_tables = std::move(tables);
		}
		std::map<RowKey, std::string> held;
		for (const auto& [key, e] : job.held) {
			if (AaDomain(key.first)) {
				held[key] = e.data;
			}
		}
		AaData aa;
		if (!AaForState(*job.aa_tables, target, held, aa, error)) {
			return false;
		}
		job.aa = std::move(aa);
	}
	job.aa_tables.reset();
	return true;
}

// After the read: the segment files of target.version (no manifest yet).
bool WriteRegistry(
	const ApplyInput& in, const State& target, RegistryJob& job, RegistryOutcome& reg, RegistryWritten& written,
	std::vector<std::string>& warnings, std::string& error)
{
	// A build's version has no usable segments: no manifest (files left by a run that stopped between them and the
	// manifest, or whose journal did not commit) or one that does not map. Either way no reader maps them, and a
	// published name is never replaced: they go first.
	{
		SegmentWriter writer(in.registry_root, target.set_id, job.build_hash);
		if (!writer.Unpublish(target.version, error)) {
			return false;
		}
	}
	RegistrySegments s;
	s.set_id          = target.set_id;
	s.version         = target.version;
	s.build_hash      = job.build_hash;
	s.compact_percent = in.compact_percent;
	s.prev            = job.prev;
	s.retired_items   = job.retired_items.empty() ? nullptr : &job.retired_items;
	s.retired_spells  = job.retired_spells.empty() ? nullptr : &job.retired_spells;
	const bool ok     = WriteRegistrySegments(
		in.registry_root, s, target, job.items, job.shields, job.aa ? &*job.aa : nullptr, written, error
	);
	job.items.clear(); // a full build holds every item record
	reg.aa_rebuilt = job.aa.has_value();
	job.aa.reset();
	if (!ok) {
		return false;
	}
	reg.items_base     = written.items_base;
	reg.spells_base    = written.spells_base;
	reg.item_delta     = written.item_delta;
	reg.spell_delta    = written.spell_delta;
	reg.changed_items  = written.changed_items;
	reg.changed_spells = written.changed_spells;
	for (const auto& w : written.warnings) {
		warnings.push_back("registry: " + w);
	}
	if (written.lost_retired) {
		warnings.push_back(
			fmt::format(
				"registry: {} retired ids have no record to keep (new bases, and no older segments of this build)",
				written.lost_retired
			)
		);
	}
	return true;
}

// Segments written for a version whose journal did not commit.
void DropRegistry(const ApplyInput& in, const State& target, const RegistryJob& job)
{
	if (!job.build) {
		return;
	}
	SegmentWriter writer(in.registry_root, target.set_id, job.build_hash);
	std::string   ignored;
	writer.Unpublish(target.version, ignored);
}

// Once the version is committed (or needed none): the manifest of what was built, "current", the meta row, and the
// files no version needs any more. Failures leave the registry not ready, with the reason in its note.
void FinishRegistry(
	ApplyStore& store, const ApplyInput& in, const RegistryJob& job, const RegistryWritten& written,
	RegistryOutcome& reg)
{
	if (!reg.kept || (!reg.ready && !job.build)) {
		return;
	}
	std::string error;
	Manifest    keep;
	if (job.build) {
		SegmentWriter writer(in.registry_root, reg.set_id, reg.build_hash);
		if (!writer.WriteManifest(written.manifest, error)) {
			reg.ready = false;
			reg.note  = fmt::format("the manifest of version {} could not be written: {}", reg.version, error);
			return;
		}
		keep      = written.manifest;
		reg.ready = true;
		reg.built = true;
		// keep the plan's reason for new bases ("version N could not be mapped (...): new bases")
		reg.note  = fmt::format(
			"segments of version {} built{}{}", reg.version, reg.full ? " (new bases)" : "",
			reg.note.empty() ? "" : "; " + reg.note
		);
	}
	else if (!ReadPublishedManifest(in.registry_root, reg.set_id, reg.version, reg.build_hash, keep, error)) {
		reg.ready = false;
		reg.note  = error;
		return;
	}
	// slice D5-2b: current.<build>, and (but for another release's build-segments) the legacy copy "current"
	if (!SegmentWriter::WriteCurrent(
			in.registry_root, CurrentLine{reg.set_id, reg.version, reg.build_hash}, error, !in.segments_only)) {
		reg.ready = false;
		reg.note  = fmt::format("\"current\" could not be written: {}", error);
		return;
	}
	if (in.segments_only) {
		return; // the running world's meta note and its files are not this run's to touch
	}
	if (!store.NoteRegistry(reg.set_id, reg.version, reg.build_hash, error)) {
		reg.note += fmt::format(" ({})", error); // informational: the files are the record
	}
	reg.pruned = PruneSegments(
		in.registry_root, keep, std::chrono::seconds(in.segment_keep_minutes * 60ull), nullptr
	);
}

// The registry's rules (content-registry.md 6, slices R3b and R3c), inside the read snapshot, after Plan: spells
// (domain 2) and items and spell server data (16, 17, journaled with the others since R3c) on every kind that plans.
// Errors go to out.problems, warnings to out.warnings. Item rows a registry build needs (job) are read in the same
// pass and built into job->items. False only for a read that failed (error).
bool CheckRegistry(
	ApplyStore& store, const ApplyInput& in, const State& journal, const State& next, const Changes& changes,
	const std::map<RowKey, HistoryEntry>& held, RegistryJob* job, ApplyOutput& out, std::string& error)
{
	const bool check_all = in.kind == ApplyKind::CheckAll;

	Findings findings;
	NextIds  ids;
	ids.spells = LiveSpellIds(next);

	// the items of the next state (read with the other domains since R3c)
	bool any_items = false;
	{
		const auto first = next.rows.lower_bound(RowKey{kDomainItems, std::string()});
		for (auto it = first; it != next.rows.end() && it->first.first == kDomainItems; ++it) {
			any_items = true;
			if (!it->second.deleted) {
				ids.items.insert(Strings::ToUnsignedInt(it->first.second));
			}
		}
	}
	ids.items_known = any_items;

	// spells: what Plan classed as added or changed (strict); the first apply of a set, baseline (legacy); and with
	// check all every unchanged row (legacy)
	const bool spells_journaled = !changes.fresh && DomainJournaled(journal, kDomainSpells);
	std::vector<std::pair<RowClass, const std::pair<const RowKey, Stored>*>> spells;
	{
		const auto first = next.rows.lower_bound(RowKey{kDomainSpells, std::string()});
		for (auto it = first; it != next.rows.end() && it->first.first == kDomainSpells; ++it) {
			if (it->second.deleted) {
				continue;
			}
			const auto cls = ClassOf(journal, spells_journaled, it->first, it->second);
			if (cls == RowClass::kUnchanged && !check_all) {
				continue;
			}
			spells.emplace_back(cls, &*it);
		}
	}
	if (!spells.empty() && !ids.items_known) {
		// a store without items rows (no items table read): the table's ids, if it has one
		std::vector<uint32> items;
		const int           got = store.ReadItemIds(items, error);
		if (got < 0) {
			return false;
		}
		ids.items.insert(items.begin(), items.end());
		ids.items_known = got > 0;
	}
	for (const auto& [cls, row] : spells) {
		CheckSpell(Strings::ToUnsignedInt(row->first.second), row->second.payload, cls, ids, findings);
	}
	out.checked_rows += spells.size();

	// what the next state's spells name (reagents; RecourseLink and effect slots), for retirements
	const auto spell_references = [&](uint8 domain, const std::set<uint32>& deleted, std::vector<Reference>& refs) {
		const auto first = next.rows.lower_bound(RowKey{kDomainSpells, std::string()});
		for (auto it = first; it != next.rows.end() && it->first.first == kDomainSpells; ++it) {
			if (it->second.deleted) {
				continue;
			}
			std::vector<uint32> named;
			SpellReferences(
				it->second.payload, domain == kDomainItems ? &named : nullptr, domain == kDomainSpells ? &named : nullptr
			);
			for (const auto id : named) {
				if (deleted.count(id) && id != Strings::ToUnsignedInt(it->first.second)) {
					refs.push_back(Reference{domain, id, fmt::format("spells_new (spell {})", it->first.second)});
				}
			}
		}
	};

	// ids deleted from a journaled domain: retirements, refused while content names them
	const auto deleted_of = [&](uint8 domain) {
		std::vector<uint32> deleted;
		for (const auto& key : changes.keys) {
			if (key.first != domain) {
				continue;
			}
			const auto it  = next.rows.find(key);
			const auto old = journal.rows.find(key);
			if (it != next.rows.end() && it->second.deleted && old != journal.rows.end() && !old->second.deleted) {
				deleted.push_back(Strings::ToUnsignedInt(key.second));
			}
		}
		return deleted;
	};
	for (const uint8 domain : {kDomainSpells, kDomainItems}) {
		const auto deleted = deleted_of(domain);
		if (deleted.empty()) {
			continue;
		}
		std::vector<Reference> refs;
		if (!store.ReadReferences(domain, deleted, refs, error)) {
			return false;
		}
		spell_references(domain, std::set<uint32>(deleted.begin(), deleted.end()), refs);
		CheckRetirements(domain, deleted, refs, findings);
	}

	// AAs (slice R5, content-registry.md 6.4): the rows the next state holds, judged when any of them changed (or with
	// check all); a delete of an applied ability or rank is refused
	const bool aa_changed = std::any_of(changes.keys.begin(), changes.keys.end(), [](const RowKey& k) {
		return AaDomain(k.first);
	});
	if (aa_changed || check_all) {
		CheckAaDeletes(journal, next, changes, findings);
		std::optional<AaData>  local;
		std::optional<AaData>& tables = job ? job->aa_tables : local;
		if (!tables) {
			AaData t;
			if (!store.ReadAa(t, error)) {
				return false;
			}
			tables = std::move(t);
		}
		std::map<RowKey, std::string> held_json;
		for (const auto& [key, e] : held) {
			if (AaDomain(key.first)) {
				held_json[key] = e.data;
			}
		}
		AaData aa;
		if (!AaForState(*tables, next, held_json, aa, error)) {
			return false;
		}
		std::set<std::pair<int32, int32>> strings; // (type, id): a rank's strings are checked against their own type
		{
			const auto first = next.rows.lower_bound(RowKey{kDomainStrings, std::string()});
			for (auto it = first; it != next.rows.end() && it->first.first == kDomainStrings; ++it) {
				const auto colon = it->first.second.find(':');
				if (!it->second.deleted && colon != std::string::npos) {
					strings.emplace(
						Strings::ToInt(it->first.second.substr(0, colon)), Strings::ToInt(it->first.second.substr(colon + 1))
					);
				}
			}
		}
		bool aa_journaled[4];
		for (uint8 d = kDomainAaAbility; d <= kDomainAaRankPrereq; ++d) {
			aa_journaled[d - kDomainAaAbility] = !changes.fresh && DomainJournaled(journal, d);
		}
		AaCheckContext actx;
		actx.check_all = check_all;
		actx.touched   = std::any_of(changes.keys.begin(), changes.keys.end(), [&](const RowKey& k) {
			return AaDomain(k.first) && aa_journaled[k.first - kDomainAaAbility];
		});
		actx.spells    = &ids.spells;
		actx.strings   = strings.empty() ? nullptr : &strings; // a store without strings: not checked
		actx.class_of  = [&](uint8 d, const std::string& key) -> std::optional<RowClass> {
			const auto it = next.rows.find(RowKey{d, key});
			if (it == next.rows.end() || it->second.deleted || !AaDomain(d)) {
				return std::nullopt;
			}
			return ClassOf(journal, aa_journaled[d - kDomainAaAbility], it->first, it->second);
		};
		CheckAa(aa, actx, findings);
		out.checked_rows += aa.abilities.size() + aa.ranks.size();
	}

	// items and spell server data: added and changed always; everything with check all; every row the first time
	// its domain is journaled (baseline, legacy)
	const bool items_journaled   = !changes.fresh && DomainJournaled(journal, kDomainItems);
	const bool shields_journaled = !changes.fresh && DomainJournaled(journal, kDomainSpellServer);
	std::unordered_map<uint32, RowClass> classes;
	std::vector<uint32>                  read;
	{
		const auto first = next.rows.lower_bound(RowKey{kDomainItems, std::string()});
		for (auto it = first; it != next.rows.end() && it->first.first <= kDomainSpellServer; ++it) {
			if (it->second.deleted) {
				continue;
			}
			const bool item = it->first.first == kDomainItems;
			const auto cls  = ClassOf(journal, item ? items_journaled : shields_journaled, it->first, it->second);
			if (cls == RowClass::kUnchanged && !check_all) {
				continue;
			}
			const auto id = Strings::ToUnsignedInt(it->first.second);
			if (item) {
				classes[id] = cls;
				read.push_back(id);
			}
			else {
				CheckDamageShield(id, cls, ids, findings);
				++out.checked_rows;
			}
		}
	}
	if (job) {
		read.insert(read.end(), job->item_ids.begin(), job->item_ids.end());
	}
	std::sort(read.begin(), read.end());
	read.erase(std::unique(read.begin(), read.end()), read.end());

	ItemCheckContext     ctx{in.rules, ids, in.served_item};
	std::vector<Problem> built_problems;
	const bool           read_ok = store.ReadItems(
		read,
		[&](const ItemsRepository::Items& row) {
			const auto id = static_cast<uint32>(row.id);
			const auto it = classes.find(id);
			if (it != classes.end()) {
				CheckItem(row, it->second, ctx, findings);
				++out.checked_rows;
			}
			if (job && job->item_ids.count(id)) {
				EQ::ItemData rec{};
				BuildItem(row, in.rules, Strictness::kLegacy, rec, built_problems);
				job->items[id] = rec;
			}
		},
		error
	);
	if (!read_ok) {
		return false;
	}

	for (auto& f : findings) {
		(f.error ? out.problems : out.warnings).push_back(f.Text());
	}
	return true;
}

// The part of changes in domains 16 and 17 (items and spell server data), or with aa in 18-21, counted against the
// journal.
Changes ServerChanges(const State& journal, const State& next, const Changes& changes, bool aa = false)
{
	Changes sc;
	sc.fresh = changes.fresh;
	for (const auto& key : changes.keys) {
		if (aa ? !AaDomain(key.first) : (key.first != kDomainItems && key.first != kDomainSpellServer)) {
			continue;
		}
		const auto it  = next.rows.find(key);
		const auto old = journal.rows.find(key);
		if (it != next.rows.end() && it->second.deleted) {
			++sc.removed;
		}
		else if (!changes.fresh && old != journal.rows.end() && !old->second.deleted) {
			++sc.changed;
		}
		else {
			++sc.added;
		}
		sc.keys.push_back(key);
		sc.domains |= DomainBit(key.first);
	}
	return sc;
}

// ---- history (slice R6) ----

// Keys by domain, in key order.
std::map<uint8, std::vector<std::string>> ByDomain(const std::vector<RowKey>& keys)
{
	std::map<uint8, std::vector<std::string>> out;
	for (const auto& k : keys) {
		out[k.first].push_back(k.second);
	}
	return out;
}

// Whether a domain keeps history and can be written back: the built-in tables, and handlers with history and restore.
bool Restorable(uint8 domain)
{
	if (FindHistoryTable(domain)) {
		return true;
	}
	const auto* h = FindDomainHandler(domain);
	return h && h->history && h->restore;
}

// The source rows of these keys as history keeps them, from the tables (the current read or transaction).
bool SourceRowsOf(ApplyStore& store, const std::vector<RowKey>& keys, std::map<RowKey, SourceRow>& out, std::string& error)
{
	for (const auto& [domain, list] : ByDomain(keys)) {
		if (FindHistoryTable(domain)) {
			std::map<std::string, SourceRow> rows;
			if (!store.ReadSourceRows(domain, list, rows, error)) {
				return false;
			}
			for (auto& [key, row] : rows) {
				out[RowKey{domain, key}] = std::move(row);
			}
			continue;
		}
		const auto* h = FindDomainHandler(domain);
		if (!h || !h->history) {
			continue; // a domain that keeps no history (rollback refuses when its rows changed)
		}
		std::map<std::string, std::string> rows;
		if (!h->history(store.Db(), list, rows, error)) {
			error = fmt::format("the history of {} could not be read: {}", DomainName(domain), error);
			return false;
		}
		for (auto& [key, data] : rows) {
			SourceRow r;
			r.data = std::move(data);
			out[RowKey{domain, key}] = std::move(r);
		}
	}
	return true;
}

// A domain built from a shared source (DomainHandler::group, the policy table: 6 and 24) keeps that whole source as its
// history row, and HistoryAt hands that row to the partner too: so it must also be what `next` holds for the partner
// (its payload from the same row, or no live row when that payload is empty). Else the row holds an edit of the
// partner this version does not apply (a selection of one of them, or an edit committed while the apply ran).
bool GroupMatches(const State& next, const RowKey& key, const std::string& data, std::string& error)
{
	const auto* h = FindDomainHandler(key.first);
	if (!h || !h->group) {
		return true;
	}
	const auto* p = FindDomainHandler(h->group);
	if (!p || !p->payload) {
		return true;
	}
	std::string payload;
	if (!p->payload(data, payload, error)) {
		error = fmt::format("the history of {} {}: {}", DomainName(key.first), key.second, error);
		return false;
	}
	const auto st   = next.rows.find(RowKey{h->group, key.second});
	const bool live = st != next.rows.end() && !st->second.deleted;
	const bool same = live ? Hash(payload) == st->second.hash : payload.empty();
	if (!same) {
		error = fmt::format(
			"{} {} shares its table with {}, whose rows there are not the ones this version applies; apply both",
			DomainName(key.first),
			key.second,
			DomainName(h->group)
		);
		return false;
	}
	return true;
}

// The history entries of one version (content-registry.md 11): every changed key at next.version, and with baseline
// every other journaled key at the version its row has (live rows with their source row, tombstones without). Each
// row is checked against the hash the journal gives it, so history never holds a row the version did not apply (an
// edit committed while the apply ran). Written in batches.
bool WriteHistoryOf(
	ApplyStore& store, const State& next, const Changes& changes, bool baseline, size_t& written, std::string& error)
{
	std::vector<RowKey> keys = changes.keys;
	if (baseline) {
		std::set<RowKey> changed(changes.keys.begin(), changes.keys.end());
		for (const auto& [key, row] : next.rows) {
			if (!changed.count(key)) {
				keys.push_back(key);
			}
		}
	}
	for (size_t at = 0; at < keys.size(); at += kHistoryBatch) {
		const std::vector<RowKey> batch(keys.begin() + at, keys.begin() + std::min(keys.size(), at + kHistoryBatch));
		std::map<RowKey, SourceRow> rows;
		if (!SourceRowsOf(store, batch, rows, error)) {
			return false;
		}
		std::vector<HistoryEntry> entries;
		for (const auto& key : batch) {
			const auto st = next.rows.find(key);
			if (st == next.rows.end()) {
				continue;
			}
			const auto* handler = FindDomainHandler(key.first);
			if (!FindHistoryTable(key.first) && (!handler || !handler->history)) {
				continue;
			}
			HistoryEntry e;
			e.domain  = key.first;
			e.key     = key.second;
			e.version = st->second.version;
			const auto row = rows.find(key);
			if (st->second.deleted) {
				e.op = kHistoryDelete;
				if (row != rows.end() && !FindHistoryTable(key.first)) {
					if (!GroupMatches(next, key, row->second.data, error)) {
						return false;
					}
					e.has_data = true; // a handler's source that outlives its row (the policy table)
					e.data     = row->second.data;
				}
				entries.push_back(std::move(e));
				continue;
			}
			if (row == rows.end()) {
				error = fmt::format(
					"{} {} is gone from its table since the apply read it; apply again", DomainName(key.first), key.second
				);
				return false;
			}
			uint64 hash = 0;
			if (row->second.hash) {
				hash = *row->second.hash;
			}
			else if (!HistoryHash(key.first, row->second.data, hash, error)) {
				// domains hashed in SQL (16-21) come with their hash (ReadSourceRows): none means it could not be read
				error = fmt::format("the history of {} {}: {}", DomainName(key.first), key.second, error);
				return false;
			}
			if (hash != st->second.hash) {
				error = fmt::format(
					"{} {} changed while the apply ran (its row is not the one this version applies); apply again",
					DomainName(key.first),
					key.second
				);
				return false;
			}
			if (!GroupMatches(next, key, row->second.data, error)) {
				return false;
			}
			e.op       = kHistoryUpsert;
			e.has_data = true;
			e.data     = row->second.data;
			entries.push_back(std::move(e));
		}
		if (!store.InsertHistory(entries, error)) {
			return false;
		}
		written += entries.size();
	}
	return true;
}

// The newest history entry of each key at or below version; a domain with a group (policy 6 and 24) takes the newer
// of its own and its partner's entry for the same key.
bool HistoryAt(
	ApplyStore& store, const std::vector<RowKey>& keys, uint32 version, bool live_only, std::map<RowKey, HistoryEntry>& out,
	std::string& error)
{
	for (const auto& [domain, list] : ByDomain(keys)) {
		std::map<std::string, HistoryEntry> found;
		if (!store.ReadHistoryAt(domain, list, version, live_only, found, error)) {
			return false;
		}
		const auto* h = FindDomainHandler(domain);
		if (h && h->group) {
			std::map<std::string, HistoryEntry> partner;
			if (!store.ReadHistoryAt(h->group, list, version, live_only, partner, error)) {
				return false;
			}
			for (auto& [key, e] : partner) {
				const auto it = found.find(key);
				if (it == found.end() || e.version > it->second.version) {
					e.domain   = domain;
					found[key] = std::move(e);
				}
			}
		}
		for (auto& [key, e] : found) {
			out[RowKey{domain, key}] = std::move(e);
		}
	}
	return true;
}

// Rows whose tables hold another edit, as history has them at `version`: every key must have a live entry (or, for a
// handler's group source, data).
bool ReadHeld(
	ApplyStore& store, const std::vector<RowKey>& keys, uint32 version, std::map<RowKey, HistoryEntry>& out,
	std::string& error)
{
	if (keys.empty()) {
		return true;
	}
	if (!HistoryAt(store, keys, version, false, out, error)) {
		return false;
	}
	for (const auto& key : keys) {
		const auto it = out.find(key);
		if (it == out.end() || !it->second.has_data) {
			error = fmt::format(
				"history has no copy of {} {} as version {} applied it", DomainName(key.first), key.second, version
			);
			return false;
		}
	}
	return true;
}

// The row an apply plans with for a held key: its journal hash, and for a payload domain the payload from history
// (checked against that hash).
bool HeldRow(const State& journal, const HistoryEntry& e, Row& row, std::string& error)
{
	const auto st = journal.rows.find(e.Key());
	if (st == journal.rows.end() || st->second.deleted) {
		error = fmt::format("{} {} is not live in the journal", DomainName(e.domain), e.key);
		return false;
	}
	std::string payload;
	bool        hashed = false;
	if (!HistoryPayload(e.domain, e.data, payload, hashed, error)) {
		return false;
	}
	if (hashed) {
		// no payload to check against the journal's hash: the entry must be the one that version wrote (a gap in
		// history, e.g. a version applied by a binary without it, leaves an older row that is not what it applied)
		bool matches = false;
		if (HashedDomain(e.domain)) {
			matches = e.op == kHistoryUpsert && e.version == st->second.version;
		}
		else {
			matches = Hash(e.data) == st->second.hash; // a handler domain hashed as Hash(row_data)
		}
		if (!matches) {
			error = fmt::format(
				"history has no copy of {} {} as version {} applied it (its newest entry is from version {})",
				DomainName(e.domain),
				e.key,
				st->second.version,
				e.version
			);
			return false;
		}
		row = HashedRow(e.domain, e.key, st->second.hash);
		return true;
	}
	if (Hash(payload) != st->second.hash) {
		error = fmt::format(
			"the history of {} {} does not match the journal's hash of it", DomainName(e.domain), e.key
		);
		return false;
	}
	row = Row{e.domain, e.key, std::move(payload)};
	return true;
}

// Held rows into a state the registry builds from (boot, adopt): the journal's version and hash, and the payload.
bool PutHeld(const State& journal, const std::map<RowKey, HistoryEntry>& held, State& target, std::string& error)
{
	for (const auto& [key, e] : held) {
		Row row;
		if (!HeldRow(journal, e, row, error)) {
			return false;
		}
		const auto& st = journal.rows.at(key);
		Stored      s;
		s.version = st.version;
		s.hash    = st.hash;
		s.payload = std::move(row.payload);
		target.rows[key] = std::move(s);
	}
	return true;
}

// The held item ids are not read from the table (it holds another edit): their records come from history. Held items
// the build does not need are dropped.
void SkipHeldItems(RegistryJob& job)
{
	for (auto it = job.held.begin(); it != job.held.end();) {
		if (it->first.first == kDomainItems) {
			const auto id = Strings::ToUnsignedInt(it->first.second);
			if (!job.item_ids.erase(id)) {
				it = job.held.erase(it);
				continue;
			}
		}
		++it;
	}
}

// After ReadRegistry: the held items' records and damage shields from history.
bool BuildHeld(const ApplyInput& in, RegistryJob& job, size_t& rebuilt, std::string& error)
{
	if (!job.build) {
		return true;
	}
	std::vector<Problem> problems;
	for (const auto& [key, e] : job.held) {
		const auto id = Strings::ToUnsignedInt(key.second);
		if (key.first == kDomainItems) {
			ItemsRepository::Items row;
			if (!HistoryItem(e.data, row, error)) {
				return false;
			}
			EQ::ItemData rec{};
			BuildItem(row, in.rules, Strictness::kLegacy, rec, problems);
			job.items[id] = rec;
			++rebuilt;
		}
		else if (key.first == kDomainSpellServer) {
			uint8 type = 0;
			if (!HistoryShield(e.data, type, error)) {
				return false;
			}
			job.shields[static_cast<int32>(id)] = type;
			++rebuilt;
		}
		else if (key.first == kDomainSpells || AaDomain(key.first)) {
			++rebuilt; // in the state the segments are built from (spells), or the AA file ReadRegistry built
		}
	}
	return true;
}

// A full build: the records of retired items and spells, from the last row each had (history), so they stay known
// (content-registry.md 6.5) when no older segments of this build hold them.
bool RetiredFromHistory(ApplyStore& store, const ApplyInput& in, const State& target, RegistryJob& job, std::string& error)
{
	if (!job.build || job.prev || !store.HistoryOn()) {
		return true;
	}
	std::vector<RowKey> retired;
	for (const uint8 d : {kDomainSpells, kDomainItems}) {
		for (auto it = target.rows.lower_bound(RowKey{d, std::string()}); it != target.rows.end() && it->first.first == d;
			++it) {
			if (it->second.deleted) {
				retired.push_back(it->first);
			}
		}
	}
	if (retired.empty()) {
		return true;
	}
	std::map<RowKey, HistoryEntry> last;
	if (!HistoryAt(store, retired, target.version, true, last, error)) {
		return false;
	}
	std::vector<Problem>     problems;
	std::vector<const char*> fields;
	std::string              line;
	for (const auto& [key, e] : last) {
		const auto id = Strings::ToUnsignedInt(key.second);
		if (key.first == kDomainItems) {
			ItemsRepository::Items row;
			if (!HistoryItem(e.data, row, error)) {
				return false;
			}
			EQ::ItemData rec{};
			BuildItem(row, in.rules, Strictness::kLegacy, rec, problems);
			job.retired_items[id] = rec;
			continue;
		}
		bool hashed = false;
		if (!HistoryPayload(kDomainSpells, e.data, line, hashed, error)) {
			return false;
		}
		if (!SplitSpellLine(line, fields)) {
			continue;
		}
		const auto         shield = job.shields.find(static_cast<int32>(id));
		SPDat_Spell_Struct rec{};
		if (BuildSpell(fields, static_cast<int32>(id), shield != job.shields.end() ? shield->second : 0, rec)) {
			job.retired_spells[id] = rec;
		}
	}
	return true;
}

// The held registry rows of `withheld` (rows of 2, 16 and 17 the tables hold another edit of) from history at the
// journal's version: into target (before PlanRegistry) and `held` (the job's, after it). False with why when history
// cannot give them.
bool HoldRegistryRows(
	ApplyStore& store, const State& journal, const std::vector<RowKey>& withheld, State& target,
	std::map<RowKey, HistoryEntry>& held, std::string& error)
{
	std::vector<RowKey> keys;
	for (const auto& k : withheld) {
		if (RegistryDomain(k.first)) {
			keys.push_back(k);
		}
	}
	if (keys.empty()) {
		return true;
	}
	if (!store.HistoryOn()) {
		error = "this server keeps no content history";
		return false;
	}
	return ReadHeld(store, keys, journal.version, held, error) && PutHeld(journal, held, target, error);
}

// One line about the registry for the result message.
std::string RegistryText(const RegistryOutcome& r)
{
	if (!r.kept) {
		return {};
	}
	if (!r.ready) {
		return fmt::format(". Registry: not ready: {}", r.note);
	}
	std::string text = fmt::format(". Registry: {}", r.note);
	if (r.built) {
		text += fmt::format(
			" ({} items and {} spells changed; items {}, spells {})",
			r.changed_items,
			r.changed_spells,
			r.items_base ? "new base" : fmt::format("delta of {}", r.item_delta),
			r.spells_base ? "new base" : fmt::format("delta of {}", r.spell_delta)
		);
		if (r.aa_rebuilt) {
			text += "; AA file rebuilt";
		}
	}
	return text;
}

} // namespace

bool MakesRegistryVersion(const State& journal, const State& next, const Changes& changes)
{
	if (next.set_id != journal.set_id) {
		return true;
	}
	return std::any_of(changes.keys.begin(), changes.keys.end(), [](const RowKey& k) { return RegistryDomain(k.first); });
}

// RunApply

ApplyOutput RunApply(Database& db, const ApplyInput& in)
{
	SqlApplyStore store(db);
	return RunApply(store, in);
}

ApplyOutput RunApply(ApplyStore& store, const ApplyInput& in)
{
	ApplyOutput out;
	out.kind = in.kind;
	const auto started = std::chrono::steady_clock::now();

	const bool publish = in.kind == ApplyKind::Publish;
	const bool adopt   = in.kind == ApplyKind::Adopt;
	const bool check   = in.kind == ApplyKind::Check || in.kind == ApplyKind::CheckAll;
	const bool rolls   = RollsBack(in.kind);
	bool       txn_open = false; // undo and rollback: their own transaction, from the first read to the commit

	const auto fail = [&](const std::string& why) -> ApplyOutput& {
		if (txn_open) {
			store.Rollback(); // every row written back goes with it
			txn_open = false;
		}
		out.ok      = false;
		out.error   = why;
		out.message = fmt::format("Content not applied: {}", why);
		// a refused apply or adopt leaves the registry as it was (what it planned was not built); the boot's comes
		// from boot_registry
		out.registry = RegistryOutcome{};
		return out;
	};

	switch (in.kind) {
	case ApplyKind::ImportApply:
		// content:import writes the tables and leaves the apply to the admin (content-registry.md 12, slice R8)
		return fail("import-apply is not a kind of its own: content:import, then #content apply");
	default:
		break;
	}
	if (in.segments_only && in.kind != ApplyKind::Adopt) {
		return fail(fmt::format("segments only is for adopt, not {}", ApplyKindName(in.kind)));
	}
	if (!in.only.Empty() && in.kind != ApplyKind::Apply && in.kind != ApplyKind::Publish && !check) {
		return fail(fmt::format("a selection is for apply, check and publish, not {}", ApplyKindName(in.kind)));
	}

	// 1. DDL commits implicitly: never inside a publish's transaction (hs-control creates its tables first)
	std::string error;
	if (!publish && !store.EnsureTables(error)) {
		return fail(error);
	}

	// 2. The read phase, in one snapshot. A publish reads inside the caller's transaction, and sees its writes; undo
	// and rollback read inside their own (content-registry.md 11: the rows go back first, then the apply reads them).
	const bool snapshot = !publish && !rolls;
	bool       reading  = false;
	const auto end_read = [&] {
		if (reading) {
			store.EndRead();
			reading = false;
		}
	};
	if (snapshot) {
		if (!store.BeginRead(error)) {
			return fail(error);
		}
		reading = true;
	}
	if (rolls) {
		if (!store.HistoryOn()) {
			return fail("this server keeps no content history");
		}
		if (!store.Begin(error)) {
			return fail(error);
		}
		txn_open = true;
	}

	State           journal;
	Rows            source;
	std::map<RowKey, HistoryEntry> selective_held; // selective apply: unselected edited rows, as history has them
	bool            have_journal = false;
	bool            have_source  = false;
	RegistryJob     job;
	RegistryWritten written;

	// The boot's registry when the apply failed (content-registry.md 7.4, "it fails validation"): the published
	// segments of the journal's version; without them (a new build, a cleared folder), slice R6: the journal's version
	// rebuilt, the rows the tables hold other edits of taken from history (restored: what Restore serves, withheld:
	// the rows it left out). Never from tables that do not match the journal.
	const auto boot_registry = [&](const State* restored, const std::vector<RowKey>* withheld) {
		if (in.kind != ApplyKind::Boot || !have_journal) {
			return;
		}
		PlanRegistry(in, journal, journal, journal.version, false, false, job, out.registry);
		if (!out.registry.ready && out.registry.kept && restored && withheld && store.HistoryOn() &&
			journal.set_id != 0 && journal.version != 0) {
			const auto                     missing = out.registry;
			std::string                    why;
			State                          target = *restored;
			std::map<RowKey, HistoryEntry> held;
			bool                           built  = false;
			if (HoldRegistryRows(store, journal, *withheld, target, held, why)) {
				PlanRegistry(in, target, journal, journal.version, true, false, job, out.registry);
				job.held = std::move(held);
				SkipHeldItems(job);
				built = job.build && ReadRegistry(store, in, target, job, why) && BuildHeld(in, job, out.rebuilt, why) &&
					RetiredFromHistory(store, in, target, job, why) &&
					WriteRegistry(in, target, job, out.registry, written, out.warnings, why);
				if (!built && job.build) {
					DropRegistry(in, target, job);
				}
			}
			if (built) {
				FinishRegistry(store, in, job, written, out.registry);
				if (out.registry.ready) {
					out.registry.note += fmt::format(
						"; rebuilt for content version {} from the tables and history ({} rows from history)",
						journal.version,
						out.rebuilt
					);
				}
				return;
			}
			job          = RegistryJob{};
			out.registry = missing;
			out.registry.note += fmt::format("; history could not rebuild it: {}", why);
		}
		FinishRegistry(store, in, job, written, out.registry);
	};

	// The fail path when the feed serves nothing yet: what Restore gives for the last applied version, with the
	// fed rows it leaves out marked resend first. Never for a publish or a check (they serve nothing).
	const auto fail_restore = [&](const std::string& why) -> ApplyOutput& {
		end_read();
		fail(why);
		if (publish || check || in.feed_loaded || !have_journal || !have_source || journal.set_id == 0 ||
			journal.version == 0) {
			boot_registry(nullptr, nullptr);
			return out;
		}
		out.journal_version = journal.version;
		out.journal_rows    = journal.rows.size();

		std::vector<RowKey> withheld;
		auto                restored = Restore(journal, source, &withheld);
		std::string         mark_error;
		if (!store.MarkResend(ResendKeys(journal, withheld), mark_error)) {
			out.restore_error = mark_error;
			boot_registry(&restored, &withheld);
			return out;
		}
		out.withheld = withheld.size();
		out.full     = BuildTransfer(restored, 0);
		boot_registry(&restored, &withheld);
		out.restored = std::move(restored);
		return out;
	};

	if (!store.ReadJournal(journal, error)) {
		return fail_restore(error);
	}
	have_journal        = true;
	out.journal_set     = journal.set_id;
	out.journal_version = journal.version;
	out.journal_rows    = journal.rows.size();
	if (!store.ReadSource(source, error)) {
		return fail_restore(error);
	}
	// domains 16 and 17, hashed in SQL (slice R3b), journaled with the others since R3c
	if (!store.ReadServerRows(source, error)) {
		return fail_restore(error);
	}
	have_source = true;

	// a connection lost and opened again mid-read read part of it outside the snapshot: nothing it read is trusted
	// (nor restored from), and a lock kind has lost its lock
	const auto lost_session = [&]() -> bool {
		if (publish || store.SameSession(error)) {
			return false;
		}
		have_source = false; // no Restore from a read that is not one moment
		return true;
	};

	// Adopt: the journal someone else wrote, as far as the tables still match it. Never Plan, never a new version.
	if (adopt) {
		if (lost_session()) {
			end_read();
			return fail(error);
		}
		if (journal.set_id == 0 || journal.version == 0) {
			end_read();
			out.ok      = true;
			out.message = "Content not adopted: nothing has been applied";
			return out;
		}
		const bool fresh = journal.set_id != in.served_set;
		if (!fresh && journal.version <= in.served_version) {
			end_read();
			out.ok      = true;
			out.message = fmt::format("Content version {} is already served", in.served_version);
			return out;
		}

		std::vector<RowKey> withheld;
		auto                restored = Restore(journal, source, &withheld);

		// the registry: segments of the journal's version, built from the tables, and the item and spell rows edited
		// since the publish from history (slice R6); without history for them the registry stays on the last version
		// that matches (stale)
		const bool registry_withheld = std::any_of(withheld.begin(), withheld.end(), [](const RowKey& k) {
			return RegistryDomain(k.first);
		});
		State                          target = restored;
		std::map<RowKey, HistoryEntry> held;
		std::string                    held_error;
		const bool                     from_history =
			registry_withheld && HoldRegistryRows(store, journal, withheld, target, held, held_error);
		PlanRegistry(
			in, target, journal, journal.version, !registry_withheld || from_history, true, job, out.registry
		);
		job.held = std::move(held);
		SkipHeldItems(job);
		if (registry_withheld && !from_history && !held_error.empty()) {
			out.registry.note += fmt::format(" (history could not give the edited rows: {})", held_error);
		}
		if (!ReadRegistry(store, in, target, job, error) || !BuildHeld(in, job, out.rebuilt, error) ||
			!RetiredFromHistory(store, in, target, job, error)) {
			end_read();
			return fail(fmt::format("version {} cannot be served ({})", journal.version, error));
		}
		if (lost_session()) {
			end_read();
			return fail(error);
		}
		end_read();

		if (!in.segments_only && !store.MarkResend(ResendKeys(journal, withheld), error)) {
			return fail(fmt::format("version {} cannot be served ({})", journal.version, error));
		}
		if (job.build && !WriteRegistry(in, target, job, out.registry, written, out.warnings, error)) {
			DropRegistry(in, target, job);
			job.build          = false;
			out.registry.ready = false;
			out.registry.note  = fmt::format("the segments of version {} could not be written: {}", journal.version, error);
		}
		FinishRegistry(store, in, job, written, out.registry);

		out.ok       = true;
		out.changed  = true;
		out.withheld = withheld.size();
		out.changes  = ChangesSince(journal, fresh, in.served_version);
		if (!fresh) { // a drift repair of a handler's own table moved no journal row (content_domains.h, moved)
			out.moved_domains = HandlerMovedSince(store.Db(), in.served_version);
			out.changes.domains |= out.moved_domains;
		}
		out.full     = BuildTransfer(restored, 0);
		out.next     = std::move(restored);
		out.message  = fmt::format(
			"Content adopted: version {} (set {:016x}), {} rows changed",
			out.next.version,
			out.next.set_id,
			out.changes.keys.size()
		);
		if (out.withheld) {
			out.message += fmt::format(
				"; {} rows were edited after it and wait for the next apply (content version {} needs an apply)",
				out.withheld,
				out.next.version
			);
		}
		out.message += RegistryText(out.registry);
		return out;
	}

	// Undo and rollback (content-registry.md 11): in this transaction, refuse when the tables hold unapplied edits,
	// write the row of every key changed after the target back as history has it at the target, then read the
	// content again: the apply below makes the new version from what is now in the tables.
	if (rolls) {
		if (journal.set_id == 0 || journal.version == 0) {
			return fail("nothing has been applied");
		}
		const uint32 target = in.kind == ApplyKind::Undo ? journal.version - 1 : in.target_version;
		const auto   dirty  = UnappliedKeys(journal, source);
		if (!dirty.empty()) {
			std::vector<std::string> names;
			for (size_t i = 0; i < dirty.size() && i < 5; ++i) {
				names.push_back(fmt::format("{} {}", DomainName(dirty[i].first), dirty[i].second));
			}
			return fail(
				fmt::format(
					"the tables hold {} unapplied edits ({}{}): apply or revert them first",
					dirty.size(),
					Strings::Join(names, ", "),
					dirty.size() > names.size() ? ", ..." : ""
				)
			);
		}
		uint32 floor = 0;
		if (!store.ReadHistoryFloor(floor, error)) {
			return fail(error);
		}
		std::map<RowKey, HistoryEntry> at;
		if (target > 0 && target < journal.version &&
			!HistoryAt(store, KeysChangedAfter(journal, target), target, false, at, error)) {
			return fail(error);
		}
		RollbackPlan plan;
		if (!PlanRollback(journal, target, floor, at, Restorable, plan, error)) {
			return fail(error);
		}
		for (const auto& step : plan.steps) {
			const std::string* data = step.has_data ? &step.data : nullptr;
			const bool         ok   = FindHistoryTable(step.key.first)
				? store.RestoreRow(step.key.first, step.key.second, data, error)
				: RestoreRow(store.Db(), step.key.first, step.key.second, data, error);
			if (!ok) {
				return fail(
					fmt::format("{} {} could not be put back: {}", DomainName(step.key.first), step.key.second, error)
				);
			}
		}
		out.rollback_to   = target;
		out.restored_rows = plan.steps.size();
		source.clear();
		if (!store.ReadSource(source, error) || !store.ReadServerRows(source, error)) {
			return fail(error);
		}
	}

	// Selective apply (content-registry.md 4): only the selected keys move. Every other journaled key keeps the
	// journal's entry; one the tables hold another edit of plans with its applied form, from history.
	if (!in.only.Empty()) {
		if (journal.set_id == 0 || journal.version == 0) {
			return fail_restore("a selective apply needs an applied version: apply everything first");
		}
		Rows                filtered;
		std::vector<RowKey> held_keys;
		SelectSource(journal, source, in.only, filtered, held_keys);
		// a domain sharing its source with another (DomainHandler::group) cannot move while the other's edit of that
		// same source stays out: its history row (the whole source) would hold the other's unapplied edit
		for (const auto& key : held_keys) {
			const auto* h = FindDomainHandler(key.first);
			if (h && h->group && in.only.Has(RowKey{h->group, key.second})) {
				return fail_restore(
					fmt::format(
						"{} {} shares its table with the selected {} {}, and that table holds an edit of it too: "
						"select {}:{} as well",
						DomainName(key.first),
						key.second,
						DomainName(h->group),
						key.second,
						key.first,
						key.second
					)
				);
			}
		}
		if (!held_keys.empty()) {
			std::map<RowKey, HistoryEntry> held;
			if (!store.HistoryOn() || !ReadHeld(store, held_keys, journal.version, held, error)) {
				return fail_restore(
					fmt::format(
						"{} edited rows are not in the selection ({} {} first), and {}: select them, or revert them",
						held_keys.size(),
						DomainName(held_keys.front().first),
						held_keys.front().second,
						store.HistoryOn() ? error : "this server keeps no content history"
					)
				);
			}
			for (const auto& [key, e] : held) {
				Row row;
				if (!HeldRow(journal, e, row, error)) {
					return fail_restore(error);
				}
				filtered.push_back(std::move(row));
				if (const auto* h = FindDomainHandler(key.first); h && h->keep) {
					h->keep(key.second, e.data);
				}
			}
			selective_held = std::move(held);
		}
		out.held = held_keys.size();
		source   = std::move(filtered);
	}

	// a domain whose own written state differs from its rows (quest data's published table) forces a version, so
	// its write repairs it (content_domains.h, drift)
	uint32 drift = 0;
	if (!HandlerDrift(store.Db(), source, drift, error)) {
		return fail_restore(error);
	}

	// Plan, then each domain handler's validate, still in the snapshot (a handler may read)
	State   next;
	Changes changes;
	if (!Plan(
		journal, source, in.new_set_id ? in.new_set_id : NewSetId(), next, changes, error, in.force_bump || publish || drift
	)) {
		out.problems.push_back(error);
		return fail_restore(error);
	}
	if (next.version != journal.version || next.set_id != journal.set_id) {
		changes.domains |= drift; // zones hear of the repair
	}
	// a journal ahead of what world serves (hs-control journaled it): what the handlers wrote since the served
	// version, for Feed::Adopt's changes from there
	if (!publish && !check && in.feed_loaded && journal.set_id == in.served_set && journal.version > in.served_version) {
		out.moved_domains = HandlerMovedSince(store.Db(), in.served_version);
	}
	{
		ApplyContext ctx{store.Db(), journal, next, changes, next.version, {}, {}};
		if (!ValidateHandlers(ctx)) {
			out.problems = ctx.errors;
			return fail_restore(ErrorText(ctx.errors));
		}
		out.warnings = std::move(ctx.warnings);
	}
	const bool moved   = next.version != journal.version || next.set_id != journal.set_id;
	out.server_changes = ServerChanges(journal, next, changes);

	// the registry's segments for the version this serves: reused, or built from the rows read in this snapshot
	// (and, for a selective apply, the unselected edited rows from history)
	if (!check && !publish) {
		PlanRegistry(in, next, next, moved ? next.version - 1 : next.version, true, false, job, out.registry);
		for (const auto& [key, e] : selective_held) {
			if (RegistryDomain(key.first)) {
				job.held.emplace(key, e);
			}
		}
		SkipHeldItems(job);
	}

	// the registry's rules (items, spells, retirements); the items a build needs are read in the same pass
	if (!CheckRegistry(store, in, journal, next, changes, selective_held, job.build ? &job : nullptr, out, error)) {
		return fail_restore(error);
	}
	if (!out.problems.empty()) {
		return fail_restore(ReportText(out.problems));
	}
	if (!ReadRegistry(store, in, next, job, error) || !BuildHeld(in, job, out.rebuilt, error) ||
		!RetiredFromHistory(store, in, next, job, error)) {
		return fail_restore(error);
	}
	if (lost_session()) {
		return fail_restore(error);
	}
	// D5-6b: a deploy whose releases have different content layouts holds every new registry version (hot-patch-ops.md
	// 4.5 point 6); read under the publish lock, after the session check. A version that reuses the registry's segments
	// (only other domains changed), a check and a version that does not move are not held.
	if (!check && moved && MakesRegistryVersion(journal, next, changes)) {
		std::string held;
		if (!store.ReadHold(held, error)) {
			return fail_restore(error);
		}
		if (!held.empty()) {
			out.held_by = held;
			return fail_restore(held);
		}
	}
	end_read();

	if (check) {
		out.ok      = true;
		out.changed = moved;
		out.message = moved
			? fmt::format(
				"Content check passed: an apply would make version {}, {} added, {} changed, {} removed",
				next.version,
				changes.added,
				changes.changed,
				changes.removed
			)
			: fmt::format("Content check passed: nothing to apply (version {})", journal.version);
		const auto& sc = out.server_changes;
		out.message += fmt::format(
			". Items and spell server data: {} added, {} changed, {} retired", sc.added, sc.changed, sc.removed
		);
		if (const auto ac = ServerChanges(journal, next, changes, true); !ac.keys.empty()) {
			out.message += fmt::format(". AA rows: {} added, {} changed, {} removed", ac.added, ac.changed, ac.removed);
		}
		// how long a check took (a check all reads the whole items table): the live test records it
		const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
		out.message += fmt::format(
			". {} rows checked in {:.1f} s, {} warnings", out.checked_rows, ms.count() / 1000.0, out.warnings.size()
		);
		if (!out.warnings.empty()) {
			out.message += ": " + ReportText(out.warnings);
		}
		out.changes = std::move(changes);
		return out;
	}

	// 4. The segment files of the new version (its manifest comes after the commit)
	if (job.build && !WriteRegistry(in, next, job, out.registry, written, out.warnings, error)) {
		DropRegistry(in, next, job);
		job.build = false;
		return fail_restore(fmt::format("the registry's segments could not be written: {}", error));
	}

	// 5. One transaction: the journal, each handler's write, the version's record and the audit row. A publish
	// writes in the caller's transaction and leaves begin, commit and rollback to it.
	if (moved) {
		out.audit.kind         = in.kind;
		out.audit.who          = in.who;
		out.audit.note         = in.note;
		out.audit.actor        = in.actor;
		out.audit.set_id       = next.set_id;
		out.audit.version      = next.version;
		out.audit.from_version = changes.fresh ? 0 : journal.version;
		out.audit.added        = changes.added;
		out.audit.changed      = changes.changed;
		out.audit.removed      = changes.removed;
		out.audit.domains      = changes.domains;
		out.audit.keys         = changes.keys;

		const auto abort = [&](const std::string& why) -> ApplyOutput& {
			if (!publish) {
				store.Rollback();
				txn_open = false;
			}
			DropRegistry(in, next, job);
			job.build = false;
			return fail_restore(why);
		};
		if (!publish && !txn_open && !store.Begin(error)) {
			DropRegistry(in, next, job);
			job.build = false;
			return fail_restore(error);
		}

		ApplyContext ctx{store.Db(), journal, next, changes, next.version, {}, {}};
		if (!store.WriteJournalBody(next, changes, error, &ctx)) {
			return abort(error);
		}
		VersionRecord record;
		record.set_id     = next.set_id;
		record.version    = next.version;
		record.applied_by = in.who;
		record.kind       = VersionKind(in.kind);
		record.note       = in.note;
		record.added      = changes.added;
		record.changed    = changes.changed;
		record.removed    = changes.removed;
		record.domains    = changes.domains;
		record.warnings   = out.warnings.size();
		record.rollback_to = out.rollback_to;
		if (!store.WriteVersionRecord(record, changes.fresh, error)) {
			return abort(error);
		}
		// history (content-registry.md 11): the changed keys' rows, the baseline the first time, and retention
		if (store.HistoryOn()) {
			uint32 floor = 0;
			if (!store.ReadHistoryFloor(floor, error)) {
				return abort(error);
			}
			// a new set's versions start at 1: its history starts with it. Without history yet (a journal written
			// before slice R6), this version writes every key's row: the baseline. A selective apply leaves that to the
			// next full one (its unselected edited rows are not what the journal holds).
			const bool fresh = changes.fresh;
			out.baseline     = fresh || (floor == 0 && in.only.Empty());
			if (fresh && !store.ClearHistory(error)) {
				return abort(error);
			}
			if (!WriteHistoryOf(store, next, changes, out.baseline && !fresh, out.history_rows, error)) {
				return abort(fmt::format("the history could not be written: {}", error));
			}
			if (out.baseline) {
				if (!store.SetHistoryFloor(next.version, error)) {
					return abort(error);
				}
				floor = next.version;
			}
			// retention only once a baseline exists (floor set): pruning without one would set a floor over a
			// history that does not hold every key, and undo would take a key with no entry for one that did not
			// exist. A publish leaves retention to world's applies (hs-control does not read Content:HistoryDays).
			if (floor != 0 && !publish &&
				!store.PruneHistory(in.history_days, in.now, floor, out.history_pruned, error)) {
				return abort(error);
			}
		}
		if (Audited(in.kind)) {
			if (const auto sink = GetAuditSink()) {
				std::string why;
				if (!sink(store.Db(), out.audit, why)) {
					return abort(fmt::format("the audit row could not be written: {}", why.empty() ? "the sink refused" : why));
				}
			}
		}
		if (!publish && !store.Commit(error)) {
			txn_open = false; // Commit rolled back what it could not commit
			DropRegistry(in, next, job);
			job.build = false;
			return fail_restore(error);
		}
		txn_open = false;
	}
	else if (txn_open) {
		// a rollback whose rows came back as the journal already has them: nothing to keep
		store.Rollback();
		txn_open = false;
	}

	// 6. The manifest, "current", and old files
	FinishRegistry(store, in, job, written, out.registry);

	out.ok      = true;
	out.changed = moved;
	if (!publish) {
		// 7. built here, so world's main thread neither waits for it nor the first login after a change
		out.full = BuildTransfer(next, 0);
	}
	const auto verb = rolls ? fmt::format("rolled back to version {} as", out.rollback_to) : std::string("applied:");
	out.message = moved
		? fmt::format(
			"Content {} version {} (set {:016x}), {} added, {} changed, {} removed",
			verb,
			next.version,
			next.set_id,
			changes.added,
			changes.changed,
			changes.removed
		)
		: rolls ? fmt::format(
			"Content unchanged: version {} already holds what version {} held", next.version, out.rollback_to)
		: fmt::format("Content unchanged: version {} (set {:016x})", next.version, next.set_id);
	if (out.held) {
		out.message += fmt::format(
			". Selected: {}; {} edited rows left out stay unapplied", in.only.Text(), out.held
		);
	}
	else if (!in.only.Empty()) {
		out.message += fmt::format(". Selected: {}", in.only.Text());
	}
	if (out.baseline && moved) {
		out.message += fmt::format(". History starts at this version ({} rows)", out.history_rows);
	}
	out.message += RegistryText(out.registry);
	out.next    = std::move(next);
	out.changes = std::move(changes);
	return out;
}

// Applier

std::optional<AfterApply> AfterOf(const ApplyInput& in, const ApplyOutput& out)
{
	if (!in.export_after || !out.ok || out.next.set_id == 0) {
		return std::nullopt;
	}
	switch (in.kind) {
	case ApplyKind::Check:
	case ApplyKind::CheckAll:
	case ApplyKind::Publish:
		return std::nullopt;
	default:
		break;
	}
	return AfterApply{in.kind, out.next.set_id, out.next.version};
}

Applier::Applier(std::unique_ptr<ApplyStore> store) : m_store(std::move(store)) {}

void Applier::SetAfter(After after)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_after = std::move(after);
}

void Applier::RunAfter(const std::optional<AfterApply>& after)
{
	if (!after) {
		return;
	}
	After fn;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		fn = m_after;
	}
	if (!fn) {
		return;
	}
	std::lock_guard<std::mutex> run(m_run); // the store's connection is this job's until the hook is done
	m_store->Ping();
	fn(*m_store, *after);
}

Applier::~Applier()
{
	Stop();
}

void Applier::Start()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	if (m_running) {
		return;
	}
	m_stop    = false;
	m_running = true;
	try {
		m_thread = std::thread([this] { Work(); });
	}
	catch (const std::system_error&) {
		m_running = false; // Post runs jobs inline
	}
}

void Applier::Stop()
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_running) {
			return;
		}
		m_stop = true;
		for (const auto& job : m_jobs) {
			if (TakesPublishLock(job.in.kind)) {
				--m_applying;
			}
		}
		m_jobs.clear();
	}
	m_wake.notify_all();
	if (m_thread.joinable()) {
		m_thread.join();
	}
	std::lock_guard<std::mutex> lock(m_mutex);
	m_running = false;
}

void Applier::SetTestHold(std::chrono::milliseconds hold)
{
	hold = std::clamp(hold, std::chrono::milliseconds{0}, kMaxTestHold);
	m_test_hold_ms.store(hold.count());
}

std::chrono::milliseconds Applier::TestHold() const
{
	return std::chrono::milliseconds{m_test_hold_ms.load()};
}

ApplyOutput Applier::Run(const ApplyInput& in, bool on_worker)
{
	std::lock_guard<std::mutex> run(m_run);
	m_store->Ping();

	if (!TakesPublishLock(in.kind)) {
		return RunApply(*m_store, in);
	}

	std::string error;
	const int   got = m_store->Lock(in.lock_seconds, error);
	if (got != 1) {
		ApplyOutput out;
		out.kind    = in.kind;
		out.busy    = got == 0;
		out.error   = got == 0 ? kBeingPublished : error;
		out.message = fmt::format("Content not applied: {}", out.error);
		return out;
	}
	// the test hold (SetTestHold): with the lock held, as a slow apply would; Stop ends it at once
	if (const auto hold = TestHold(); on_worker && hold.count() > 0) {
		std::unique_lock<std::mutex> lock(m_mutex);
		m_wake.wait_for(lock, hold, [this] { return m_stop; });
	}
	auto out = RunApply(*m_store, in);
	m_store->Unlock();
	return out;
}

ApplyOutput Applier::RunNow(const ApplyInput& in)
{
	const bool lock_kind = TakesPublishLock(in.kind);
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (lock_kind && m_applying) {
			ApplyOutput out;
			out.kind    = in.kind;
			out.busy    = true;
			out.error   = kApplyRunning;
			out.message = fmt::format("Content not applied: {}", out.error);
			return out;
		}
		if (lock_kind) {
			++m_applying;
		}
	}
	auto out = Run(in);
	if (lock_kind) {
		std::lock_guard<std::mutex> lock(m_mutex);
		--m_applying;
	}
	RunAfter(AfterOf(in, out));
	return out;
}

void Applier::Post(const ApplyInput& in, Done done)
{
	const bool lock_kind = TakesPublishLock(in.kind);
	bool       inline_run;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (lock_kind && m_applying) {
			ApplyOutput out;
			out.kind    = in.kind;
			out.busy    = true;
			out.error   = kApplyRunning;
			out.message = fmt::format("Content not applied: {}", out.error);
			m_done.emplace_back(std::move(done), std::move(out));
			return;
		}
		if (lock_kind) {
			++m_applying;
		}
		inline_run = !m_running;
		if (!inline_run) {
			m_jobs.push_back(Job{in, std::move(done)});
		}
	}
	if (!inline_run) {
		m_wake.notify_one();
		return;
	}

	auto       out   = Run(in);
	const auto after = AfterOf(in, out);
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (lock_kind) {
			--m_applying;
		}
		m_done.emplace_back(std::move(done), std::move(out));
	}
	RunAfter(after);
}

void Applier::Work()
{
	// DBcore and the domain handlers may log here: to the console and the file only, never through world's hooks
	EQEmuLogSys::MarkWorkerThread();
	for (;;) {
		Job job;
		{
			std::unique_lock<std::mutex> lock(m_mutex);
			m_wake.wait(lock, [this] { return m_stop || !m_jobs.empty(); });
			if (m_stop) {
				return;
			}
			job = std::move(m_jobs.front());
			m_jobs.pop_front();
			++m_working;
		}

		auto       out   = Run(job.in, true);
		const auto after = AfterOf(job.in, out);
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (TakesPublishLock(job.in.kind)) {
				--m_applying;
			}
			m_done.emplace_back(std::move(job.done), std::move(out));
		}
		// after the result is posted, still counted as working (Idle stays false until the export is done)
		RunAfter(after);
		std::lock_guard<std::mutex> lock(m_mutex);
		--m_working;
	}
}

size_t Applier::Poll()
{
	std::deque<std::pair<Done, ApplyOutput>> done;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		done.swap(m_done);
	}
	for (auto& [fn, out] : done) {
		if (fn) {
			fn(std::move(out));
		}
	}
	return done.size();
}

bool Applier::Applying() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_applying != 0;
}

bool Applier::Idle() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_jobs.empty() && m_working == 0 && m_done.empty();
}

} // namespace hs::content
