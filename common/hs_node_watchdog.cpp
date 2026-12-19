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
#include "common/hs_node_watchdog.h"

#include "common/eqemu_logsys.h"
#include "common/event/event_loop.h"

#include "uv.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <thread>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#else
#include <windows.h>
#include <csignal>
#endif

namespace hs::node {

namespace {

std::atomic<int>      g_fd{-1};
std::atomic<uint64_t> g_progress_ms{0}; // the main loop's last turn (CLOCK_MONOTONIC ms); 0: not yet
uint64_t              g_stall_ms = kDefaultWatchdogStallMs;
uv_timer_t            g_timer;
bool                  g_running = false;

uint64_t MonotonicMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The feeder thread: one byte a second while the main loop has turned within g_stall_ms.
void FeedLoop()
{
#ifndef _WIN32
	bool stalled = false;
	for (;;) {
		std::this_thread::sleep_for(std::chrono::seconds(1));
		const int fd = g_fd.load();
		if (fd < 0) {
			return;
		}
		const auto now = MonotonicMs();
		if (!WatchdogShouldFeed(g_progress_ms.load(std::memory_order_relaxed), now, g_stall_ms)) {
			if (!stalled && g_progress_ms.load(std::memory_order_relaxed) != 0) {
				stalled = true;
				// stderr (logs/node/<name>.log), not the log system, which is not written from other threads
				std::fprintf(stderr, "hs-node watchdog: the main loop has not turned for %llu ms; no more bytes\n",
					static_cast<unsigned long long>(now - g_progress_ms.load(std::memory_order_relaxed)));
			}
			continue;
		}
		stalled = false;
		const char b = 1;
		if (::send(fd, &b, 1, MSG_NOSIGNAL | MSG_DONTWAIT) < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
			errno != EINTR) {
			// hs-node is gone (its container is stopping): stop feeding, quietly
			g_fd.store(-1);
			::close(fd);
			return;
		}
	}
#endif
}

} // namespace

bool WatchdogShouldFeed(uint64_t last_progress_ms, uint64_t now_ms, uint64_t stall_ms)
{
	if (last_progress_ms == 0) {
		return false; // the loop never ran: the watchdog is not armed
	}
	return now_ms < last_progress_ms || now_ms - last_progress_ms <= stall_ms;
}

uint64_t ParseWatchdogStallMs(const char* text)
{
	if (!text || !*text) {
		return kDefaultWatchdogStallMs;
	}
	char*      end = nullptr;
	const long s   = std::strtol(text, &end, 10);
	if (!end || *end || s < 1 || s > 3600) {
		return 0;
	}
	return uint64_t(s) * 1000;
}

void NoteWatchdogProgress()
{
	g_progress_ms.store(MonotonicMs(), std::memory_order_relaxed);
}

void StartWatchdogFeed()
{
#ifdef _WIN32
	// A worker inherits two private events. Consume them on the main loop so a stalled worker stops feeding.
	static HANDLE stop = nullptr;
	static HANDLE pulse = nullptr;
	if (stop) return;
	auto take = [](const char* key) -> HANDLE {
		const char* value = std::getenv(key);
		if (!value || !*value) return nullptr;
		char* end = nullptr;
		const auto raw = std::strtoull(value, &end, 10);
		if (!raw || !end || *end) return nullptr;
		_putenv_s(key, "");
		auto h = reinterpret_cast<HANDLE>(raw);
		return SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0) ? h : nullptr;
	};
	stop = take("HS_NODE_STOP_HANDLE");
	if (!stop) return;
	pulse = take("HS_NODE_PULSE_HANDLE");
	uv_timer_init(EQ::EventLoop::Get().Handle(), &g_timer);
	uv_timer_start(&g_timer, [](uv_timer_t*) {
		if (WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) std::raise(SIGTERM);
		if (pulse) SetEvent(pulse);
	}, 0, 1000);
	uv_unref(reinterpret_cast<uv_handle_t*>(&g_timer));
	g_running = pulse != nullptr;
#else
	if (g_running) {
		return;
	}
	const char* env = std::getenv("HS_NODE_WATCHDOG_FD");
	if (!env || !*env) {
		return;
	}
	char*      end = nullptr;
	const long fd  = std::strtol(env, &end, 10);
	::unsetenv("HS_NODE_WATCHDOG_FD");
	if (!end || *end || fd < 0 || fd > 65535 || ::fcntl(static_cast<int>(fd), F_GETFD) < 0) {
		LogWarning("HS_NODE_WATCHDOG_FD [{}] is not an open fd: no watchdog feed", env);
		return;
	}
	const char* stall_env = std::getenv("HS_NODE_WATCHDOG_STALL_S");
	g_stall_ms            = ParseWatchdogStallMs(stall_env);
	if (g_stall_ms == 0) {
		g_stall_ms = kDefaultWatchdogStallMs;
		LogWarning("HS_NODE_WATCHDOG_STALL_S [{}] must be 1 to 3600: [{}] s used", stall_env, g_stall_ms / 1000);
	}
	::fcntl(static_cast<int>(fd), F_SETFD, FD_CLOEXEC);
	g_fd.store(static_cast<int>(fd));
	auto* loop = EQ::EventLoop::Get().Handle();
	uv_timer_init(loop, &g_timer);
	uv_timer_start(&g_timer, [](uv_timer_t*) { NoteWatchdogProgress(); }, 0, 1000);
	uv_unref(reinterpret_cast<uv_handle_t*>(&g_timer));
	std::thread(FeedLoop).detach();
	g_running = true;
	LogInfo("hs-node watchdog: one byte a second on fd [{}] while the main loop turns within [{}] s", g_fd.load(),
		g_stall_ms / 1000);
#endif
}

bool WatchdogFeedRunning()
{
#ifdef _WIN32
	return g_running;
#else
	return g_running && g_fd.load() >= 0;
#endif
}

} // namespace hs::node
