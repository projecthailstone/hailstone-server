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

// World's zone hosts (docs/server/zone-hosts.md 6.1, 6.2; slice H5-5c). Each host keeps one servertalk connection
// to world with the identity "ZoneHost" (beside its zones' own "Zone" connections) carrying H's ops on
// ServerOP_HsCluster (common/hs_host_protocol.h). World sends world.hello first; the host answers hello, then metrics
// every 5 s and its zones' events. Everything runs on world's main thread.
//
//   Boot          ZSList::TriggerBootup and SOPZoneBootup: a boot of the zone already in
//                 progress returns its id (two players zoning in at once start it once); else the host choice
//                 (hs::hosts::HostList::Choose: accepting, a free slot and port, the lowest load) gets zone.start and
//                 the boot's id (high bit set: never a ZoneServer id) is returned. 0 when no host can take it.
//   fast refusal  a host's refusal or boot_failed (or the host's link going before it answered) tells the players
//                 waiting on that boot "zone unavailable" at once (ClientList::BootFailed), and a GM who asked is told
//   ZoneUp        the zone registered with world (ZoneServer::SetZone): the boot is done
//   console       zonehosts (the list), zonehost boot|stop|shutdown|drain|undrain|log (world/console.cpp)

#include "common/hs_host_protocol.h"
#include "common/json/json.hpp"
#include "common/types.h"

#include <memory>
#include <string>
#include <vector>

namespace EQ::Net {
class ServertalkServerConnection;
}

namespace WorldZoneHosts {

void Add(std::shared_ptr<EQ::Net::ServertalkServerConnection> connection);
void Remove(std::shared_ptr<EQ::Net::ServertalkServerConnection> connection);

// The id of a host boot of this zone in progress, else 0
bool CrashLimitDown(uint32 zone_id, uint32 instance_id);
uint32 BootInProgress(uint32 zone_id, uint32 instance_id);
// A boot on a zone host (above); 0 when none can take it
uint32 Boot(
	uint32 zone_id, uint32 instance_id, hs::hosts::StartReason reason, bool is_static, const std::string& admin = ""
);
// The zone registered with world: a boot of it is done
void ZoneUp(uint32 zone_id, uint32 instance_id);
// The main loop's pass: boots kept past 30 s are forgotten
void Process();

// The zone list's lines (ZSList::SendZoneStatus, the console): one per host with its free slots
std::vector<std::string> StatusLines();

// H5-7 (zone-hosts.md 6.2 step 2, 6.3): hs-control's placement, the `placement` op on its link: Boot prefers a pinned
// or static zone's primary, boots an isolated zone only on its isolation host, never picks an isolation host for any
// other zone, and takes the hosts it names draining as not accepting. Replaced whole by each push. False with why when
// the body is not a placement.
bool SetPlacement(const nlohmann::json &body, std::string &why);
// The placement world holds: {"at", "zones", "isolation_hosts", "draining"}
nlohmann::json PlacementJson();

// Operator requests (the console's zonehost): sent to the host, its answer logged and told to `admin` when given.
// False with why when there is no such host or the request is malformed.
bool StopZone(const std::string& host, const std::string& zone, uint32 instance_id, const std::string& kind,
              const std::string& admin, std::string& why);
bool HostCommand(const std::string& host, const std::string& op, const hs::hosts::HostCommand& command,
                 const std::string& admin, std::string& why);

} // namespace WorldZoneHosts
