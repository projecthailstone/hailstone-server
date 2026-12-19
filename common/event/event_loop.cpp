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

#include "common/event/event_loop.h"
#include "uv.h"

#include <atomic>

#ifdef __linux__
#include <pthread.h>
#include <sys/eventfd.h>
#include <unistd.h>

// The pinned static libuv (1.51) owns Linux io_uring descriptors and mappings
// in opaque loop storage. Its platform cleanup releases them without walking
// the stale handle queue. Recheck this internal entry point on libuv upgrades.
extern "C" void uv__platform_loop_delete(uv_loop_t *);
#endif

namespace EQ {

namespace {
std::atomic<DispatchGate> s_dispatch_gate{nullptr};
std::atomic<int>          s_kept_loops{0}; // loops destroyed with handles still open (~EventLoop)
std::atomic<int>          s_late_closed{0}; // of those, whose fds were closed at the thread's end (FinishKeptLoop)

#ifdef __linux__
void CloseFd(int &fd)
{
	if (fd >= 0) {
		close(fd);
	}
	fd = -1;
}

// One eventfd for the whole process that nobody reads: a kept loop's async fd is pointed at it (below). A write to it
// only adds to its counter; once full, a non-blocking write fails with EAGAIN, which libuv's async send ignores.
int AsyncSink()
{
	static const int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	return fd;
}

// A pthread key's destructor runs after every C++ thread_local of the thread is destroyed (glibc: __call_tls_dtors,
// then the keys), so nothing on this thread touches the kept loop again. The loop's memory stays kept (its handle
// queue may still link handles that lived in freed objects: walking or running it corrupted the heap), but its own
// fds are closed and set to -1: the epoll fd, the signal pipe and the reserved EMFILE and inotify fds. A late uv_close
// from another thread then reaches epoll_ctl(-1) (EBADF, ignored), never a reused fd number. The async eventfd is
// another thread's target too: libuv's threadpool wakes the loop through it when a request (a DNS lookup, fs work)
// ends, and aborts when that write fails with anything but EAGAIN. So the field is pointed at the process's sink
// before the loop's own eventfd is closed. Without this a zone thread of a host (H5-5a) kept 5 fds per zone stop: a
// host that started zones a few hundred times ran out of fds (2048) and aborted (wave 9 live).
void FinishKeptLoop(void *p)
{
	auto *loop = static_cast<uv_loop_t *>(p);
	if (!loop) {
		return;
	}
	CloseFd(loop->backend_fd);
	CloseFd(loop->signal_pipefd[0]);
	CloseFd(loop->signal_pipefd[1]);
	CloseFd(loop->emfile_fd);
	CloseFd(loop->inotify_fd);
	// With inotify_fd invalidated this only disposes of the two rings.
	uv__platform_loop_delete(loop);
	const int sink = AsyncSink();
	if (sink >= 0 && loop->async_wfd == -1 && loop->async_io_watcher.fd >= 0) { // Linux: one eventfd, no write end
		const int own = loop->async_io_watcher.fd;
		__atomic_store_n(&loop->async_io_watcher.fd, sink, __ATOMIC_SEQ_CST);
		close(own);
	}
	s_late_closed.fetch_add(1, std::memory_order_relaxed);
}

pthread_key_t KeptLoopKey()
{
	static const pthread_key_t key = [] {
		pthread_key_t k{};
		pthread_key_create(&k, &FinishKeptLoop);
		return k;
	}();
	return key;
}
#endif
} // namespace

void SetDispatchGate(DispatchGate gate)
{
	s_dispatch_gate.store(gate);
}

bool DispatchAllowed()
{
	const auto gate = s_dispatch_gate.load(std::memory_order_acquire);
	return !gate || gate();
}

EventLoop& EventLoop::Get()
{
	thread_local EventLoop inst;
	return inst;
}

EventLoop::EventLoop()
	: m_loop(std::make_unique<uv_loop_t>())
{
	memset(m_loop.get(), 0, sizeof(uv_loop_t));
	uv_loop_init(m_loop.get());
}

EventLoop::~EventLoop()
{
	// This loop is a thread_local, so at exit it goes before the process's statics and before any thread_local
	// built earlier than it (zone's worldserver is one: it connects, and so makes the loop, after it is built). Those
	// still own handles on this loop and close them in their destructors: uv_close and uv_timer_stop write into the
	// loop (its closing list, its timer heap). Freeing the loop here made those writes land in freed memory, which
	// at a zone's exit showed as "corrupted double-linked list" after "Proper zone shutdown complete" (slice ZX).
	// So the loop is freed only when it closed, that is when no handle is left on it; otherwise it is kept.
	if (uv_loop_close(m_loop.get()) != 0) {
		s_kept_loops.fetch_add(1, std::memory_order_relaxed);
		// still referenced by open handles: kept until the process ends; its fds are closed at the thread's very end
		// (FinishKeptLoop; never for the main thread, whose keys are not destroyed at exit)
		#ifdef __linux__
		pthread_setspecific(KeptLoopKey(), m_loop.release());
#else
		// A pending callback can still reference the loop. Only Linux supports the late fd cleanup above.
		(void)m_loop.release();
#endif
	}
}

int EventLoop::KeptLoops()
{
	return s_kept_loops.load(std::memory_order_relaxed);
}

int EventLoop::LateClosedLoops()
{
	return s_late_closed.load(std::memory_order_relaxed);
}

void EventLoop::Process()
{
	uv_run(m_loop.get(), UV_RUN_NOWAIT);
}

void EventLoop::Run()
{
	uv_run(m_loop.get(), UV_RUN_DEFAULT);
}

void EventLoop::Shutdown()
{
	uv_stop(m_loop.get());
}

} // namespace EQ
