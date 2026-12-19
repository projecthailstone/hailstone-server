#pragma once

// The phase-one systems' records and the doors' runtime changes (common/zone_state/system_records.h,
// docs/server/zone-state.md 2.5, 3.5, 5.2 section 21; slice S5-10). One test per system: its live maps (modelled as
// zone/<system>.cpp keeps them, with process-clock deadlines and stamps) saved, read in another process with another
// clock, applied and saved again: the bytes are equal and every deadline and cooldown means the same. Then the
// droppable rule per kind, malformed records, and doors moved, resized and renamed by quests, or made by them.

#include "common/timer.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/system_records.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"

#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

extern thread_local uint32 current_time; // common/timer.cpp: the process clock

class ZoneStateSystemsTest : public Test::Suite {
public:
	ZoneStateSystemsTest()
	{
		TEST_ADD(ZoneStateSystemsTest::DeadlineTest);
		TEST_ADD(ZoneStateSystemsTest::HousingTest);
		TEST_ADD(ZoneStateSystemsTest::FellowshipTest);
		TEST_ADD(ZoneStateSystemsTest::GuildWarTest);
		TEST_ADD(ZoneStateSystemsTest::GuildBannerTest);
		TEST_ADD(ZoneStateSystemsTest::MarketplaceTest);
		TEST_ADD(ZoneStateSystemsTest::MercTransferTest);
		TEST_ADD(ZoneStateSystemsTest::TrophyTributeTest);
		TEST_ADD(ZoneStateSystemsTest::EveryKindTest);
		TEST_ADD(ZoneStateSystemsTest::DroppableRuleTest);
		TEST_ADD(ZoneStateSystemsTest::MalformedRefusedTest);
		TEST_ADD(ZoneStateSystemsTest::DoorChangesTest);
		TEST_ADD(ZoneStateSystemsTest::MadeDoorTest);
		TEST_ADD(ZoneStateSystemsTest::MadeDoorPlanTest);
		TEST_ADD(ZoneStateSystemsTest::SavedRefTest);
	}

private:
	using SystemsState = hs::zone_state::SystemsState;

	static hs::zone_state::Header MakeHeader()
	{
		hs::zone_state::Header h;
		h.zone_id = 202;
		h.seq     = 77;
		return h;
	}

	static std::string Save(const SystemsState &s)
	{
		hs::zone_state::StateBuilder b;
		hs::zone_state::AddSystems(b, s);
		std::string error;
		return b.Finish(MakeHeader(), error);
	}

	static bool Load(const std::string &bytes, SystemsState &out, std::vector<std::string> &dropped, std::string &error)
	{
		hs::zone_state::Blob blob;
		return hs::zone_state::ParseBlob(bytes, blob, error) && hs::zone_state::ReadSystems(blob, out, dropped, error);
	}

	// Saved, read back and saved again: equal state, equal bytes.
	static bool RoundTrip(const SystemsState &s, SystemsState &read)
	{
		const std::string first = Save(s);
		std::vector<std::string> dropped;
		std::string error;
		return !first.empty() && Load(first, read, dropped, error) && dropped.empty() && read == s &&
			Save(read) == first;
	}

	// -----------------------------------------------------------------------------------------------------------------

	void DeadlineTest()
	{
		namespace zs = hs::zone_state;
		TEST_ASSERT_EQUALS(zs::RemainingMs(1500, 1000), 500);
		TEST_ASSERT_EQUALS(zs::RemainingMs(1000, 1500), -500);
		TEST_ASSERT_EQUALS(zs::RemainingMs(10, 0xFFFFFFF0u), 26); // across the clock's wrap
		TEST_ASSERT_EQUALS(zs::DeadlineFromRemaining(500, 7000), 7500u);
		TEST_ASSERT_EQUALS(zs::DeadlineFromRemaining(-500, 7000), 6500u);
		// A deadline that passed before this process's clock began is passed now, not 49 days away.
		TEST_ASSERT_EQUALS(zs::DeadlineFromRemaining(-500, 100), 0u);
		TEST_ASSERT(100u >= zs::DeadlineFromRemaining(-500, 100));
	}

