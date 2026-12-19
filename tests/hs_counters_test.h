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

// common/hs_counters (docs/server/world-ha.md 4.4 step 2, slice W5-2): group id ranges from hs_counters. Two
// simulated worlds sharing one store never get overlapping ranges; a restarted world continues above the old ranges
// (stock world started again at 1); the seed comes from the live tables and never lowers the counter; the wrap past
// 2^31 - 1 (the id columns are signed); a missing row is made and the take retried; a DB failure gives no range;
// a zone whose range failed at connect asks again from its tick before a group needs an id; the epochs; the SQL text.

#include "common/database/db_roles.h"
#include "common/hs_counters.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <string>
#include <vector>

class HsCountersTest : public Test::Suite {
public:
	HsCountersTest()
	{
		TEST_ADD(HsCountersTest::FirstRangeTest);
		TEST_ADD(HsCountersTest::TwoWorldsTest);
		TEST_ADD(HsCountersTest::RestartTest);
		TEST_ADD(HsCountersTest::SeedTest);
		TEST_ADD(HsCountersTest::WrapTest);
		TEST_ADD(HsCountersTest::RangeFromTakenTest);
		TEST_ADD(HsCountersTest::MissingRowTest);
		TEST_ADD(HsCountersTest::FailureTest);
		TEST_ADD(HsCountersTest::ZoneRetryTest);
		TEST_ADD(HsCountersTest::ConnectFailThenRecoverTest);
		TEST_ADD(HsCountersTest::EpochTest);
		TEST_ADD(HsCountersTest::SqlTest);
		TEST_ADD(HsCountersTest::PlayerSchemaTest);
	}

	~HsCountersTest() override { hs::db::Configure("", ""); }

private:
	using Range = hs::counters::Range;

	static bool Overlap(const Range& a, const Range& b) { return a.start <= b.end && b.start <= a.end; }

	static bool AllDisjoint(std::vector<Range> v)
	{
		std::sort(v.begin(), v.end(), [](const Range& a, const Range& b) { return a.start < b.start; });
		for (size_t i = 1; i < v.size(); ++i) {
			if (Overlap(v[i - 1], v[i])) {
				return false;
			}
		}
		return true;
	}

	void FirstRangeTest()
	{
		hs::counters::MemoryStore db;
		TEST_ASSERT(db.Seed());
		TEST_ASSERT_EQUALS(db.rows["group_id"], uint64_t{1});
		const auto r = hs::counters::TakeGroupIdRange(db);
		TEST_ASSERT(r.Valid());
		TEST_ASSERT_EQUALS(r.start, uint32_t{1});
		TEST_ASSERT_EQUALS(r.end, uint32_t{1000});
		TEST_ASSERT_EQUALS(db.rows["group_id"], uint64_t{1001});
		const auto r2 = hs::counters::TakeGroupIdRange(db);
		TEST_ASSERT_EQUALS(r2.start, uint32_t{1001});
		TEST_ASSERT_EQUALS(r2.end, uint32_t{2000});
	}

	// Two worlds (say a leader and one that wrongly thinks it leads) share one DB and take ranges in turn, for their
	// own zones: no range is handed out twice, and every range is a full block.
	void TwoWorldsTest()
	{
		hs::counters::MemoryStore db;
		db.max_group_id = 41; // a group from before the counter existed
		TEST_ASSERT(db.Seed());
		std::vector<Range> world_a, world_b, all;
		for (int i = 0; i < 300; ++i) {
			auto& mine = (i % 3 == 0) ? world_b : world_a;
			const auto r = hs::counters::TakeGroupIdRange(db);
			TEST_ASSERT(r.Valid());
			TEST_ASSERT_EQUALS(r.end - r.start + 1, hs::counters::kGroupIdBlock);
			TEST_ASSERT(r.start > 41);
			mine.push_back(r);
			all.push_back(r);
		}
		TEST_ASSERT(AllDisjoint(all));
		for (const auto& a : world_a) {
			for (const auto& b : world_b) {
				TEST_ASSERT(!Overlap(a, b));
			}
		}
	}

	// The stock bug: a new world started its counter at 1 again, so a zone's new groups took ids a live group still
	// had. With the counter in the DB, a restarted world continues above everything handed out before, after the
	// boot's seed and clears.
	void RestartTest()
	{
		hs::counters::MemoryStore db;
		TEST_ASSERT(db.Seed());
		const auto before = hs::counters::TakeGroupIdRange(db); // world 1 gives a zone [1, 1000]; group 1 forms
		db.max_group_id = before.start; // the group's row is in group_id when world 1 dies

		// world 2 boots: seed (before the clears), clears, then a zone reconnects and gets a range
		TEST_ASSERT(db.Seed());
		db.max_group_id = 0; // ClearGroup
		const auto after = hs::counters::TakeGroupIdRange(db);
		TEST_ASSERT(after.Valid());
		TEST_ASSERT(!Overlap(before, after));
		TEST_ASSERT(after.start > before.end);

		// And again with no take between boots: the counter only moves up.
		TEST_ASSERT(db.Seed());
		const auto again = hs::counters::TakeGroupIdRange(db);
		TEST_ASSERT(again.start > after.end);
	}

