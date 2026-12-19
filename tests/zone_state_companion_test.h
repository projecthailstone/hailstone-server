#pragma once

// zone_state_pet_test: pets, swarm pets, bots, mercs and bot heal rotations in the zone state
// (common/zone_state/companion_records.h, docs/server/zone-state.md 3.3, 16.7; slice S5-5). Mobs cannot be built in a
// unit test: the tests run the records (round trip, defaults left out, malformed refused, sizes) and the pairing rules
// a load in place uses (MatchCompanions, MatchById), which zone/zone_state_companions.cpp calls as they are.

#include "common/zone_state/companion_records.h"
#include "common/zone_state/format.h"
#include "common/zone_state/npc_ai_records.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

class ZoneStateCompanionTest : public Test::Suite {
public:
	ZoneStateCompanionTest()
	{
		TEST_ADD(ZoneStateCompanionTest::RoundTripTest);
		TEST_ADD(ZoneStateCompanionTest::DeterministicTest);
		TEST_ADD(ZoneStateCompanionTest::DefaultsLeftOutTest);
		TEST_ADD(ZoneStateCompanionTest::MalformedRefusedTest);
		TEST_ADD(ZoneStateCompanionTest::ZoneLevelIgnoresCompanionsTest);
		TEST_ADD(ZoneStateCompanionTest::MatchByIdTest);
		TEST_ADD(ZoneStateCompanionTest::MatchPetsTest);
		TEST_ADD(ZoneStateCompanionTest::ClassifyCarriedTest);
		TEST_ADD(ZoneStateCompanionTest::SizesTest);
	}

private:
	using CompanionState = hs::zone_state::CompanionState;

	static hs::zone_state::Header TestHeader()
	{
		hs::zone_state::Header h;
		h.zone_id = 2;
		h.seq     = 777;
		return h;
	}

	static std::string Save(const CompanionState &s)
	{
		hs::zone_state::StateBuilder b;
		hs::zone_state::AddZoneLevel(b, hs::zone_state::ZoneLevelState{});
		hs::zone_state::AddCompanions(b, s);
		std::string error;
		const std::string blob = b.Finish(TestHeader(), error);
		if (blob.empty()) {
			throw std::runtime_error("save: " + error);
		}
		return blob;
	}

	static bool Load(const std::string &bytes, CompanionState &out, std::string &error)
	{
		hs::zone_state::Blob blob;
		return hs::zone_state::ParseBlob(bytes, blob, error) && hs::zone_state::ReadCompanions(blob, out, error);
	}

	static hs::zone_state::MobRef Ref(uint16 id, uint64 uid, uint32 cid = 0)
	{
		hs::zone_state::MobRef r;
		r.entity_id    = id;
		r.uid          = uid;
		r.character_id = cid;
		return r;
	}

	static hs::zone_state::NpcRecord Core(uint16 id, const char *name, uint32 type)
	{
		hs::zone_state::NpcRecord r;
		r.entity_id   = id;
		r.npc_type_id = type;
		r.name        = name;
		r.x           = 10.5f;
		r.y           = -20.25f;
		r.z           = 3.0f;
		r.heading     = 128.0f;
		r.hp          = 900;
		return r;
	}

