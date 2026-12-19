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

// Ground items (docs/server/zone-state.md 10.2, slice S5-11): the item format of hs_ground_items.item_data (a bag
// with contents, augments, charges, custom data round trip; malformed, unknown-format and too-deep data refused), the
// SQL text (DB clock only, no time bound on an instance, the pickup's lock, the instance and sweep deletes, the blob
// as hex), the row parser, the migration entry, and the zone
// state's dropped-item record (section 11 kind 2: round trip, objects at 1.2 since slice WC, the pairing a load in place uses).
// GroundItemsLiveTest runs the DB calls against a test schema (utils/zone_state/smoke/s5_11_ground_items_db.sh): a
// row written in a unit that fails is gone with it, a committed one loads with the DB's time left, a pickup deletes
// it once, a decayed row is purged at load, an instance's rows end with it, the pickup's lock holds the row, world's
// sweep takes only long-decayed rows.

#include "common/database/database_update.h"
#include "common/database/db_roles.h"
#include "common/dbcore.h"
#include "common/eqemu_config.h"
#include "common/hs_db_unit.h"
#include "common/hs_ground_items.h"
#include "common/version.h"
#include "common/zone_state/format.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

class GroundItemsTest : public Test::Suite {
public:
	GroundItemsTest()
	{
		TEST_ADD(GroundItemsTest::ItemRoundTripTest);
		TEST_ADD(GroundItemsTest::ItemDefaultsTest);
		TEST_ADD(GroundItemsTest::ItemRefusedTest);
		TEST_ADD(GroundItemsTest::HexTest);
		TEST_ADD(GroundItemsTest::SqlTest);
		TEST_ADD(GroundItemsTest::ParseRowTest);
		TEST_ADD(GroundItemsTest::MigrationTest);
		TEST_ADD(GroundItemsTest::RecordRoundTripTest);
		TEST_ADD(GroundItemsTest::PairingTest);
	}

private:
	using ItemData = hs::ground_items::ItemData;

	static ItemData Bag()
	{
		ItemData bag;
		bag.item_id = 17005; // a backpack
		bag.charges = 1;
		bag.serial = 4242;
		ItemData sword;
		sword.item_id = 5019;
		sword.slot = 0;
		sword.charges = -1;
		sword.attuned = true;
		sword.color = 0xFF112233;
		sword.custom_data = "hs^1;note^a b";
		sword.ornament_icon = 1001;
		sword.ornament_idfile = 2002;
		sword.ornament_hero_model = 3003;
		sword.augments = {0, 40001, 0, 0, 0, 40006};
		sword.serial = -7;
		ItemData chips;
		chips.item_id = 13073;
		chips.slot = 7;
		chips.charges = 20;
		bag.contents = {sword, chips};
		return bag;
	}

	void ItemRoundTripTest()
	{
		const ItemData bag = Bag();
		const std::string bytes = hs::ground_items::EncodeItem(bag);
		TEST_ASSERT(!bytes.empty());
		TEST_ASSERT_EQUALS(static_cast<int>(static_cast<uint8>(bytes[0])), 1);
		ItemData back;
		std::string error;
		TEST_ASSERT_MSG(hs::ground_items::DecodeItem(bytes, back, error), error.c_str());
		TEST_ASSERT(back == bag);
		TEST_ASSERT_EQUALS(back.contents.size(), 2u);
		TEST_ASSERT_EQUALS(back.contents[0].charges, -1);
		TEST_ASSERT_EQUALS(back.contents[0].augments[5], 40006u);
		TEST_ASSERT_EQUALS(back.contents[1].slot, static_cast<uint8>(7));
		// deterministic bytes: the same item encodes the same
		TEST_ASSERT(hs::ground_items::EncodeItem(back) == bytes);
	}

	// Default fields are left out: a plain item is a few bytes.
	void ItemDefaultsTest()
	{
		ItemData d;
		d.item_id = 13073;
		const std::string bytes = hs::ground_items::EncodeItem(d);
		TEST_ASSERT(!bytes.empty());
		TEST_ASSERT(bytes.size() <= 5u);
		ItemData back;
		std::string error;
		TEST_ASSERT(hs::ground_items::DecodeItem(bytes, back, error));
		TEST_ASSERT(back == d);
	}