	void SeedTest()
	{
		TEST_ASSERT_EQUALS(hs::counters::GroupIdSeed(0, 0, 0, 0), uint64_t{1});
		TEST_ASSERT_EQUALS(hs::counters::GroupIdSeed(10, 2, 7, 3), uint64_t{11});
		TEST_ASSERT_EQUALS(hs::counters::GroupIdSeed(10, 2, 2500, 3), uint64_t{2501});
		TEST_ASSERT_EQUALS(hs::counters::GroupIdSeed(1, 9000, 2, 3), uint64_t{9001});
		TEST_ASSERT_EQUALS(hs::counters::GroupIdSeed(1, 2, 3, 77777), uint64_t{77778});

		// A fresh table: the seed from the live tables, raid ids included; the epochs at 0.
		hs::counters::MemoryStore db;
		db.max_group_id    = 120;
		db.max_raid_member = 5000;
		TEST_ASSERT(db.Seed());
		TEST_ASSERT_EQUALS(db.rows["group_id"], uint64_t{5001});
		TEST_ASSERT_EQUALS(db.rows["world_epoch"], uint64_t{0});
		TEST_ASSERT_EQUALS(db.rows["holder_epoch"], uint64_t{0});
		TEST_ASSERT_EQUALS(hs::counters::TakeGroupIdRange(db).start, uint32_t{5001});

		// A later seed never lowers the counter...
		db.max_raid_member = 0;
		TEST_ASSERT(db.Seed());
		TEST_ASSERT_EQUALS(db.rows["group_id"], uint64_t{6001});
		// ...and raises it past ids it did not hand out (a stock world, a hand edit).
		db.max_group_leader = 90000;
		TEST_ASSERT(db.Seed());
		TEST_ASSERT_EQUALS(db.rows["group_id"], uint64_t{90001});
		// The epochs are left alone.
		db.rows["world_epoch"] = 7;
		TEST_ASSERT(db.Seed());
		TEST_ASSERT_EQUALS(db.rows["world_epoch"], uint64_t{7});
	}

	void WrapTest()
	{
		using hs::counters::kGroupIdMax;
		using hs::counters::NextGroupIdValue;
		TEST_ASSERT_EQUALS(NextGroupIdValue(1), uint64_t{1001});
		TEST_ASSERT_EQUALS(NextGroupIdValue(0), uint64_t{1001}); // a zeroed row never hands out id 0
		TEST_ASSERT_EQUALS(NextGroupIdValue(kGroupIdMax - 1000), kGroupIdMax);
		TEST_ASSERT_EQUALS(NextGroupIdValue(kGroupIdMax - 999), uint64_t{1001});
		TEST_ASSERT_EQUALS(NextGroupIdValue(kGroupIdMax), uint64_t{1001});
		TEST_ASSERT_EQUALS(NextGroupIdValue(kGroupIdMax + 50), uint64_t{1001});

		hs::counters::MemoryStore db;
		TEST_ASSERT(db.Seed());
		db.rows["group_id"] = kGroupIdMax - 1000;
		const auto last = hs::counters::TakeGroupIdRange(db);
		TEST_ASSERT(last.Valid());
		TEST_ASSERT_EQUALS(last.start, uint32_t(kGroupIdMax - 1000));
		TEST_ASSERT_EQUALS(last.end, uint32_t(kGroupIdMax - 1));
		const auto wrapped = hs::counters::TakeGroupIdRange(db);
		TEST_ASSERT_EQUALS(wrapped.start, uint32_t{1});
		TEST_ASSERT_EQUALS(wrapped.end, uint32_t{1000});

		// Every id handed out fits the signed 32-bit columns that store it (group_leaders.gid, raid_members.raidid,
		// raid_details.raidid).
		TEST_ASSERT_EQUALS(kGroupIdMax, uint64_t{2147483647});
		TEST_ASSERT(last.end <= uint32_t{2147483647});
		TEST_ASSERT(static_cast<int32_t>(last.end) > 0);
	}