	// housing.cpp: transfer offers (deadline), occupancy, travel cooldown (stamp), feeds sent, pending placements,
	// anchor offers (Unix seconds) and the NPC an NPC item spawned (entity id + uid).
	void HousingTest()
	{
		namespace zs = hs::zone_state;
		struct Transfer {
			uint32 recipient, offerer, expires_ms;
		};
		constexpr uint32 kOfferMs = 300000;
		current_time = 1000000;
		std::map<uint32, Transfer> transfers{{77, {501, 502, current_time + kOfferMs}}, {78, {503, 504, current_time - 5}}};
		std::map<uint32, uint32> last_travel{{501, current_time - 2000}};

		SystemsState s;
		const uint32 now = current_time;
		for (const auto &[plot, t] : transfers) {
			s.housing_transfers[plot] = {t.recipient, t.offerer, zs::RemainingMs(t.expires_ms, now)};
		}
		for (const auto &[cid, at] : last_travel) {
			s.housing_travel[cid] = now - at;
		}
		s.housing_npcs[9001] = {412, 0x0000000500000011ull};
		s.housing_npcs[9002] = {0, 0}; // an entry whose NPC is gone
		s.housing_occupancy[501] = {77, true, false};
		s.housing_occupancy[502] = {0, false, true};
		s.housing_feeds[501].plots = {77, 80, 1234567};
		s.housing_feeds[503].plots = {};
		zs::HousingPlacementRecord p;
		p.key = "0123456789abcdef";
		p.object_id = 44;
		p.plot_id = 77;
		p.is_move = true;
		p.item_serial = -3;
		p.item_id = 87000;
		p.actor_tag = "Tester";
		s.housing_placements[501] = p;
		zs::HousingAnchorRecord a;
		a.caster = "Caster";
		a.zone_id = 202;
		a.x = 1.5f;
		a.y = -2.25f;
		a.z = 3.0f;
		a.heading = 128.0f;
		a.expires = 1765584035;
		s.housing_anchors[502] = a;

		SystemsState read;
		TEST_ASSERT(RoundTrip(s, read));

		// A new process, its clock just started: the open offer has its 5 minutes, the passed one stays passed, the
		// cooldown counts the same 2 s.
		current_time = 40;
		const uint32 later = current_time;
		const uint32 open_deadline   = zs::DeadlineFromRemaining(read.housing_transfers.at(77).remaining_ms, later);
		const uint32 passed_deadline = zs::DeadlineFromRemaining(read.housing_transfers.at(78).remaining_ms, later);
		TEST_ASSERT_EQUALS(open_deadline - later, kOfferMs);
		TEST_ASSERT(static_cast<int32>(later - passed_deadline) >= 0); // housing.cpp TransferExpired
		const uint32 travel_at = later - read.housing_travel.at(501);
		TEST_ASSERT_EQUALS(later - travel_at, 2000u); // HandleTravel: now_ms - last < cooldown
	}

	// fellowship.cpp: invitations (Unix seconds) and campfires (the fire NPC by entity id + uid, the cached roster).
	void FellowshipTest()
	{
		SystemsState s;
		s.fellowship_invites[601] = {31, 600, 1765584100};
		s.fellowship_invites[602] = {31, 600, 0};
		s.campfires[31] = {88, 0x0000000500000099ull, 4071, 1765584000, false, {600, 601, 3}};
		s.campfires[32] = {12, 0, 0, 0, true, {}};
		SystemsState read;
		TEST_ASSERT(RoundTrip(s, read));
		TEST_ASSERT(read.campfires.at(31).members == (std::vector<uint32>{600, 601, 3})); // order kept, not sorted
	}

	// guild_war.cpp: offers delivered to leaders here.
	void GuildWarTest()
	{
		SystemsState s;
		s.guild_war_offers[700] = {701, 5, 6, 3, true, 1765584015};
		s.guild_war_offers[702] = {703, 7, 8, -1, false, 0};
		SystemsState read;
		TEST_ASSERT(RoundTrip(s, read));
	}

