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

#include "common/types.h"

// Disgrace: for windows compile
#ifdef _WINDOWS
struct timeval;
int gettimeofday (timeval *tp, ...);
#endif

#include <chrono>

class Timer
{
public:
	Timer();
	Timer(uint32 timer_time, bool iUseAcurateTiming = false);
	Timer(uint32 start, uint32 timer, bool iUseAcurateTiming);
	~Timer() { }

	bool Check(bool iReset = true);
	void Enable();
	void Disable();
	void Start(uint32 set_timer_time=0, bool ChangeResetTimer = true);
	void SetTimer(uint32 set_timer_time=0);
	uint32 GetRemainingTime() const;
	inline const uint32& GetTimerTime()		{ return timer_time; }
	inline const uint32& GetSetAtTrigger()	{ return set_at_trigger; }
	void Trigger();
	void SetAtTrigger(uint32 set_at_trigger, bool iEnableIfDisabled = false, bool ChangeTimerTime = false);

	inline bool Enabled() const { return enabled; }
	inline uint32 GetStartTime() { return(start_time); }
	inline uint32 GetDuration() { return(timer_time); }

	// A timer's whole state measured against the process clock now, for the zone state format
	// (docs/server/zone-state.md 4, rule 2): no absolute clock value leaves the process. remaining_ms is signed:
	// a timer past due but not yet checked (and one Trigger()ed) is negative, so it is still due after a load.
	struct SavedState {
		bool   enabled           = false;
		int64  remaining_ms      = 0; // meaningful only when enabled
		uint32 period_ms         = 0;
		uint32 set_at_trigger_ms = 0;
		bool   accurate          = false;

		bool operator==(const SavedState &o) const
		{
			return enabled == o.enabled && (!enabled || remaining_ms == o.remaining_ms) && period_ms == o.period_ms &&
				set_at_trigger_ms == o.set_at_trigger_ms && accurate == o.accurate;
		}
		bool operator!=(const SavedState &o) const { return !(*this == o); }
	};
	SavedState SaveState() const;
	// Sets the whole state, restarted against this process's clock. A disabled timer restarts from now if a later
	// Enable() turns it on (its old start is not carried).
	void LoadState(const SavedState &state);
	// The state a Timer(period, accurate) has right after construction: the default a saved timer is compared with.
	static SavedState DefaultState(uint32 period_ms, bool accurate = false);

	static const uint32 SetCurrentTime();
	// The end of a freeze (docs/server/zone-hosts.md 4.3, slice H5-4b): the calling thread's clock goes on from the
	// value it stopped at, so the time since its last SetCurrentTime (the pause) never reaches its Timers. A 1 s Timer
	// started before a 2 s pause fires 1 s after it. Returns the milliseconds left out.
	static const uint32 ThawCurrentTime();
	static const uint32 RollForward(uint32 seconds);
	static const uint32 GetCurrentTime();
	static const uint32 GetTimeSeconds();

private:
	uint32	start_time;
	uint32	timer_time;
	bool	enabled;
	uint32	set_at_trigger;

	// Tells the timer to be more acurate about happening every X ms.
	// Instead of Check() setting the start_time = now,
	// it it sets it to start_time += timer_time
	bool	pUseAcurateTiming;
};

/* Wrapper around chrono to make adding simple time based benching easy
 * ex:
 * void foo() {
 * ...
 * BenchTimer timer;
 * ... (expensive work here)
 * auto dur = timer.elapsed();
 * std::cout << "foo() took " << dur << seconds" << std::endl;
 * ...
 * }
 * */

struct BenchTimer
{
	typedef std::chrono::high_resolution_clock clock;

	BenchTimer() : start_time(clock::now()) {}
	void reset() { start_time = clock::now(); }
	// this is seconds
	double elapsed() { return std::chrono::duration<double> (clock::now() - start_time).count(); }
	std::chrono::milliseconds::rep elapsedMilliseconds() { return std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - start_time).count(); }
	std::chrono::microseconds::rep elapsedMicroseconds() { return std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - start_time).count(); }
	std::chrono::nanoseconds::rep elapsedNanoseconds() { return std::chrono::duration_cast<std::chrono::nanoseconds>(clock::now() - start_time).count(); }
private:
	std::chrono::time_point<std::chrono::high_resolution_clock> start_time;
};
