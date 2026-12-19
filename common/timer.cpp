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
#include "timer.h"

// Disgrace: for windows compile
#ifndef WIN32
#include <sys/time.h>
#else
#include <sys/timeb.h>
#include <WinSock2.h>
#undef GetCurrentTime
#endif

// Per thread (zone-hosts.md 3.4, slice H5-2): each loop calls SetCurrentTime on its own tick, and a Timer reads the
// clock of the thread it runs on. A thread that never calls SetCurrentTime sees 0, and its Timers never fire.
thread_local uint32 current_time = 0;
thread_local uint32 last_time = 0;

Timer::Timer() {
	timer_time = 0;
	start_time = current_time;
	set_at_trigger = timer_time;
	pUseAcurateTiming = false;
	enabled = false;
}

Timer::Timer(uint32 in_timer_time, bool iUseAcurateTiming) {
	timer_time = in_timer_time;
	start_time = current_time;
	set_at_trigger = timer_time;
	pUseAcurateTiming = iUseAcurateTiming;
	if (timer_time == 0) {
		enabled = false;
	}
	else {
		enabled = true;
	}
}

Timer::Timer(uint32 start, uint32 timer, bool iUseAcurateTiming = false) {
	timer_time = timer;
	start_time = start;
	set_at_trigger = timer_time;
	pUseAcurateTiming = iUseAcurateTiming;
	if (timer_time == 0) {
		enabled = false;
	}
	else {
		enabled = true;
	}
}

/* Reimplemented for MSVC - Bounce */
#ifdef _WINDOWS
int gettimeofday (timeval *tp, ...)
{
	timeb tb;

	ftime (&tb);

	tp->tv_sec = tb.time;
	tp->tv_usec = tb.millitm * 1000;

	return 0;
}
#endif

/* This function checks if the timer triggered */
bool Timer::Check(bool iReset)
{
	if (enabled && current_time-start_time > timer_time) {
		if (iReset) {
			if (pUseAcurateTiming)
				start_time += timer_time;
			else
				start_time = current_time; // Reset timer
			timer_time = set_at_trigger;
		}
		return true;
	}

	return false;
}

/* This function disables the timer */
void Timer::Disable() {
	enabled = false;
}

void Timer::Enable() {
	enabled = true;
}

/* This function set the timer and restart it */
void Timer::Start(uint32 set_timer_time, bool ChangeResetTimer) {
	start_time = current_time;
	enabled = true;
	if (set_timer_time != 0)
	{
		timer_time = set_timer_time;
		if (ChangeResetTimer)
			set_at_trigger = set_timer_time;
	}
}

/* This timer updates the timer without restarting it */
void Timer::SetTimer(uint32 set_timer_time) {
	/* If we were disabled before => restart the timer */
	if (!enabled) {
		start_time = current_time;
		enabled = true;
	}
	if (set_timer_time != 0) {
		timer_time = set_timer_time;
		set_at_trigger = set_timer_time;
	}
}

uint32 Timer::GetRemainingTime() const
{
	if (enabled) {
		if (current_time - start_time > timer_time) {
			return 0;
		}
		else {
			return (start_time + timer_time) - current_time;
		}
	}
	else {
		return 0xFFFFFFFF;
	}
}

void Timer::SetAtTrigger(uint32 in_set_at_trigger, bool iEnableIfDisabled, bool ChangeTimerTime) {
	set_at_trigger = in_set_at_trigger;
	if (!Enabled() && iEnableIfDisabled) {
		Enable();
	}
	if (ChangeTimerTime)
		timer_time = set_at_trigger;
}

void Timer::Trigger()
{
	enabled = true;

	timer_time = set_at_trigger;
	start_time = current_time-timer_time-1;
}

Timer::SavedState Timer::SaveState() const
{
	SavedState s;
	s.enabled           = enabled;
	s.period_ms         = timer_time;
	s.set_at_trigger_ms = set_at_trigger;
	s.accurate          = pUseAcurateTiming;
	if (enabled) {
		const uint32 elapsed = current_time - start_time; // modular: right across a wrap and after Trigger()
		s.remaining_ms = static_cast<int64>(timer_time) - static_cast<int64>(elapsed);
	}
	return s;
}

void Timer::LoadState(const SavedState &s)
{
	enabled           = s.enabled;
	timer_time        = s.period_ms;
	set_at_trigger    = s.set_at_trigger_ms;
	pUseAcurateTiming = s.accurate;
	start_time        = current_time;
	if (enabled) {
		const int64 elapsed = static_cast<int64>(timer_time) - s.remaining_ms;
		start_time = current_time - static_cast<uint32>(elapsed);
	}
}

Timer::SavedState Timer::DefaultState(uint32 period_ms, bool accurate)
{
	SavedState s;
	s.enabled           = period_ms != 0;
	s.remaining_ms      = s.enabled ? period_ms : 0;
	s.period_ms         = period_ms;
	s.set_at_trigger_ms = period_ms;
	s.accurate          = accurate;
	return s;
}

const uint32 Timer::GetCurrentTime()
{
	return current_time;
}

//just to keep all time related crap in one place... not really related to timers.
const uint32 Timer::GetTimeSeconds() {
	struct timeval read_time;

	gettimeofday(&read_time,0);
	return(read_time.tv_sec);
}

const uint32 Timer::SetCurrentTime()
{
	struct timeval read_time;
	uint32 this_time;

	gettimeofday(&read_time,0);
	this_time = read_time.tv_sec * 1000 + read_time.tv_usec / 1000;

	if (last_time == 0)
	{
		current_time = 0;
	}
	else
	{
		current_time += this_time - last_time;
	}

	last_time = this_time;

//	cerr << "Current time:" << current_time << endl;
	return current_time;
}

const uint32 Timer::ThawCurrentTime()
{
	struct timeval read_time{};
	gettimeofday(&read_time, nullptr);
	const uint32 this_time = read_time.tv_sec * 1000 + read_time.tv_usec / 1000;
	const uint32 skipped   = last_time == 0 ? 0 : this_time - last_time;
	if (last_time != 0) {
		last_time = this_time; // current_time stays: the next SetCurrentTime adds only what comes after now
	}
	return skipped;
}

const uint32 Timer::RollForward(uint32 seconds)
{
	struct timeval read_time{};
	uint32 this_time;

	gettimeofday(&read_time, nullptr);
	this_time = read_time.tv_sec * 1000 + read_time.tv_usec / 1000;

	if (last_time == 0) {
		current_time = 0;
	}
	else {
		current_time += this_time - last_time;
	}

	last_time = this_time;

	// Roll forward the specified number of seconds (converted to milliseconds)
	current_time += seconds * 1000;

	return current_time;
}
