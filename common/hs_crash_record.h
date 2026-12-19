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

// The crash record (zone-hosts.md 4.7, zone-state.md 11.1, step5-plan.md 1.5; slice H5-4c): one JSON line per crash
// in logs/crash/<host>-<pid>.rec, written by the crash handler (common/crash.cpp) with plain write(2) before it starts
// gdb, so that hs-node (D5-4a: hs-node/node_core.h ParseCrashRecord, FindCrashRecord) can tell which zone took its
// host down:
//
//   {"host":"zonehost-1","pid":4242,"signal":11,"thread_kind":"zone","zone":"qeynos2","instance":0,
//    "reason":"signal","time":1765000000}
//
// `zone` is null when the crashing thread holds no zone. `reason` is "signal", or "watchdog:<phase>" when the host's
// watchdog aborted the process for a stuck zone (common/hs_zone_watch.h): then the record names the stuck zone and its
// thread kind "zone", whichever thread ran the abort. `time` is unix seconds.
//
// Each thread says what it is (its kind) and, on a zone thread, which zone it runs (its zone key) once, in
// thread-locals the handler reads: no allocation, no lock, so it is safe in a signal handler.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace hs::crash {

// The thread kinds of zone-hosts.md 4.7. A thread that never said is a job thread (libuv's pool, helpers).
enum class ThreadKind : uint8_t {
	Job     = 0,
	Host    = 1,
	Zone    = 2,
	Network = 3,
	Db      = 4,
};
const char* ThreadKindName(ThreadKind kind); // "job", "host", "zone", "network", "db"

constexpr size_t kZoneNameMax = 31; // short names are at most 31 bytes (the tick page's field less its NUL)

// The calling thread's kind and zone key (thread-local, read by the crash handler on that thread).
void       SetThreadKind(ThreadKind kind);
ThreadKind CurrentThreadKind();
void       SetZoneKey(std::string_view short_name, uint32_t instance_id);
void       ClearZoneKey();
// The calling thread's zone short name ("" when none) and instance.
std::string ZoneKeyName();
uint32_t    ZoneKeyInstance();

// The fields of one record line.
struct Fields {
	const char* host        = "";
	uint32_t    pid         = 0;
	int         signal      = 0;
	const char* thread_kind = "job";
	const char* zone        = nullptr; // null: "zone":null
	uint32_t    instance    = 0;
	const char* reason      = "signal";
	int64_t     time        = 0;
};
// One record line, with its newline, into buf (at most cap bytes; strings are JSON-escaped and cut to fit). Returns the
// length written (0 when cap is too small for any line). No allocation, no locale, no stdio: async-signal-safe.
size_t Format(char* buf, size_t cap, const Fields& f);

// The host name records and the tick page use: $HS_NODE_NAME (hs-node sets it for its children), else "zone".
std::string HostName();

// Sets the record's file for this process: <dir>/<host>-<pid>.rec, and makes <dir>. The file itself is made only when
// a record is written (open(2) in the handler), so a process that never crashes leaves nothing. False with `error`
// when the folder cannot be made or the path is too long.
bool        Open(const std::string& dir, const std::string& host, std::string* error = nullptr);
bool        IsOpen();
std::string RecordPath();
void        CloseForTest(); // forgets the path (tests)

// The watchdog (common/hs_zone_watch.h) calls this just before it aborts the process: the record then names this zone
// with thread kind "zone" and this reason ("watchdog:game"), whichever thread runs the handler.
void SetWatchdogOverride(std::string_view zone, uint32_t instance, std::string_view reason);
void ClearWatchdogOverride(); // tests
// The zone a crash on this thread is about: the watchdog's override, else this thread's zone key; "" when none. The
// crash log (logs/crashes/crash_<name>_<pid>.log) is named after it.
std::string CrashZoneName();

// From the crash handler, on the crashing thread: writes one line for this thread (or the watchdog's override) to the
// record, once per process. Async-signal-safe. Returns whether a line was written.
bool WriteFromHandler(int signal);
// The line WriteFromHandler would write now (tests: same code path, no file).
size_t FormatForThisThread(char* buf, size_t cap, int signal, int64_t time);

} // namespace hs::crash
