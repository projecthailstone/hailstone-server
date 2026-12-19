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

// The zone thread and the per-zone globals (docs/server/zone-hosts.md 4.1, slice H5-3a).
//
// A zone lives on one thread for its whole life, so the per-zone globals (class Z of zone-hosts.md 3.3) are
// `thread_local`: each zone thread has its own copy, exactly as each zone process has its own today. Only a zone
// thread may touch them. A thread says it is one with `hs::zone_thread::Mark()` (today's zone process: the main
// thread, first thing in main()). Debug and TSan builds check every access path:
//   - a per-zone object with a constructor (`entity_list`, `worldserver`, `quest_manager`) is constructed lazily by
//     the thread that first uses it; its constructor calls `hs::zone_thread::Check`;
//   - a per-zone pointer is a `ZonePtr<T>`: `zone->X`, `*zone`, `if (zone)`, `zone == nullptr`, `zone = new ...`
//     and passing `zone` as a `T*` compile unchanged, and each read or write checks the thread first. In a release
//     build a ZonePtr is a plain pointer load.
// A check that fails calls the violation handler: by default it prints the object's name and aborts (a null `zone`
// on a worker would otherwise be a segfault somewhere later, in a host with every zone in it).

#include "common/zone_thread_flag.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>

#ifdef _MSC_VER
#define HS_ZONE_PTR_FUNCTION __FUNCSIG__
#else
#define HS_ZONE_PTR_FUNCTION __PRETTY_FUNCTION__
#endif

#if !defined(NDEBUG) || defined(__SANITIZE_THREAD__) || defined(HS_ZONE_THREAD_CHECKS)
#define HS_ZONE_THREAD_CHECKS_ON 1
#else
#define HS_ZONE_THREAD_CHECKS_ON 0
#endif

namespace hs::zone_thread {

// t_zone_thread (common/zone_thread_flag.h): true on a thread that owns a zone (or will: today's zone process marks
// its main thread at start)

inline constexpr bool kChecks = HS_ZONE_THREAD_CHECKS_ON != 0;

inline bool IsZoneThread() { return t_zone_thread; }

// this thread owns a zone from now on (or no longer, with false: tests)
void Mark(bool on = true);

// zone threads alive in this process: marked and not yet ended or unmarked (H5-3d). A host-shared reload that must
// not run under another zone thread's readers (the RoF2 opcode tables, hs::host_shared::Opcodes) runs only while
// this is 1 until zones can be paused (H5-4b).
int LiveZoneThreads();

// Runs fn only while the calling thread is the one live zone thread (LiveZoneThreads() <= 1), and keeps any other
// thread from becoming one until fn returns: Mark(true) waits on the same mutex, so no zone thread can start and read
// what fn rewrites (the RoF2 opcode tables, hs::host_shared::Opcodes). False, with the count in *live, when another
// zone thread runs; fn did not run. A thread that starts a zone marks itself before it reads any shared table (H5-4a).
bool RunAsSoleZoneThread(const std::function<void()> &fn, int *live = nullptr);

// called with the name of the per-zone object a non-zone thread touched. Default: print and abort.
using ViolationHandler = void (*)(const char *what);

// sets the handler (nullptr: the default); returns the one before. For tests.
ViolationHandler SetViolationHandler(ViolationHandler handler);

// counts every violation reported since start (tests and the crash record)
uint64_t Violations();

// reports a violation (the handler, or print and abort)
void Violation(const char *what);

// checks the calling thread when checks are on; nothing in a release build
inline void Check(const char *what)
{
	if constexpr (kChecks) {
		if (!t_zone_thread) {
			Violation(what);
		}
	}
}

// the per-zone context: what a zone process kept in process-wide config and a zone host keeps per zone
struct Context {
	uint16_t port = 0; // the zone's UDP port (and its WebSocket API's TCP port); was ZoneConfig::ZonePort
};

// the calling zone thread's context (checked)
Context &ThisZone();

// the zone's port, 0 before world (or the command line) gave one
inline uint16_t Port() { return ThisZone().port; }
inline void SetPort(uint16_t port) { ThisZone().port = port; }

} // namespace hs::zone_thread

// A per-zone pointer global: `thread_local constinit ZonePtr<Zone> zone;`. Trivially destructible and constant
// initialized, so a thread_local of it needs no TLS init call; with checks on, every access checks the thread.
template <typename T, bool Checked = hs::zone_thread::kChecks>
class BasicZonePtr {
public:
	constexpr BasicZonePtr() = default;
	constexpr BasicZonePtr(std::nullptr_t) {}
	constexpr BasicZonePtr(T *p) : m_p(p) {}
	BasicZonePtr(const BasicZonePtr &) = delete; // a per-zone global is not copied, only read
	BasicZonePtr &operator=(const BasicZonePtr &) = delete;

	BasicZonePtr &operator=(T *p)
	{
		Touch();
		m_p = p;
		return *this;
	}
	BasicZonePtr &operator=(std::nullptr_t)
	{
		Touch();
		m_p = nullptr;
		return *this;
	}

	T *get() const
	{
		Touch();
		return m_p;
	}
	T *operator->() const { return get(); }
	T &operator*() const { return *get(); }
	// `if (zone)`, `zone == nullptr`, `delete zone` and `Foo(zone)` go through this conversion
	operator T *() const { return get(); }

	// the pointer without the check: only for code that proves it runs on the owning thread another way (tests)
	T *unchecked() const { return m_p; }

private:
	void Touch() const
	{
		if constexpr (Checked) {
			if (!hs::zone_thread::t_zone_thread) {
				hs::zone_thread::Violation(HS_ZONE_PTR_FUNCTION); // its text names T
			}
		}
	}

	T *m_p = nullptr;
};

template <typename T>
using ZonePtr = BasicZonePtr<T>;
