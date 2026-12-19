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

// The content feed, zone side (docs/server/content-feed.md). World owns the feed; a zone passes a client's
// request on to world and world's answer back, tells its feed clients where the content stands (a notice), and
// when world says a change was applied, reloads its own copy of what changed.

#include "common/content_swap.h"
#include "common/types.h"

#include <functional>
#include <cstdint>
#include <string>

class Client;
class EQApplicationPacket;
class ServerPacket;

namespace ZoneContentFeed {

// Whether world offers the feed and this zone knows its version.
bool On();

// The content version world last told this zone (0 before it told one). A domain hook reads its table checked
// against the journal at this version.
uint32 Version();
// The set of that version.
uint64 SetId();

// A kind-2 OP_HailstoneContent to a client that has the feed capability; nothing for any other client.
void SendNotice(Client *client);

// A kind-5 OP_HailstoneContent (reset of the HAILSTONE_CONTENT_RESET_* tables) to a client that has
// HAILSTONE_CAP_LIVE_TABLES; nothing for any other client. True when sent.
bool SendReset(Client *client, uint32 tables);

// A client's OP_HailstoneContentRequest, to world. The connection is metered (hs::content::RequestGate): a request
// it cannot pay for yet waits, and SendWaitingRequests passes it on later (from Client::Process).
void ForwardRequest(Client *client, const EQApplicationPacket *app);
void SendWaitingRequests(Client *client);

// #content apply [note] / #content status: world carries it out and answers the GM in text. action is a
// HAILSTONE_CONTENT_ACTION_* (common/servertalk.h). target_version: rollback; domain and key: history; only: a
// selective apply's selection (hs::content::Selection::Text()).
void RequestApply(
	Client *gm, uint8 action, const std::string& note = "", uint32 target_version = 0, uint8 domain = 0,
	const std::string& key = "", const std::string& only = "");

// What world's ServerOP_HailstoneContentVersion says (common/content_swap.h).
using VersionNotice = hs::content::VersionNotice;

// ServerOP_HailstoneContentVersion and ServerOP_HailstoneContentReply from world. A version is taken at the registry's
// swap (zone/zone_content_registry.h), not here.
void HandleVersion(ServerPacket *pack);
void HandleReply(ServerPacket *pack);

// At the registry's swap (ZoneContentRegistry::SwapIfPrepared): takes the version as the one this zone plays by, runs
// the built-in reloads (skill caps, zone names, base data) and every domain hook of the changed domains, the version
// hooks, and sends the notice to the feed's clients. Returns the domains it ran.
uint32 Take(const VersionNotice& notice);

} // namespace ZoneContentFeed

namespace hs::content::zone {

// Runs `hook` on this zone's main thread after the zone took a content version that changed `domain` (a
// hs::content::kDomain* number), after the zone's own reloads and before its feed clients get the notice. A version
// that moved without naming its domains (world restarted and applied while this zone ran) runs every domain's
// hooks (hs::content::kEveryDomain). Register at zone boot; hooks are never removed. Since content-registry.md R3c
// they run at the registry's swap point (the tick boundary after the version's segments were prepared), in the same
// tick as items and spells change.
void OnDomainChanged(uint8 domain, std::function<void()> hook);

// Runs `hook` after every version notice world sends this zone (the first one, which names no domains, too), after
// the domain hooks. For an owner whose last read did not match the journal (it read before world's apply
// committed, or an edit was pending) to read again; a hook with nothing pending should do nothing.
void OnVersion(std::function<void()> hook);

} // namespace hs::content::zone
