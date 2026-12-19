#pragma once

// Step 4 wave 8 slice W7F: a death above level 89 no longer sets the character to level 1 (common/hs_death_exp.h).

#include "common/hs_death_exp.h"
#include "cppunit/cpptest.h"

#include <cstdint>

class DeathExpTest : public Test::Suite {
public:
	DeathExpTest()
	{
		TEST_ADD(DeathExpTest::HighLevelTest);
		TEST_ADD(DeathExpTest::StockRulesTest);
		TEST_ADD(DeathExpTest::KeepLevelTest);
		TEST_ADD(DeathExpTest::RezExpTest);
		TEST_ADD(DeathExpTest::RezBackTest);
	}

private:
	// Client::GetEXPForLevel's stock curve from level 61: (level - 1)^3 * 3.1 * 1000, in integers (the zone's float
	// math gives 3,007,926,784 for level 100 where this gives 3,007,926,900; both are above INT32_MAX)
	static uint64_t ExpFor(uint64_t level) { return (level - 1) * (level - 1) * (level - 1) * 3100; }
	// the stock loss without Character:UseDeathExpLossMult: level * (level / 18.0) * 12000
	static int64_t StockLoss(int level) { return static_cast<int64_t>(level * (level / 18.0) * 12000); }

	void HighLevelTest()
	{
		// the experience passes INT32_MAX between level 89 and 90: that is where the int32 broke
		TEST_ASSERT(ExpFor(89) < static_cast<uint64_t>(INT32_MAX));
		TEST_ASSERT(ExpFor(90) > static_cast<uint64_t>(INT32_MAX));

		// Hailtest: level 100 at its level's start (#level 100), killed in PoNightmare
		const uint64_t exp  = ExpFor(100); // 3,007,926,900
		const int64_t  loss = StockLoss(100); // 6,666,666
		TEST_ASSERT_EQUALS(exp, 3007926900ull);
		TEST_ASSERT_EQUALS(loss, 6666666);
		TEST_ASSERT_EQUALS(hs::DeathExpAfterLoss(exp, loss), exp - 6666666);
		// what the old code did: the experience read into an int32 is negative, so "lost more than we have" gave 1
		TEST_ASSERT(static_cast<int32_t>(static_cast<uint32_t>(exp)) < 0);
		// the result is still in level 99 (as for any death at a level's start), far from level 1
		TEST_ASSERT(hs::DeathExpAfterLoss(exp, loss) >= ExpFor(99));

		// the most a uint32 holds (the client's exp field) still works
		TEST_ASSERT_EQUALS(hs::DeathExpAfterLoss(UINT32_MAX, 1000), static_cast<uint64_t>(UINT32_MAX) - 1000);
	}

	void StockRulesTest()
	{
		TEST_ASSERT_EQUALS(hs::DeathExpAfterLoss(5000, 0), 5000ull); // nothing lost
		TEST_ASSERT_EQUALS(hs::DeathExpAfterLoss(5000, -3), 5000ull);
		TEST_ASSERT_EQUALS(hs::DeathExpAfterLoss(5000, 4000), 1000ull);
		TEST_ASSERT_EQUALS(hs::DeathExpAfterLoss(5000, 5000), 0ull); // all of it: 0, as the stock code
		TEST_ASSERT_EQUALS(hs::DeathExpAfterLoss(5000, 5001), 1ull); // more than all of it: 1, as the stock code
	}

	void KeepLevelTest()
	{
		const uint64_t start = ExpFor(95);
		TEST_ASSERT_EQUALS(hs::DeathLossKeepingLevel(StockLoss(95), start + 1000, start), 1000);
		TEST_ASSERT_EQUALS(hs::DeathLossKeepingLevel(500, start + 1000, start), 500);
		TEST_ASSERT_EQUALS(hs::DeathLossKeepingLevel(500, start, start), 0);
		TEST_ASSERT_EQUALS(hs::DeathLossKeepingLevel(500, start - 10, start), 0); // below the level's start: none
	}

	void RezExpTest()
	{
		TEST_ASSERT_EQUALS(hs::DeathRezExp(6666666), 6666666);
		TEST_ASSERT_EQUALS(hs::DeathRezExp(-5), 0);
		TEST_ASSERT_EQUALS(hs::DeathRezExp(int64_t{INT32_MAX} + 10), INT32_MAX);
	}

	void RezBackTest()
	{
		// a level 100 death from its level's start, then a 96% rez (Reviviscence): back into level 100
		const uint64_t start = ExpFor(100);
		const uint64_t dead  = hs::DeathExpAfterLoss(start, StockLoss(100));
		const int32_t  rez   = hs::DeathRezExp(StockLoss(100));
		const uint64_t after = hs::RezExpAfter(dead, rez, 96);
		TEST_ASSERT_EQUALS(after, dead + 6666666ull * 96 / 100);
		TEST_ASSERT(after > dead);
		TEST_ASSERT(after >= ExpFor(99) && after < start);
		// what the stock float sum gave: above INT32_MAX, so the int cast was out of range (2,147,483,648 stored)
		TEST_ASSERT(static_cast<float>(dead) > static_cast<float>(INT32_MAX));
		// 100% returns all of it: back at level 100's start
		TEST_ASSERT_EQUALS(hs::RezExpAfter(dead, rez, 100), start);
		// nothing back: no rez exp, a 0% or an out-of-range percent (the stock branches)
		TEST_ASSERT_EQUALS(hs::RezExpAfter(dead, 0, 96), dead);
		TEST_ASSERT_EQUALS(hs::RezExpAfter(dead, -1, 96), dead);
		TEST_ASSERT_EQUALS(hs::RezExpAfter(dead, rez, 0), dead);
		TEST_ASSERT_EQUALS(hs::RezExpAfter(dead, rez, 101), dead);
		// never past what the profile's uint32 holds
		TEST_ASSERT_EQUALS(hs::RezExpAfter(UINT32_MAX - 10, 1000, 100), static_cast<uint64_t>(UINT32_MAX));
		// low levels as before: 50% of 1000
		TEST_ASSERT_EQUALS(hs::RezExpAfter(5000, 1000, 50), 5500ull);
	}
};
