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

#include <memory>

typedef struct uv_loop_s uv_loop_t;

namespace EQ {

// hailstorm (W5-1b, docs/server/world-ha.md 3.3): the dispatch gate. When set, it is asked at the start of every
// event-loop callback that can make the process act (timers, TCP reads, UDP receives, the reliable-stream timer, the
// end of a queued task), so a process resumed after a freeze notices the time before it handles any I/O. False drops
// the callback's work. World sets it to its leader deadline check (which fences, or with the fence off logs and
// allows); no other process sets it. One atomic load per callback when unset.
using DispatchGate = bool (*)();
void SetDispatchGate(DispatchGate gate);
bool DispatchAllowed();

class EventLoop
{
public:
	static EventLoop& Get();

	~EventLoop();
	EventLoop(const EventLoop&) = delete;
	EventLoop& operator=(const EventLoop&) = delete;

	void Process();
	void Run();
	void Shutdown();

	uv_loop_t* Handle() { return m_loop.get(); }

	// How many loops (any thread's) were destroyed with handles still open, and so kept allocated (slice ZX)
	static int KeptLoops();
	// Of those, how many gave back their fds at their thread's end (wave 9: a host's zone thread keeps no fd of its
	// loop once it ended)
	static int LateClosedLoops();

private:
	EventLoop();

	std::unique_ptr<uv_loop_t> m_loop;
};

} // namespace EQ