	void ItemRefusedTest()
	{
		ItemData back;
		std::string error;
		TEST_ASSERT(!hs::ground_items::DecodeItem("", back, error));
		// an unknown format
		std::string bytes = hs::ground_items::EncodeItem(Bag());
		bytes[0] = 2;
		TEST_ASSERT(!hs::ground_items::DecodeItem(bytes, back, error));
		TEST_ASSERT(error.find("format 2") != std::string::npos);
		// truncated fields
		bytes = hs::ground_items::EncodeItem(Bag());
		TEST_ASSERT(!hs::ground_items::DecodeItem(bytes.substr(0, bytes.size() - 3), back, error));
		// no item id
		ItemData none;
		TEST_ASSERT(!hs::ground_items::DecodeItem(hs::ground_items::EncodeItem(none), back, error));
		// contents out of slot order
		ItemData bag = Bag();
		std::swap(bag.contents[0], bag.contents[1]);
		TEST_ASSERT(!hs::ground_items::DecodeItem(hs::ground_items::EncodeItem(bag), back, error));
		TEST_ASSERT(error.find("order") != std::string::npos);
		// too deep: 4 levels of bags below the top item is not written
		ItemData deep;
		deep.item_id = 1;
		ItemData *at = &deep;
		for (int i = 0; i < hs::ground_items::kMaxItemDepth + 1; ++i) {
			ItemData inner;
			inner.item_id = 2 + i;
			at->contents.push_back(inner);
			at = &at->contents.back();
		}
		TEST_ASSERT(hs::ground_items::EncodeItem(deep).empty());
		// exactly kMaxItemDepth is
		deep.contents[0].contents[0].contents[0].contents.clear();
		TEST_ASSERT(!hs::ground_items::EncodeItem(deep).empty());
		// too large
		ItemData big;
		big.item_id = 1;
		big.custom_data.assign(hs::ground_items::kMaxItemBytes, 'x');
		TEST_ASSERT(hs::ground_items::EncodeItem(big).empty());
	}

	void HexTest()
	{
		const std::string raw("\x00\x01\x7f\x80\xff", 5);
		TEST_ASSERT_EQUALS(hs::ground_items::ToHex(raw), std::string("00017F80FF"));
		std::string back;
		TEST_ASSERT(hs::ground_items::FromHex("00017f80FF", back));
		TEST_ASSERT(back == raw);
		TEST_ASSERT(!hs::ground_items::FromHex("ABC", back));
		TEST_ASSERT(!hs::ground_items::FromHex("0G", back));
		TEST_ASSERT(hs::ground_items::FromHex("", back) && back.empty());
	}

