#pragma once

// Slice WC (docs/server/zone-state.md 16.13; owner's answer 2026-12-14, step5-plan.md section 4): a world
// container's last user is a character id. The stock rule by character (the same character keeps no-drop and no-rent
// items, any other one clears them, an unknown last user clears); the user of an open container is the one a save
// names; the zone state's record (section 11 kind 3: round trip with equal bytes, the objects section at 1.2 even with
// no container, an older record with no last user loads none, a state at objects 1.1 speaks for no container, a uid
// that is not the object's refused, an unknown objects kind still skipped); the plan a load applies (every live
// container takes its record's last user or none; records of containers not here named); the DB stamp's SQL and its
// custom migration (an expand on the player DB, the newest custom version). Review fixes: a load keeps the rows' DB
// stamp over a disagreeing record; Object::Close's hand-back keeps a refused item in the container and reports no
// change, so the rows are not written over (the item would be in neither table).

#include "common/database/database_update.h"
#include "common/hs_world_container.h"
#include "common/item_data.h"
#include "common/item_instance.h"
#include "common/version.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

extern std::vector<ManifestEntry> manifest_entries_custom;

class WorldContainerTest : public Test::Suite {
public:
	WorldContainerTest()
	{
		TEST_ADD(WorldContainerTest::ClearRuleTest);
		TEST_ADD(WorldContainerTest::RecordRoundTripTest);
		TEST_ADD(WorldContainerTest::OlderRecordTest);
		TEST_ADD(WorldContainerTest::OlderSectionTest);
		TEST_ADD(WorldContainerTest::RefusedTest);
		TEST_ADD(WorldContainerTest::PlanTest);
		TEST_ADD(WorldContainerTest::PlanDbStampTest);
		TEST_ADD(WorldContainerTest::ReturnItemsTest);
		TEST_ADD(WorldContainerTest::SqlTest);
		TEST_ADD(WorldContainerTest::MigrationTest);
	}

private:
	static hs::zone_state::Header MakeHeader()
	{
		hs::zone_state::Header h;
		h.zone_id = 2;
		h.seq     = 77;
		return h;
	}

	static std::string Save(const hs::zone_state::ZoneLevelState &s)
	{
		namespace zs = hs::zone_state;
		zs::StateBuilder b;
		zs::AddZoneLevel(b, s);
		std::string error;
		return b.Finish(MakeHeader(), error);
	}

	static const hs::zone_state::SectionData *Objects(const hs::zone_state::Blob &blob)
	{
		for (const auto &sec : blob.sections) {
			if (sec.id == hs::zone_state::kSectionObjects) {
				return &sec;
			}
		}
		return nullptr;
	}

	void ClearRuleTest()
	{
		using namespace hs::world_container;
		// the same character keeps its items: after a restart, a load, a move or a takeover alike, since only the
		// character id is compared
		TEST_ASSERT(!ClearsOnOpen(1001, 1001));
		// a different character clears them, as stock does
		TEST_ASSERT(ClearsOnOpen(1001, 1002));
		// an unknown last user (a fresh container, a row written by an older build) counts as another character
		TEST_ASSERT(ClearsOnOpen(0, 1001));
		// the character a container answers to: its user while open, else its last user
		TEST_ASSERT_EQUALS(Effective(5, 7), 5u);
		TEST_ASSERT_EQUALS(Effective(0, 7), 7u);
		TEST_ASSERT_EQUALS(Effective(0, 0), 0u);
	}

