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

// World's side of the leases (docs/server/world-ha.md 4.1-4.3, 5.8; slice W5-4b). The logic and the SQL are in
// common/hs_world_warm.{h,cpp}. Everything runs on world's main thread, on its main connection.
//
//   Boot        DatabaseLoadRoutines asks DecideAtBoot (after the group id counter's seed, before the clears): a cold
//               boot clears as today; a warm one skips the group, raid, guild online, bazaar and merchant clears
//   Process     each main-loop pass (from WorldCluster::Process): once the resync wait is over and the grace period
//               has passed, a warm boot runs the precise clears once; housekeeping every minute after the grace
//   Bazaar      ZoneServer::CheckToClearTraderAndBuyerTables with cluster.warm_boot on and LeaseMode 1 or 2: only rows
//               of characters with no lease row

#include "common/hs_cluster.h"
#include "common/types.h"

#include <map>

namespace WorldWarm {

// main(): world was started with --cold-start.
void SetColdStartArg(bool cold);
// cluster.warm_boot (hailstorm.json).
bool Enabled();
// Decides warm or cold for this boot (logged); takes a pending cold-start request. False: cold.
bool DecideAtBoot();
// This boot is warm.
bool Warm();
// World:ClearTempMerchantlist applies at this boot: a cold one, or a warm one with no zone holder heartbeat in 5
// minutes (a full outage: no running zone holds those lists).
bool ClearMerchantTemp();
// The bazaar link-loss rule applies: cluster.warm_boot and leases on (with LeaseMode 0 no row has a lease).
bool BazaarRule();

// Each main-loop pass; `wait_over`: the resync wait has ended; `resyncs`: the zones' reports since this world leads.
void Process(bool wait_over, const std::map<uint32, hs::cluster::ZoneResync>& resyncs);

// A zone link went away (flag on): the bazaar rows of characters with no lease row.
void BazaarLinkLoss(uint32 zone_id, uint32 instance_id);

} // namespace WorldWarm
