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

// World's side of the leader lock (docs/server/world-ha.md 3, slice W5-1b): the lock connection, the two watchdog
// threads, the write gate and the exit-75 fence. The logic is common/hs_world_leader.{h,cpp}.
//
//   main()  Start()                        lock connection, threads, gate; the process is a standby
//           WaitForLeadership(RunLoops)    blocks until this world holds the lock (or: asked to stop, holder id in use)
//           [same-machine kill done; bind check, boot]
//           CheckMainLoop() each iteration fences before any processing once the deadline has passed
//           Stop()                         orderly exit: release the lock, join the threads

#include "common/hs_world_leader.h"

#include <cstdint>
#include <string>

namespace WorldLeader {

// Reads world.leader, opens the lock connection (its own Database, DBcoreOptions::LockConnection with the configured
// wait_timeout) and starts the threads. False only when the holder id is unusable.
bool Start();

// Waits as a standby until the lock is taken. Stopped: `run` turned false first (a signal), the caller exits 0.
// Refused: a running world on this machine has this holder id, the caller exits 1.
enum class Wait { Leader, Stopped, Refused };
Wait WaitForLeadership(const volatile bool& run);

// The main loop's check (3.3). True: carry on. It also runs at the start of every event-loop callback (the dispatch
// gate, common/event/event_loop.h) and before every DB statement (the write gate). When another thread is fencing,
// these wait for its exit 75 rather than return.
bool CheckMainLoop();

// A fence for a reason of world's own (the port never came free). With the fence off it logs "would fence".
// Returns true when the process should run on (fence off).
bool Fail(const std::string& reason);

// world's main connection id, for KILL CONNECTION by a standby that finds this leader frozen.
void SetMainConnectionId(uint64_t id);

const hs::world_leader::Config& Settings();
uint64_t WorldEpoch();
// This world holds the leader lock now (W5-3: a handover is refused otherwise). True without the leader machinery.
bool Leading();
const std::string& HolderId();

// Orderly shutdown: RELEASE_LOCK, the hs_holders row's role to 0, the threads joined.
void Stop();

} // namespace WorldLeader