	void RecordRoundTripTest()
	{
		namespace zs = hs::zone_state;
		zs::ZoneLevelState s;
		s.zone.variables["k"] = "v";
		s.world_containers[zs::WorldContainerUid(16001)] = zs::WorldContainerRecord{16001, 684};
		s.world_containers[zs::WorldContainerUid(16007)] = zs::WorldContainerRecord{16007, 1};
		const std::string bytes = Save(s);
		TEST_ASSERT(!bytes.empty());
		zs::Blob blob;
		std::string error;
		TEST_ASSERT_MSG(zs::ParseBlob(bytes, blob, error), error.c_str());
		const auto *objects = Objects(blob);
		TEST_ASSERT(objects != nullptr);
		if (!objects) {
			return;
		}
		TEST_ASSERT_EQUALS(static_cast<int>(objects->major), 1);
		TEST_ASSERT_EQUALS(static_cast<int>(objects->minor), 2);
		TEST_ASSERT_EQUALS(objects->records.size(), 2u);
		TEST_ASSERT_EQUALS(objects->records[0].kind, static_cast<uint32>(zs::kKindWorldContainer));
		TEST_ASSERT_EQUALS(objects->records[0].uid, zs::WorldContainerUid(16001));

		zs::ZoneLevelState read;
		std::vector<std::string> skipped;
		TEST_ASSERT_MSG(zs::ReadZoneLevel(blob, read, skipped, error), error.c_str());
		TEST_ASSERT(skipped.empty());
		TEST_ASSERT(read.has_world_containers);
		TEST_ASSERT(read.world_containers == s.world_containers);
		TEST_ASSERT(read == s);
		TEST_ASSERT(Save(read) == bytes);

		// No container answers to anyone: the objects section is still written (at 1.2), so a load knows the writer
		// spoke for every container and clears the zone's last users.
		zs::ZoneLevelState empty;
		const std::string none = Save(empty);
		zs::Blob nb;
		TEST_ASSERT_MSG(zs::ParseBlob(none, nb, error), error.c_str());
		const auto *eo = Objects(nb);
		TEST_ASSERT(eo != nullptr && eo->minor == 2 && eo->records.empty());
		zs::ZoneLevelState read_empty;
		TEST_ASSERT_MSG(zs::ReadZoneLevel(nb, read_empty, skipped, error), error.c_str());
		TEST_ASSERT(read_empty.has_world_containers);
		TEST_ASSERT(read_empty.world_containers.empty());

		// A record with no last user writes the object id only (the default is left out).
		const std::string bare = zs::EncodeWorldContainer(zs::WorldContainerRecord{16001, 0}).bytes();
		const std::string full = zs::EncodeWorldContainer(zs::WorldContainerRecord{16001, 684}).bytes();
		TEST_ASSERT(bare.size() < full.size());
	}

	// A kind 3 record without tag 2 (an older writer's, or one with nothing to say) loads with no last user.
	void OlderRecordTest()
	{
		namespace zs = hs::zone_state;
		zs::StateBuilder b;
		zs::AddZoneLevel(b, zs::ZoneLevelState{});
		zs::Fields f;
		f.Varint(zs::kTagWorldContainerObjectId, 16001);
		b.Add(zs::kSectionObjects, zs::WorldContainerUid(16001), zs::kKindWorldContainer, f);
		std::string error;
		const std::string bytes = b.Finish(MakeHeader(), error);
		TEST_ASSERT_MSG(!bytes.empty(), error.c_str());
		zs::Blob blob;
		TEST_ASSERT_MSG(zs::ParseBlob(bytes, blob, error), error.c_str());
		zs::ZoneLevelState read;
		std::vector<std::string> skipped;
		TEST_ASSERT_MSG(zs::ReadZoneLevel(blob, read, skipped, error), error.c_str());
		TEST_ASSERT_EQUALS(read.world_containers.size(), 1u);
		const auto &r = read.world_containers.at(zs::WorldContainerUid(16001));
		TEST_ASSERT_EQUALS(r.object_id, 16001u);
		TEST_ASSERT_EQUALS(r.last_user, 0u);
		// and a load gives that container no last user
		const auto plan = zs::PlanWorldContainers(read.world_containers, {16001});
		TEST_ASSERT_EQUALS(plan.last_user.at(16001), 0u);
	}

