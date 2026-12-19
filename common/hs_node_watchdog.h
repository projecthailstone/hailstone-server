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

// The child's side of hs-node's hang watchdog (hot-patch-ops.md 6.2, "Hung host watchdog"; slice D5-4a). hs-node
// starts a process with "watchdog": true holding one end of a socket pair on the fd named by HS_NODE_WATCHDOG_FD; once
// the first byte has arrived, a gap of node.hang_kill_ms (3 s) makes hs-node send SIGABRT (then SIGCONT, so a stopped
// process takes it), and SIGKILL 5 s later.
//
// The byte is written by a thread of its own, not by the main loop: a plain zone does seconds of synchronous work on
// its loop (Zone::Bootup loads maps, navmesh, spawns and quests in a worldserver packet handler; #reload, #repop, slow
// queries), which must not read as a hang. The thread writes one byte a second while the main loop has turned (a 1 s
// libuv timer notes it) within the stall limit, HS_NODE_WATCHDOG_STALL_S (default 120 s, 1 to 3600). So a process is
// aborted when its main loop has been stuck for the stall limit plus hang_kill_ms, or when the whole process is
// stopped or wedged (no byte at all). H5-4c's zone hosts call NoteWatchdogProgress from their control thread instead
// and set a short limit. A process whose loop never turns never arms the watchdog.
//
// A socket pair rather than a pipe: send() with MSG_NOSIGNAL never raises SIGPIPE, whatever the process does with it.

#include <cstdint>

namespace hs::node {

constexpr uint64_t kDefaultWatchdogStallMs = 120 * 1000;

// Called once by PathManager::Init (every server process): takes HS_NODE_WATCHDOG_FD (and unsets it, so nothing the
// process starts inherits it; the fd is close-on-exec), starts the 1 s progress timer on EQ::EventLoop (it does not
// keep the loop alive) and the feeder thread. Nothing happens without the variable.
void StartWatchdogFeed();

// Marks progress now (the main loop's timer calls it; any thread may).
void NoteWatchdogProgress();

// Whether the feeder writes a byte: progress was noted, at most stall_ms before now.
bool WatchdogShouldFeed(uint64_t last_progress_ms, uint64_t now_ms, uint64_t stall_ms);
// HS_NODE_WATCHDOG_STALL_S as ms: unset or empty is the default; not a number of 1 to 3600 is 0 (a mistake).
uint64_t ParseWatchdogStallMs(const char* text);

// Whether the feed runs (for logs and tests).
bool WatchdogFeedRunning();

} // namespace hs::node
