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
#include "common/hs_lease.h"

#include "common/dbcore.h"
#include "common/json/json.h"

#include "fmt/format.h"
#include <sodium.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace hs::lease {

const char* const kCreateSql = R"(
CREATE TABLE IF NOT EXISTS `hs_character_online` (
  `character_id` int unsigned NOT NULL,
  `account_id` int unsigned NOT NULL,
  `state` tinyint unsigned NOT NULL COMMENT '1 held, 2 transit (zoning)',
  `holder_id` varchar(64) NOT NULL COMMENT 'hs_holders.holder_id',
  `holder_epoch` bigint unsigned NOT NULL COMMENT 'the holder epoch when it took the lease',
  `lease_token` bigint unsigned NOT NULL COMMENT 'random, new at every acquire; kept on the Client',
  `zone_id` int unsigned NOT NULL COMMENT 'held: where it is; transit: where it is going',
  `instance_id` int unsigned NOT NULL,
  `session_id` bigint unsigned NOT NULL COMMENT 'world hailstone_session: random per world login, kept across zoning',
  `unit_seq` bigint unsigned NOT NULL DEFAULT 0 COMMENT '+1 by every committed unit with this character (W5-5c)',
  `save_seq` bigint unsigned NOT NULL DEFAULT 0 COMMENT '+1 by every committed full Save (W5-5c)',
  `transit_until` datetime(3) NULL DEFAULT NULL,
  `acquired_at` datetime(3) NOT NULL,
  `updated_at` datetime(3) NOT NULL,
  PRIMARY KEY (`character_id`),
  KEY `by_holder` (`holder_id`, `holder_epoch`),
  KEY `by_zone` (`zone_id`, `instance_id`),
  KEY `by_account` (`account_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)";

Mode ModeFromRule(int value)
{
	if (value >= 2) {
		return Mode::Enforce;
	}
	return value == 1 ? Mode::Shadow : Mode::Off;
}

const char* ModeName(Mode m)
{
	switch (m) {
		case Mode::Off: return "off";
		case Mode::Shadow: return "shadow";
		case Mode::Enforce: return "enforce";
	}
	return "?";
}

namespace {

void ReadKey(const Json::Value& cluster, const char* key, uint32_t lo, uint32_t hi, uint32_t& out)
{
	const auto& v = cluster[key];
	if (!v.isUInt()) {
		return;
	}
	const uint32_t n = v.asUInt();
	if (n >= lo && n <= hi) {
		out = n;
	}
}

uint64_t U64(const char* s)
{
	return s ? std::strtoull(s, nullptr, 10) : 0;
}

} // namespace

Settings ParseSettings(const Json::Value& cluster)
{
	Settings s;
	if (!cluster.isObject()) {
		return s;
	}
	ReadKey(cluster, "holder_heartbeat_ms", 100, 60000, s.holder_heartbeat_ms);
	ReadKey(cluster, "holder_dead_s", 2, 3600, s.holder_dead_s);
	ReadKey(cluster, "zone_in_wait_ms", 0, 60000, s.zone_in_wait_ms);
	ReadKey(cluster, "lease_reconcile_ms", 1000, 600000, s.lease_reconcile_ms);
	ReadKey(cluster, "transit_s", 5, 3600, s.transit_s);
	if (cluster["warm_boot"].isBool()) {
		s.warm_boot = cluster["warm_boot"].asBool();
	}
	return s;
}

// ---- decision ----------------------------------------------------------------------------------------------------

bool Takes(Decision d)
{
	return d != Decision::Busy;
}

const char* DecisionName(Decision d)
{
	switch (d) {
		case Decision::TakeFree: return "free";
		case Decision::TakeTransit: return "transit";
		case Decision::TakeDead: return "dead holder";
		case Decision::TakeGhost: return "ghost hand-over";
		case Decision::TakeOwn: return "already ours";
		case Decision::TakeForced: return "busy, taken in shadow mode";
		case Decision::Busy: return "busy";
	}
	return "?";
}

Decision Decide(
	const std::optional<Existing>& row, std::string_view holder_id, uint64_t holder_epoch, uint64_t token,
	uint64_t replace_token, bool force
)
{
	if (!row) {
		return Decision::TakeFree;
	}
	if (row->state == kStateTransit) {
		return Decision::TakeTransit;
	}
	if (!row->live) {
		return Decision::TakeDead;
	}
	if (replace_token != 0 && row->lease_token == replace_token) {
		return Decision::TakeGhost;
	}
	if (row->holder_id == holder_id && row->holder_epoch == holder_epoch && row->lease_token == token) {
		return Decision::TakeOwn;
	}
	return force ? Decision::TakeForced : Decision::Busy;
}

namespace {

// libsodium's init, once (0 or 1, already); thread-safe after the first call
bool SodiumReady()
{
	static const bool ok = sodium_init() >= 0;
	return ok;
}

} // namespace

uint64_t NewToken()
{
	SodiumReady();
	uint64_t t = 0;
	while (t == 0) {
		randombytes_buf(&t, sizeof(t));
	}
	return t;
}

// ---- SQL ---------------------------------------------------------------------------------------------------------

std::string AcquireSelectSql(uint32_t character_id, uint32_t holder_dead_s)
{
	// The holder's liveness is a scalar subquery, so the locking read locks only the lease row, never the holder
	// row (a locking clause does not reach a nested subquery): the holder's heartbeat never waits for an acquire.
	return fmt::format(
		"SELECT c.`state`, c.`holder_id`, c.`holder_epoch`, c.`lease_token`, c.`zone_id`, c.`instance_id`, "
		"c.`session_id`, IFNULL((SELECT h.`epoch` = c.`holder_epoch` AND h.`heartbeat_at` > NOW(3) - INTERVAL {1} "
		"SECOND FROM `hs_holders` h WHERE h.`holder_id` = c.`holder_id`), 0) AS `live` "
		"FROM `hs_character_online` c WHERE c.`character_id` = {0} FOR UPDATE",
		character_id,
		holder_dead_s
	);
}

std::string AcquireWriteSql(const Holder& holder, const AcquireRequest& r, std::string_view escaped_holder_id)
{
	return fmt::format(
		"INSERT INTO `hs_character_online` (`character_id`, `account_id`, `state`, `holder_id`, `holder_epoch`, "
		"`lease_token`, `zone_id`, `instance_id`, `session_id`, `transit_until`, `acquired_at`, `updated_at`) "
		"VALUES ({0}, {1}, {2}, '{3}', {4}, {5}, {6}, {7}, {8}, NULL, NOW(3), NOW(3)) "
		"ON DUPLICATE KEY UPDATE `account_id` = VALUES(`account_id`), `state` = VALUES(`state`), "
		"`holder_id` = VALUES(`holder_id`), `holder_epoch` = VALUES(`holder_epoch`), "
		"`lease_token` = VALUES(`lease_token`), `zone_id` = VALUES(`zone_id`), `instance_id` = VALUES(`instance_id`), "
		"`session_id` = VALUES(`session_id`), `transit_until` = NULL, `acquired_at` = NOW(3), `updated_at` = NOW(3)",
		r.character_id,
		r.account_id,
		kStateHeld,
		escaped_holder_id,
		holder.epoch,
		r.token,
		r.zone_id,
		r.instance_id,
		r.session_id
	);
}

std::string ReleaseSql(std::string_view escaped_holder_id, uint64_t epoch, uint32_t character_id, uint64_t token)
{
	return fmt::format(
		"DELETE FROM `hs_character_online` WHERE `character_id` = {} AND `state` = {} AND `holder_id` = '{}' AND "
		"`holder_epoch` = {} AND `lease_token` = {}",
		character_id,
		kStateHeld,
		escaped_holder_id,
		epoch,
		token
	);
}

std::string TransitSql(
	std::string_view escaped_holder_id, uint64_t epoch, uint32_t character_id, uint64_t token, uint32_t zone_id,
	uint32_t instance_id, uint32_t transit_s
)
{
	return fmt::format(
		"UPDATE `hs_character_online` SET `state` = {}, `zone_id` = {}, `instance_id` = {}, "
		"`transit_until` = NOW(3) + INTERVAL {} SECOND, `updated_at` = NOW(3) WHERE `character_id` = {} AND "
		"`state` = {} AND `holder_id` = '{}' AND `holder_epoch` = {} AND `lease_token` = {}",
		kStateTransit,
		zone_id,
		instance_id,
		transit_s,
		character_id,
		kStateHeld,
		escaped_holder_id,
		epoch,
		token
	);
}

std::string ReconcileHeldSql(
	std::string_view escaped_holder_id, uint64_t epoch, const std::vector<std::pair<uint32_t, uint64_t>>& keep
)
{
	std::string sql = fmt::format(
		"DELETE FROM `hs_character_online` WHERE `holder_id` = '{}' AND `holder_epoch` = {} AND `state` = {} AND "
		"`acquired_at` < NOW(3) - INTERVAL 5 SECOND",
		escaped_holder_id,
		epoch,
		kStateHeld
	);
	if (!keep.empty()) {
		sql += " AND (`character_id`, `lease_token`) NOT IN (";
		for (size_t i = 0; i < keep.size(); ++i) {
			sql += fmt::format("{}({}, {})", i ? ", " : "", keep[i].first, keep[i].second);
		}
		sql += ")";
	}
	return sql;
}

std::string ReconcileTransitSql()
{
	return fmt::format(
		"DELETE FROM `hs_character_online` WHERE `state` = {} AND `transit_until` < NOW(3)",
		kStateTransit
	);
}

std::string MoveUpdateSql(
	uint32_t zone_id, uint32_t instance_id, std::string_view escaped_from, uint64_t from_epoch,
	std::string_view escaped_to, uint64_t to_epoch
)
{
	return fmt::format(
		"UPDATE `hs_character_online` SET `holder_id` = '{}', `holder_epoch` = {}, `updated_at` = NOW(3) "
		"WHERE `zone_id` = {} AND `instance_id` = {} AND `state` = {} AND `holder_id` = '{}' AND `holder_epoch` = {}",
		escaped_to,
		to_epoch,
		zone_id,
		instance_id,
		kStateHeld,
		escaped_from,
		from_epoch
	);
}

std::string TakeoverMoveSql(uint32_t zone_id, uint32_t instance_id, std::string_view escaped_to, uint64_t to_epoch)
{
	return fmt::format(
		"UPDATE `hs_character_online` SET `holder_id` = '{}', `holder_epoch` = {}, `updated_at` = NOW(3) "
		"WHERE `zone_id` = {} AND `instance_id` = {} AND `state` = {} AND NOT (`holder_id` = '{}' AND "
		"`holder_epoch` = {})",
		escaped_to,
		to_epoch,
		zone_id,
		instance_id,
		kStateHeld,
		escaped_to,
		to_epoch
	);
}

std::string HeldSaveSeqsSql(uint32_t zone_id, uint32_t instance_id)
{
	return fmt::format(
		"SELECT `character_id`, `save_seq` FROM `hs_character_online` WHERE `zone_id` = {} AND `instance_id` = {} "
		"AND `state` = {} ORDER BY `character_id`",
		zone_id,
		instance_id,
		kStateHeld
	);
}

std::string MoveSelectSql(uint32_t zone_id, uint32_t instance_id, std::string_view escaped_to, uint64_t to_epoch)
{
	return fmt::format(
		"SELECT `character_id`, `lease_token` FROM `hs_character_online` WHERE `zone_id` = {} AND `instance_id` = {} "
		"AND `state` = {} AND `holder_id` = '{}' AND `holder_epoch` = {} ORDER BY `character_id`",
		zone_id,
		instance_id,
		kStateHeld,
		escaped_to,
		to_epoch
	);
}

std::string HolderInsertSql(const HolderRow& row, std::string_view escaped_holder_id, std::string_view escaped_machine,
	std::string_view escaped_build)
{
	return fmt::format(
		"INSERT INTO `hs_holders` (`holder_id`, `kind`, `epoch`, `role`, `lock_conn_id`, `main_conn_id`, `machine`, "
		"`pid`, `proc_start`, `build`, `started_at`, `heartbeat_at`) "
		"VALUES ('{0}', {1}, {2}, 0, 0, 0, '{3}', {4}, {5}, '{6}', NOW(3), NOW(3))",
		escaped_holder_id,
		row.kind,
		row.epoch,
		escaped_machine,
		row.pid,
		row.proc_start,
		escaped_build
	);
}

std::string HolderWriteSql(const HolderRow& row, std::string_view escaped_holder_id, std::string_view escaped_machine,
	std::string_view escaped_build)
{
	return HolderInsertSql(row, escaped_holder_id, escaped_machine, escaped_build) + std::string(
		" ON DUPLICATE KEY UPDATE `kind` = VALUES(`kind`), `epoch` = VALUES(`epoch`), `role` = 0, `lock_conn_id` = 0, "
		"`main_conn_id` = 0, `machine` = VALUES(`machine`), `pid` = VALUES(`pid`), `proc_start` = VALUES(`proc_start`), "
		"`build` = VALUES(`build`), `started_at` = NOW(3), `heartbeat_at` = NOW(3)"
	);
}

std::string HeartbeatSql(std::string_view escaped_holder_id, uint64_t epoch)
{
	return fmt::format(
		"UPDATE `hs_holders` SET `heartbeat_at` = NOW(3) WHERE `holder_id` = '{}' AND `epoch` = {}",
		escaped_holder_id,
		epoch
	);
}

std::string HolderDeleteSql(std::string_view escaped_holder_id, uint64_t epoch)
{
	return fmt::format("DELETE FROM `hs_holders` WHERE `holder_id` = '{}' AND `epoch` = {}", escaped_holder_id, epoch);
}

std::string HolderPruneSql()
{
	return fmt::format(
		"DELETE FROM `hs_holders` WHERE `kind` = {} AND `heartbeat_at` < NOW(3) - INTERVAL 1 DAY AND `holder_id` NOT "
		"IN (SELECT `holder_id` FROM `hs_character_online`)",
		kKindZoneHost
	);
}

const char* HeartbeatName(Heartbeat h)
{
	switch (h) {
		case Heartbeat::Ok: return "ok";
		case Heartbeat::Missing: return "missing";
		case Heartbeat::Superseded: return "superseded";
		case Heartbeat::Error: return "error";
	}
	return "?";
}

std::string ZoneHolderId(std::string_view machine, uint32_t pid, uint32_t nonce)
{
	// varchar(64): "zone-" + at most 36 characters of the machine + "-" + pid (10 digits at most) + "-" + 8 hex
	std::string m(machine.substr(0, 36));
	if (m.empty()) {
		m = "unknown";
	}
	return fmt::format("zone-{}-{}-{:08x}", m, pid, nonce);
}

uint32_t NewNonce()
{
	SodiumReady();
	return randombytes_random();
}

uint64_t ProcStart()
{
#ifdef __linux__
	std::ifstream f("/proc/self/stat");
	std::string   s;
	if (!std::getline(f, s)) {
		return 0;
	}
	const auto close = s.rfind(')'); // the command name may hold spaces and parentheses
	if (close == std::string::npos) {
		return 0;
	}
	std::istringstream rest(s.substr(close + 1));
	std::string        field;
	for (int i = 3; i <= 22; ++i) { // fields 3.. follow the name; 22 is starttime
		if (!(rest >> field)) {
			return 0;
		}
	}
	return std::strtoull(field.c_str(), nullptr, 10);
#else
	return 0;
#endif
}

std::string MachineName()
{
#ifndef _WIN32
	char buf[256] = {};
	if (gethostname(buf, sizeof(buf) - 1) == 0 && buf[0]) {
		return buf;
	}
#endif
	return "unknown";
}

// ---- DbStore -----------------------------------------------------------------------------------------------------

std::string DbStore::Esc(std::string_view s)
{
	return m_db.Escape(std::string(s));
}

AcquireOutcome DbStore::Acquire(const Holder& holder, const AcquireRequest& r, uint32_t holder_dead_s)
{
	AcquireOutcome out;
	// a strict transaction: no silent reconnect inside it (that would run the write outside the lock)
	if (!m_db.TransactionBeginStrict().Success()) {
		out.error = true;
		return out;
	}
	auto sel = m_db.QueryDatabase(AcquireSelectSql(r.character_id, holder_dead_s));
	if (!sel.Success()) {
		m_db.TransactionRollbackStrict();
		out.error = true;
		return out;
	}
	if (sel.RowCount() == 1) {
		auto     row = sel.begin();
		Existing e;
		e.state        = static_cast<uint8_t>(U64(row[0]));
		e.holder_id    = row[1] ? row[1] : "";
		e.holder_epoch = U64(row[2]);
		e.lease_token  = U64(row[3]);
		e.zone_id      = static_cast<uint32_t>(U64(row[4]));
		e.instance_id  = static_cast<uint32_t>(U64(row[5]));
		e.session_id   = U64(row[6]);
		e.live         = e.state == kStateHeld && U64(row[7]) != 0;
		out.before     = e;
	}
	out.decision = Decide(out.before, holder.holder_id, holder.epoch, r.token, r.replace_token, r.force);
	if (!Takes(out.decision)) {
		m_db.TransactionRollbackStrict();
		return out;
	}
	auto w = m_db.QueryDatabase(AcquireWriteSql(holder, r, Esc(holder.holder_id)));
	if (!w.Success()) {
		m_db.TransactionRollbackStrict();
		out.error = true;
		return out;
	}
	if (!m_db.TransactionCommitStrict().Success()) {
		out.error = true;
	}
	return out;
}

std::optional<uint32_t> DbStore::Release(const Holder& holder, uint32_t character_id, uint64_t token)
{
	auto r = m_db.QueryDatabase(ReleaseSql(Esc(holder.holder_id), holder.epoch, character_id, token));
	if (!r.Success()) {
		return std::nullopt;
	}
	return r.RowsAffected();
}

std::optional<uint32_t> DbStore::Transit(
	const Holder& holder, uint32_t character_id, uint64_t token, uint32_t zone_id, uint32_t instance_id,
	uint32_t transit_s
)
{
	auto r = m_db.QueryDatabase(
		TransitSql(Esc(holder.holder_id), holder.epoch, character_id, token, zone_id, instance_id, transit_s)
	);
	if (!r.Success()) {
		return std::nullopt;
	}
	return r.RowsAffected();
}

std::optional<uint32_t> DbStore::Reconcile(
	const Holder& holder, const std::vector<std::pair<uint32_t, uint64_t>>& keep
)
{
	auto a = m_db.QueryDatabase(ReconcileHeldSql(Esc(holder.holder_id), holder.epoch, keep));
	if (!a.Success()) {
		return std::nullopt;
	}
	auto b = m_db.QueryDatabase(ReconcileTransitSql());
	if (!b.Success()) {
		return std::nullopt;
	}
	return a.RowsAffected() + b.RowsAffected();
}

std::optional<std::vector<std::pair<uint32_t, uint64_t>>> DbStore::TakeoverLeases(
	uint32_t zone_id, uint32_t instance_id, const Holder& to, uint32_t& moved
)
{
	moved = 0;
	if (!m_db.TransactionBeginStrict().Success()) {
		return std::nullopt;
	}
	const auto to_id = Esc(to.holder_id);
	auto       u     = m_db.QueryDatabase(TakeoverMoveSql(zone_id, instance_id, to_id, to.epoch));
	auto       s     = m_db.QueryDatabase(MoveSelectSql(zone_id, instance_id, to_id, to.epoch));
	if (!u.Success() || !s.Success()) {
		m_db.TransactionRollbackStrict();
		return std::nullopt;
	}
	moved = static_cast<uint32_t>(u.RowsAffected());
	std::vector<std::pair<uint32_t, uint64_t>> held;
	for (auto row : s) {
		held.emplace_back(static_cast<uint32_t>(U64(row[0])), U64(row[1]));
	}
	if (!m_db.TransactionCommitStrict().Success()) {
		return std::nullopt;
	}
	return held;
}

std::optional<std::vector<std::pair<uint32_t, uint64_t>>> DbStore::MoveLeases(
	uint32_t zone_id, uint32_t instance_id, const Holder& from, const Holder& to
)
{
	if (!m_db.TransactionBeginStrict().Success()) {
		return std::nullopt;
	}
	const auto to_id = Esc(to.holder_id);
	auto       u     = m_db.QueryDatabase(MoveUpdateSql(zone_id, instance_id, Esc(from.holder_id), from.epoch, to_id, to.epoch));
	auto       s     = m_db.QueryDatabase(MoveSelectSql(zone_id, instance_id, to_id, to.epoch));
	if (!u.Success() || !s.Success()) {
		m_db.TransactionRollbackStrict();
		return std::nullopt;
	}
	std::vector<std::pair<uint32_t, uint64_t>> held;
	for (auto row : s) {
		held.emplace_back(static_cast<uint32_t>(U64(row[0])), U64(row[1]));
	}
	if (!m_db.TransactionCommitStrict().Success()) {
		return std::nullopt;
	}
	return held;
}

bool DbStore::WriteHolder(const HolderRow& row)
{
	return m_db.QueryDatabase(HolderWriteSql(row, Esc(row.holder_id), Esc(row.machine), Esc(row.build))).Success();
}

Heartbeat DbStore::HeartbeatHolder(const HolderRow& row)
{
	const auto id = Esc(row.holder_id);
	auto       r  = m_db.QueryDatabase(HeartbeatSql(id, row.epoch));
	if (!r.Success()) {
		return Heartbeat::Error;
	}
	if (r.RowsAffected() == 1) {
		return Heartbeat::Ok;
	}
	// 0 rows: the row is gone, has another epoch, or NOW(3) did not move since the last beat (same millisecond)
	auto q = m_db.QueryDatabase(fmt::format("SELECT `epoch` FROM `hs_holders` WHERE `holder_id` = '{}'", id));
	if (!q.Success()) {
		return Heartbeat::Error;
	}
	if (q.RowCount() == 0) {
		// a plain INSERT, never an upsert: a row another process wrote since the SELECT keeps its epoch
		auto w = m_db.QueryDatabase(HolderInsertSql(row, id, Esc(row.machine), Esc(row.build)));
		if (w.Success()) {
			return Heartbeat::Missing;
		}
		return w.ErrorNumber() == 1062 ? Heartbeat::Superseded : Heartbeat::Error; // ER_DUP_ENTRY
	}
	return U64(q.begin()[0]) == row.epoch ? Heartbeat::Ok : Heartbeat::Superseded;
}

bool DbStore::DeleteHolder(const Holder& holder)
{
	return m_db.QueryDatabase(HolderDeleteSql(Esc(holder.holder_id), holder.epoch)).Success();
}

bool DbStore::PruneHolders()
{
	return m_db.QueryDatabase(HolderPruneSql()).Success();
}

std::optional<Existing> DbStore::Read(uint32_t character_id, uint32_t holder_dead_s)
{
	std::string sql = AcquireSelectSql(character_id, holder_dead_s);
	sql.resize(sql.size() - std::string_view(" FOR UPDATE").size()); // a plain read
	auto r = m_db.QueryDatabase(sql);
	if (!r.Success() || r.RowCount() != 1) {
		return std::nullopt;
	}
	auto     row = r.begin();
	Existing e;
	e.state        = static_cast<uint8_t>(U64(row[0]));
	e.holder_id    = row[1] ? row[1] : "";
	e.holder_epoch = U64(row[2]);
	e.lease_token  = U64(row[3]);
	e.zone_id      = static_cast<uint32_t>(U64(row[4]));
	e.instance_id  = static_cast<uint32_t>(U64(row[5]));
	e.session_id   = U64(row[6]);
	e.live         = e.state == kStateHeld && U64(row[7]) != 0;
	return e;
}

// ---- MemoryStore -------------------------------------------------------------------------------------------------

bool MemoryStore::Live(const Row& r, uint32_t holder_dead_s) const
{
	if (r.state != kStateHeld) {
		return false;
	}
	auto h = holders.find(r.holder_id);
	return h != holders.end() && h->second.epoch == r.holder_epoch &&
		h->second.heartbeat_at + uint64_t{holder_dead_s} * 1000 > now_ms;
}

std::optional<Existing> MemoryStore::Read(uint32_t character_id, uint32_t holder_dead_s)
{
	if (fail) {
		return std::nullopt;
	}
	auto it = rows.find(character_id);
	if (it == rows.end()) {
		return std::nullopt;
	}
	const Row& r = it->second;
	Existing   e;
	e.state        = r.state;
	e.holder_id    = r.holder_id;
	e.holder_epoch = r.holder_epoch;
	e.lease_token  = r.lease_token;
	e.zone_id      = r.zone_id;
	e.instance_id  = r.instance_id;
	e.session_id   = r.session_id;
	e.live         = Live(r, holder_dead_s);
	return e;
}

AcquireOutcome MemoryStore::Acquire(const Holder& holder, const AcquireRequest& r, uint32_t holder_dead_s)
{
	AcquireOutcome out;
	if (fail) {
		out.error = true;
		return out;
	}
	out.before   = Read(r.character_id, holder_dead_s);
	out.decision = Decide(out.before, holder.holder_id, holder.epoch, r.token, r.replace_token, r.force);
	if (!Takes(out.decision)) {
		return out;
	}
	Row& row          = rows[r.character_id]; // unit_seq and save_seq stay, as ON DUPLICATE KEY UPDATE keeps them
	row.account_id    = r.account_id;
	row.state         = kStateHeld;
	row.holder_id     = holder.holder_id;
	row.holder_epoch  = holder.epoch;
	row.lease_token   = r.token;
	row.zone_id       = r.zone_id;
	row.instance_id   = r.instance_id;
	row.session_id    = r.session_id;
	row.transit_until = 0;
	row.acquired_at   = now_ms;
	return out;
}

std::optional<uint32_t> MemoryStore::Release(const Holder& holder, uint32_t character_id, uint64_t token)
{
	if (fail) {
		return std::nullopt;
	}
	auto it = rows.find(character_id);
	if (it == rows.end() || it->second.state != kStateHeld || it->second.holder_id != holder.holder_id ||
		it->second.holder_epoch != holder.epoch || it->second.lease_token != token) {
		return 0u;
	}
	rows.erase(it);
	return 1u;
}

std::optional<uint32_t> MemoryStore::Transit(
	const Holder& holder, uint32_t character_id, uint64_t token, uint32_t zone_id, uint32_t instance_id,
	uint32_t transit_s
)
{
	if (fail) {
		return std::nullopt;
	}
	auto it = rows.find(character_id);
	if (it == rows.end() || it->second.state != kStateHeld || it->second.holder_id != holder.holder_id ||
		it->second.holder_epoch != holder.epoch || it->second.lease_token != token) {
		return 0u;
	}
	it->second.state         = kStateTransit;
	it->second.zone_id       = zone_id;
	it->second.instance_id   = instance_id;
	it->second.transit_until = now_ms + uint64_t{transit_s} * 1000;
	return 1u;
}

std::optional<uint32_t> MemoryStore::Reconcile(
	const Holder& holder, const std::vector<std::pair<uint32_t, uint64_t>>& keep
)
{
	if (fail) {
		return std::nullopt;
	}
	uint32_t n = 0;
	for (auto it = rows.begin(); it != rows.end();) {
		const Row& r    = it->second;
		const bool mine = r.state == kStateHeld && r.holder_id == holder.holder_id && r.holder_epoch == holder.epoch &&
			r.acquired_at + 5000 < now_ms &&
			std::find(keep.begin(), keep.end(), std::make_pair(it->first, r.lease_token)) == keep.end();
		if (mine) {
			it = rows.erase(it);
			++n;
		}
		else {
			++it;
		}
	}
	for (auto it = rows.begin(); it != rows.end();) {
		if (it->second.state == kStateTransit && it->second.transit_until < now_ms) {
			it = rows.erase(it);
			++n;
		}
		else {
			++it;
		}
	}
	return n;
}

std::optional<std::vector<std::pair<uint32_t, uint64_t>>> MemoryStore::TakeoverLeases(
	uint32_t zone_id, uint32_t instance_id, const Holder& to, uint32_t& moved
)
{
	moved = 0;
	if (fail) {
		return std::nullopt;
	}
	std::vector<std::pair<uint32_t, uint64_t>> held;
	for (auto& [id, r] : rows) {
		if (r.zone_id != zone_id || r.instance_id != instance_id || r.state != kStateHeld) {
			continue;
		}
		if (!(r.holder_id == to.holder_id && r.holder_epoch == to.epoch)) {
			r.holder_id    = to.holder_id;
			r.holder_epoch = to.epoch;
			++moved;
		}
		held.emplace_back(id, r.lease_token);
	}
	return held;
}

std::optional<std::vector<std::pair<uint32_t, uint64_t>>> MemoryStore::MoveLeases(
	uint32_t zone_id, uint32_t instance_id, const Holder& from, const Holder& to
)
{
	if (fail) {
		return std::nullopt;
	}
	std::vector<std::pair<uint32_t, uint64_t>> held;
	for (auto& [id, r] : rows) {
		if (r.zone_id != zone_id || r.instance_id != instance_id || r.state != kStateHeld) {
			continue;
		}
		if (r.holder_id == from.holder_id && r.holder_epoch == from.epoch) {
			r.holder_id    = to.holder_id;
			r.holder_epoch = to.epoch;
		}
		if (r.holder_id == to.holder_id && r.holder_epoch == to.epoch) {
			held.emplace_back(id, r.lease_token);
		}
	}
	return held;
}

bool MemoryStore::WriteHolder(const HolderRow& row)
{
	if (fail) {
		return false;
	}
	auto& h        = holders[row.holder_id];
	h.kind         = row.kind;
	h.epoch        = row.epoch;
	h.heartbeat_at = now_ms;
	return true;
}

Heartbeat MemoryStore::HeartbeatHolder(const HolderRow& row)
{
	if (fail) {
		return Heartbeat::Error;
	}
	auto it = holders.find(row.holder_id);
	if (it == holders.end()) {
		WriteHolder(row);
		return Heartbeat::Missing;
	}
	if (it->second.epoch != row.epoch) {
		return Heartbeat::Superseded;
	}
	it->second.heartbeat_at = now_ms;
	return Heartbeat::Ok;
}

bool MemoryStore::DeleteHolder(const Holder& holder)
{
	if (fail) {
		return false;
	}
	auto it = holders.find(holder.holder_id);
	if (it != holders.end() && it->second.epoch == holder.epoch) {
		holders.erase(it);
	}
	return true;
}

bool MemoryStore::PruneHolders()
{
	if (fail) {
		return false;
	}
	for (auto it = holders.begin(); it != holders.end();) {
		const bool named = std::any_of(rows.begin(), rows.end(), [&](const auto& r) {
			return r.second.holder_id == it->first;
		});
		if (it->second.kind == kKindZoneHost && it->second.heartbeat_at + 86'400'000ull < now_ms && !named) {
			it = holders.erase(it);
		}
		else {
			++it;
		}
	}
	return true;
}

// ---- ZoneGate ----------------------------------------------------------------------------------------------------

ZoneGate::Step ZoneGate::Begin(uint32_t entity_id, const AcquireRequest& r, uint64_t now_ms)
{
	Entry e;
	e.entity_id = entity_id;
	e.request   = r;
	e.deadline  = now_ms + m_wait_ms;
	auto& slot  = m_entries[r.token] = e;
	return Post(slot);
}

ZoneGate::Step ZoneGate::Post(Entry& e)
{
	e.in_flight = true;
	++e.tries;
	Step s;
	s.kind      = Step::Kind::Post;
	s.entity_id = e.entity_id;
	s.request   = e.request;
	s.tries     = e.tries;
	return s;
}

ZoneGate::Step ZoneGate::Finish(Step::Kind kind, const Entry& e) const
{
	Step s;
	s.kind      = kind;
	s.entity_id = e.entity_id;
	s.request   = e.request;
	s.tries     = e.tries;
	if (e.last) {
		s.outcome = *e.last;
	}
	else {
		s.outcome.error = true; // no answer at all
	}
	return s;
}

void ZoneGate::Expire(uint64_t token, Entry& e, Mode mode, std::vector<Step>& out)
{
	if (mode == Mode::Enforce) {
		auto s       = Finish(Step::Kind::Refuse, e);
		s.unanswered = !e.last || e.last->error;
		out.push_back(s);
		m_entries.erase(token);
		return;
	}
	// shadow (or the mode turned off meanwhile): one forced acquire after a busy answer, logged as such
	if (mode == Mode::Shadow && !e.forced && e.last && !e.last->error) {
		e.forced        = true;
		e.request.force = true;
		out.push_back(Post(e));
		return;
	}
	auto s       = Finish(Step::Kind::Grant, e); // the DB gave no usable answer: in without a lease
	s.unanswered = true;
	out.push_back(s);
	m_entries.erase(token);
}

std::vector<ZoneGate::Step> ZoneGate::OnAnswer(
	uint64_t token, const AcquireOutcome& outcome, Mode mode, uint64_t now_ms, const Waiting& waiting
)
{
	std::vector<Step> out;
	auto              it = m_entries.find(token);
	if (it == m_entries.end()) {
		return out; // nobody waits for it any more (gone, refused, let in late, or the zone shut down)
	}
	Entry& e = it->second;
	if (!waiting(e.entity_id, token)) {
		m_entries.erase(it); // the client went away: its ~Client releases the token, after this acquire
		return out;
	}
	e.in_flight = false;
	e.last      = outcome;
	if (outcome.no_holder || (!outcome.error && Takes(outcome.decision))) {
		auto s = Finish(Step::Kind::Grant, e);
		s.keep_token = !outcome.no_holder;
		out.push_back(s);
		m_entries.erase(it);
		return out;
	}
	if (now_ms < e.deadline) {
		e.next = now_ms + m_retry_ms;
		return out;
	}
	Expire(token, e, mode, out);
	return out;
}

std::vector<ZoneGate::Step> ZoneGate::Tick(Mode mode, uint64_t now_ms, const Waiting& waiting)
{
	std::vector<Step> out;
	std::vector<uint64_t> tokens;
	tokens.reserve(m_entries.size());
	for (const auto& [token, e] : m_entries) {
		tokens.push_back(token);
	}
	for (const uint64_t token : tokens) {
		auto it = m_entries.find(token);
		if (it == m_entries.end()) {
			continue;
		}
		Entry& e = it->second;
		if (!waiting(e.entity_id, token)) {
			m_entries.erase(it);
			continue;
		}
		if (e.in_flight) {
			// the worker has not answered (a hung connection, a long queue): the deadline holds anyway
			if (mode == Mode::Enforce && now_ms >= e.deadline + kInFlightGraceMs) {
				auto s       = Finish(Step::Kind::Refuse, e);
				s.unanswered = true;
				out.push_back(s);
				auto r = Finish(Step::Kind::Release, e); // runs after the acquire: a late write is undone
				out.push_back(r);
				m_entries.erase(it);
			}
			else if (mode != Mode::Enforce && now_ms >= e.deadline + kShadowGraceMs) {
				auto s       = Finish(Step::Kind::Grant, e);
				s.unanswered = true;
				s.keep_token = true; // a late write is this session's lease; its ~Client releases it
				out.push_back(s);
				m_entries.erase(it);
			}
			continue;
		}
		if (now_ms >= e.deadline) {
			Expire(token, e, mode, out);
			continue;
		}
		if (now_ms >= e.next) {
			out.push_back(Post(e));
		}
	}
	return out;
}

// ---- ReconcileRounds ---------------------------------------------------------------------------------------------

void ReconcileRounds::Register(uint32_t zone, uint64_t now_ms)
{
	m_zones.insert(zone);
	if (m_next == 0) {
		m_next = now_ms + m_interval_ms;
	}
}

std::optional<Pairs> ReconcileRounds::Unregister(uint32_t zone)
{
	m_zones.erase(zone);
	if (m_open && m_waiting.erase(zone) && m_waiting.empty()) {
		return Close();
	}
	return std::nullopt;
}

std::optional<Pairs> ReconcileRounds::Close()
{
	m_open = false;
	Pairs keep;
	keep.swap(m_keep);
	return keep;
}

std::optional<uint64_t> ReconcileRounds::Due(uint32_t zone, uint64_t now_ms)
{
	if (m_open && now_ms >= m_started + m_timeout_ms) {
		// a zone did not answer (stalled): delete nothing this time
		m_open = false;
		m_keep.clear();
		m_waiting.clear();
		++m_dropped;
	}
	if (!m_open && m_zones.count(zone)) {
		const bool soon = m_soon && now_ms >= m_last + m_soon_gap_ms;
		if (soon || now_ms >= m_next) {
			m_soon    = false;
			m_open    = true;
			m_round   = m_round + 1;
			m_started = now_ms;
			m_last    = now_ms;
			m_next    = now_ms + m_interval_ms;
			m_waiting = m_zones;
			m_keep.clear();
		}
	}
	if (m_open && m_waiting.count(zone)) {
		return m_round;
	}
	return std::nullopt;
}

std::optional<Pairs> ReconcileRounds::Submit(uint32_t zone, uint64_t round, const Pairs& keep)
{
	if (!m_open || round != m_round || !m_waiting.erase(zone)) {
		return std::nullopt; // a dropped or finished round
	}
	m_keep.insert(m_keep.end(), keep.begin(), keep.end());
	if (m_waiting.empty()) {
		return Close();
	}
	return std::nullopt;
}

} // namespace hs::lease