	// One of every kind, every field set off its default.
	static CompanionState Full()
	{
		namespace zs = hs::zone_state;
		CompanionState s;

		zs::PetRecord pet;
		pet.core               = Core(31, "Gobaner", 613);
		pet.core.type_hash     = 0x1234567890abcdefull;
		pet.owner              = Ref(5, 0x100000005ull, 42);
		pet.owner_kind         = zs::OwnerKind::kClient;
		pet.pet_type           = 2;
		pet.pet_power          = -3;
		pet.spell_id           = 1677;
		pet.pet_order          = 2;
		pet.previous_pet_order = 1;
		pet.taunting = pet.held = pet.gheld = pet.nocast = pet.focused = pet.pet_stop = pet.pet_regroup = true;
		pet.target_lock        = Ref(77, 0x100000077ull);
		s.pets[0x100000031ull] = pet;

		zs::PetRecord charmed;
		charmed.core           = Core(40, "a_gnoll000", 4001);
		charmed.core.spawn2_id = 9001;
		charmed.owner          = Ref(5, 0x100000005ull, 42);
		charmed.owner_kind     = zs::OwnerKind::kClient;
		charmed.pet_type       = zs::kPetTypeCharmed;
		s.pets[0x100000040ull] = charmed;

		zs::SwarmPetRecord swarm;
		swarm.core                      = Core(32, "Gobaner_swarm", 614);
		swarm.owner                     = Ref(5, 0x100000005ull, 42);
		swarm.target                    = Ref(77, 0x100000077ull);
		swarm.duration.enabled          = true;
		swarm.duration.remaining_ms     = 23456;
		swarm.duration.period_ms        = 30000;
		swarm.swarm_timer.enabled       = true;
		swarm.swarm_timer.remaining_ms  = 40;
		swarm.swarm_timer.period_ms     = 100;
		swarm.target_lock               = Ref(77, 0x100000077ull);
		s.swarm_pets[0x100000032ull]    = swarm;

		zs::BotRecord bot;
		bot.bot_id             = 12;
		bot.owner_character_id = 42;
		bot.core.entity_id     = 33;
		bot.core.name          = "Healbot";
		bot.core.x             = 1.5f;
		bot.core.y             = -2.5f;
		bot.core.z             = 0.125f;
		bot.core.heading       = 64.0f;
		bot.core.hp            = 1500;
		bot.core.mana          = 800;
		bot.core.endurance     = 120;
		bot.core.appearance    = 1;
		bot.core.entity_variables["role"] = "healer";
		bot.guard = bot.hold = bot.attack = bot.pull = bot.pulling = bot.returning = bot.pause_ai = true;
		zs::BotTimerRecord spell_timer;
		spell_timer.timer_id     = 3;
		spell_timer.remaining_ms = 599000;
		spell_timer.recast_ms    = 600000;
		spell_timer.is_spell     = true;
		spell_timer.spell_id     = 1290;
		zs::BotTimerRecord item_timer;
		item_timer.timer_id     = 4;
		item_timer.remaining_ms = 1200;
		item_timer.recast_ms    = 5000;
		item_timer.is_item      = true;
		item_timer.item_id      = 77001;
		zs::BotTimerRecord disc_timer;
		disc_timer.timer_id     = 9;
		disc_timer.remaining_ms = 30;
		disc_timer.is_disc      = true;
		disc_timer.spell_id     = -1;
		bot.timers = {spell_timer, item_timer, disc_timer};
		bot.spells = {{0, 13, 2500}, {4, 1290, 7000}};
		s.bots[0x100000033ull] = bot;

		zs::BotRecord bot2;
		bot2.bot_id             = 13;
		bot2.owner_character_id = 42;
		bot2.core.entity_id     = 34;
		bot2.core.name          = "Clericbot";
		s.bots[0x100000034ull]  = bot2;

		zs::MercRecord merc;
		merc.merc_id            = 7;
		merc.owner_character_id = 42;
		merc.core.entity_id     = 35;
		merc.core.name          = "Mercy";
		merc.core.hp            = 700;
		merc.core.mana          = -1; // a negative value round trips (sint)
		merc.core.endurance     = 50;
		merc.spells             = {{1, 200, 4000}};
		merc.timers             = {{1, 1, 200, 1500}, {6, 2, 4585, 60000}};
		s.mercs[0x100000035ull] = merc;

		zs::HealRotationRecord hr;
		hr.members             = {12, 13};
		hr.cycle               = {13, 12};
		hr.targets             = {Ref(5, 0x100000005ull, 42), Ref(31, 0x100000031ull)};
		hr.hot_target          = Ref(5, 0x100000005ull, 42);
		hr.interval_ms         = 2500;
		hr.fast_heals          = true;
		hr.adaptive_targeting  = true;
		hr.casting_override    = true;
		hr.casting_target_poke = false;
		hr.active_heal_target  = true;
		hr.active              = true;
		hr.hot_active          = true;
		hr.consumed            = true;
		hr.creation_age_ms     = 360000;
		hr.last_heal_age_ms    = 1200;
		hr.next_cast_ms        = 1300;
		hr.next_poke_ms        = 40;
		hr.stats_begin_age_ms  = 12000;
		for (uint32 a = 0; a < zs::kHealRotationArmorTypes; ++a) {
			hr.ratios.push_back({a, 70.0f + a, 30.0f + a});
		}
		s.heal_rotations[zs::HealRotationUid(12)] = hr;
		return s;
	}