	void SqlTest()
	{
		hs::ground_items::Drop d;
		d.zone_id = 2;
		d.instance_id = 0;
		d.uid = (5ull << 32) | 9;
		d.x = 1.5f;
		d.y = -20.25f;
		d.z = 3.0999999046325684; // a float's exact double
		d.heading = 128.0;
		d.item_id = 13073;
		d.item_data = std::string("\x01\x08\x91\x66", 4);
		d.dropped_by = 77;
		d.decay_ms = 300000;
		const std::string ins = hs::ground_items::InsertSql(d);
		TEST_ASSERT(ins.find("INSERT INTO `hs_ground_items`") == 0);
		TEST_ASSERT(ins.find("X'01089166'") != std::string::npos);
		TEST_ASSERT(ins.find(std::to_string(d.uid)) != std::string::npos);
		TEST_ASSERT(ins.find("-20.25") != std::string::npos);
		TEST_ASSERT(ins.find("3.0999999046325684") != std::string::npos);
		// both times are the DB's clock
		TEST_ASSERT(ins.find("NOW(3), NOW(3) + INTERVAL 300000000 MICROSECOND") != std::string::npos);

		TEST_ASSERT_EQUALS(hs::ground_items::DeleteSql(12), std::string("DELETE FROM `hs_ground_items` WHERE `id` = 12"));
		TEST_ASSERT(hs::ground_items::SetUidSql(12, 99).find("SET `uid` = 99 WHERE `id` = 12") != std::string::npos);

		const std::string load = hs::ground_items::LoadSql(2, 0);
		TEST_ASSERT(load.find("`zone_id` = 2 AND `instance_id` = 0 AND `decay_at` > NOW(3) ORDER BY `id`") !=
			std::string::npos);
		TEST_ASSERT(load.find("HEX(`item_data`)") != std::string::npos);
		TEST_ASSERT(load.find("GREATEST(1, TIMESTAMPDIFF(MICROSECOND, NOW(3), `decay_at`) DIV 1000)") != std::string::npos);
		// an instance is told apart by its id alone: no time bound (an instance's start_time moves; rows of a deleted
		// or reused id are deleted with it, ForgetInstancesSql)
		const std::string inst = hs::ground_items::LoadSql(2, 30);
		TEST_ASSERT(inst.find("`instance_id` = 30 AND `decay_at` > NOW(3) ORDER BY") != std::string::npos);
		TEST_ASSERT(inst.find("dropped_at") == std::string::npos);
		TEST_ASSERT_EQUALS(hs::ground_items::PurgeSql(2, 30),
			std::string("DELETE FROM `hs_ground_items` WHERE `zone_id` = 2 AND `instance_id` = 30 AND `decay_at` <= NOW(3)"));

		// the pickup's row lock, before any side effect (a locking read: it begins the unit's transaction)
		TEST_ASSERT_EQUALS(hs::ground_items::LockSql(12),
			std::string("SELECT `id` FROM `hs_ground_items` WHERE `id` = 12 FOR UPDATE"));
		TEST_ASSERT(hs::db::ClassifyStatement(hs::ground_items::LockSql(12)) == hs::db::StatementKind::LockingRead);

		// an instance's rows end with it and are cleared when its id is handed out again; instance 0 never
		TEST_ASSERT_EQUALS(hs::ground_items::ForgetInstancesSql({30}),
			std::string("DELETE FROM `hs_ground_items` WHERE `instance_id` IN (30)"));
		TEST_ASSERT_EQUALS(hs::ground_items::ForgetInstancesSql({0, 30, 31}),
			std::string("DELETE FROM `hs_ground_items` WHERE `instance_id` IN (30, 31)"));
		TEST_ASSERT(hs::ground_items::ForgetInstancesSql({}).empty());
		TEST_ASSERT(hs::ground_items::ForgetInstancesSql({0}).empty());

		// world's sweep: rows decayed a day ago, bounded
		TEST_ASSERT_EQUALS(hs::ground_items::SweepSql(500),
			std::string("DELETE FROM `hs_ground_items` WHERE `decay_at` < NOW(3) - INTERVAL 1 DAY ORDER BY `id` LIMIT 500"));
		TEST_ASSERT(hs::ground_items::SweepSql(0).find("LIMIT 1") != std::string::npos);
	}

	void ParseRowTest()
	{
		const char *cols[] = {"12", "21474836489", "1.5", "-20.25", "3.0999999046325684", "128", "13073", "01089166", "77",
			"299998"};
		hs::ground_items::Row r;
		TEST_ASSERT(hs::ground_items::ParseRow(cols, 10, r));
		TEST_ASSERT_EQUALS(r.id, 12u);
		TEST_ASSERT_EQUALS(r.uid, 21474836489ull);
		TEST_ASSERT(r.y == -20.25);
		TEST_ASSERT(static_cast<float>(r.z) == 3.1f);
		TEST_ASSERT(r.item_data == std::string("\x01\x08\x91\x66", 4));
		TEST_ASSERT_EQUALS(r.dropped_by, 77u);
		TEST_ASSERT_EQUALS(r.decay_ms, 299998u);

		const char *zero[] = {"12", "0", "0", "0", "0", "0", "1", "01", "0", "0"};
		TEST_ASSERT(hs::ground_items::ParseRow(zero, 10, r));
		TEST_ASSERT_EQUALS(r.decay_ms, 1u); // never a 0 period

		const char *bad_hex[] = {"12", "0", "0", "0", "0", "0", "1", "0", "0", "5"};
		TEST_ASSERT(!hs::ground_items::ParseRow(bad_hex, 10, r));
		const char *null_col[] = {"12", "0", nullptr, "0", "0", "0", "1", "01", "0", "5"};
		TEST_ASSERT(!hs::ground_items::ParseRow(null_col, 10, r));
		const char *junk[] = {"12x", "0", "0", "0", "0", "0", "1", "01", "0", "5"};
		TEST_ASSERT(!hs::ground_items::ParseRow(junk, 10, r));
		TEST_ASSERT(!hs::ground_items::ParseRow(cols, 9, r));
	}

