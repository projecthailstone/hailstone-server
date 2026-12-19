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

// The zone-thread flag, in common (docs/server/zone-hosts.md 4.1, slices H5-3a and H5-3b).
//
// zone/zone_thread.h has the zone thread itself (Mark, the checks, ZonePtr). The flag lives here so that a common
// singleton that is per zone in the zone program (RuleManager, WorldContentService) can pick its copy:
//
//   static RuleManager *Instance()
//   {
//       if (hs::zone_thread::t_zone_thread) {   // a zone thread: its own, one per zone (H5-3b)
//           thread_local RuleManager rules;
//           return &rules;
//       }
//       static RuleManager process_rules;       // every other thread, and every other program: one per process
//       return &process_rules;
//   }
//
// World, UCS, query server, login server, shared memory and the unit tests never mark a thread, so they keep one per
// process, as before, on all their threads. In the zone program the zone thread has its own; a thread that is not a
// zone thread (the lease worker, a libuv pool thread) reads the process copy, which the zone program never loads, so
// RuleB there gives the defaults. Common code that runs on whatever thread calls it reads RuleBAnyThread instead (the
// bool rules last loaded or set on any thread): the crash handler's Analytics:CrashReporting (common/crash.cpp) and the
// logger's Logging:PrintFileFunctionAndLine (common/eqemu_logsys.cpp); zone-hosts.md 3.9 lists both.

#include <atomic>

namespace hs::zone_thread {

// true on a thread that owns a zone (zone/zone_thread.h: hs::zone_thread::Mark sets it)
inline thread_local constinit bool t_zone_thread = false;

// true in a zone host that runs several zones (zone-hosts.md 4.2; H5-5a sets it). Host-wide settings are then the
// host's to change, not one zone's: the zone API refuses set_logging_level (zone-hosts.md 4.7, slice H5-4c).
inline std::atomic<bool> g_host_mode{false};

} // namespace hs::zone_thread
