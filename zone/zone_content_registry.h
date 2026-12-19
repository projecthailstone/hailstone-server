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

// The content registry, zone side (docs/server/content-registry.md 8.3, slice R3c). World's version message
// names the content version and the registry's segments it plays by. The zone maps those segments beside the ones it
// plays by now (Prepare, between ticks) and swaps at the next tick boundary (SwapIfPrepared, called by the zone loop
// right after worldserver.Process(), before any entity runs). At the swap it runs, in order: the prepare/swap pairs'
// swaps, the feed's own reloads and every domain hook (hs::content::zone::OnDomainChanged), the version hooks, the
// running buffs' spell records (every buff pinned to the data it had, the outgoing record of each changed spell a
// buff still reads kept in hs::content::RetiredSpells, slice R7; a sweep once a minute drops the unused ones), the
// items in play (slice R4, common/item_refresh.h: every client's, bot's and ground object's instances of a changed
// item refreshed in place, open trades holding one cancelled, bonuses and bars sent, item packets queued per client
// and sent Content:ItemRefreshPerTick a tick, the cursor's front only), the AAs (slice R5: the zone's AA maps, built
// when the version was offered, replaced; every client's bonuses recalculated and the changed abilities queued, then its
// points), the feed notices to Hailstone clients, and last ServerOP_HailstoneContentTaken to world. A version whose segments do
// not prepare leaves the zone on its old version: world hears ok 0 with the reason, and the zone tries again every
// Content:ZoneRetrySeconds until it succeeds or a newer version arrives.

#include "zone/zone_content_feed.h"

#include <functional>
#include <string>

class Client;

namespace ZoneContentRegistry {

// A version message from world (ZoneContentFeed::HandleVersion). Merged with one still waiting for its swap.
void Offer(const ZoneContentFeed::VersionNotice& notice);

// The tick boundary: swaps to a prepared version and runs the follow-ups. Also retries a failed prepare, and sends
// each client its share of the item packets it is owed.
void SwapIfPrepared();

// At zone-in (slice R5b): a client with HAILSTONE_CAP_LIVE_TABLES that zoned here keeps the AA table of the zone it
// left. When that may be stale (hs::content::AaZoneInNeedsReset: it was between zones while an AA change that needs a
// reset was swapped in) it is queued the reset (OP_HailstoneContent kind 5), every ability and its points.
void ClientZonedIn(Client* client);

// For #content status in this zone's log: the last prepare failure, or empty.
const std::string& LastError();

// The version message being prepared (or waiting for its swap): what a prepare/swap pair's prepare reads to know which
// set and version it prepares for (quest data, quest-data.md 4.3).
const ZoneContentFeed::VersionNotice& Pending();

} // namespace ZoneContentRegistry

namespace hs::content::zone {

// A prepare/swap pair (content-registry.md 8.3), for data that can fail to load and must change in the same tick as
// items and spells: quest data (22, quest-data.md 4.3) registers one. When a version changes any domain of `domains`
// (a DomainBit mask), `prepare` runs after the registry's own prepare, off the game state (it builds what it will
// swap in); if it or any other prepare fails, every prepared state is dropped (`drop`) and world hears ok 0. `swap`
// runs at the tick boundary, right after the registry's swap and before the domain hooks. Register at zone boot.
void OnPrepareSwap(
	uint32                                    domains,
	std::function<bool(std::string& error)>   prepare,
	std::function<void()>                     swap,
	std::function<void()>                     drop
);

} // namespace hs::content::zone
