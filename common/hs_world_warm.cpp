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
#include "common/hs_world_warm.h"

#include "common/dbcore.h"

#include "fmt/format.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <set>

namespace hs::warm {

namespace {

uint64_t U64(const char* v)
{
	return v ? std::strtoull(v, nullptr, 10) : 0;
}

std::string IdList(const std::vector<uint32_t>& ids, size_t from, size_t count)
{
	std::string out;
	for (size_t i = from; i < from + count && i < ids.size(); ++i) {
		if (!out.empty()) {
			out += ",";
		}
		out += std::to_string(ids[i]);
	}
	return out;
}

// A float for SQL: finite, fixed notation (std::to_string would give "nan" or "inf").
std::string Num(float v)
{
	if (!std::isfinite(v)) {
		v = 0;
	}
	return fmt::format("{:.6f}", v);
}

constexpr size_t kChunk = 1000; // ids per INSERT ... VALUES

} // namespace

// ---- the boot decision ---------------------------------------------------------------------------------------------

BootDecision DecideBoot(const BootFacts& f)
{
	if (!f.warm_boot_flag) {
		return {false, "cluster.warm_boot is false: every boot clears as before"};
	}
	if (f.cold_arg) {
		return {false, "started with --cold-start"};
	}
	if (f.cold_requested) {
		return {false, "a cold start was requested (hsctl cluster cold-start)"};
	}
	if (f.leases_off) {
		return {false, "Hailstorm:LeaseMode is 0: a warm boot needs the leases (set it to 1 or 2)"};
	}
	if (f.lease_rows && f.recent_zone_holders && *f.lease_rows == 0 && *f.recent_zone_holders == 0) {
		return {false, fmt::format("the cluster is empty: no lease row and no zone holder heartbeat in {} s", kEmptyClusterS)};
	}
	if (!f.lease_rows || !f.recent_zone_holders) {
		return {true, "warm: the cluster could not be read (a warm boot whose zones are gone costs nothing)"};
	}
	if (*f.recent_zone_holders == 0) {
		BootDecision d{true, fmt::format("warm: {} lease rows, but no zone holder heartbeated in {} s (the temp merchant "
			"lists are cleared as on a cold start)", *f.lease_rows, kEmptyClusterS)};
		d.clear_merchant_temp = true;
		return d;
	}
	return {true, fmt::format("warm: {} lease rows, {} zone holders heartbeated in {} s", *f.lease_rows,
		*f.recent_zone_holders, kEmptyClusterS)};
}

std::string ColdRequestSetSql()
{
	return fmt::format(
		"INSERT INTO `hs_counters` (`name`, `value`, `updated_at`) VALUES ('{0}', 1, NOW(3)) "
		"ON DUPLICATE KEY UPDATE `value` = 1, `updated_at` = NOW(3)",
		kColdStartCounter
	);
}

std::string ColdRequestTakeSql(uint32_t max_age_s)
{
	return fmt::format(
		"UPDATE `hs_counters` SET `value` = 0 WHERE `name` = '{}' AND `value` <> 0 AND `updated_at` > NOW(3) - "
		"INTERVAL {} SECOND",
		kColdStartCounter,
		max_age_s
	);
}

std::string ColdRequestDropSql()
{
	return fmt::format("UPDATE `hs_counters` SET `value` = 0 WHERE `name` = '{}' AND `value` <> 0", kColdStartCounter);
}

std::string LeaseRowsSql()
{
	return "SELECT COUNT(*) FROM `hs_character_online`";
}

std::string RecentZoneHoldersSql(uint32_t within_s)
{
	return fmt::format(
		"SELECT COUNT(*) FROM `hs_holders` WHERE `kind` = {} AND `heartbeat_at` > NOW(3) - INTERVAL {} SECOND",
		hs::lease::kKindZoneHost,
		within_s
	);
}

bool TakeColdStartArg(int& argc, char** argv)
{
	bool found = false;
	int  out   = 1;
	for (int i = 1; i < argc; ++i) {
		if (argv[i] && std::strcmp(argv[i], kColdStartArg) == 0) {
			found = true;
			continue;
		}
		argv[out++] = argv[i];
	}
	if (found) {
		for (int i = out; i < argc; ++i) {
			argv[i] = nullptr;
		}
		argc = out;
	}
	return found;
}

// ---- grace and the DB watch ----------------------------------------------------------------------------------------

void ClearsSchedule::Start(uint64_t now_ms, uint32_t holder_dead_s)
{
	m_started   = true;
	m_grace_end = now_ms + uint64_t{holder_dead_s} * 1000;
}

bool ClearsSchedule::Due(uint64_t now_ms, bool wait_over) const
{
	return m_started && !m_done && wait_over && now_ms >= m_grace_end && now_ms >= m_next_try;
}

void DbWatch::Record(bool ok, uint64_t now_ms)
{
	if (ok && (!m_seen || !m_last_ok)) {
		m_first_ok = now_ms;
	}
	m_seen    = true;
	m_last_ok = ok;
}

bool DbWatch::Quiet(uint64_t now_ms, uint64_t quiet_ms) const
{
	return m_seen && m_last_ok && now_ms >= m_first_ok && now_ms - m_first_ok >= quiet_ms;
}

// ---- the online set and the clears ---------------------------------------------------------------------------------

std::vector<uint32_t> ReportedCharIds(const std::vector<hs::cluster::ZoneResync>& resyncs,
	const std::vector<uint32_t>& also)
{
	std::set<uint32_t> ids;
	for (auto id : also) {
		if (id) {
			ids.insert(id);
		}
	}
	for (const auto& r : resyncs) {
		for (const auto& p : r.players) {
			if (p.char_id) {
				ids.insert(p.char_id);
			}
		}
	}
	return {ids.begin(), ids.end()};
}

std::vector<uint32_t> Without(const std::vector<uint32_t>& ids, const std::vector<uint32_t>& keep)
{
	const std::set<uint32_t> k(keep.begin(), keep.end());
	std::vector<uint32_t>    out;
	for (auto id : ids) {
		if (!k.count(id)) {
			out.push_back(id);
		}
	}
	return out;
}

std::vector<std::string> PreciseClearsSql(uint32_t holder_dead_s, const std::vector<uint32_t>& reported)
{
	const std::string t = kOnlineTable;
	std::vector<std::string> s;
	s.push_back("DROP TEMPORARY TABLE IF EXISTS `" + t + "`");
	s.push_back("CREATE TEMPORARY TABLE `" + t + "` (`character_id` int unsigned NOT NULL, PRIMARY KEY (`character_id`)) "
		"ENGINE=MEMORY");
	// 4.2 (1) and (2): held by a live holder (same epoch, heartbeat within holder_dead_s by the DB clock), or zoning
	s.push_back(fmt::format(
		"INSERT IGNORE INTO `{0}` (`character_id`) SELECT c.`character_id` FROM `hs_character_online` c "
		"WHERE (c.`state` = {1} AND IFNULL((SELECT h.`epoch` = c.`holder_epoch` AND h.`heartbeat_at` > NOW(3) - "
		"INTERVAL {3} SECOND FROM `hs_holders` h WHERE h.`holder_id` = c.`holder_id`), 0)) "
		"OR (c.`state` = {2} AND c.`transit_until` > NOW(3))",
		t, hs::lease::kStateHeld, hs::lease::kStateTransit, holder_dead_s
	));
	// 4.2 (3): reported by a zone since this world leads
	for (size_t i = 0; i < reported.size(); i += kChunk) {
		std::string values;
		for (size_t j = i; j < i + kChunk && j < reported.size(); ++j) {
			values += fmt::format("{}({})", values.empty() ? "" : ",", reported[j]);
		}
		s.push_back(fmt::format("INSERT IGNORE INTO `{}` (`character_id`) VALUES {}", t, values));
	}
	// groups: every row of a group none of whose players is online (bots and mercs go with their group)
	s.push_back(fmt::format(
		"DELETE FROM `group_id` WHERE `group_id` NOT IN (SELECT k.`gid` FROM (SELECT DISTINCT g.`group_id` AS `gid` "
		"FROM `group_id` g JOIN `{}` o ON o.`character_id` = g.`character_id` WHERE g.`character_id` > 0) AS k)",
		t
	));
	s.push_back("DELETE FROM `group_leaders` WHERE `gid` NOT IN (SELECT k.`gid` FROM (SELECT DISTINCT `group_id` AS "
		"`gid` FROM `group_id`) AS k)");
	// raids: the same by raid id, then details and leader rows of raids with no member left
	s.push_back(fmt::format(
		"DELETE FROM `raid_members` WHERE `raidid` NOT IN (SELECT k.`rid` FROM (SELECT DISTINCT r.`raidid` AS `rid` "
		"FROM `raid_members` r JOIN `{}` o ON o.`character_id` = r.`charid` WHERE r.`charid` > 0) AS k)",
		t
	));
	s.push_back("DELETE FROM `raid_details` WHERE `raidid` NOT IN (SELECT DISTINCT `raidid` FROM `raid_members`)");
	s.push_back("DELETE FROM `raid_leaders` WHERE `rid` NOT IN (SELECT DISTINCT `raidid` FROM `raid_members`)");
	s.push_back(fmt::format(
		"UPDATE `guild_members` SET `online` = 0 WHERE `online` = 1 AND `char_id` NOT IN (SELECT `character_id` FROM `{}`)",
		t
	));
	s.push_back(fmt::format("DELETE FROM `trader` WHERE `char_id` NOT IN (SELECT `character_id` FROM `{}`)", t));
	s.push_back(fmt::format(
		"DELETE FROM `buyer_trade_items` WHERE `buyer_buy_lines_id` IN (SELECT k.`id` FROM (SELECT l.`id` FROM "
		"`buyer_buy_lines` l JOIN `buyer` b ON b.`id` = l.`buyer_id` LEFT JOIN `{}` o ON o.`character_id` = b.`char_id` "
		"WHERE o.`character_id` IS NULL) AS k)",
		t
	));
	s.push_back(fmt::format(
		"DELETE FROM `buyer_buy_lines` WHERE `buyer_id` IN (SELECT k.`id` FROM (SELECT b.`id` FROM `buyer` b LEFT JOIN "
		"`{}` o ON o.`character_id` = b.`char_id` WHERE o.`character_id` IS NULL) AS k)",
		t
	));
	s.push_back(fmt::format("DELETE FROM `buyer` WHERE `char_id` NOT IN (SELECT `character_id` FROM `{}`)", t));
	s.push_back("DROP TEMPORARY TABLE IF EXISTS `" + t + "`");
	return s;
}

std::vector<std::string> PreciseClearsLabels(size_t reported)
{
	std::vector<std::string> l = {"", "", "online (leases)"};
	for (size_t i = 0; i < reported; i += kChunk) {
		l.push_back("online (reported)");
	}
	for (const char* x : {"group rows", "group leaders", "raid members", "raid details", "raid leaders",
		"guild members set offline", "trader rows", "buyer trade items", "buyer lines", "buyers", ""}) {
		l.push_back(x);
	}
	return l;
}

// ---- the bazaar ----------------------------------------------------------------------------------------------------

std::vector<std::string> BazaarLinkLossSql(uint32_t zone_id, uint32_t instance_id)
{
	const auto where = fmt::format(
		"b.`char_zone_id` = {} AND b.`char_zone_instance_id` = {} AND b.`char_id` NOT IN (SELECT `character_id` FROM "
		"`hs_character_online`)",
		zone_id, instance_id
	);
	return {
		fmt::format(
			"DELETE FROM `trader` WHERE `char_zone_id` = {} AND `char_zone_instance_id` = {} AND `char_id` NOT IN "
			"(SELECT `character_id` FROM `hs_character_online`)",
			zone_id, instance_id
		),
		fmt::format(
			"DELETE FROM `buyer_trade_items` WHERE `buyer_buy_lines_id` IN (SELECT k.`id` FROM (SELECT l.`id` FROM "
			"`buyer_buy_lines` l JOIN `buyer` b ON b.`id` = l.`buyer_id` WHERE {}) AS k)",
			where
		),
		fmt::format(
			"DELETE FROM `buyer_buy_lines` WHERE `buyer_id` IN (SELECT k.`id` FROM (SELECT b.`id` FROM `buyer` b WHERE {}) AS k)",
			where
		),
		fmt::format(
			"DELETE FROM `buyer` WHERE `char_zone_id` = {} AND `char_zone_instance_id` = {} AND `char_id` NOT IN "
			"(SELECT `character_id` FROM `hs_character_online`)",
			zone_id, instance_id
		),
	};
}

// ---- housekeeping --------------------------------------------------------------------------------------------------

std::string HousekeepingSelectSql(bool dead_holders, uint32_t gone_s, uint32_t limit)
{
	std::string held;
	if (dead_holders) {
		// a scalar subquery per condition: a plain read that locks nothing, so no heartbeat waits for it
		held = fmt::format(
			" OR (c.`state` = {0} AND NOT EXISTS (SELECT 1 FROM `hs_holders` h WHERE h.`holder_id` = c.`holder_id` AND "
			"h.`heartbeat_at` > NOW(3) - INTERVAL {1} SECOND AND (h.`epoch` = c.`holder_epoch` OR h.`started_at` > NOW(3) - "
			"INTERVAL {1} SECOND)))",
			hs::lease::kStateHeld, gone_s
		);
	}
	return fmt::format(
		"SELECT c.`character_id`, c.`lease_token`, c.`state`, c.`holder_id`, c.`holder_epoch` FROM `hs_character_online` c "
		"WHERE (c.`state` = {0} AND c.`transit_until` < NOW(3)){1} ORDER BY c.`character_id` LIMIT {2}",
		hs::lease::kStateTransit, held, limit
	);
}

std::string HousekeepingDeleteSql(const ExpiredLease& lease, std::string_view escaped_holder_id)
{
	return fmt::format(
		"DELETE FROM `hs_character_online` WHERE `character_id` = {} AND `lease_token` = {} AND `state` = {} AND "
		"`holder_id` = '{}' AND `holder_epoch` = {}",
		lease.character_id, lease.lease_token, lease.state, escaped_holder_id, lease.holder_epoch
	);
}

std::vector<std::string> HousekeepingCleanupSql(const std::vector<uint32_t>& character_ids)
{
	std::vector<std::string> s;
	for (size_t i = 0; i < character_ids.size(); i += kChunk) {
		// only characters with no lease now: one taken again since the select keeps its rows
		const auto ids   = IdList(character_ids, i, kChunk);
		const auto where = fmt::format("IN ({}) AND `char_id` NOT IN (SELECT `character_id` FROM `hs_character_online`)", ids);
		s.push_back(fmt::format("UPDATE `guild_members` SET `online` = 0 WHERE `online` = 1 AND `char_id` {}", where));
		s.push_back(fmt::format("DELETE FROM `trader` WHERE `char_id` {}", where));
		s.push_back(fmt::format(
			"DELETE FROM `buyer_trade_items` WHERE `buyer_buy_lines_id` IN (SELECT k.`id` FROM (SELECT l.`id` FROM "
			"`buyer_buy_lines` l JOIN `buyer` b ON b.`id` = l.`buyer_id` WHERE b.`char_id` IN ({}) AND b.`char_id` NOT IN "
			"(SELECT `character_id` FROM `hs_character_online`)) AS k)",
			ids
		));
		s.push_back(fmt::format(
			"DELETE FROM `buyer_buy_lines` WHERE `buyer_id` IN (SELECT k.`id` FROM (SELECT b.`id` FROM `buyer` b WHERE "
			"b.`char_id` IN ({}) AND b.`char_id` NOT IN (SELECT `character_id` FROM `hs_character_online`)) AS k)",
			ids
		));
		s.push_back(fmt::format("DELETE FROM `buyer` WHERE `char_id` {}", where));
	}
	return s;
}

// ---- enter world and delete ----------------------------------------------------------------------------------------

LeaseRead ReadLease(DBcore& db, uint32_t character_id, uint32_t holder_dead_s, bool locking)
{
	LeaseRead out;
	std::string sql = hs::lease::AcquireSelectSql(character_id, holder_dead_s);
	if (!locking) {
		sql.resize(sql.size() - std::string_view(" FOR UPDATE").size());
	}
	auto r = db.QueryDatabase(sql);
	if (!r.Success()) {
		out.error = true;
		return out;
	}
	if (r.RowCount() == 1) {
		auto                row = r.begin();
		hs::lease::Existing e;
		e.state        = static_cast<uint8_t>(U64(row[0]));
		e.holder_id    = row[1] ? row[1] : "";
		e.holder_epoch = U64(row[2]);
		e.lease_token  = U64(row[3]);
		e.zone_id      = static_cast<uint32_t>(U64(row[4]));
		e.instance_id  = static_cast<uint32_t>(U64(row[5]));
		e.session_id   = U64(row[6]);
		e.live         = e.state == hs::lease::kStateHeld && U64(row[7]) != 0;
		out.row        = e;
	}
	return out;
}

const char* EnterName(Enter e)
{
	switch (e) {
		case Enter::Proceed: return "proceed";
		case Enter::Wait: return "wait";
		case Enter::Refuse: return "refuse";
		case Enter::ProceedShadow: return "proceed (shadow: would refuse)";
	}
	return "?";
}

Enter DecideEnter(hs::lease::Mode mode, const LeaseRead& read, uint64_t now_ms, uint64_t deadline_ms)
{
	if (mode == hs::lease::Mode::Off || read.error || !read.Live()) {
		return Enter::Proceed;
	}
	if (now_ms < deadline_ms) {
		return Enter::Wait;
	}
	return mode == hs::lease::Mode::Enforce ? Enter::Refuse : Enter::ProceedShadow;
}

const char* DeleteName(Delete d)
{
	switch (d) {
		case Delete::Allow: return "allowed";
		case Delete::Refuse: return "refused";
		case Delete::AllowShadow: return "allowed (shadow: would refuse)";
		case Delete::Error: return "refused (the lease could not be read)";
	}
	return "?";
}

Delete DecideDelete(hs::lease::Mode mode, const LeaseRead& read)
{
	if (mode == hs::lease::Mode::Off) {
		return Delete::Allow;
	}
	if (read.error) {
		// a delete is never undone: with the check on, an unknown lease refuses (the player tries again)
		return mode == hs::lease::Mode::Enforce ? Delete::Error : Delete::Allow;
	}
	if (!read.Live()) {
		return Delete::Allow;
	}
	return mode == hs::lease::Mode::Enforce ? Delete::Refuse : Delete::AllowShadow;
}

// ---- intents -------------------------------------------------------------------------------------------------------

const char* IntentName(Intent::Kind k)
{
	switch (k) {
		case Intent::Kind::Bind: return "bind";
		case Intent::Kind::Zone: return "zone";
		case Intent::Kind::Place: return "place";
		case Intent::Kind::Login: return "login";
	}
	return "?";
}

namespace {

std::optional<Intent::Kind> KindOf(const std::string& s)
{
	for (auto k : {Intent::Kind::Bind, Intent::Kind::Zone, Intent::Kind::Place, Intent::Kind::Login}) {
		if (s == IntentName(k)) {
			return k;
		}
	}
	return std::nullopt;
}

template <typename T>
bool Unsigned(const nlohmann::json& j, const char* key, T& out, uint64_t max)
{
	if (!j.contains(key)) {
		return true; // optional, 0
	}
	if (!j[key].is_number_unsigned() || j[key].get<uint64_t>() > max) {
		return false;
	}
	out = static_cast<T>(j[key].get<uint64_t>());
	return true;
}

bool Float(const nlohmann::json& j, const char* key, float& out)
{
	if (!j.contains(key)) {
		return true;
	}
	if (!j[key].is_number()) {
		return false;
	}
	const double v = j[key].get<double>();
	if (!std::isfinite(v) || std::fabs(v) > 1e7) {
		return false;
	}
	out = static_cast<float>(v);
	return true;
}

} // namespace

nlohmann::json IntentsJson(const ClientIntents& c)
{
	auto list = nlohmann::json::array();
	for (const auto& i : c.intents) {
		nlohmann::json j{{"kind", IntentName(i.kind)}};
		switch (i.kind) {
			case Intent::Kind::Bind:
				j["slot"] = i.slot;
				break;
			case Intent::Kind::Zone:
				j["zone_id"] = i.zone_id;
				break;
			case Intent::Kind::Place:
				j["zone_id"]     = i.zone_id;
				j["instance_id"] = i.instance_id;
				j["x"]           = i.x;
				j["y"]           = i.y;
				j["z"]           = i.z;
				j["heading"]     = i.heading;
				break;
			case Intent::Kind::Login:
				break;
		}
		list.push_back(std::move(j));
	}
	return nlohmann::json{
		{"op", op::kClientIntent},
		{"char_id", c.character_id},
		{"session", c.session_id},
		{"name", c.name},
		{"intents", std::move(list)},
	};
}

bool ParseIntents(const nlohmann::json& body, ClientIntents& out, std::string& error)
{
	out = {};
	if (!body.is_object() || !body.contains("char_id") || !body["char_id"].is_number_unsigned() ||
		!body.contains("intents") || !body["intents"].is_array()) {
		error = "char_id and intents are required";
		return false;
	}
	if (!Unsigned(body, "char_id", out.character_id, UINT32_MAX) || out.character_id == 0) {
		error = "char_id is not a character id";
		return false;
	}
	if (!Unsigned(body, "session", out.session_id, UINT64_MAX)) {
		error = "session is not a number";
		return false;
	}
	if (body.contains("name")) {
		if (!body["name"].is_string() || body["name"].get<std::string>().size() > 63) {
			error = "name is not a character name";
			return false;
		}
		out.name = body["name"].get<std::string>();
	}
	if (body["intents"].size() > 8) {
		error = "too many intents";
		return false;
	}
	for (const auto& j : body["intents"]) {
		Intent i;
		if (!j.is_object() || !j.contains("kind") || !j["kind"].is_string()) {
			error = "an intent has no kind";
			return false;
		}
		const auto kind = KindOf(j["kind"].get<std::string>());
		if (!kind) {
			error = "unknown intent kind " + j["kind"].get<std::string>();
			return false;
		}
		i.kind = *kind;
		if (!Unsigned(j, "slot", i.slot, 4) || !Unsigned(j, "zone_id", i.zone_id, UINT32_MAX) ||
			!Unsigned(j, "instance_id", i.instance_id, UINT32_MAX) || !Float(j, "x", i.x) || !Float(j, "y", i.y) ||
			!Float(j, "z", i.z) || !Float(j, "heading", i.heading)) {
			error = fmt::format("intent {} has a bad field", IntentName(i.kind));
			return false;
		}
		if ((i.kind == Intent::Kind::Zone || i.kind == Intent::Kind::Place) && i.zone_id == 0) {
			error = fmt::format("intent {} has no zone_id", IntentName(i.kind));
			return false;
		}
		out.intents.push_back(i);
	}
	return true;
}

std::vector<std::string> IntentSql(const Intent& i, uint32_t character_id, std::string_view escaped_name)
{
	switch (i.kind) {
		case Intent::Kind::Bind:
			// WorldDatabase::MoveCharacterToBind's write, in one statement (no row for that slot: nothing moves)
			return {fmt::format(
				"UPDATE `character_data` cd JOIN `character_bind` b ON b.`id` = cd.`id` AND b.`slot` = {1} SET "
				"cd.`zone_id` = b.`zone_id`, cd.`zone_instance` = b.`instance_id`, cd.`x` = b.`x`, cd.`y` = b.`y`, "
				"cd.`z` = b.`z`, cd.`heading` = b.`heading` WHERE cd.`id` = {0}",
				character_id, i.slot
			)};
		case Intent::Kind::Zone:
			// Database::MoveCharacterToZone's write
			return {fmt::format(
				"UPDATE `character_data` SET `zone_id` = {}, `x` = -1, `y` = -1, `z` = -1 WHERE `id` = {}",
				i.zone_id, character_id
			)};
		case Intent::Kind::Place:
			// WorldDatabase::MoveCharacterToInstanceSafeReturn's write
			return {fmt::format(
				"UPDATE `character_data` SET `zone_id` = {}, `zone_instance` = {}, `x` = {}, `y` = {}, `z` = {}, "
				"`heading` = {} WHERE `id` = {}",
				i.zone_id, i.instance_id, Num(i.x), Num(i.y), Num(i.z), Num(i.heading), character_id
			)};
		case Intent::Kind::Login:
			// world/client.cpp's GroupIdRepository::DeleteWhere and Database::SetLoginFlags(id, false, false, 1)
			return {
				fmt::format("DELETE FROM `group_id` WHERE `character_id` = {} AND `name` = '{}'", character_id, escaped_name),
				fmt::format("UPDATE `character_data` SET `ingame` = 1, `lfg` = 0, `lfp` = 0 WHERE `id` = {}", character_id),
			};
	}
	return {};
}

std::string BindReadSql(uint32_t character_id, uint8_t slot)
{
	return fmt::format(
		"SELECT `zone_id`, `instance_id`, `x`, `y`, `z`, `heading` FROM `character_bind` WHERE `id` = {} AND `slot` = {} "
		"LIMIT 1",
		character_id, slot > 4 ? 0 : slot
	);
}

void IntentBook::Put(const ClientIntents& c, uint64_t now_ms)
{
	m_entries.erase(std::remove_if(m_entries.begin(), m_entries.end(), [&](const Entry& e) {
		return e.intents.character_id == c.character_id || now_ms < e.at || now_ms - e.at > kMaxAgeMs;
	}), m_entries.end());
	m_entries.push_back({c, now_ms});
}

std::optional<ClientIntents> IntentBook::Take(uint32_t character_id, uint64_t session_id)
{
	for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
		if (it->intents.character_id == character_id) {
			auto c = std::move(it->intents);
			m_entries.erase(it);
			if (c.session_id != session_id) {
				return std::nullopt;
			}
			return c;
		}
	}
	return std::nullopt;
}

} // namespace hs::warm
