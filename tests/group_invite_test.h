#pragma once

// Group invite bookkeeping (common/hailstone/invite_book.h, docs/server/hailstone-native.md section 6).

#include "common/hailstone/invite_book.h"
#include "cppunit/cpptest.h"

#include <string>

class GroupInviteTest : public Test::Suite {
public:
	GroupInviteTest()
	{
		TEST_ADD(GroupInviteTest::RecordTakeTest);
		TEST_ADD(GroupInviteTest::CaseTest);
		TEST_ADD(GroupInviteTest::ExpiryTest);
		TEST_ADD(GroupInviteTest::FourSlotsTest);
		TEST_ADD(GroupInviteTest::RefreshTest);
		TEST_ADD(GroupInviteTest::NamesTest);
		TEST_ADD(GroupInviteTest::RateTest);
		TEST_ADD(GroupInviteTest::RateSlidesTest);
		TEST_ADD(GroupInviteTest::RateOffTest);
		TEST_ADD(GroupInviteTest::TargetsTest);
	}

private:
	using Book = hailstone::InviteBook;
	static constexpr int64_t kLife = Book::kInviteLifetimeMs;

	void RecordTakeTest()
	{
		Book b;
		TEST_ASSERT(!b.Has("Alice", 0));
		TEST_ASSERT(!b.Take("Alice", 0)); // a decline or follow with no invite
		b.Record("Alice", 1000);
		TEST_ASSERT(b.Has("Alice", 1000));
		TEST_ASSERT(!b.Has("Bob", 1000));
		TEST_ASSERT(!b.Take("Bob", 1000));
		TEST_ASSERT_EQUALS(b.Count(1000), (size_t) 1);
		TEST_ASSERT(b.Take("Alice", 2000));
		TEST_ASSERT(!b.Has("Alice", 2000)); // take clears
		TEST_ASSERT(!b.Take("Alice", 2000)); // a second answer to one invite is dropped
		TEST_ASSERT_EQUALS(b.Count(2000), (size_t) 0);
	}

	void CaseTest()
	{
		Book b;
		b.Record("Alice", 0);
		TEST_ASSERT(b.Has("alice", 0));
		TEST_ASSERT(b.Has("ALICE", 0));
		TEST_ASSERT(b.Take("aLiCe", 0));
		TEST_ASSERT(!b.Has("Alice", 0));
	}

	void ExpiryTest()
	{
		Book b;
		b.Record("Alice", 1000);
		TEST_ASSERT(b.Has("Alice", 1000 + kLife - 1));
		TEST_ASSERT(!b.Has("Alice", 1000 + kLife));
		TEST_ASSERT(!b.Take("Alice", 1000 + kLife));
		TEST_ASSERT_EQUALS(b.Count(1000 + kLife), (size_t) 0);
	}

	void FourSlotsTest()
	{
		Book b;
		b.Record("A", 0);
		b.Record("B", 10);
		b.Record("C", 20);
		b.Record("D", 30);
		TEST_ASSERT_EQUALS(b.Count(30), (size_t) 4);
		TEST_ASSERT(b.Has("A", 30) && b.Has("B", 30) && b.Has("C", 30) && b.Has("D", 30));
		// A fifth replaces the one closest to expiring (A).
		b.Record("E", 40);
		TEST_ASSERT_EQUALS(b.Count(40), (size_t) 4);
		TEST_ASSERT(!b.Has("A", 40));
		TEST_ASSERT(b.Has("E", 40) && b.Has("B", 40));
		// A taken slot is reused before anything is replaced.
		TEST_ASSERT(b.Take("C", 50));
		b.Record("F", 60);
		TEST_ASSERT(b.Has("B", 60) && b.Has("D", 60) && b.Has("E", 60) && b.Has("F", 60));
		// So is an expired one.
		b.Clear();
		TEST_ASSERT_EQUALS(b.Count(0), (size_t) 0);
		b.Record("A", 0);
		b.Record("B", kLife);
		b.Record("C", kLife);
		b.Record("D", kLife);
		b.Record("E", kLife + 1); // A expired at kLife
		TEST_ASSERT(b.Has("B", kLife + 1) && b.Has("C", kLife + 1) && b.Has("D", kLife + 1) && b.Has("E", kLife + 1));
	}

	void RefreshTest()
	{
		Book b;
		b.Record("Alice", 0);
		b.Record("alice", 1000); // one slot, later expiry
		TEST_ASSERT_EQUALS(b.Count(1000), (size_t) 1);
		TEST_ASSERT(b.Has("Alice", kLife + 500));
		TEST_ASSERT(b.Take("Alice", kLife + 500));
	}

	void NamesTest()
	{
		Book b;
		b.Record("", 0);
		TEST_ASSERT_EQUALS(b.Count(0), (size_t) 0);
		TEST_ASSERT(!b.Take("", 0));
		// A packet's char[64]: a NUL ends the name; at most 63 characters count.
		b.Record(std::string_view("Alice\0junk", 10), 0);
		TEST_ASSERT(b.Has("Alice", 0));
		const std::string long_name(80, 'x');
		b.Record(long_name, 0);
		TEST_ASSERT(b.Has(std::string(63, 'x'), 0));
		TEST_ASSERT(b.Has(std::string(70, 'X'), 0));
		TEST_ASSERT(!b.Has(std::string(62, 'x'), 0));
	}

	void RateTest()
	{
		hailstone::RateCounter r(60000);
		for (int i = 0; i < 10; ++i) {
			TEST_ASSERT(r.Allow(i * 1000, 10));
			TEST_ASSERT_EQUALS(r.Refused(), 0);
		}
		TEST_ASSERT(!r.Allow(10000, 10)); // the 11th in a minute
		TEST_ASSERT_EQUALS(r.Refused(), 1);
		TEST_ASSERT(!r.Allow(20000, 10));
		TEST_ASSERT_EQUALS(r.Refused(), 2);
	}

	void RateSlidesTest()
	{
		hailstone::RateCounter r(60000);
		for (int i = 0; i < 10; ++i) {
			TEST_ASSERT(r.Allow(i * 1000, 10)); // at 0, 1000, ... 9000
		}
		TEST_ASSERT(!r.Allow(59999, 10));
		TEST_ASSERT(r.Allow(60000, 10)); // the one at 0 left the window
		TEST_ASSERT_EQUALS(r.Refused(), 0);
		TEST_ASSERT(!r.Allow(60500, 10)); // 1000 is still in it
		TEST_ASSERT(r.Allow(61000, 10));
		// Refusals are not counted, so a sender refused all along gets through once the window has passed.
		for (int t = 62000; t < 120000; t += 500) {
			r.Allow(t, 10);
		}
		TEST_ASSERT(r.Allow(200000, 10));
	}

	void RateOffTest()
	{
		hailstone::RateCounter r(60000);
		for (int i = 0; i < 100; ++i) {
			TEST_ASSERT(r.Allow(i, 0));
			TEST_ASSERT(r.AllowTarget(i, i, -1));
		}
		TEST_ASSERT(r.Allow(100, 1)); // nothing was counted while off
	}

	void TargetsTest()
	{
		hailstone::RateCounter r(60000);
		for (uint64_t t = 1; t <= 5; ++t) {
			TEST_ASSERT(r.AllowTarget(t, 0, 5));
		}
		TEST_ASSERT(r.AllowTarget(3, 1000, 5)); // again: not a new target
		TEST_ASSERT(!r.AllowTarget(6, 1000, 5));
		TEST_ASSERT_EQUALS(r.Refused(), 1);
		TEST_ASSERT(r.AllowTarget(6, 60000, 5)); // the first five left the window
	}
};
