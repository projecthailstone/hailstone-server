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

// The zone side of zone-hosts.md 3.10 (slice H5-3d): the host-shared objects that world's reloads rewrite.
//
// World fans a reload out to every zone, so in a zone host each zone thread asks for the same reload of a host-shared
// object at about the same moment. These functions apply the host's part once for such a burst (hs::SharedReload,
// common/hs_shared_reload.h): a call returns after a reload that began after it was made, and N zones asking
// together cost one or two reloads, not N. Each zone then does its own per-zone part (its parser, its timers, its
// clients) as before.
//
// The host's part runs on the calling zone thread, under the reload's mutex and on the host's connections (zone_db.h),
// never the zone's own: world's reloads arrive on each zone's own link. The host thread (H5-4a) runs the boot loads
// (QuestStore, ProfanityList) before it starts the zone thread. A later slice may move the reloads to the host
// thread's inbox; the callers do not change.
//
// Class V objects (the saylink cache, skill caps, evolving items, the zone store, tasks, titles, tributes, corpse
// decay times, horses, the command and opcode handler tables) are not here: each zone thread has its own copy and
// reloads it itself (thread_local, H5-3d).

#include <cstdint>
#include <string>

namespace hs::host_shared {

// The quest script store (hs::quests::ScriptStore): loaded through the host's content connection, published as an
// immutable snapshot that every zone thread's quest parser reads. QuestParserCollection::ReloadQuests calls it and
// then pins the current snapshot for its zone (ScriptStore::Pin), so another zone's reload does not change its view.
void QuestStore();

// The log settings (EQEmuLogSys, relaxed atomics) and the player event settings (PlayerEventLogs, a snapshot), on
// the host's connection: world's `Logs` reload.
void LogSettings();
// World only fans reloads out to existing zone links. Check for a missed
// global Logs reload before the new zone starts using host settings.
void CatchUpLogSettings();

// The profanity list (EQ::ProfanityManager, a snapshot), on the host's connection: ServerOP_RefreshCensorship. False
// when the last load failed (the list is then empty, as before).
bool ProfanityList();

// The RoF2 opcode tables (`#reload opcodes`, ReloadAllPatches). Every zone thread reads them for every packet with
// no lock, so they are rewritten only while no other zone thread runs: with one zone thread (a zone process) it
// reloads as before; with more it refuses and says why (zone-hosts.md 3.4: stop-the-world or refused; the pause of
// H5-4b may allow it later). True when it reloaded.
bool Opcodes(std::string *why = nullptr);

// what the shared reloads did so far (tests and logs)
struct Counts {
	uint64_t quest_runs       = 0;
	uint64_t quest_coalesced  = 0;
	uint64_t logs_runs        = 0;
	uint64_t profanity_runs   = 0;
	uint64_t opcodes_refused  = 0;
};
Counts GetCounts();

} // namespace hs::host_shared
