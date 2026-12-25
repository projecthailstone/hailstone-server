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

// World's side of the HsCluster link (docs/server/world-ha.md 3.5, 3.6, 4.4; slice W5-3). Envelope and ops:
// common/hs_cluster.h. Everything runs on world's main thread.
//
//   SendHello        first thing on every zone connection (ZSList::Add): world_epoch (W5-1b), holder id, build, and
//                    the connection's zone server id, so a zone that outlived the old world names itself correctly
//                    in a local #reload
//   OnMessage        zone.resync: kept per zone server (W5-4b's online set reads them); zone.owner (S5-14): the
//                    zone server's owner claim, registered in ZSList's routing
//   HoldWorldTime    during the resync wait world does not answer ServerOP_GetWorldTime; it adopts the clock most
//                    zones reported and answers then (4.4 step 5)
//   Process          ends the wait (every running zone resynced after 3 s, or 10 s): clock, guild online re-mark,
//                    DZ member statuses, world.resync_done to each zone; a later resync is answered at once
//   Handover         hs-control's world.handover (HsControl link): refuse without a ready standby (unless forced),
//                    else send world.handover to every zone server (and to one that connects meanwhile) and keep
//                    taking their messages for 250 ms, then stop the main loop and incoming messages, save the time,
//                    write the queued player event logs, RELEASE_LOCK, reply done, exit 0 (no orderly shutdown: it
//                    would stop the zones)

#include "common/hs_cluster.h"
#include "common/hs_control_protocol.h"
#include "common/hs_zone_routing.h"
#include "common/json/json.hpp"
#include "common/types.h"

#include <functional>
#include <map>
#include <vector>

class ServerPacket;
class ZoneServer;

namespace WorldCluster {

void SendHello(ZoneServer* zs);
// world.hello's body (zone_server_id 0 on a zone host's own link, H5-5c: world/zone_host_link.h)
nlohmann::json HelloBody(uint32 zone_server_id);
// One HsCluster message to a zone server (request_id 0: no reply expected).
void SendBody(ZoneServer* zs, const nlohmann::json& body, uint32 request_id = 0);
// zone.owner (S5-14): the zone server's claim for its zone (common/hs_zone_routing.h).
void ZoneOwner(ZoneServer* zs, uint32 request_id, const nlohmann::json& body);
void OnMessage(ZoneServer* zs, const ServerPacket* pack);
// True: the answer is held until the wait ends.
bool HoldWorldTime(ZoneServer* zs);
void ZoneGone(uint32 zone_server_id);
void Process();

// A handover has started: world's main loop and its message handlers do nothing more.
bool HandingOver();
// world.handover has gone to the hosts (world still runs until HandingOver): the bazaar rows are the next leader's.
bool HandoverBegan();

using Reply = std::function<void(hs::control::protocol::Status, nlohmann::json)>;
void Handover(const nlohmann::json& body, Reply reply);

// C5-8 (client-resume.md 18): each connected zone server's last resume.metrics report, for hs-control's
// resume.metrics: {"at": <unix now>, "zones": [{"zone_server_id", "received", ...the report}]}, by zone server id.
nlohmann::json ResumeMetricsJson();

// Tracks HS Control's numbered Rules/Logs reload until each capable zone replies or its result becomes unknown.
bool TrackReloadDispatch(uint64_t generation, uint32_t type, bool world_succeeded,
	                     const std::vector<uint32_t>& reporting_peers, const std::vector<uint32_t>& untracked_peers);
nlohmann::json ReloadStatusJson(uint64_t generation);

// The resyncs received since this world leads, by zone server id (W5-4b).
const std::map<uint32, hs::cluster::ZoneResync>& Resyncs();

// True when that zone server's last zone.resync listed `op` in "takes" (its build handles that world -> zone op).
// A zone built before the op, or one that has not resynced yet, does not take it.
bool ZoneTakes(uint32 zone_server_id, const std::string& op);

} // namespace WorldCluster
