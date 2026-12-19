#pragma once

// hs::BootPhaseTimer (common/boot_phase_timer.h): Zone::Bootup's per-phase timing, zone-hosts.md slice H5-1. The
// line it logs is parsed by utils/scripts/hs_boot_timings.sh, so its format is pinned here.

#include "common/boot_phase_timer.h"
#include "cppunit/cpptest.h"

#include <cstdint>
#include <memory>

class BootPhaseTimerTest : public Test::Suite {
public:
	BootPhaseTimerTest()
	{
		TEST_ADD(BootPhaseTimerTest::PhasesInOrderTest);
		TEST_ADD(BootPhaseTimerTest::RepeatedPhaseAddsUpTest);
		TEST_ADD(BootPhaseTimerTest::SummaryFormatTest);
		TEST_ADD(BootPhaseTimerTest::ClockGoingBackIsZeroTest);
		TEST_ADD(BootPhaseTimerTest::RealClockTest);
	}

private:
	// a fake clock: each test sets *now before a mark
	static hs::BootPhaseTimer::Clock FakeClock(std::shared_ptr<int64_t> now)
	{
		return [now]() { return *now; };
	}

	void PhasesInOrderTest()
	{
		auto now = std::make_shared<int64_t>(1000);
		hs::BootPhaseTimer t(FakeClock(now));
		*now = 1500;
		TEST_ASSERT_EQUALS(t.Mark("cfg"), 500);
		*now = 41500;
		TEST_ASSERT_EQUALS(t.Mark("maps"), 40000);
		*now = 42000;
		t.Mark("water");

		TEST_ASSERT_EQUALS(t.Phases().size(), 3u);
		TEST_ASSERT(t.Phases()[0].first == "cfg");
		TEST_ASSERT(t.Phases()[1].first == "maps");
		TEST_ASSERT(t.Phases()[2].first == "water");
		TEST_ASSERT_EQUALS(t.PhaseMicros("maps"), 40000);
		TEST_ASSERT_EQUALS(t.PhaseMicros("nav"), 0); // never marked
		TEST_ASSERT_EQUALS(t.TotalMicros(), 41000);
	}

	void RepeatedPhaseAddsUpTest()
	{
		auto now = std::make_shared<int64_t>(0);
		hs::BootPhaseTimer t(FakeClock(now));
		*now = 100;
		t.Mark("data");
		*now = 300;
		t.Mark("quests");
		*now = 1000;
		t.Mark("data");

		TEST_ASSERT_EQUALS(t.Phases().size(), 2u);
		TEST_ASSERT(t.Phases()[0].first == "data"); // keeps its first position
		TEST_ASSERT_EQUALS(t.PhaseMicros("data"), 800);
		TEST_ASSERT_EQUALS(t.PhaseMicros("quests"), 200);
		TEST_ASSERT_EQUALS(t.TotalMicros(), 1000);
	}

	void SummaryFormatTest()
	{
		auto now = std::make_shared<int64_t>(0);
		hs::BootPhaseTimer t(FakeClock(now));
		TEST_ASSERT(t.Summary() == "total_ms=0.0");

		*now = 1250;
		t.Mark("cfg");
		*now = 431250;
		t.Mark("maps");
		*now = 431310;
		t.Mark("water");
		TEST_ASSERT(t.Summary() == "total_ms=431.3 cfg=1.2 maps=430.0 water=0.1");
	}

	void ClockGoingBackIsZeroTest()
	{
		auto now = std::make_shared<int64_t>(5000);
		hs::BootPhaseTimer t(FakeClock(now));
		*now = 4000; // a broken clock never books a negative phase
		TEST_ASSERT_EQUALS(t.Mark("cfg"), 0);
		TEST_ASSERT_EQUALS(t.PhaseMicros("cfg"), 0);
	}

	void RealClockTest()
	{
		hs::BootPhaseTimer t;
		t.Mark("a");
		t.Mark("b");
		TEST_ASSERT(t.TotalMicros() >= 0);
		TEST_ASSERT(t.TotalMicros() >= t.PhaseMicros("a"));
		TEST_ASSERT_EQUALS(t.Phases().size(), 2u);
	}
};
