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
#include "common/hs_counters.h"

#include "common/dbcore.h"
#include "common/eqemu_logsys.h"

#include "fmt/format.h"

#include <algorithm>

namespace hs::counters {

const char* const kCreateSql = R"(
CREATE TABLE IF NOT EXISTS `hs_counters` (
  `name` varchar(32) NOT NULL COMMENT 'group_id, world_epoch, holder_epoch',
  `value` bigint(20) unsigned NOT NULL DEFAULT 0 COMMENT 'only moves up (group_id wraps past 2^31 - 1: signed id columns)',
  `updated_at` timestamp(3) NOT NULL DEFAULT CURRENT_TIMESTAMP(3) ON UPDATE CURRENT_TIMESTAMP(3),
  PRIMARY KEY (`name`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;
INSERT INTO `hs_counters` (`name`, `value`) SELECT 'group_id', GREATEST(
  IFNULL((SELECT MAX(`group_id`) FROM `group_id`), 0),
  IFNULL((SELECT MAX(`gid`) FROM `group_leaders`), 0),
  IFNULL((SELECT MAX(`raidid`) FROM `raid_members`), 0),
  IFNULL((SELECT MAX(`raidid`) FROM `raid_details`), 0)) + 1
ON DUPLICATE KEY UPDATE `value` = GREATEST(`value`, VALUES(`value`));
INSERT IGNORE INTO `hs_counters` (`name`, `value`) VALUES ('world_epoch', 0), ('holder_epoch', 0);
)";

uint64_t NextGroupIdValue(uint64_t value, uint32_t block)
{
	const uint64_t from = std::max<uint64_t>(value, 1);
	if (from + block > kGroupIdMax) {
		return 1 + static_cast<uint64_t>(block);
	}
	return from + block;
}

std::string GroupIdTakeSql(uint32_t block)
{
	// The same as NextGroupIdValue: GREATEST(value, 1) keeps a hand-zeroed row from handing out id 0.
	return fmt::format(
		"UPDATE `hs_counters` SET `value` = LAST_INSERT_ID(IF(GREATEST(`value`, 1) + {0} > {1}, {2}, "
		"GREATEST(`value`, 1) + {0})) WHERE `name` = '{3}'",
		block,
		kGroupIdMax,
		1 + static_cast<uint64_t>(block),
		kGroupId
	);
}

std::string IncrementSql(std::string_view name)
{
	// Only the fixed names reach here (kWorldEpoch, kHolderEpoch); anything else is refused by the caller.
	return fmt::format(
		"UPDATE `hs_counters` SET `value` = LAST_INSERT_ID(`value` + 1) WHERE `name` = '{}'",
		name
	);
}

std::string SeedGroupIdSql()
{
	return "INSERT INTO `hs_counters` (`name`, `value`) SELECT 'group_id', GREATEST("
		"IFNULL((SELECT MAX(`group_id`) FROM `group_id`), 0), "
		"IFNULL((SELECT MAX(`gid`) FROM `group_leaders`), 0), "
		"IFNULL((SELECT MAX(`raidid`) FROM `raid_members`), 0), "
		"IFNULL((SELECT MAX(`raidid`) FROM `raid_details`), 0)) + 1 "
		"ON DUPLICATE KEY UPDATE `value` = GREATEST(`value`, VALUES(`value`))";
}

std::string SeedEpochsSql()
{
	return "INSERT IGNORE INTO `hs_counters` (`name`, `value`) VALUES ('world_epoch', 0), ('holder_epoch', 0)";
}

uint64_t GroupIdSeed(uint64_t max_group_id, uint64_t max_group_leader, uint64_t max_raid_member, uint64_t max_raid_detail)
{
	return std::max({max_group_id, max_group_leader, max_raid_member, max_raid_detail}) + 1;
}

Range RangeFromTaken(uint64_t taken, uint32_t block)
{
	Range r;
	if (block == 0 || taken < 1 + static_cast<uint64_t>(block) || taken > kGroupIdMax) {
		return r;
	}
	r.start = static_cast<uint32_t>(taken - block);
	r.end   = static_cast<uint32_t>(taken - 1);
	return r;
}

namespace {

bool KnownEpoch(std::string_view name)
{
	return name == kWorldEpoch || name == kHolderEpoch;
}

} // namespace

// DbStore

std::optional<uint64_t> DbStore::TakeGroupIds(uint32_t block)
{
	auto r = m_db.QueryDatabase(GroupIdTakeSql(block));
	if (!r.Success() || r.RowsAffected() != 1) {
		return std::nullopt;
	}
	return r.LastInsertedID();
}

std::optional<uint64_t> DbStore::Increment(std::string_view name)
{
	if (!KnownEpoch(name)) {
		return std::nullopt;
	}
	auto r = m_db.QueryDatabase(IncrementSql(name));
	if (!r.Success() || r.RowsAffected() != 1) {
		return std::nullopt;
	}
	return r.LastInsertedID();
}

bool DbStore::Seed()
{
	auto a = m_db.QueryDatabase(SeedGroupIdSql());
	auto b = m_db.QueryDatabase(SeedEpochsSql());
	return a.Success() && b.Success();
}

// MemoryStore

std::optional<uint64_t> MemoryStore::TakeGroupIds(uint32_t block)
{
	if (fail) {
		return std::nullopt;
	}
	auto it = rows.find(kGroupId);
	if (it == rows.end()) {
		return std::nullopt;
	}
	it->second = NextGroupIdValue(it->second, block);
	return it->second;
}

std::optional<uint64_t> MemoryStore::Increment(std::string_view name)
{
	if (fail || !KnownEpoch(name)) {
		return std::nullopt;
	}
	auto it = rows.find(name);
	if (it == rows.end()) {
		return std::nullopt;
	}
	return ++it->second;
}

bool MemoryStore::Seed()
{
	if (fail) {
		return false;
	}
	const uint64_t seed = GroupIdSeed(max_group_id, max_group_leader, max_raid_member, max_raid_detail);
	auto [it, inserted] = rows.try_emplace(std::string(kGroupId), seed);
	if (!inserted) {
		it->second = std::max(it->second, seed);
	}
	rows.try_emplace(std::string(kWorldEpoch), 0);
	rows.try_emplace(std::string(kHolderEpoch), 0);
	return true;
}

// Callers

Range TakeGroupIdRange(Store& store, uint32_t block)
{
	auto taken = store.TakeGroupIds(block);
	if (!taken) {
		// The row may be missing (deleted by hand, or a partly applied migration): make it and try once more.
		if (!store.Seed()) {
			LogError("hs_counters: could not take group ids, and could not seed the counter");
			return {};
		}
		taken = store.TakeGroupIds(block);
		if (!taken) {
			LogError("hs_counters: could not take group ids from the DB");
			return {};
		}
	}
	Range r = RangeFromTaken(*taken, block);
	if (!r.Valid()) {
		LogError("hs_counters: group_id counter returned [{}], not a valid range end", *taken);
		return {};
	}
	if (r.start == 1) {
		LogInfo("hs_counters: group ids start again at 1 (fresh counter, or wrapped past 2^31 - 1)");
	}
	return r;
}

std::optional<uint64_t> NextEpoch(Store& store, std::string_view name)
{
	auto v = store.Increment(name);
	if (!v && store.Seed()) {
		v = store.Increment(name);
	}
	if (!v) {
		LogError("hs_counters: could not increment [{}]", name);
	}
	return v;
}

bool GroupIdsWanted(uint32_t cur, uint32_t last)
{
	if (cur >= last) {
		return true;
	}
	return last >= kGroupIdLowWater && cur > last - kGroupIdLowWater;
}

bool GroupIdRetryDue(uint32_t cur, uint32_t last, uint32_t now_ms, uint32_t last_request_ms, uint32_t retry_ms)
{
	return GroupIdsWanted(cur, last) && static_cast<uint32_t>(now_ms - last_request_ms) >= retry_ms;
}

} // namespace hs::counters