	// A state written before slice WC: the objects section at minor 1, no kind 3. It speaks for no world container, so
	// a load leaves the zone's last users as they are (ZoneAccess::Apply checks has_world_containers).
	void OlderSectionTest()
	{
		namespace zs = hs::zone_state;
		zs::ZoneLevelState s;
		zs::DroppedItemRecord d;
		d.entity_id = 300;
		d.ground_id = 51;
		d.item_id   = 13073;
		s.dropped_items[(7ull << 32) | 1] = d;
		zs::Blob blob;
		std::string error;
		TEST_ASSERT_MSG(zs::ParseBlob(Save(s), blob, error), error.c_str());
		for (auto &sec : blob.sections) {
			if (sec.id == zs::kSectionObjects) {
				sec.minor = 1;
			}
		}
		zs::ZoneLevelState read;
		std::vector<std::string> skipped;
		TEST_ASSERT_MSG(zs::ReadZoneLevel(blob, read, skipped, error), error.c_str());
		TEST_ASSERT(!read.has_world_containers);
		TEST_ASSERT(read.world_containers.empty());
		TEST_ASSERT(read.dropped_items == s.dropped_items);

		// No objects section at all (a writer older than the Touch): nothing spoken for either.
		blob.sections.erase(std::remove_if(blob.sections.begin(), blob.sections.end(),
			[](const auto &sec) { return sec.id == zs::kSectionObjects; }), blob.sections.end());
		TEST_ASSERT_MSG(zs::ReadZoneLevel(blob, read, skipped, error), error.c_str());
		TEST_ASSERT(!read.has_world_containers);

		// This build writes objects at the minor that speaks for world containers.
		const zs::SectionDef *objects = zs::FindSection(zs::kSectionObjects);
		TEST_ASSERT(objects != nullptr && objects->minor >= zs::kObjectsMinorWorldContainers);
	}

	void RefusedTest()
	{
		namespace zs = hs::zone_state;
		std::string error;
		// a uid that is not the object id's
		{
			zs::StateBuilder b;
			zs::AddZoneLevel(b, zs::ZoneLevelState{});
			b.Add(zs::kSectionObjects, zs::WorldContainerUid(16002), zs::kKindWorldContainer,
				zs::EncodeWorldContainer(zs::WorldContainerRecord{16001, 5}));
			zs::Blob blob;
			TEST_ASSERT_MSG(zs::ParseBlob(b.Finish(MakeHeader(), error), blob, error), error.c_str());
			zs::ZoneLevelState read;
			std::vector<std::string> skipped;
			TEST_ASSERT(!zs::ReadZoneLevel(blob, read, skipped, error));
		}
		// no object id
		{
			zs::StateBuilder b;
			zs::AddZoneLevel(b, zs::ZoneLevelState{});
			zs::Fields f;
			f.Varint(zs::kTagWorldContainerLastUser, 5);
			b.Add(zs::kSectionObjects, zs::WorldContainerUid(0), zs::kKindWorldContainer, f);
			zs::Blob blob;
			TEST_ASSERT_MSG(zs::ParseBlob(b.Finish(MakeHeader(), error), blob, error), error.c_str());
			zs::ZoneLevelState read;
			std::vector<std::string> skipped;
			TEST_ASSERT(!zs::ReadZoneLevel(blob, read, skipped, error));
		}
		// a later objects kind is still skipped and named
		{
			zs::StateBuilder b;
			zs::AddZoneLevel(b, zs::ZoneLevelState{});
			zs::Fields f;
			f.Varint(1, 5);
			b.Add(zs::kSectionObjects, 99, 9, f);
			zs::Blob blob;
			TEST_ASSERT_MSG(zs::ParseBlob(b.Finish(MakeHeader(), error), blob, error), error.c_str());
			zs::ZoneLevelState read;
			std::vector<std::string> skipped;
			TEST_ASSERT_MSG(zs::ReadZoneLevel(blob, read, skipped, error), error.c_str());
			TEST_ASSERT_EQUALS(skipped.size(), 1u);
		}
	}