	// guild_banner.cpp: the plant cooldown, as an age, survives a clock that starts again.
	void GuildBannerTest()
	{
		SystemsState s;
		current_time = 5000;
		const uint32 planted_at = current_time - 1500;
		s.banner_plants[800] = current_time - planted_at;
		SystemsState read;
		TEST_ASSERT(RoundTrip(s, read));
		current_time = 3;
		const uint32 at = current_time - read.banner_plants.at(800);
		TEST_ASSERT_EQUALS(current_time - at, 1500u);
	}

	void MarketplaceTest()
	{
		SystemsState s;
		s.market_parked = {900, 901, 4000000000u};
		SystemsState read;
		TEST_ASSERT(RoundTrip(s, read));
	}

	// merc_transfer.cpp: offers and upgrade prompts with their deadlines (checked as now >= expires).
	void MercTransferTest()
	{
		namespace zs = hs::zone_state;
		current_time = 200000;
		SystemsState s;
		s.merc_transfers[1001] = {1002, 33, 34, 55, zs::RemainingMs(current_time + 15000, current_time)};
		zs::MercUpgradeRecord u;
		for (size_t i = 0; i < u.head.size(); ++i) {
			u.head[i] = static_cast<uint8>(0xF0 + i);
		}
		u.alt_currency_id = 7;
		u.merc_id = 55;
		u.remaining_ms = -20; // already past
		s.merc_upgrades[1002] = u;
		SystemsState read;
		TEST_ASSERT(RoundTrip(s, read));
		current_time = 10;
		TEST_ASSERT_EQUALS(zs::DeadlineFromRemaining(read.merc_transfers.at(1001).remaining_ms, current_time), 15010u);
		TEST_ASSERT(current_time >= zs::DeadlineFromRemaining(read.merc_upgrades.at(1002).remaining_ms, current_time));
	}

	// trophy_tribute.cpp: a guild's state with its age, so TimeLeft counts on from where it was.
	void TrophyTributeTest()
	{
		SystemsState s;
		hs::zone_state::TrophyGuildRecord g;
		g.enabled = true;
		g.favor = 1234;
		g.time_remaining = 600000;
		g.age_ms = 1000;
		g.ids = {11, 0xFFFFFFFFu, 13, 0xFFFFFFFFu};
		g.tiers = {1, 0, 3, 0};
		s.trophy_guilds[42] = g;
		s.trophy_guilds[43] = hs::zone_state::TrophyGuildRecord{};
		SystemsState read;
		TEST_ASSERT(RoundTrip(s, read));
	}

	// Every kind this build writes has a test above, a name, and its tags (tag 1 the key) in the schema.
	void EveryKindTest()
	{
		namespace zs = hs::zone_state;
		TEST_ASSERT_EQUALS(zs::kSystemKinds.size(), 15u);
		uint32 last = 0;
		for (const auto &k : zs::kSystemKinds) {
			TEST_ASSERT(k.kind > last);
			last = k.kind;
			bool key = false;
			for (const auto &t : zs::kTags) {
				if (t.section == zs::kSectionSystems && t.kind == k.kind) {
					const std::string name(t.name);
					TEST_ASSERT_MSG(name.rfind(std::string(k.name) + ".", 0) == 0, name.c_str());
					key = key || t.tag == 1;
				}
			}
			TEST_ASSERT_MSG(key, k.name);
		}
	}

	// Kinds below kSystemsDroppableKind are refused by a reader that does not know them; the others are dropped with a
	// line. The two required kinds are the ones that link a carried NPC to its system.
	void DroppableRuleTest()
	{
		namespace zs = hs::zone_state;
		for (const auto &k : zs::kSystemKinds) {
			TEST_ASSERT_EQUALS(k.droppable, k.kind >= zs::kSystemsDroppableKind);
		}
		TEST_ASSERT(!zs::FindSystemKind(zs::kKindSysHousingNpc)->droppable);
		TEST_ASSERT(!zs::FindSystemKind(zs::kKindSysCampfire)->droppable);

		SystemsState s;
		s.fellowship_invites[601] = {31, 600, 1765584100};
		zs::Fields f;
		f.Varint(1, 5);

		// a later build's droppable kind: dropped, the rest read
		{
			zs::StateBuilder b;
			zs::AddSystems(b, s);
			b.Add(zs::kSectionSystems, zs::ContentUid(99, 5), 99, f);
			std::string error;
			const std::string blob = b.Finish(MakeHeader(), error);
			SystemsState read;
			std::vector<std::string> dropped;
			TEST_ASSERT_MSG(Load(blob, read, dropped, error), error.c_str());
			TEST_ASSERT_EQUALS(dropped.size(), 1u);
			TEST_ASSERT(read == s);
		}
		// a later build's required kind: refused
		{
			zs::StateBuilder b;
			zs::AddSystems(b, s);
			b.Add(zs::kSectionSystems, zs::ContentUid(3, 5), 3, f);
			std::string error;
			const std::string blob = b.Finish(MakeHeader(), error);
			SystemsState read;
			std::vector<std::string> dropped;
			TEST_ASSERT(!Load(blob, read, dropped, error));
			TEST_ASSERT(error.find("required") != std::string::npos);
		}
	}