	// Every kind, every field: records -> state -> records gives the same state and the same bytes.
	void RoundTripTest()
	{
		const CompanionState s = Full();
		const std::string a    = Save(s);
		CompanionState read;
		std::string error;
		TEST_ASSERT_MSG(Load(a, read, error), error.c_str());
		TEST_ASSERT(read.pets == s.pets);
		TEST_ASSERT(read.swarm_pets == s.swarm_pets);
		TEST_ASSERT(read.bots == s.bots);
		TEST_ASSERT(read.mercs == s.mercs);
		TEST_ASSERT(read.heal_rotations == s.heal_rotations);
		TEST_ASSERT(read == s);
		TEST_ASSERT(Save(read) == a);

		// An empty state reads back empty.
		CompanionState none;
		TEST_ASSERT_MSG(Load(Save(CompanionState{}), none, error), error.c_str());
		TEST_ASSERT(none.empty());
	}

	// Rule 5: the same state gives the same bytes whatever order it was built in.
	void DeterministicTest()
	{
		CompanionState a = Full();
		CompanionState b;
		for (auto it = a.bots.rbegin(); it != a.bots.rend(); ++it) {
			b.bots.emplace(it->first, it->second);
		}
		b.pets           = a.pets;
		b.swarm_pets     = a.swarm_pets;
		b.mercs          = a.mercs;
		b.heal_rotations = a.heal_rotations;
		TEST_ASSERT(Save(a) == Save(b));
	}

	// Rule 4: a record at its defaults carries only what it must (the keys).
	void DefaultsLeftOutTest()
	{
		namespace zs = hs::zone_state;
		zs::PetRecord pet;
		const zs::Fields pf = zs::EncodePet(pet);
		TEST_ASSERT(pf.ok());
		// Only the nested core (an NPC record at its defaults is itself empty, but the core is always one record).
		zs::FieldView pv;
		std::string error;
		TEST_ASSERT(pv.Parse(pf.bytes(), error));
		TEST_ASSERT(pv.all().size() == 1);

		zs::SwarmPetRecord swarm;
		zs::FieldView sv;
		TEST_ASSERT(sv.Parse(zs::EncodeSwarmPet(swarm).bytes(), error));
		TEST_ASSERT(sv.all().size() == 1); // the core; both timers at their idle states are left out

		zs::BotRecord bot;
		bot.bot_id = 9;
		zs::FieldView bv;
		TEST_ASSERT(bv.Parse(zs::EncodeBot(bot).bytes(), error));
		TEST_ASSERT(bv.all().size() == 1);

		zs::MercRecord merc;
		merc.merc_id = 9;
		zs::FieldView mv;
		TEST_ASSERT(mv.Parse(zs::EncodeMerc(merc).bytes(), error));
		TEST_ASSERT(mv.all().size() == 1);

		zs::HealRotationRecord hr;
		hr.members = {9};
		zs::FieldView hv;
		TEST_ASSERT(hv.Parse(zs::EncodeHealRotation(hr).bytes(), error));
		TEST_ASSERT(hv.all().size() == 1);

		// Defaults read back as defaults (a core needs its entity id and NPC type to read).
		pet.core   = Core(3, "x", 1);
		swarm.core = Core(4, "y", 1);
		CompanionState s;
		s.pets[1]                         = pet;
		s.swarm_pets[2]                   = swarm;
		s.bots[3]                         = bot;
		s.mercs[4]                        = merc;
		s.heal_rotations[zs::HealRotationUid(9)] = hr;
		CompanionState read;
		TEST_ASSERT_MSG(Load(Save(s), read, error), error.c_str());
		TEST_ASSERT(read == s);
	}