	void RangeFromTakenTest()
	{
		using hs::counters::RangeFromTaken;
		TEST_ASSERT(!RangeFromTaken(0).Valid());
		TEST_ASSERT(!RangeFromTaken(1000).Valid()); // would start at 0
		TEST_ASSERT(RangeFromTaken(1001).Valid());
		TEST_ASSERT(RangeFromTaken(hs::counters::kGroupIdMax).Valid());
		TEST_ASSERT(!RangeFromTaken(hs::counters::kGroupIdMax + 1).Valid());
		TEST_ASSERT(!RangeFromTaken(5000, 0).Valid());
		const auto r = RangeFromTaken(43001);
		TEST_ASSERT_EQUALS(r.start, uint32_t{42001});
		TEST_ASSERT_EQUALS(r.end, uint32_t{43000});
		const auto s = RangeFromTaken(60, 10);
		TEST_ASSERT_EQUALS(s.start, uint32_t{50});
		TEST_ASSERT_EQUALS(s.end, uint32_t{59});
	}

	// The row is gone (deleted by hand, or the migration only made the table): the take seeds it and tries again.
	void MissingRowTest()
	{
		hs::counters::MemoryStore db;
		db.max_raid_detail = 314;
		const auto r = hs::counters::TakeGroupIdRange(db);
		TEST_ASSERT(r.Valid());
		TEST_ASSERT_EQUALS(r.start, uint32_t{315});
		TEST_ASSERT_EQUALS(r.end, uint32_t{1314});
	}

	void FailureTest()
	{
		hs::counters::MemoryStore db;
		TEST_ASSERT(db.Seed());
		db.fail = true;
		TEST_ASSERT(!hs::counters::TakeGroupIdRange(db).Valid());
		TEST_ASSERT(!hs::counters::NextEpoch(db, hs::counters::kWorldEpoch));
		db.fail = false; // the DB is back: the next take continues where the counter was
		TEST_ASSERT_EQUALS(hs::counters::TakeGroupIdRange(db).start, uint32_t{1});
	}

	// The zone side: whether NextGroupID / the process tick asks world for ids.
	void ZoneRetryTest()
	{
		using hs::counters::GroupIdRetryDue;
		using hs::counters::GroupIdsWanted;
		using hs::counters::kGroupIdRetryMs;
		// None yet (a fresh zone, or world sent nothing), or used up.
		TEST_ASSERT(GroupIdsWanted(0, 0));
		TEST_ASSERT(GroupIdsWanted(2000, 2000));
		// A fresh range [1001, 2000]: not wanted until stock's low-water mark (cur > last - 995).
		TEST_ASSERT(!GroupIdsWanted(1001, 2000));
		TEST_ASSERT(!GroupIdsWanted(1005, 2000));
		TEST_ASSERT(GroupIdsWanted(1006, 2000));
		// A short range does not underflow into "low".
		TEST_ASSERT(!GroupIdsWanted(1, 100));

		// Asked at t = 1000 (the connect): no retry until kGroupIdRetryMs later.
		TEST_ASSERT(!GroupIdRetryDue(0, 0, 1000, 1000));
		TEST_ASSERT(!GroupIdRetryDue(0, 0, 1000 + kGroupIdRetryMs - 1, 1000));
		TEST_ASSERT(GroupIdRetryDue(0, 0, 1000 + kGroupIdRetryMs, 1000));
		// A range in hand: never, however long ago the last ask.
		TEST_ASSERT(!GroupIdRetryDue(1001, 2000, 1000000, 0));
		// The millisecond clock wraps.
		TEST_ASSERT(GroupIdRetryDue(0, 0, 3000, 0xFFFFFFFFu - 3000));
		TEST_ASSERT(!GroupIdRetryDue(0, 0, 100, 0xFFFFFFFFu - 100));
	}

	// The review's case: a zone connects while the DB is down, so world sends no range; the DB comes back. The zone's
	// tick asks again and has a range before the first group, which before took the failed path and was lost.
	void ConnectFailThenRecoverTest()
	{
		hs::counters::MemoryStore db;
		TEST_ASSERT(db.Seed());

		uint32_t cur = 0, last = 0, asked_ms = 0, now = 50000;
		int asks = 0;
		// What world does for one ServerOP_GroupIDReq (ZoneServer::SendGroupIDs): a range, or nothing.
		auto world_answers = [&]() {
			++asks;
			const auto r = hs::counters::TakeGroupIdRange(db);
			if (r.Valid()) {
				cur  = r.start;
				last = r.end;
			}
		};
		// The connect (ZSList::Add sends a range unasked; OnConnected stamps the time).
		db.fail  = true;
		asked_ms = now;
		world_answers();
		TEST_ASSERT_EQUALS(cur, uint32_t{0});
		TEST_ASSERT_EQUALS(last, uint32_t{0});

		// WorldServer::Process runs once a second. While the DB is down it asks every kGroupIdRetryMs.
		for (int i = 0; i < 12; ++i) {
			now += 1000;
			if (hs::counters::GroupIdRetryDue(cur, last, now, asked_ms)) {
				asked_ms = now;
				world_answers();
			}
		}
		TEST_ASSERT_EQUALS(asks, 3); // the connect, then t + 5 s and t + 10 s
		TEST_ASSERT(hs::counters::GroupIdsWanted(cur, last));

		db.fail = false; // the DB is back
		for (int i = 0; i < 6; ++i) {
			now += 1000;
			if (hs::counters::GroupIdRetryDue(cur, last, now, asked_ms)) {
				asked_ms = now;
				world_answers();
			}
		}
		TEST_ASSERT_EQUALS(cur, uint32_t{1});
		TEST_ASSERT_EQUALS(last, uint32_t{1000});
		TEST_ASSERT(!hs::counters::GroupIdsWanted(cur, last)); // the first group gets id 1, no retry from the tick
		const int asks_then = asks;
		now += 60000;
		TEST_ASSERT(!hs::counters::GroupIdRetryDue(cur, last, now, asked_ms));
		TEST_ASSERT_EQUALS(asks, asks_then);
	}

