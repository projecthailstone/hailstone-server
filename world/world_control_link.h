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

#include "common/json/json.hpp"

// World's side of the hs-control link (docs/server/management.md, "Talking to world", slice M3). hs-control
// connects as a servertalk client with the identity "HsControl"; world keeps at most one such connection (a second
// replaces the first, logged). Envelopes and ops: common/hs_control_protocol.h.
//
// On connect world sends the hello event. It answers content.status, content.apply (the same as #content apply,
// audited as the admin through the registry's audit sink), quests.reload and zones.list, and sends feed.version when
// the feed moves and zones.changed when the zone servers do. Everything runs on world's main thread.

#include "common/server_reload_types.h"
#include "common/types.h"

#include <memory>
#include <string>

class ServerPacket;
class ZoneServer;

namespace EQ::Net {
class ServertalkServerConnection;
}

namespace WorldControlLink {

void SetConnection(std::shared_ptr<EQ::Net::ServertalkServerConnection> connection);
void RemoveConnection(std::shared_ptr<EQ::Net::ServertalkServerConnection> connection);
bool Connected();

// Hooks the feed's version listener (WorldContentFeed::SetVersionListener). Call once at boot.
void Start();

// A GM's #reload quest (or #rq) that a zone passed on, timers reset or not: world's audit row, on its main thread
// (management.md "The audit log": action quests.reload, source world, the GM's account and character, target the
// zone's short name or "*"). Other reload types, and requests without a GM, write nothing.
void AuditZoneReload(ZoneServer* from, const ServerReload::Request& request);

// ServerOP_HailstoneManagement from a zone (slice N8c): a character's in-game Server Management request, sent to
// hs-control as ingame.policy; its answer goes back to the zone the character is in then. Without hs-control the zone
// is answered Unavailable at once.
void ForwardManagement(ZoneServer* from, const ServerPacket* pack);

// The caps mask hs-control's release.caps set (hot-patch-ops.md 4.1 rule 3, slice D5-6a): world's handshake offers new
// logins only these bits. All bits until hs-control sends one; a world restart forgets it (hs-control sends it again
// at world's hello).
uint32 ReleaseCapsMask();

// From world's main loop: sends zones.changed when the zone servers changed since the last one (checked every 2 s).
void Process();
void PlayerResult(uint32 server, uint64 epoch, uint32 serial, bool ok, bool outcome_unknown, const std::string& message);
void PlayerInspectResult(uint32 server, uint64 epoch, uint32 serial, const nlohmann::json& result);

} // namespace WorldControlLink
