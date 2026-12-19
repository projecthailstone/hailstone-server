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

// Signals in a zone host (zone-hosts.md 3.8 and 4.2, slice H5-4c). The kernel gives a process-directed signal to any
// thread that does not block it: a libuv pool thread, the lease worker, or a zone thread in the middle of its tick. So
// main() blocks the shutdown signals before it makes any thread (every thread inherits the mask), and the host thread
// takes them itself (TakePending, from its loop) and turns them into a shutdown of its zones. Zone threads also block
// SIGABRT, so a SIGABRT sent from outside (hs-node's hang kill) runs the crash handler on the host thread, not on a
// zone that did nothing wrong; abort() on a zone thread still works (it unblocks SIGABRT for itself first).
//
// The synchronous faults (SIGSEGV, SIGFPE, SIGBUS, SIGILL) and SIGALRM (the crash dump's time limit) are never blocked.

namespace hs::signals {

// SIGINT, SIGTERM and SIGHUP blocked in the calling thread (main(), before any thread exists). False on failure.
bool BlockShutdownSignals();
// SIGABRT blocked in the calling thread (a zone thread, at its start).
bool BlockAbortHere();
// A pending shutdown signal taken (without waiting): its number, or 0 when none is pending. Host thread.
int TakePending();
// Whether the calling thread blocks `sig` (tests).
bool Blocked(int sig);

} // namespace hs::signals
