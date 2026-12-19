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
#pragma once

// The planned world handover's mark and the boot's content withdraw (docs/server/hot-patch-ops.md 4.5 point 5 and
// 8.2 R-W3, slice D5-5).
//
// A world that hands over (world.handover, W5-3) writes the hs_counters row 'world_handover' as its last write as
// leader, before RELEASE_LOCK. The next leader takes the row at its boot (within kHandoverMarkMaxAgeS). A leader that
// takes over a running cluster does not withdraw the content registry's current.<hash> files, whose running and
// starting zones depend on them (DecideWithdraw): after a planned handover (the mark), or by a warm takeover (4.5
// point 5(b), W 4.1: cluster.warm_boot is on and zone hosts heartbeated within holder_dead_s, as after a crash or a
// fence). Every cold boot withdraws as before (a first start, --cold-start, a pending cold-start request from
// hs-control, no live zone host): content edited while no world ran must not be served from the old version.
// hs-control clears the mark when it writes a cold-start request (POST cluster/cold-start).

#include <cstdint>
#include <optional>
#include <string>

namespace hs::world_handover {

inline constexpr const char* kHandoverCounter     = "world_handover"; // an hs_counters row: 1 from the mark to the take
inline constexpr uint32_t    kHandoverMarkMaxAgeS = 60;               // an older mark is not a takeover of a live cluster

// The old leader's mark (custom migration 17's hs_counters).
std::string MarkSql();
// The new leader's take: one row changed when a mark younger than `max_age_s` was there. Any mark is cleared.
std::string TakeSql(uint32_t max_age_s = kHandoverMarkMaxAgeS);
std::string ClearSql();

// hs-control's cold-start request (hs_world_warm.h kColdStartCounter), still pending: COUNT(*) is 1 when one younger
// than `max_age_s` waits to be taken by WorldWarm::DecideAtBoot. Read only: the warm boot decision takes it later.
std::string ColdRequestPendingSql(uint32_t max_age_s);
// The zone host holders (hs_holders kind 2) that heartbeated within `within_s`: COUNT(*).
std::string LiveZoneHostsSql(uint32_t within_s);

struct BootFacts {
	bool                    took_mark      = false; // a planned handover's mark was taken
	bool                    cold_arg       = false; // --cold-start
	bool                    cold_pending   = false; // a fresh cold-start request from hs-control waits
	bool                    warm_boot_flag = false; // hailstorm.json cluster.warm_boot
	std::optional<uint64_t> live_zone_hosts;        // LiveZoneHostsSql (nothing: not read, or the read failed)
};
struct BootDecision {
	bool        withdraw = true;
	std::string reason;
};
// Whether this boot withdraws its layout's current.<hash> (content_build.h WithdrawBootVersion): yes on --cold-start
// or a pending cold-start request, whatever else; no after a planned handover's mark; no on a warm takeover
// (warm_boot_flag and at least one live zone host); yes otherwise, and when the zone hosts could not be counted.
BootDecision DecideWithdraw(const BootFacts& facts);

} // namespace hs::world_handover
