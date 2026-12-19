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
#include "common/hs_world_handover.h"

#include "common/hs_world_warm.h"

#include "fmt/format.h"

namespace hs::world_handover {

std::string MarkSql()
{
	return fmt::format(
		"INSERT INTO `hs_counters` (`name`, `value`, `updated_at`) VALUES ('{0}', 1, NOW(3)) "
		"ON DUPLICATE KEY UPDATE `value` = 1, `updated_at` = NOW(3)",
		kHandoverCounter
	);
}

std::string TakeSql(uint32_t max_age_s)
{
	return fmt::format(
		"UPDATE `hs_counters` SET `value` = 0 WHERE `name` = '{}' AND `value` <> 0 AND `updated_at` > NOW(3) - "
		"INTERVAL {} SECOND",
		kHandoverCounter,
		max_age_s
	);
}

std::string ClearSql()
{
	return fmt::format("UPDATE `hs_counters` SET `value` = 0 WHERE `name` = '{}' AND `value` <> 0", kHandoverCounter);
}

std::string ColdRequestPendingSql(uint32_t max_age_s)
{
	return fmt::format(
		"SELECT COUNT(*) FROM `hs_counters` WHERE `name` = '{}' AND `value` <> 0 AND `updated_at` > NOW(3) - "
		"INTERVAL {} SECOND",
		hs::warm::kColdStartCounter,
		max_age_s
	);
}

std::string LiveZoneHostsSql(uint32_t within_s)
{
	return hs::warm::RecentZoneHoldersSql(within_s);
}

BootDecision DecideWithdraw(const BootFacts& f)
{
	if (f.cold_arg) {
		return {true, "--cold-start"};
	}
	if (f.cold_pending) {
		return {true, "a cold-start request from hs-control is pending"};
	}
	if (f.took_mark) {
		return {false, "this world takes over from a planned handover"};
	}
	if (f.warm_boot_flag && f.live_zone_hosts && *f.live_zone_hosts > 0) {
		return {false, fmt::format("a warm takeover: {} zone hosts are live", *f.live_zone_hosts)};
	}
	if (!f.warm_boot_flag) {
		return {true, "a cold boot (cluster.warm_boot is false)"};
	}
	if (!f.live_zone_hosts) {
		return {true, "a cold boot (the zone hosts could not be counted)"};
	}
	return {true, "a cold boot (no zone host is live)"};
}

} // namespace hs::world_handover