	// The table is a custom expand migration in the player DB (step5-plan.md 1.6).
	void MigrationTest()
	{
		bool found = false;
		for (const auto &e : DatabaseUpdate::CustomEntries()) {
			if (e.check == "SHOW TABLES LIKE 'hs_ground_items'") {
				found = true;
				TEST_ASSERT(!e.content_schema_update);
				TEST_ASSERT(e.phase == MigrationPhase::Expand);
				TEST_ASSERT(e.sql == hs::ground_items::kCreateSql);
				TEST_ASSERT(e.version <= CUSTOM_BINARY_DATABASE_VERSION);
			}
		}
		TEST_ASSERT(found);
		TEST_ASSERT(hs::db::TableRole("hs_ground_items") == hs::db::Role::Player);
		const std::string sql = hs::ground_items::kCreateSql;
		for (const char *col : {"`id`", "`zone_id`", "`instance_id`", "`uid`", "`x`", "`y`", "`z`", "`heading`",
			"`item_data`", "`dropped_by`", "`dropped_at`", "`decay_at`"}) {
			TEST_ASSERT_MSG(sql.find(col) != std::string::npos, col);
		}
	}

	static std::string Save(const hs::zone_state::ZoneLevelState &s)
	{
		namespace zs = hs::zone_state;
		zs::StateBuilder b;
		zs::AddZoneLevel(b, s);
		zs::Header h;
		h.zone_id = 2;
		std::string error;
		return b.Finish(h, error);
	}

	void RecordRoundTripTest()
	{
		namespace zs = hs::zone_state;
		zs::ZoneLevelState s;
		zs::DroppedItemRecord persisted;
		persisted.entity_id = 300;
		persisted.ground_id = 51;
		persisted.item_id = 13073;
		persisted.x = 1.5f;
		persisted.y = -2.0f;
		persisted.z = 3.25f;
		persisted.heading = 64.0f;
		persisted.decay_timer = Timer::DefaultState(300000);
		persisted.decay_timer.remaining_ms = 120000;
		s.dropped_items[(7ull << 32) | 1] = persisted;
		zs::DroppedItemRecord memory = persisted;
		memory.entity_id = 301;
		memory.ground_id = 0;
		memory.item_data = hs::ground_items::EncodeItem(Bag());
		s.dropped_items[(7ull << 32) | 2] = memory;

		const std::string bytes = Save(s);
		TEST_ASSERT(!bytes.empty());
		zs::Blob blob;
		std::string error;
		TEST_ASSERT_MSG(zs::ParseBlob(bytes, blob, error), error.c_str());
		bool objects = false;
		for (const auto &sec : blob.sections) {
			if (sec.id == zs::kSectionObjects) {
				objects = true;
				TEST_ASSERT_EQUALS(static_cast<int>(sec.major), 1);
				TEST_ASSERT_EQUALS(static_cast<int>(sec.minor), 2); // 1.2 since slice WC (world containers)
				TEST_ASSERT_EQUALS(sec.records.size(), 2u);
				TEST_ASSERT_EQUALS(sec.records[0].kind, static_cast<uint32>(zs::kKindDroppedItem));
			}
		}
		TEST_ASSERT(objects);
		zs::ZoneLevelState read;
		std::vector<std::string> skipped;
		TEST_ASSERT_MSG(zs::ReadZoneLevel(blob, read, skipped, error), error.c_str());
		TEST_ASSERT(skipped.empty());
		TEST_ASSERT(read.dropped_items == s.dropped_items);
		TEST_ASSERT(Save(read) == bytes);

		// a persisted record never carries the item: the player DB holds it
		zs::DroppedItemRecord both = persisted;
		both.item_data = "x";
		TEST_ASSERT(zs::EncodeDroppedItem(both).bytes() == zs::EncodeDroppedItem(persisted).bytes());
		// and a record with both is refused
		zs::Fields f;
		f.Varint(zs::kTagDroppedItemEntityId, 1)
			.Varint(zs::kTagDroppedItemGroundId, 2)
			.Varint(zs::kTagDroppedItemItemId, 3)
			.Bytes(zs::kTagDroppedItemItemData, "x");
		zs::StateBuilder b;
		zs::AddZoneLevel(b, zs::ZoneLevelState{});
		b.Add(zs::kSectionObjects, 5, zs::kKindDroppedItem, f);
		zs::Header h;
		const std::string bad = b.Finish(h, error);
		TEST_ASSERT(zs::ParseBlob(bad, blob, error));
		TEST_ASSERT(!zs::ReadZoneLevel(blob, read, skipped, error));
	}