	void PlanTest()
	{
		namespace zs = hs::zone_state;
		std::map<uint64, zs::WorldContainerRecord> saved;
		saved[zs::WorldContainerUid(10)] = zs::WorldContainerRecord{10, 684};
		saved[zs::WorldContainerUid(30)] = zs::WorldContainerRecord{30, 7};
		saved[zs::WorldContainerUid(20)] = zs::WorldContainerRecord{20, 9};
		const auto plan = zs::PlanWorldContainers(saved, {10, 11, 20});
		TEST_ASSERT_EQUALS(plan.last_user.size(), 3u);
		TEST_ASSERT_EQUALS(plan.last_user.at(10), 684u); // carried
		TEST_ASSERT_EQUALS(plan.last_user.at(11), 0u);   // no record: none (whatever the zone had)
		TEST_ASSERT_EQUALS(plan.last_user.at(20), 9u);
		TEST_ASSERT_EQUALS(plan.not_here.size(), 1u);
		TEST_ASSERT_EQUALS(plan.not_here[0], 30u);
		// an empty state clears every live container's last user
		const auto none = zs::PlanWorldContainers({}, {10, 11});
		TEST_ASSERT_EQUALS(none.last_user.at(10), 0u);
		TEST_ASSERT_EQUALS(none.last_user.at(11), 0u);
		TEST_ASSERT(none.not_here.empty());
	}

	void PlanDbStampTest()
	{
		namespace zs = hs::zone_state;
		std::map<uint64, zs::WorldContainerRecord> saved;
		saved[zs::WorldContainerUid(10)] = zs::WorldContainerRecord{10, 684}; // a stale copy: the rows are B's
		saved[zs::WorldContainerUid(20)] = zs::WorldContainerRecord{20, 9};   // agrees with the rows
		saved[zs::WorldContainerUid(40)] = zs::WorldContainerRecord{40, 5};   // no rows (empty container)
		// 11: rows stamped by A, the state saved while it was empty (no record); 12: rows from an older build (stamp
		// 0 is never in the map); 10: rows stamped by B over a record naming A
		const std::map<uint32, uint32> stamps{{10, 700}, {11, 684}, {20, 9}};
		const auto plan = zs::PlanWorldContainers(saved, {10, 11, 12, 20, 40}, stamps);
		TEST_ASSERT_EQUALS(plan.last_user.at(10), 700u); // the rows' writer, not the copy's A
		TEST_ASSERT_EQUALS(plan.last_user.at(11), 684u); // not cleared to none by a copy older than the rows
		TEST_ASSERT_EQUALS(plan.last_user.at(12), 0u);
		TEST_ASSERT_EQUALS(plan.last_user.at(20), 9u);
		TEST_ASSERT_EQUALS(plan.last_user.at(40), 5u);   // no rows: the record's
		TEST_ASSERT_EQUALS(plan.db_wins.size(), 2u);
		TEST_ASSERT_EQUALS(plan.db_wins[0], 10u);
		TEST_ASSERT_EQUALS(plan.db_wins[1], 11u);
		TEST_ASSERT(plan.not_here.empty());
		// a stamp of a container not here changes nothing
		const auto other = zs::PlanWorldContainers({}, {10}, {{99, 3}});
		TEST_ASSERT_EQUALS(other.last_user.size(), 1u);
		TEST_ASSERT_EQUALS(other.last_user.at(10), 0u);
		TEST_ASSERT(other.db_wins.empty());
	}

	static EQ::ItemData Item(uint32 id, uint8 item_class = EQ::item::ItemClassCommon)
	{
		EQ::ItemData d{};
		d.ID        = id;
		d.ItemClass = item_class;
		d.Slots     = 0xffffffff;
		d.StackSize = 20;
		d.Stackable = true;
		std::strncpy(d.Name, "Test Item", sizeof(d.Name) - 1);
		if (item_class == EQ::item::ItemClassBag) {
			d.BagSlots = 10;
			d.BagSize  = 4;
		}
		return d;
	}