	void MalformedRefusedTest()
	{
		namespace zs = hs::zone_state;
		auto refused = [](uint64 uid, uint32 kind, const zs::Fields &f) {
			zs::StateBuilder b;
			b.Add(zs::kSectionSystems, uid, kind, f);
			std::string error;
			const std::string blob = b.Finish(MakeHeader(), error);
			SystemsState read;
			std::vector<std::string> dropped;
			return !Load(blob, read, dropped, error) && !error.empty();
		};
		// the key field disagrees with the uid
		zs::Fields wrong_key;
		wrong_key.Varint(1, 6).Varint(2, 31);
		TEST_ASSERT(refused(zs::ContentUid(zs::kKindSysFellowshipInvite, 5), zs::kKindSysFellowshipInvite, wrong_key));
		// a uid that is not ContentUid(kind, key)
		zs::Fields ok_key;
		ok_key.Varint(1, 5);
		TEST_ASSERT(refused(5, zs::kKindSysMarketParked, ok_key));
		TEST_ASSERT(refused(zs::ContentUid(zs::kKindSysBannerPlant, 5), zs::kKindSysMarketParked, ok_key));
		// a field of the wrong wire type
		zs::Fields wire;
		wire.Varint(1, 5).Bytes(2, "x");
		TEST_ASSERT(refused(zs::ContentUid(zs::kKindSysHousingTravel, 5), zs::kKindSysHousingTravel, wire));
		// an upgrade head of the wrong size, a trophy guild with three slots
		zs::Fields head;
		head.Varint(1, 5).Bytes(2, "short");
		TEST_ASSERT(refused(zs::ContentUid(zs::kKindSysMercUpgrade, 5), zs::kKindSysMercUpgrade, head));
		std::string three;
		zs::PutVarint(three, 1);
		zs::PutVarint(three, 2);
		zs::PutVarint(three, 3);
		zs::Fields slots;
		slots.Varint(1, 5).Bytes(6, three).Bytes(7, three);
		TEST_ASSERT(refused(zs::ContentUid(zs::kKindSysTrophyGuild, 5), zs::kKindSysTrophyGuild, slots));
		// a plot list out of order
		std::string desc;
		zs::PutVarint(desc, 9);
		zs::PutVarint(desc, 3);
		zs::Fields feeds;
		feeds.Varint(1, 5).Bytes(2, desc);
		TEST_ASSERT(refused(zs::ContentUid(zs::kKindSysHousingFeeds, 5), zs::kKindSysHousingFeeds, feeds));
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Doors (zone-state.md 3.5): what quests change is written as the fields that differ from the content row.

	static hs::zone_state::DoorLook ContentRow()
	{
		hs::zone_state::DoorLook l;
		l.name      = "POKTELDOOR";
		l.x         = 10.0f;
		l.y         = -20.0f;
		l.z         = 3.5f;
		l.heading   = 64.0f;
		l.size      = 100;
		l.open_type = 58;
		return l;
	}

	static hs::zone_state::ZoneLevelState WithDoor(const hs::zone_state::DoorRecord &d)
	{
		hs::zone_state::ZoneLevelState s;
		s.doors[0x0000000500000003ull] = d;
		return s;
	}

	static hs::zone_state::ZoneLevelState DoorRoundTrip(const hs::zone_state::ZoneLevelState &s, std::string &bytes)
	{
		namespace zs = hs::zone_state;
		zs::StateBuilder b;
		zs::AddZoneLevel(b, s);
		std::string error;
		bytes = b.Finish(MakeHeader(), error);
		zs::Blob blob;
		zs::ZoneLevelState read;
		std::vector<std::string> skipped;
		if (!zs::ParseBlob(bytes, blob, error) || !zs::ReadZoneLevel(blob, read, skipped, error) || !skipped.empty()) {
			return zs::ZoneLevelState{}; // never equal to a state with a door: the caller's comparison fails
		}
		return read;
	}

	void DoorChangesTest()
	{
		namespace zs = hs::zone_state;
		const zs::DoorLook row = ContentRow();

		// unchanged: nothing written beyond S5-2's fields
		zs::DoorRecord plain;
		plain.entity_id = 3;
		plain.door_id   = 7;
		zs::DoorChanges(plain, row, row, false);
		TEST_ASSERT(!plain.name && !plain.x && !plain.size && !plain.made);
		std::string plain_bytes;
		TEST_ASSERT(DoorRoundTrip(WithDoor(plain), plain_bytes) == WithDoor(plain));

		// a quest moved it, turned it and made it bigger: those fields only
		zs::DoorLook moved = row;
		moved.x       = 15.0f;
		moved.y       = -25.0f;
		moved.heading = 128.0f;
		moved.size    = 150;
		zs::DoorRecord d = plain;
		zs::DoorChanges(d, moved, row, false);
		TEST_ASSERT(d.x && d.y && d.heading && d.size && !d.z && !d.name && !d.open_type && !d.incline);
		std::string bytes;
		const zs::ZoneLevelState read = DoorRoundTrip(WithDoor(d), bytes);
		TEST_ASSERT(read == WithDoor(d));
		TEST_ASSERT(bytes.size() > plain_bytes.size());
		const zs::DoorRecord &rd = read.doors.begin()->second;
		TEST_ASSERT(zs::DoorLookOf(rd, row) == moved);

		// a fresh zone's door is at its content row: the load puts the quest's place back over it
		TEST_ASSERT(zs::DoorLookOf(rd, row) != row);
		// a change made after the save (renamed) is undone by the load: the saved record names no name
		zs::DoorLook renamed = moved;
		renamed.name = "OTHERDOOR";
		TEST_ASSERT(zs::DoorLookOf(rd, row) == moved);
		TEST_ASSERT(zs::DoorLookOf(rd, row) != renamed);

		// every field quests can set
		zs::DoorLook all = row;
		all.name = "NEWMODEL";
		all.z = -1.0f;
		all.incline = -30;
		all.open_type = 9;
		all.invert_state = 1;
		all.lockpick = 201;
		all.key_item = 20033;
		all.no_keyring = 1;
		zs::DoorRecord e = plain;
		zs::DoorChanges(e, all, row, false);
		TEST_ASSERT(zs::DoorLookOf(DoorRoundTrip(WithDoor(e), bytes).doors.begin()->second, row) == all);

		// -0.0 is a change of +0.0 (compared by bits, as the writer's defaults are)
		zs::DoorLook zero = row;
		zero.x = 0.0f;
		zs::DoorLook neg = zero;
		neg.x = -0.0f;
		zs::DoorRecord z = plain;
		zs::DoorChanges(z, neg, zero, false);
		TEST_ASSERT(z.x.has_value());
	}

	// A door a quest made has no content row: every field is written, and it is made again from the record alone.
	void MadeDoorTest()
	{
		namespace zs = hs::zone_state;
		zs::DoorLook made;
		made.name      = "PORTAL1";
		made.x         = 1.0f;
		made.y         = 2.0f;
		made.z         = 3.0f;
		made.heading   = 0.0f;
		made.size      = 100;
		made.open_type = 58;
		zs::DoorRecord d;
		d.entity_id = 900;
		d.door_id   = 31;
		d.db_id     = 4100;
		zs::DoorChanges(d, made, made, true);
		TEST_ASSERT(d.made && d.name && d.x && d.y && d.z && d.heading && d.size && d.incline && d.open_type &&
			d.invert_state && d.lockpick && d.key_item && d.no_keyring);
		std::string bytes;
		const zs::ZoneLevelState read = DoorRoundTrip(WithDoor(d), bytes);
		TEST_ASSERT(read == WithDoor(d));
		// made again over an empty look: the same door
		TEST_ASSERT(zs::DoorLookOf(read.doors.begin()->second, zs::DoorLook{}) == made);
	}

	// Which made doors a load removes, makes again, or pairs with a content door (zone/zone_state.cpp Apply).
	void MadeDoorPlanTest()
	{
		namespace zs = hs::zone_state;
		using Counts = std::map<uint32, size_t>;
		using Ids    = std::set<uint32>;
		// the same on both sides: nothing to do
		TEST_ASSERT(zs::PlanMadeDoors(Counts{{31, 2}}, Ids{1}, Counts{{31, 2}}, Ids{1}) == zs::MadeDoorPlan{});
		// a fresh zone (restart, move, takeover): every saved made door is made again
		{
			const zs::MadeDoorPlan p = zs::PlanMadeDoors(Counts{{31, 2}, {32, 1}}, Ids{1, 2}, Counts{}, Ids{1, 2});
			TEST_ASSERT(p.make == (Counts{{31, 2}, {32, 1}}));
			TEST_ASSERT(p.remove.empty() && p.as_content.empty());
		}
		// in place: one made since the save goes, one removed since is made again, per door id
		{
			const zs::MadeDoorPlan p = zs::PlanMadeDoors(Counts{{31, 1}, {32, 3}}, Ids{}, Counts{{31, 3}, {32, 1}, {33, 1}}, Ids{});
			TEST_ASSERT(p.remove == (Counts{{31, 2}, {33, 1}}));
			TEST_ASSERT(p.make == (Counts{{32, 2}}));
			TEST_ASSERT(p.as_content.empty());
		}
		// the made door was written to the content database (#door save) and the zone loaded it as a content door: the
		// saved made door pairs with it instead of making a second door with that door id
		{
			const zs::MadeDoorPlan p = zs::PlanMadeDoors(Counts{{31, 1}}, Ids{1}, Counts{}, Ids{1, 31});
			TEST_ASSERT(p.as_content == (Ids{31}));
			TEST_ASSERT(p.make.empty() && p.remove.empty());
		}
		// two made with that id: the first pairs with the content door, the second is made again
		{
			const zs::MadeDoorPlan p = zs::PlanMadeDoors(Counts{{31, 2}}, Ids{}, Counts{}, Ids{31});
			TEST_ASSERT(p.as_content == (Ids{31}));
			TEST_ASSERT(p.make == (Counts{{31, 1}}));
		}
		// the state has a content door of that id too: the made one is made again (the state had both)
		{
			const zs::MadeDoorPlan p = zs::PlanMadeDoors(Counts{{31, 1}}, Ids{31}, Counts{}, Ids{31});
			TEST_ASSERT(p.as_content.empty());
			TEST_ASSERT(p.make == (Counts{{31, 1}}));
		}
		// this zone still has its made door of that id: they pair as made doors
		{
			const zs::MadeDoorPlan p = zs::PlanMadeDoors(Counts{{31, 1}}, Ids{}, Counts{{31, 1}}, Ids{31});
			TEST_ASSERT(p == zs::MadeDoorPlan{});
		}
	}

	// A saved NPC reference (housing NPC, campfire) at a load: only a resolved one names an NPC; the saved entity id is
	// never written (a uid of 0, or a uid not here, keeps the zone's own entry, else names no NPC).
	void SavedRefTest()
	{
		namespace zs = hs::zone_state;
		TEST_ASSERT(zs::DecideSavedRef(true, false) == zs::SavedRef::Resolved);
		TEST_ASSERT(zs::DecideSavedRef(true, true) == zs::SavedRef::Resolved);
		TEST_ASSERT(zs::DecideSavedRef(false, true) == zs::SavedRef::KeepOwn);
		TEST_ASSERT(zs::DecideSavedRef(false, false) == zs::SavedRef::Detach);
	}
};