	void MalformedRefusedTest()
	{
		namespace zs = hs::zone_state;
		std::string error;
		const auto refused = [&](uint64 uid, uint32 kind, const zs::Fields &f) {
			zs::StateBuilder b;
			b.Add(zs::kSectionNpcs, uid, kind, f);
			const std::string blob = b.Finish(TestHeader(), error);
			CompanionState out;
			error.clear();
			return !blob.empty() && !Load(blob, out, error) && !error.empty();
		};
		const auto core = [] {
			zs::NestedList l;
			l.Add(zs::kKindNpc, zs::EncodeNpc(Core(3, "x", 1)));
			return l;
		};

		{ // a pet with no core
			zs::Fields f;
			f.Varint(zs::kTagPetPetType, 2);
			TEST_ASSERT(refused(1, zs::kKindPet, f));
		}
		{ // a pet whose core holds two records
			zs::NestedList l;
			l.Add(zs::kKindNpc, zs::EncodeNpc(Core(3, "x", 1)));
			l.Add(zs::kKindNpc, zs::EncodeNpc(Core(4, "y", 1)));
			zs::Fields f;
			f.Nested(zs::kTagPetCore, l);
			TEST_ASSERT(refused(1, zs::kKindPet, f));
		}
		{ // an unknown owner kind
			zs::Fields f;
			f.Nested(zs::kTagPetCore, core()).Varint(zs::kTagPetOwnerKind, 9);
			TEST_ASSERT(refused(1, zs::kKindPet, f));
		}
		{ // a pet field of the wrong wire type
			zs::Fields f;
			f.Nested(zs::kTagPetCore, core()).Bytes(zs::kTagPetPetType, "x");
			TEST_ASSERT(refused(1, zs::kKindPet, f));
		}
		{ // a swarm pet's duration that is not a timer
			zs::Fields f;
			f.Nested(zs::kTagSwarmPetCore, core()).Varint(zs::kTagSwarmPetDuration, 5);
			TEST_ASSERT(refused(2, zs::kKindSwarmPet, f));
		}
		{ // a bot without a bot id
			zs::Fields f;
			f.Bytes(zs::kTagBotName, "Healbot");
			TEST_ASSERT(refused(3, zs::kKindBot, f));
		}
		{ // a bot timer list holding a merc timer
			zs::NestedList l;
			zs::Fields t;
			t.Varint(zs::kTagMercTimerTimerId, 1);
			l.Add(zs::kKindMercTimer, t);
			zs::Fields f;
			f.Varint(zs::kTagBotBotId, 3).Nested(zs::kTagBotTimers, l);
			TEST_ASSERT(refused(3, zs::kKindBot, f));
		}
		{ // bot spells out of order
			zs::BotRecord bot;
			bot.bot_id = 3;
			bot.spells = {{4, 1, 10}, {2, 2, 10}};
			TEST_ASSERT(refused(3, zs::kKindBot, zs::EncodeBot(bot)));
		}
		{ // a bot id twice
			zs::BotRecord bot;
			bot.bot_id = 3;
			zs::StateBuilder b;
			b.Add(zs::kSectionNpcs, 3, zs::kKindBot, zs::EncodeBot(bot));
			b.Add(zs::kSectionNpcs, 4, zs::kKindBot, zs::EncodeBot(bot));
			CompanionState out;
			TEST_ASSERT(!Load(b.Finish(TestHeader(), error), out, error));
		}
		{ // a merc without a merc id
			zs::Fields f;
			f.Bytes(zs::kTagMercName, "Mercy");
			TEST_ASSERT(refused(5, zs::kKindMerc, f));
		}
		{ // merc timers out of order
			zs::MercRecord merc;
			merc.merc_id = 5;
			merc.timers  = {{6, 1, 1, 10}, {1, 1, 1, 10}};
			TEST_ASSERT(refused(5, zs::kKindMerc, zs::EncodeMerc(merc)));
		}
		{ // a heal rotation without members
			zs::Fields f;
			f.Varint(zs::kTagHealRotationIntervalMs, 100);
			TEST_ASSERT(refused(zs::HealRotationUid(1), zs::kKindHealRotation, f));
		}
		{ // a heal rotation under another uid than its first member's
			zs::HealRotationRecord hr;
			hr.members = {12, 13};
			TEST_ASSERT(refused(zs::HealRotationUid(13), zs::kKindHealRotation, zs::EncodeHealRotation(hr)));
		}
		{ // a member list cut short
			zs::Fields f;
			f.Bytes(zs::kTagHealRotationMembers, std::string(1, '\x80'));
			TEST_ASSERT(refused(zs::HealRotationUid(1), zs::kKindHealRotation, f));
		}
		{ // ratios out of order
			zs::HealRotationRecord hr;
			hr.members = {1};
			hr.ratios  = {{2, 1.0f, 1.0f}, {1, 1.0f, 1.0f}};
			TEST_ASSERT(refused(zs::HealRotationUid(1), zs::kKindHealRotation, zs::EncodeHealRotation(hr)));
		}
	}