	void ReturnItemsTest()
	{
		using hs::world_container::ReturnItems;
		const auto forge = Item(17000, EQ::item::ItemClassBag);
		const auto chips = Item(13073);
		const auto ore   = Item(10000);

		// every hand-back saved: the container is empty and changed (Close writes it back)
		{
			EQ::ItemInstance box(&forge);
			box.PutItem(0, EQ::ItemInstance(&chips, 5));
			box.PutItem(3, EQ::ItemInstance(&ore, 1));
			std::vector<uint32> given;
			TEST_ASSERT(ReturnItems(box, [&](EQ::ItemInstance *i) { given.push_back(i->GetID()); return true; }));
			TEST_ASSERT(box.GetContents()->empty());
			TEST_ASSERT_EQUALS(given.size(), 2u);
		}
		// every hand-back refused (a retired session, a poisoned character): the items stay in their slots and
		// nothing changed, so Close leaves the object_contents rows alone
		{
			EQ::ItemInstance box(&forge);
			box.PutItem(0, EQ::ItemInstance(&chips, 5));
			box.PutItem(3, EQ::ItemInstance(&ore, 1));
			TEST_ASSERT(!ReturnItems(box, [](EQ::ItemInstance *) { return false; }));
			TEST_ASSERT_EQUALS(box.GetContents()->size(), 2u);
			TEST_ASSERT(box.GetItem(0) && box.GetItem(0)->GetID() == 13073u && box.GetItem(0)->GetCharges() == 5);
			TEST_ASSERT(box.GetItem(3) && box.GetItem(3)->GetID() == 10000u);
		}
		// one saved, one refused: changed (the refused one is written back with the container)
		{
			EQ::ItemInstance box(&forge);
			box.PutItem(0, EQ::ItemInstance(&chips, 5));
			box.PutItem(3, EQ::ItemInstance(&ore, 1));
			TEST_ASSERT(ReturnItems(box, [](EQ::ItemInstance *i) { return i->GetID() == 13073u; }));
			TEST_ASSERT_EQUALS(box.GetContents()->size(), 1u);
			TEST_ASSERT(!box.GetItem(0));
			TEST_ASSERT(box.GetItem(3) && box.GetItem(3)->GetID() == 10000u);
		}
		// part of a stack saved, the rest refused: what is left stays, and it changed
		{
			EQ::ItemInstance box(&forge);
			box.PutItem(0, EQ::ItemInstance(&chips, 5));
			TEST_ASSERT(ReturnItems(box, [](EQ::ItemInstance *i) { i->SetCharges(2); return false; }));
			TEST_ASSERT(box.GetItem(0) && box.GetItem(0)->GetCharges() == 2);
		}
		// an empty container: nothing to write
		{
			EQ::ItemInstance box(&forge);
			TEST_ASSERT(!ReturnItems(box, [](EQ::ItemInstance *) { return true; }));
		}
	}

	void SqlTest()
	{
		using namespace hs::world_container;
		TEST_ASSERT_EQUALS(LastUsersSql({16001, 16002}), std::string("SELECT `parentid`, MAX(`hs_last_user`) FROM "
			"`object_contents` WHERE `parentid` IN (16001, 16002) GROUP BY `parentid`"));
		TEST_ASSERT(LastUsersSql({}).empty());
		TEST_ASSERT_EQUALS(StampSql(2, 16001, 684),
			std::string("UPDATE `object_contents` SET `hs_last_user` = 684 WHERE `parentid` = 16001 AND `zoneid` = 2"));
		TEST_ASSERT_EQUALS(LastUserSql(16001),
			std::string("SELECT MAX(`hs_last_user`) FROM `object_contents` WHERE `parentid` = 16001"));
	}

	void MigrationTest()
	{
		const ManifestEntry *e = nullptr;
		int top = 0;
		for (const auto &m : manifest_entries_custom) {
			top = std::max(top, m.version);
			if (m.description.find("object_contents_hs_last_user") != std::string::npos) {
				e = &m;
			}
		}
		TEST_ASSERT(e != nullptr);
		if (!e) {
			return;
		}
		TEST_ASSERT(e->version <= top); // later slices add entries above it (S5-13: 33)
		TEST_ASSERT(e->version <= CUSTOM_BINARY_DATABASE_VERSION);
		TEST_ASSERT(e->phase == MigrationPhase::Expand);
		TEST_ASSERT(!e->content_schema_update);
		TEST_ASSERT_EQUALS(e->condition, std::string("empty"));
		TEST_ASSERT(e->check == std::string(hs::world_container::kMigrationCheck));
		TEST_ASSERT(e->sql == std::string(hs::world_container::kMigrationSql));
		const std::string sql = e->sql;
		TEST_ASSERT(sql.find("ALTER TABLE `object_contents` ADD COLUMN IF NOT EXISTS `hs_last_user` int unsigned NOT "
			"NULL DEFAULT 0") != std::string::npos);
	}
};