	void EpochTest()
	{
		hs::counters::MemoryStore db;
		// Missing rows are made at 0, so the first world leader is epoch 1.
		TEST_ASSERT_EQUALS(hs::counters::NextEpoch(db, hs::counters::kWorldEpoch).value_or(0), uint64_t{1});
		TEST_ASSERT_EQUALS(hs::counters::NextEpoch(db, hs::counters::kWorldEpoch).value_or(0), uint64_t{2});
		TEST_ASSERT_EQUALS(hs::counters::NextEpoch(db, hs::counters::kHolderEpoch).value_or(0), uint64_t{1});
		// group_id is not an epoch, and an unknown name is refused (the name goes into SQL text).
		TEST_ASSERT(!hs::counters::NextEpoch(db, hs::counters::kGroupId));
		TEST_ASSERT(!hs::counters::NextEpoch(db, "x'; DROP TABLE hs_counters; --"));
		// Group ids and epochs are separate counters.
		const auto r = hs::counters::TakeGroupIdRange(db);
		TEST_ASSERT_EQUALS(r.start, uint32_t{1});
		TEST_ASSERT_EQUALS(db.rows["world_epoch"], uint64_t{2});
	}

	static bool Has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

	void SqlTest()
	{
		const std::string take = hs::counters::GroupIdTakeSql();
		TEST_ASSERT_EQUALS(take, std::string(
			"UPDATE `hs_counters` SET `value` = LAST_INSERT_ID(IF(GREATEST(`value`, 1) + 1000 > 2147483647, 1001, "
			"GREATEST(`value`, 1) + 1000)) WHERE `name` = 'group_id'"));
		TEST_ASSERT_EQUALS(hs::counters::IncrementSql(hs::counters::kWorldEpoch), std::string(
			"UPDATE `hs_counters` SET `value` = LAST_INSERT_ID(`value` + 1) WHERE `name` = 'world_epoch'"));

		// The seed reads all four tables that hold group and raid ids, and only raises the value.
		const std::string seed = hs::counters::SeedGroupIdSql();
		const std::string create = hs::counters::kCreateSql;
		for (const std::string& part : {
			std::string("MAX(`group_id`) FROM `group_id`"),
			std::string("MAX(`gid`) FROM `group_leaders`"),
			std::string("MAX(`raidid`) FROM `raid_members`"),
			std::string("MAX(`raidid`) FROM `raid_details`"),
			std::string("ON DUPLICATE KEY UPDATE `value` = GREATEST(`value`, VALUES(`value`))"),
		}) {
			TEST_ASSERT_MSG(Has(seed, part), part.c_str());
			TEST_ASSERT_MSG(Has(create, part), part.c_str());
		}
		TEST_ASSERT(Has(create, "CREATE TABLE IF NOT EXISTS `hs_counters`"));
		TEST_ASSERT(Has(create, "PRIMARY KEY (`name`)"));
		TEST_ASSERT(Has(create, "bigint(20) unsigned"));
		TEST_ASSERT(Has(create, hs::counters::SeedEpochsSql()));
	}

	// hs_counters, and every table the seed reads, are player tables: on a split server QualifyTables leaves the SQL
	// alone, so the counter commits with the character writes it will fence (world-ha.md 2.2).
	void PlayerSchemaTest()
	{
		TEST_ASSERT(hs::db::TableRole("hs_counters") == hs::db::Role::Player);
		hs::db::Configure("peq_runtime", "peq_logs");
		std::string out;
		TEST_ASSERT(!hs::db::QualifyTables(hs::counters::SeedGroupIdSql(), out));
		TEST_ASSERT(!hs::db::QualifyTables(hs::counters::GroupIdTakeSql(), out));
		TEST_ASSERT(!hs::db::QualifyTables(hs::counters::IncrementSql(hs::counters::kHolderEpoch), out));
		hs::db::Configure("", "");
	}
};