	// Section 5's zone-level reader leaves kinds 2-6 to ReadCompanions: it reads the NPCs and does not report the
	// companions as skipped; and ReadCompanions leaves the NPCs alone.
	void ZoneLevelIgnoresCompanionsTest()
	{
		namespace zs = hs::zone_state;
		zs::ZoneLevelState z;
		z.npcs[0x100000050ull] = Core(50, "a_rat000", 1);
		zs::StateBuilder b;
		zs::AddZoneLevel(b, z);
		zs::AddCompanions(b, Full());
		std::string error;
		const std::string bytes = b.Finish(TestHeader(), error);
		TEST_ASSERT_MSG(!bytes.empty(), error.c_str());
		zs::Blob blob;
		TEST_ASSERT_MSG(zs::ParseBlob(bytes, blob, error), error.c_str());
		std::vector<std::string> dropped;
		TEST_ASSERT_MSG(zs::CheckSections(blob, dropped, error), error.c_str());
		TEST_ASSERT(dropped.empty());
		zs::ZoneLevelState read;
		std::vector<std::string> skipped;
		TEST_ASSERT_MSG(zs::ReadZoneLevel(blob, read, skipped, error), error.c_str());
		TEST_ASSERT(skipped.empty());
		TEST_ASSERT(read.npcs.size() == 1);
		TEST_ASSERT(read.npcs.count(0x100000050ull) == 1);
		CompanionState c;
		TEST_ASSERT_MSG(zs::ReadCompanions(blob, c, error), error.c_str());
		TEST_ASSERT(c == Full());

		// The pet's core decodes on its own as an NPC record.
		zs::NpcRecord r;
		const auto pet = Full().pets.begin()->second;
		zs::NestedList l;
		l.Add(zs::kKindNpc, zs::EncodeNpc(pet.core));
		zs::FieldView v;
		TEST_ASSERT(v.Parse(zs::EncodeNpc(pet.core).bytes(), error));
		TEST_ASSERT_MSG(zs::DecodeNpcFields(zs::EncodeNpc(pet.core).bytes(), r, error), error.c_str());
		TEST_ASSERT(r == pet.core);
	}

	// Bots by bot id, mercs by merc id: pairs, records with no live one (not made), live ones the state lacks (stay).
	void MatchByIdTest()
	{
		namespace zs = hs::zone_state;
		const std::vector<uint32> live = {13, 40, 12};
		const std::map<uint64, uint32> records = {{0x10, 12}, {0x11, 13}, {0x12, 99}};
		const zs::IdMatch m = zs::MatchById(live, records);
		TEST_ASSERT(m.pairs.size() == 2);
		TEST_ASSERT(m.pairs[0] == std::make_pair(size_t(2), uint64(0x10)));
		TEST_ASSERT(m.pairs[1] == std::make_pair(size_t(0), uint64(0x11)));
		TEST_ASSERT(m.missing == std::vector<uint64>{0x12});
		TEST_ASSERT(m.extra == std::vector<size_t>{1});

		// Nothing live: every record missing; nothing saved: every live one extra.
		const zs::IdMatch none = zs::MatchById({}, records);
		TEST_ASSERT(none.pairs.empty() && none.missing.size() == 3 && none.extra.empty());
		const zs::IdMatch all_extra = zs::MatchById(live, {});
		TEST_ASSERT(all_extra.pairs.empty() && all_extra.missing.empty() && all_extra.extra.size() == 3);
	}

