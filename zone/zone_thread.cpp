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
#include "zone/zone_thread.h"

#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace hs::zone_thread {

namespace {

std::atomic<ViolationHandler> g_handler{nullptr};
std::atomic<uint64_t>         g_violations{0};

thread_local constinit Context t_context{};

std::atomic<int> g_live_zone_threads{0};
// held while a zone thread is counted in and while RunAsSoleZoneThread runs (process-wide, class L)
std::mutex       g_sole_mutex;

// counts the thread out when it ends still marked
struct LiveZoneThread {
	bool counted = false;
	~LiveZoneThread()
	{
		if (counted) {
			g_live_zone_threads.fetch_sub(1, std::memory_order_acq_rel);
		}
	}
};

thread_local LiveZoneThread t_live;

} // namespace

void Mark(bool on)
{
	t_zone_thread = on;
	if (on != t_live.counted) {
		// counting in waits for a sole-thread rewrite to end; counting out never needs to (one reader fewer)
		std::unique_lock<std::mutex> lock(g_sole_mutex, std::defer_lock);
		if (on) {
			lock.lock();
		}
		t_live.counted = on;
		g_live_zone_threads.fetch_add(on ? 1 : -1, std::memory_order_acq_rel);
	}
}

bool RunAsSoleZoneThread(const std::function<void()> &fn, int *live)
{
	std::lock_guard<std::mutex> lock(g_sole_mutex);
	const int n = g_live_zone_threads.load(std::memory_order_acquire);
	if (live) {
		*live = n;
	}
	if (n > 1) {
		return false;
	}
	fn();
	return true;
}

int LiveZoneThreads()
{
	return g_live_zone_threads.load(std::memory_order_acquire);
}

ViolationHandler SetViolationHandler(ViolationHandler handler)
{
	return g_handler.exchange(handler);
}

uint64_t Violations()
{
	return g_violations.load(std::memory_order_relaxed);
}

void Violation(const char *what)
{
	g_violations.fetch_add(1, std::memory_order_relaxed);
	if (auto handler = g_handler.load()) {
		handler(what);
		return;
	}
	// no logging here: a log line can reach the GM-say hook, which reads the per-zone entity list again
	std::fprintf(
		stderr,
		"FATAL: per-zone state [%s] touched on a thread that is not a zone thread (zone-hosts.md 4.1)\n",
		what ? what : "?"
	);
	std::fflush(stderr);
	std::abort();
}

Context &ThisZone()
{
	Check("zone context");
	return t_context;
}

} // namespace hs::zone_thread