	void PairingTest()
	{
		namespace zs = hs::zone_state;
		std::map<uint64, zs::DroppedItemRecord> saved;
		auto rec = [](uint16 eid, uint32 ground, uint32 item) {
			zs::DroppedItemRecord r;
			r.entity_id = eid;
			r.ground_id = ground;
			r.item_id = item;
			return r;
		};
		saved[1] = rec(10, 51, 13073); // persisted: by ground id, wherever it is now
		saved[2] = rec(11, 0, 5019);   // in memory: by item id and order
		saved[3] = rec(12, 0, 5019);
		saved[4] = rec(13, 52, 13073); // picked up since: not here
		saved[5] = rec(14, 0, 1001);   // not here either
		std::vector<zs::DroppedLive> live = {
			{0, 40, 0, 5019},  // second 5019 by entity id
			{1, 30, 51, 13073},
			{2, 35, 0, 5019},  // first 5019
			{3, 50, 53, 13073}, // dropped after the save: its own ground id
			{4, 60, 0, 1002},
		};
		const auto p = zs::PairDroppedItems(saved, live);
		std::map<uint64, size_t> by_uid;
		for (const auto &[i, uid] : p.pairs) {
			by_uid[uid] = i;
		}
		TEST_ASSERT_EQUALS(by_uid.size(), 3u);
		TEST_ASSERT_EQUALS(by_uid.at(1), 1u);
		TEST_ASSERT_EQUALS(by_uid.at(2), 2u);
		TEST_ASSERT_EQUALS(by_uid.at(3), 0u);
		TEST_ASSERT(p.saved_only == (std::vector<uint64>{4, 5}));
		TEST_ASSERT(p.live_only == (std::vector<size_t>{3, 4}));
		// a live object with a ground id is never paired by item id
		std::map<uint64, zs::DroppedItemRecord> one;
		one[9] = rec(10, 0, 13073);
		const auto q = zs::PairDroppedItems(one, {{0, 30, 51, 13073}});
		TEST_ASSERT(q.pairs.empty());
		TEST_ASSERT_EQUALS(q.saved_only.size(), 1u);
		TEST_ASSERT_EQUALS(q.live_only.size(), 1u);
	}
};

// Against a real MariaDB in a test schema (utils/zone_state/smoke/s5_11_ground_items_db.sh makes and drops it).
class GroundItemsLiveTest : public Test::Suite {
public:
	static bool Enabled()
	{
		const char *v      = std::getenv("HS_TEST_DB");
		const char *schema = std::getenv("HS_TEST_DB_SCHEMA");
		if (!v || std::string(v) != "1" || !schema || !*schema || !EQEmuConfig::get()) {
			std::printf("GroundItemsLiveTest: skipped (set HS_TEST_DB=1 and HS_TEST_DB_SCHEMA to a test schema; "
			            "utils/zone_state/smoke/s5_11_ground_items_db.sh does both)\n");
			return false;
		}
		return true;
	}

	GroundItemsLiveTest() { TEST_ADD(GroundItemsLiveTest::LiveTest); }

private:
	struct Conn : DBcore {
		bool Connect()
		{
			const auto *c = EQEmuConfig::get();
			return Open(c->DatabaseHost.c_str(), c->DatabaseUsername.c_str(), c->DatabasePassword.c_str(),
			            std::getenv("HS_TEST_DB_SCHEMA"), c->DatabasePort);
		}
		std::string One(const std::string &sql)
		{
			auto r = QueryDatabase(sql);
			if (!r.Success() || r.RowCount() != 1) {
				return "<failed>";
			}
			auto row = r.begin();
			return row[0] ? row[0] : "<null>";
		}
	};