	void MatchPetsTest()
	{
		namespace zs = hs::zone_state;
		const CompanionState s = Full();
		const uint64 pet_uid     = 0x100000031ull; // the client's summoned pet
		const uint64 charmed_uid = 0x100000040ull; // the client's charmed gnoll
		const uint64 swarm_uid   = 0x100000032ull;

		{ // A load of this boot's own state: every one by uid.
			std::vector<zs::CompanionLive> live = {
				{swarm_uid, zs::kKindSwarmPet, 0x100000005ull, false},
				{pet_uid, zs::kKindPet, 0x100000005ull, true},
				{charmed_uid, zs::kKindPet, 0x100000005ull, false},
			};
			const auto m = zs::MatchCompanions(live, s, {});
			TEST_ASSERT(m.pairs.size() == 3);
			TEST_ASSERT(m.remove.empty() && m.keep.empty() && m.create.empty());
		}
		{ // After a restart: the player came back with a pet of a new uid; the charmed NPC and the swarm pet are gone.
			// The pet pairs by its owner and side; the others are made.
			std::vector<zs::CompanionLive> live = {{0x200000001ull, zs::kKindPet, 0x900000005ull, true}};
			const std::map<uint64, uint64> owner_here = {{pet_uid, 0x900000005ull}, {charmed_uid, 0x900000005ull}};
			const auto m = zs::MatchCompanions(live, s, owner_here);
			TEST_ASSERT(m.pairs.size() == 1);
			TEST_ASSERT(m.pairs[0] == std::make_pair(size_t(0), pet_uid));
			TEST_ASSERT(m.remove.empty() && m.keep.empty());
			TEST_ASSERT(m.create.size() == 2);
			TEST_ASSERT(std::is_sorted(m.create.begin(), m.create.end()));
			TEST_ASSERT(std::find(m.create.begin(), m.create.end(), charmed_uid) != m.create.end());
			TEST_ASSERT(std::find(m.create.begin(), m.create.end(), swarm_uid) != m.create.end());
		}
		{ // A player's pet the state does not have stays; an NPC-side one (a charmed NPC, an NPC's pet) goes. A
			// player-side pet does not pair with a charmed record of the same owner.
			CompanionState only_charmed;
			only_charmed.pets[charmed_uid] = s.pets.at(charmed_uid);
			std::vector<zs::CompanionLive> live = {
				{0x200000001ull, zs::kKindPet, 0x900000005ull, true},
				{0x200000002ull, zs::kKindPet, 0x900000077ull, false},
				{0x200000003ull, zs::kKindSwarmPet, 0x900000005ull, false},
			};
			const std::map<uint64, uint64> owner_here = {{charmed_uid, 0x900000005ull}};
			const auto m = zs::MatchCompanions(live, only_charmed, owner_here);
			TEST_ASSERT(m.pairs.empty());
			TEST_ASSERT(m.keep == std::vector<size_t>{0});
			TEST_ASSERT((m.remove == std::vector<size_t>{1, 2}));
			TEST_ASSERT(m.create == std::vector<uint64>{charmed_uid});
		}
		{ // A record whose owner is not here pairs with nothing; a uid of the wrong kind does not pair.
			std::vector<zs::CompanionLive> live = {{swarm_uid, zs::kKindPet, 0x900000005ull, false}};
			const auto m = zs::MatchCompanions(live, s, {{pet_uid, 0}});
			TEST_ASSERT(m.pairs.empty());
			TEST_ASSERT(m.remove == std::vector<size_t>{0});
			TEST_ASSERT(m.create.size() == 3);
		}
		{ // Each owner's pet pairs once.
			CompanionState two;
			two.pets[1] = s.pets.at(pet_uid);
			two.pets[2] = s.pets.at(pet_uid);
			std::vector<zs::CompanionLive> live = {{0x7, zs::kKindPet, 0x900000005ull, true}};
			const auto m = zs::MatchCompanions(live, two, {{1, 0x900000005ull}, {2, 0x900000005ull}});
			TEST_ASSERT(m.pairs.size() == 1 && m.pairs[0].second == 1);
			TEST_ASSERT(m.create == std::vector<uint64>{2});
		}
	}

