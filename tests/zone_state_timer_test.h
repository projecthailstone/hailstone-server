#pragma once

// The timer rule (docs/server/zone-state.md 4, rule 2; slice S5-2): a Timer is saved whole, measured against the
// clock of the moment, and its default is the state right after its owner's constructor, not "disabled".

#include "common/timer.h"
#include "common/zone_state/format.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"

#include <string>

extern thread_local uint32 current_time; // common/timer.cpp (thread_local since H5-2)

class ZoneStateTimerTest : public Test::Suite {
public:
	ZoneStateTimerTest()
	{
		TEST_ADD(ZoneStateTimerTest::DisabledAtRuntimeTest);
		TEST_ADD(ZoneStateTimerTest::PeriodChangedTest);
		TEST_ADD(ZoneStateTimerTest::AccurateTest);
		TEST_ADD(ZoneStateTimerTest::TriggeredStaysDueTest);
		TEST_ADD(ZoneStateTimerTest::DefaultLeftOutTest);
	}

private:
	using TimerState = hs::zone_state::TimerState;

	// Encode a timer against its constructor default, decode it, and load it into a timer built by the same constructor
	// in another process (another clock).
	static Timer RoundTrip(const Timer &t, const TimerState &def, uint32 new_clock)
	{
		namespace zs = hs::zone_state;
		zs::Fields f;
		zs::NestedList l;
		l.Add(zs::kKindTimer, zs::EncodeTimer(t.SaveState(), def));
		f.Nested(1, l);
		zs::FieldView v;
		std::string error;
		if (!v.Parse(f.bytes(), error)) {
			throw std::runtime_error(error);
		}
		TimerState out;
		if (!zs::DecodeTimer(v, 1, def, out, error)) {
			throw std::runtime_error(error);
		}
		current_time = new_clock;
		Timer loaded(def.period_ms, def.accurate);
		loaded.LoadState(out);
		return loaded;
	}

	// A constructor-enabled timer disabled at runtime comes back disabled.
	void DisabledAtRuntimeTest()
	{
		current_time = 10000;
		Timer t(1000); // enabled by its constructor
		t.Disable();
		const Timer u = RoundTrip(t, Timer::DefaultState(1000), 777777);
		TEST_ASSERT(!u.Enabled());
		Timer w = u;
		current_time += 5000;
		TEST_ASSERT(!w.Check());
	}

	// A period changed at runtime (haste changes Mob::attack_timer, built as Timer(2000)) comes back changed, with the
	// time left.
	void PeriodChangedTest()
	{
		current_time = 50000;
		Timer attack_timer(2000);
		attack_timer.SetAtTrigger(1500, false, true); // haste: the next and later swings every 1.5 s
		attack_timer.Start(1500, true);
		current_time += 400;
		Timer u = RoundTrip(attack_timer, Timer::DefaultState(2000), 3000000);
		TEST_ASSERT_EQUALS(u.GetDuration(), 1500u);
		TEST_ASSERT_EQUALS(u.GetSetAtTrigger(), 1500u);
		TEST_ASSERT_EQUALS(u.GetRemainingTime(), 1100u);
		current_time += 1100;
		TEST_ASSERT(!u.Check());
		current_time += 1;
		TEST_ASSERT(u.Check());
		TEST_ASSERT_EQUALS(u.GetRemainingTime(), 1500u);
	}

	// An accurate timer stays accurate: after a late check it keeps its rhythm.
	void AccurateTest()
	{
		current_time = 0;
		Timer t(100, true);
		current_time = 30;
		Timer u = RoundTrip(t, Timer::DefaultState(100, false), 123456);
		current_time += 70 + 50; // 50 ms late
		TEST_ASSERT(u.Check());
		// accurate: the next is due 100 ms after the last due time, 50 ms from now
		TEST_ASSERT_EQUALS(u.GetRemainingTime(), 50u);
	}

	// A timer Trigger()ed (or past due) but not yet checked is still due after a load.
	void TriggeredStaysDueTest()
	{
		current_time = 9000;
		Timer t(60000);
		t.Trigger();
		Timer u = RoundTrip(t, Timer::DefaultState(60000), 42);
		TEST_ASSERT(u.Check());

		current_time = 9000;
		Timer late(100);
		current_time += 250; // 150 ms past due, not checked
		Timer v = RoundTrip(late, Timer::DefaultState(100), 1000000);
		TEST_ASSERT(v.Check());
	}

	// A timer equal to its default writes no field at all; one that is not writes only what differs.
	void DefaultLeftOutTest()
	{
		namespace zs = hs::zone_state;
		current_time = 100;
		Timer t(5000);
		TEST_ASSERT(zs::EncodeTimer(t.SaveState(), Timer::DefaultState(5000)).empty());
		current_time = 101;
		const zs::Fields f = zs::EncodeTimer(t.SaveState(), Timer::DefaultState(5000));
		TEST_ASSERT_EQUALS(f.bytes().size(), 3u); // remaining 4999 only: key + two-byte varint
		TEST_ASSERT(zs::EncodeTimer(Timer().SaveState(), TimerState{}).empty());
	}
};