	static hs::ground_items::Drop MakeDrop(uint32 zone, uint32 instance, uint32 decay_ms)
	{
		hs::ground_items::ItemData item;
		item.item_id = 13073;
		item.charges = 5;
		hs::ground_items::Drop d;
		d.zone_id = zone;
		d.instance_id = instance;
		d.uid = (3ull << 32) | 4;
		d.x = 10.5f;
		d.y = -3.25f;
		d.z = 0.1f;
		d.heading = 255.0f;
		d.item_id = item.item_id;
		d.item_data = hs::ground_items::EncodeItem(item);
		d.dropped_by = 501;
		d.decay_ms = decay_ms;
		return d;
	}

	void LiveTest()
	{
		namespace gi = hs::ground_items;
		Conn a;
		a.SetOptions(DBcoreOptions::ZoneUnits());
		TEST_ASSERT(a.Connect());
		TEST_ASSERT(a.QueryDatabase("DROP TABLE IF EXISTS hs_ground_items").Success());
		TEST_ASSERT(a.QueryDatabase(gi::kCreateSql).Success());

		// a drop whose unit fails leaves no row (the inventory write it came with is rolled back with it)
		{
			hs::db::UnitScope u(a, "OP_MoveItem drop (fails)", 501);
			TEST_ASSERT(gi::DbInsert(a, MakeDrop(2, 0, 300000)) != 0);
			hs::db::FailCurrentUnit("test");
		}
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM hs_ground_items"), std::string("0"));

		// a committed drop
		uint32 id = 0;
		{
			hs::db::UnitScope u(a, "OP_MoveItem drop", 501);
			id = gi::DbInsert(a, MakeDrop(2, 0, 300000));
			TEST_ASSERT(id != 0);
		}
		std::vector<gi::Row> rows;
		std::string error;
		TEST_ASSERT_MSG(gi::DbLoad(a, 2, 0, rows, error), error.c_str());
		TEST_ASSERT(error.empty());
		TEST_ASSERT_EQUALS(rows.size(), 1u);
		const auto want = MakeDrop(2, 0, 300000);
		TEST_ASSERT_EQUALS(rows[0].id, id);
		TEST_ASSERT_EQUALS(rows[0].uid, want.uid);
		TEST_ASSERT(static_cast<float>(rows[0].x) == 10.5f);
		TEST_ASSERT(static_cast<float>(rows[0].z) == 0.1f); // exact through the DOUBLE column
		TEST_ASSERT(rows[0].item_data == want.item_data);
		TEST_ASSERT_EQUALS(rows[0].dropped_by, 501u);
		TEST_ASSERT(rows[0].decay_ms > 290000 && rows[0].decay_ms <= 300000);
		// another zone, or the same zone's instance, does not see it
		TEST_ASSERT(gi::DbLoad(a, 3, 0, rows, error) && rows.empty());
		TEST_ASSERT(gi::DbLoad(a, 2, 1, rows, error) && rows.empty());

		TEST_ASSERT(gi::DbSetUid(a, id, 777));
		TEST_ASSERT_EQUALS(a.One("SELECT uid FROM hs_ground_items WHERE id = " + std::to_string(id)), std::string("777"));

		// a pickup takes it once; the second finds it gone
		{
			hs::db::UnitScope u(a, "OP_ClickObject", 502);
			TEST_ASSERT(gi::DbDelete(a, id) == gi::Taken::Deleted);
		}
		TEST_ASSERT(gi::DbDelete(a, id) == gi::Taken::Gone);
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM hs_ground_items"), std::string("0"));

		// a pickup in a unit that fails leaves the row for the next one
		id = gi::DbInsert(a, MakeDrop(2, 0, 300000));
		TEST_ASSERT(id != 0);
		{
			hs::db::UnitScope u(a, "OP_ClickObject (fails)", 502);
			TEST_ASSERT(gi::DbDelete(a, id) == gi::Taken::Deleted);
			hs::db::FailCurrentUnit("test");
		}
		TEST_ASSERT(gi::DbDelete(a, id) == gi::Taken::Deleted);

		// a decayed row is purged at the load and not returned
		TEST_ASSERT(gi::DbInsert(a, MakeDrop(2, 0, 1)) != 0);
		const uint32 keep = gi::DbInsert(a, MakeDrop(2, 0, 60000));
		TEST_ASSERT(keep != 0);
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		TEST_ASSERT(gi::DbLoad(a, 2, 0, rows, error));
		TEST_ASSERT_EQUALS(rows.size(), 1u);
		TEST_ASSERT_EQUALS(rows.empty() ? 0u : rows[0].id, keep);
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM hs_ground_items"), std::string("1"));

		// an instance's rows load whenever they were dropped (no time bound), and end with the instance: deleting or
		// handing out its id again deletes them, other instances' and the open world's rows stay
		const uint32 in40 = gi::DbInsert(a, MakeDrop(2, 40, 60000));
		TEST_ASSERT(in40 != 0);
		TEST_ASSERT(gi::DbInsert(a, MakeDrop(5, 40, 60000)) != 0); // the same id, another zone (a reused id)
		TEST_ASSERT(gi::DbInsert(a, MakeDrop(2, 41, 60000)) != 0);
		TEST_ASSERT(a.QueryDatabase("UPDATE hs_ground_items SET dropped_at = NOW(3) - INTERVAL 1 HOUR WHERE instance_id = 40")
			.Success());
		TEST_ASSERT(gi::DbLoad(a, 2, 40, rows, error));
		TEST_ASSERT_EQUALS(rows.size(), 1u);
		TEST_ASSERT_EQUALS(rows.empty() ? 0u : rows[0].id, in40);
		TEST_ASSERT(gi::DbForgetInstances(a, {0, 40}));
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM hs_ground_items WHERE instance_id = 40"), std::string("0"));
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM hs_ground_items WHERE instance_id = 41"), std::string("1"));
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM hs_ground_items WHERE instance_id = 0"), std::string("1"));
		TEST_ASSERT(gi::DbForgetInstances(a, {}));

		// the pickup's lock: a row that is there is found (and held to the unit's end: another connection cannot
		// delete it meanwhile), one that is gone is Gone before anything else happens
		{
			Conn b;
			TEST_ASSERT(b.Connect());
			TEST_ASSERT(b.QueryDatabase("SET SESSION innodb_lock_wait_timeout = 1").Success());
			{
				hs::db::UnitScope u(a, "OP_ClickObject", 502);
				TEST_ASSERT(gi::DbLock(a, keep) == gi::Taken::Deleted);
				TEST_ASSERT(gi::DbDelete(b, keep) == gi::Taken::Error); // lock wait timeout
				TEST_ASSERT(gi::DbDelete(a, keep) == gi::Taken::Deleted);
			}
			TEST_ASSERT(gi::DbLock(a, keep) == gi::Taken::Gone);
			TEST_ASSERT(gi::DbDelete(b, keep) == gi::Taken::Gone);
			// a pickup a quest cancelled after the lock: the row stays
			const uint32 again = gi::DbInsert(a, MakeDrop(2, 0, 60000));
			{
				hs::db::UnitScope u(a, "OP_ClickObject (cancelled)", 502);
				TEST_ASSERT(gi::DbLock(a, again) == gi::Taken::Deleted);
			}
			TEST_ASSERT(gi::DbDelete(b, again) == gi::Taken::Deleted);
		}

		// world's sweep: only rows decayed more than a day ago, of any zone
		TEST_ASSERT(a.QueryDatabase("DELETE FROM hs_ground_items").Success());
		TEST_ASSERT(gi::DbInsert(a, MakeDrop(7, 0, 60000)) != 0);
		TEST_ASSERT(gi::DbInsert(a, MakeDrop(8, 3, 60000)) != 0);
		TEST_ASSERT(gi::DbInsert(a, MakeDrop(9, 0, 60000)) != 0);
		TEST_ASSERT(a.QueryDatabase("UPDATE hs_ground_items SET decay_at = NOW(3) - INTERVAL 2 DAY WHERE zone_id IN (7, 8)")
			.Success());
		TEST_ASSERT(a.QueryDatabase("UPDATE hs_ground_items SET decay_at = NOW(3) - INTERVAL 1 HOUR WHERE zone_id = 9")
			.Success());
		TEST_ASSERT_EQUALS(gi::DbSweep(a, 1), static_cast<int64>(1));
		TEST_ASSERT_EQUALS(gi::DbSweep(a), static_cast<int64>(1));
		TEST_ASSERT_EQUALS(gi::DbSweep(a), static_cast<int64>(0));
		TEST_ASSERT_EQUALS(a.One("SELECT GROUP_CONCAT(zone_id) FROM hs_ground_items"), std::string("9"));

		TEST_ASSERT(a.QueryDatabase("DROP TABLE IF EXISTS hs_ground_items").Success());
	}
};