	// An NPC is carried as an NPC (kind 1) or as a pet or swarm pet, never both (review of S5-5: a swarm pet a load could
	// not tie to its owner has swarm info and no owner; carried as both, its uid was added to section npcs twice and
	// every later save failed).
	void ClassifyCarriedTest()
	{
		namespace zs = hs::zone_state;
		using C = zs::CarryClass;
		zs::CarryFacts npc;
		npc.usable = npc.type_data = npc.npc_type_id = true;
		TEST_ASSERT(zs::ClassifyCarried(npc) == C::kNpc);

		zs::CarryFacts f = npc;
		f.swarm_info = true; // the ownerless swarm pet
		TEST_ASSERT(zs::ClassifyCarried(f) == C::kCompanion);
		f.swarm_owner = true;
		TEST_ASSERT(zs::ClassifyCarried(f) == C::kCompanion);
		f = npc;
		f.owner = f.pet = true; // a pet
		TEST_ASSERT(zs::ClassifyCarried(f) == C::kCompanion);
		f.npc_type_id = false; // a player's pet of a type with no NPC type id: still the pet's
		TEST_ASSERT(zs::ClassifyCarried(f) == C::kCompanion);
		f = npc;
		f.pet = true; // flagged a pet with no owner and no swarm info: neither, as before S5-5
		TEST_ASSERT(zs::ClassifyCarried(f) == C::kNone);
		f = npc;
		f.npc_type_id = false;
		TEST_ASSERT(zs::ClassifyCarried(f) == C::kNone);
		for (int i = 0; i < 3; ++i) {
			f = npc;
			f.owner = true;
			if (i == 0) {
				f.usable = false;
			} else if (i == 1) {
				f.excluded = true;
			} else {
				f.type_data = false;
			}
			TEST_ASSERT(zs::ClassifyCarried(f) == C::kNone);
		}

		// Every combination: one class at most, and a mob with swarm info or an owner is never an NPC record.
		for (uint32 bits = 0; bits < (1u << 8); ++bits) {
			zs::CarryFacts g;
			g.usable      = bits & 1;
			g.excluded    = bits & 2;
			g.type_data   = bits & 4;
			g.npc_type_id = bits & 8;
			g.pet         = bits & 16;
			g.owner       = bits & 32;
			g.swarm_info  = bits & 64;
			g.swarm_owner = bits & 128;
			const C c = zs::ClassifyCarried(g);
			if (g.owner || g.swarm_info || g.swarm_owner || g.pet) {
				TEST_ASSERT(c != C::kNpc);
			}
		}
	}

	// zone-state.md 5.5: the record sizes of a pet, a bot with timers, a merc and a heal rotation.
	void SizesTest()
	{
		namespace zs = hs::zone_state;
		const CompanionState s = Full();
		const size_t pet   = zs::EncodePet(s.pets.at(0x100000031ull)).bytes().size();
		const size_t swarm = zs::EncodeSwarmPet(s.swarm_pets.at(0x100000032ull)).bytes().size();
		const size_t bot   = zs::EncodeBot(s.bots.at(0x100000033ull)).bytes().size();
		const size_t merc  = zs::EncodeMerc(s.mercs.at(0x100000035ull)).bytes().size();
		const size_t hr    = zs::EncodeHealRotation(s.heal_rotations.begin()->second).bytes().size();
		std::cout << "zone_state_pet: pet " << pet << ", swarm pet " << swarm << ", bot " << bot << ", merc " << merc
			<< ", heal rotation " << hr << " field bytes" << std::endl;
		TEST_ASSERT(pet <= 120);
		TEST_ASSERT(swarm <= 120);
		TEST_ASSERT(bot <= 160);
		TEST_ASSERT(merc <= 100);
		TEST_ASSERT(hr <= 180); // 5 armor types' ratios are 55 of it
	}
};
