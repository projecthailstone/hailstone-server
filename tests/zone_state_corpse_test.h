#pragma once

// Corpses and short-lived entities (common/zone_state/corpse_records.h, docs/server/zone-state.md 3.4, 3.5, 5.2,
// 16.7; slice S5-6): NPC corpses (loot, coin, decay and unlock timers, looters, the looter now, the dead NPC's uid),
// player corpses' runtime fields, beacons, auras and encounters. Corpses, auras and beacons cannot be built in a unit
// test: the tests run the records, the "speaks for" rule (a state from before S5-6 leaves the zone's own alone), the
// pairing a load in place uses (PairShortLived), the looter list and the timers the zone code puts back.

#include "common/timer.h"
#include "common/zone_state/corpse_records.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

class ZoneStateCorpseTest : public Test::Suite {
public:
	ZoneStateCorpseTest()
	{
		TEST_ADD(ZoneStateCorpseTest::RecordsRoundTripTest);
		TEST_ADD(ZoneStateCorpseTest::DefaultsLeftOutTest);
		TEST_ADD(ZoneStateCorpseTest::SpeaksForTest);
		TEST_ADD(ZoneStateCorpseTest::ZoneLevelLeavesThemTest);
		TEST_ADD(ZoneStateCorpseTest::LootersTest);
		TEST_ADD(ZoneStateCorpseTest::DecayKeptAcrossClocksTest);
		TEST_ADD(ZoneStateCorpseTest::SettledTimersTest);
		TEST_ADD(ZoneStateCorpseTest::PairingTest);
		TEST_ADD(ZoneStateCorpseTest::MalformedRefusedTest);
		TEST_ADD(ZoneStateCorpseTest::UnknownKindSkippedTest);
		TEST_ADD(ZoneStateCorpseTest::SizesTest);
	}

private:
	using ShortLivedState = hs::zone_state::ShortLivedState;
	using TimerState      = hs::zone_state::TimerState;

	static hs::zone_state::Header TestHeader()
	{
		hs::zone_state::Header h;
		h.zone_id = 2;
		h.seq     = 77;
		return h;
	}

	static std::string Save(const ShortLivedState &s)
	{
		hs::zone_state::StateBuilder b;
		hs::zone_state::AddShortLived(b, s);
		std::string error;
		const std::string blob = b.Finish(TestHeader(), error);
		if (blob.empty()) {
			throw std::runtime_error("save: " + error);
		}
		return blob;
	}

	static bool Load(const std::string &blob, ShortLivedState &out, std::string &error,
		std::vector<std::string> *skipped_out = nullptr)
	{
		hs::zone_state::Blob parsed;
		if (!hs::zone_state::ParseBlob(blob, parsed, error)) {
			return false;
		}
		std::vector<std::string> skipped;
		const bool ok = hs::zone_state::ReadShortLived(parsed, out, skipped, error);
		if (skipped_out) {
			*skipped_out = skipped;
		}
		return ok;
	}

	static TimerState Running(int64 remaining, uint32 period)
	{
		TimerState t;
		t.enabled      = true;
		t.remaining_ms = remaining;
		t.period_ms    = period;
		t.set_at_trigger_ms = period;
		return t;
	}

	static ShortLivedState Sample()
	{
		namespace zs = hs::zone_state;
		ShortLivedState s;
		s.has_corpses     = true;
		s.has_short_lived = true;

		zs::NpcCorpseRecord n;
		n.entity_id    = 412;
		n.npc_type_id  = 4155;
		n.npc_uid      = (uint64(1765000000) << 32) | 77;
		n.name         = "a_large_rat003";
		n.x            = 10.5f;
		n.y            = -220.25f;
		n.z            = 3.0f;
		n.heading      = 128.0f;
		n.race         = 36;
		n.gender       = 2;
		n.class_id     = 1;
		n.level        = 4;
		n.texture      = 1;
		n.size         = 3.5f;
		zs::NpcLootItemRecord i;
		i.item_id    = 13071;
		i.charges    = 1;
		i.lootslot   = 22;
		i.lootdrop_id = 888;
		n.loot_items.push_back(i);
		i.item_id    = 1001;
		i.equip_slot = 13;
		i.custom_data = "glow";
		n.loot_items.push_back(i);
		n.copper       = 7;
		n.silver       = 3;
		n.platinum     = 1;
		n.decay_timer  = Running(271000, 300000);
		n.unlock_timer = Running(17000, 30000);
		n.looters      = {0, 4242, 0, 777};
		n.locked       = true;
		n.player_kill_item = -1;
		n.looter       = {301, (uint64(1765000000) << 32) | 90, 4242};
		n.loot_request_type = 4;
		n.entity_variables = {{"zs_corpse", "a"}, {"x", "y"}};
		s.npc_corpses[(uint64(1765000000) << 32) | 500] = n;

		zs::PlayerCorpseRecord p;
		p.entity_id        = 413;
		p.corpse_db_id     = 99;
		p.character_id     = 4242;
		p.decay_timer      = Running(600000000, 604800000);
		p.rez_timer        = Running(5000, 10800000);
		p.graveyard_timer  = hs::zone_state::DisabledTimer(1200000);
		p.unlock_timer     = Running(1, 30000);
		p.looters          = {4242};
		p.rezzed           = true;
		p.remaining_rez_ms = 5000;
		p.owner_online     = true;
		p.consent_group_id = 3;
		p.consent_guild_id = 12;
		p.consent_names    = {"Bob", "Alice"};
		s.player_corpses[(uint64(1765000000) << 32) | 501] = p;

		zs::BeaconRecord b;
		b.entity_id    = 414;
		b.x            = 1.0f;
		b.y            = 2.0f;
		b.z            = 3.0f;
		b.remove_timer = Running(9000, 12000);
		b.spell_id     = 1234;
		b.resist_adjust = -10;
		b.iterations   = 3;
		b.spell_timer  = Running(1500, 2500);
		b.max_targets  = 0;
		b.caster       = {301, (uint64(1765000000) << 32) | 90, 4242};
		s.beacons[(uint64(1765000000) << 32) | 502] = b;

		zs::AuraStateRecord a;
		a.entity_id     = 415;
		a.aura_spell_id = 8468;
		a.spell_id      = 8469;
		a.owner         = {301, (uint64(1765000000) << 32) | 90, 4242};
		a.trap          = false;
		a.x             = 1.5f;
		a.remove_timer  = Running(5300000, 5400000);
		a.cast_timer    = hs::zone_state::DisabledTimer(12000);
		a.casted_on     = {{301, (uint64(1765000000) << 32) | 90, 4242}, {302, (uint64(1765000000) << 32) | 91, 0}};
		a.name          = "Champion`s_Aura000";
		a.icon          = 2;
		s.auras[(uint64(1765000000) << 32) | 503] = a;

		zs::EncounterRecord e;
		e.entity_id = 416;
		e.name      = "omm";
		s.encounters[(uint64(1765000000) << 32) | 504] = e;
		return s;
	}

	void RecordsRoundTripTest()
	{
		const ShortLivedState s = Sample();
		const std::string a = Save(s);
		ShortLivedState back;
		std::string error;
		TEST_ASSERT_MSG(Load(a, back, error), error.c_str());
		TEST_ASSERT(back == s);
		TEST_ASSERT(back.has_corpses && back.has_short_lived);
		TEST_ASSERT_EQUALS(back.npc_corpses.begin()->second.loot_items.size(), 2u);
		TEST_ASSERT_EQUALS(back.npc_corpses.begin()->second.loot_items[1].custom_data, std::string("glow"));
		TEST_ASSERT(Save(back) == a); // records -> state -> records: the same bytes (rule 5)

		// The digest and record count of the whole state (zone-state.md 5.3).
		hs::zone_state::Blob parsed;
		TEST_ASSERT(hs::zone_state::ParseBlob(a, parsed, error));
		TEST_ASSERT_EQUALS(parsed.header.record_count, 5u);
	}

	void DefaultsLeftOutTest()
	{
		namespace zs = hs::zone_state;
		// A beacon as Beacon::Beacon leaves it, an encounter with only its name: nothing but their fields set.
		zs::BeaconRecord b;
		TEST_ASSERT(zs::EncodeBeacon(b).empty());
		zs::EncounterRecord e;
		e.name = "x";
		TEST_ASSERT_EQUALS(zs::EncodeEncounter(e).bytes().size(), 3u); // tag, length, "x"
		// A disabled timer of period 0 is the default; anything else is written.
		zs::NpcCorpseRecord n;
		const size_t bare = zs::EncodeNpcCorpse(n).bytes().size();
		TEST_ASSERT_EQUALS(bare, 0u);
		n.decay_timer = zs::DisabledTimer(0);
		TEST_ASSERT_EQUALS(zs::EncodeNpcCorpse(n).bytes().size(), 0u);
		n.decay_timer = Running(1000, 1000);
		TEST_ASSERT(zs::EncodeNpcCorpse(n).bytes().size() > 0);

		// An empty state still states both sections: a reader tells "none" from "not known to the writer".
		ShortLivedState empty;
		ShortLivedState back;
		std::string error;
		TEST_ASSERT_MSG(Load(Save(empty), back, error), error.c_str());
		TEST_ASSERT(back.has_corpses);
		TEST_ASSERT(back.has_short_lived);
		TEST_ASSERT(back.npc_corpses.empty() && back.auras.empty());
	}

	void SpeaksForTest()
	{
		namespace zs = hs::zone_state;
		// A state written before S5-6: no corpses section, the traps section at minor 1. Nothing is spoken for, so a
		// load leaves the zone's corpses, beacons, auras and encounters alone.
		zs::BlobWriter w(TestHeader());
		w.BeginSection(zs::kSectionTraps, 1, 1);
		w.EndSection();
		std::string error;
		const std::string old = w.Finish();
		TEST_ASSERT_MSG(!old.empty(), w.error().c_str());
		ShortLivedState back;
		TEST_ASSERT_MSG(Load(old, back, error), error.c_str());
		TEST_ASSERT(!back.has_corpses);
		TEST_ASSERT(!back.has_short_lived);

		// Traps at minor 2 without a corpses section: auras are spoken for, corpses not.
		zs::BlobWriter w2(TestHeader());
		w2.BeginSection(zs::kSectionTraps, 1, zs::kTrapsMinorShortLived);
		w2.EndSection();
		const std::string newer = w2.Finish();
		TEST_ASSERT_MSG(!newer.empty(), w2.error().c_str());
		TEST_ASSERT_MSG(Load(newer, back, error), error.c_str());
		TEST_ASSERT(!back.has_corpses);
		TEST_ASSERT(back.has_short_lived);

		// This build writes the traps section at minor 2.
		const zs::SectionDef *traps = zs::FindSection(zs::kSectionTraps);
		TEST_ASSERT(traps != nullptr);
		TEST_ASSERT(traps->minor >= zs::kTrapsMinorShortLived);
	}

	void ZoneLevelLeavesThemTest()
	{
		namespace zs = hs::zone_state;
		// ReadZoneLevel reads section 12's traps, areas and proximities and leaves beacons, auras and encounters to
		// ReadShortLived: they are not reported as unknown kinds.
		zs::StateBuilder b;
		zs::ZoneLevelState level;
		zs::AddZoneLevel(b, level);
		zs::AddShortLived(b, Sample());
		std::string error;
		const std::string blob = b.Finish(TestHeader(), error);
		TEST_ASSERT_MSG(!blob.empty(), error.c_str());
		zs::Blob parsed;
		TEST_ASSERT(zs::ParseBlob(blob, parsed, error));
		zs::ZoneLevelState read;
		std::vector<std::string> skipped;
		TEST_ASSERT_MSG(zs::ReadZoneLevel(parsed, read, skipped, error), error.c_str());
		for (const auto &s : skipped) {
			TEST_FAIL(("ReadZoneLevel skipped " + s).c_str());
		}
		ShortLivedState back;
		skipped.clear();
		TEST_ASSERT_MSG(zs::ReadShortLived(parsed, back, skipped, error), error.c_str());
		TEST_ASSERT(skipped.empty());
		TEST_ASSERT(back == Sample());
	}

	void LootersTest()
	{
		namespace zs = hs::zone_state;
		zs::LooterSlots slots = {0, 5, 0, 9, 0, 0};
		const std::string packed = zs::PackLooters(slots);
		zs::LooterSlots back;
		std::string error;
		TEST_ASSERT_MSG(zs::UnpackLooters(packed, back, error), error.c_str());
		TEST_ASSERT((back == zs::LooterSlots{0, 5, 0, 9})); // trailing empty slots cut
		TEST_ASSERT(zs::PackLooters({0, 0}).empty());
		TEST_ASSERT(zs::UnpackLooters("", back, error) && back.empty());

		// More slots than a corpse has, a list ending in an empty slot, a cut varint: refused.
		zs::LooterSlots many(zs::kCorpseLooterSlots + 1, 1);
		TEST_ASSERT(!zs::UnpackLooters(zs::PackLooters(many), back, error));
		std::string trailing;
		zs::PutVarint(trailing, 5);
		zs::PutVarint(trailing, 0);
		TEST_ASSERT(!zs::UnpackLooters(trailing, back, error));
		TEST_ASSERT(!zs::UnpackLooters(std::string(1, '\x80'), back, error));
	}

	void DecayKeptAcrossClocksTest()
	{
		namespace zs = hs::zone_state;
		// A corpse with 271 s left to decay is saved on one process clock and loaded on another: it decays 271 s
		// after the load, not at its full time and not at once (zone-state.md 16.7 live test: "decay time kept").
		current_time = 2000000;
		Timer decay(300000);
		current_time += 29000;
		ShortLivedState s;
		s.has_corpses = true;
		zs::NpcCorpseRecord n;
		n.npc_type_id = 1;
		n.name        = "a_rat";
		n.decay_timer = zs::Settled(decay.SaveState());
		s.npc_corpses[1] = n;

		ShortLivedState back;
		std::string error;
		TEST_ASSERT_MSG(Load(Save(s), back, error), error.c_str());
		current_time = 70000000; // the loading process
		Timer loaded(0);
		loaded.LoadState(back.npc_corpses.at(1).decay_timer);
		TEST_ASSERT(loaded.Enabled());
		TEST_ASSERT_EQUALS(loaded.GetRemainingTime(), 271000u);
		current_time += 270999;
		TEST_ASSERT(!loaded.Check(false));
		current_time += 2;
		TEST_ASSERT(loaded.Check(false)); // Corpse::Process: the corpse goes now
	}

	void SettledTimersTest()
	{
		namespace zs = hs::zone_state;
		// A beacon's spell timer past due (the wave is due at its next Process) is written once as -1, so two saves a
		// second apart are the same bytes.
		current_time = 500000;
		Timer wave(2500);
		current_time += 6000;
		ShortLivedState s;
		s.has_short_lived = true;
		zs::BeaconRecord b;
		b.spell_timer = wave.SaveState();
		s.beacons[1] = b;
		const std::string first = Save(s);
		current_time += 1000;
		s.beacons[1].spell_timer = wave.SaveState();
		TEST_ASSERT(Save(s) == first);
		ShortLivedState back;
		std::string error;
		TEST_ASSERT(Load(first, back, error));
		TEST_ASSERT_EQUALS(back.beacons.at(1).spell_timer.remaining_ms, (int64) -1);
	}

	void PairingTest()
	{
		namespace zs = hs::zone_state;
		// Live: uid 10 (rat, entity 5), uid 11 (rat, entity 3), uid 12 (bat, entity 4), uid 0 key "" (entity 9).
		std::vector<zs::ShortLivedLive> live = {
			{10, 5, zs::NpcCorpseKey(1, "a_rat")},
			{11, 3, zs::NpcCorpseKey(1, "a_rat")},
			{12, 4, zs::NpcCorpseKey(2, "a_bat")},
			{0, 9, ""},
		};
		// Saved: uid 10 (the same boot: pairs by uid whatever its key), uid 20 (rat, entity 7), uid 21 (rat, entity 6),
		// uid 22 (wolf).
		std::vector<zs::ShortLivedSaved> saved = {
			{10, 5, zs::NpcCorpseKey(9, "changed")},
			{20, 7, zs::NpcCorpseKey(1, "a_rat")},
			{21, 6, zs::NpcCorpseKey(1, "a_rat")},
			{22, 8, zs::NpcCorpseKey(3, "a_wolf")},
		};
		const auto p = zs::PairShortLived(live, saved);
		// uid 10 by uid; the one rat left (uid 11, entity 3) with the saved rat of the lowest entity id (uid 21).
		TEST_ASSERT_EQUALS(p.pairs.size(), 2u);
		TEST_ASSERT((p.pairs[0] == std::pair<size_t, uint64>{0, 10}));
		TEST_ASSERT((p.pairs[1] == std::pair<size_t, uint64>{1, 21}));
		TEST_ASSERT((p.remove == std::vector<size_t>{2, 3}));
		TEST_ASSERT((p.create == std::vector<uint64>{20, 22}));

		// A uid match is never taken by a key match first: saved uid 30 (key k) is live uid 30's even though another
		// live entity of key k has a lower entity id.
		std::vector<zs::ShortLivedLive> live2 = {{31, 1, "k"}, {30, 2, "k"}};
		std::vector<zs::ShortLivedSaved> saved2 = {{30, 2, "k"}};
		const auto q = zs::PairShortLived(live2, saved2);
		TEST_ASSERT_EQUALS(q.pairs.size(), 1u);
		TEST_ASSERT((q.pairs[0] == std::pair<size_t, uint64>{1, 30}));
		TEST_ASSERT((q.remove == std::vector<size_t>{0}));

		// Aura keys: no owner here pairs by uid only; encounter keys are names.
		TEST_ASSERT(zs::AuraKey(0, 8468).empty());
		TEST_ASSERT(zs::AuraKey(5, 8468) != zs::AuraKey(6, 8468));
		std::vector<zs::ShortLivedLive> auras = {{40, 1, zs::AuraKey(0, 8468)}};
		std::vector<zs::ShortLivedSaved> saved_auras = {{41, 1, zs::AuraKey(0, 8468)}};
		const auto r = zs::PairShortLived(auras, saved_auras);
		TEST_ASSERT(r.pairs.empty());
		TEST_ASSERT_EQUALS(r.remove.size(), 1u);
		TEST_ASSERT_EQUALS(r.create.size(), 1u);
		std::vector<zs::ShortLivedLive> enc = {{50, 3, zs::EncounterKey("omm")}};
		std::vector<zs::ShortLivedSaved> saved_enc = {{60, 9, zs::EncounterKey("omm")}};
		const auto t = zs::PairShortLived(enc, saved_enc);
		TEST_ASSERT_EQUALS(t.pairs.size(), 1u);
		TEST_ASSERT_EQUALS(t.pairs[0].second, (uint64) 60);
	}

	void MalformedRefusedTest()
	{
		namespace zs = hs::zone_state;
		std::string error;
		ShortLivedState back;
		const auto refused = [&](uint16 section, uint32 kind, const zs::Fields &f, uint64 uid = 7) {
			zs::StateBuilder b;
			b.Add(section, uid, kind, f);
			std::string e;
			const std::string blob = b.Finish(TestHeader(), e);
			if (blob.empty()) {
				return false;
			}
			return !Load(blob, back, error);
		};
		// A player corpse without its corpse DB id, an aura without an owner, an encounter without a name.
		zs::PlayerCorpseRecord p;
		p.character_id = 5;
		TEST_ASSERT(refused(zs::kSectionCorpses, zs::kKindPlayerCorpse, zs::EncodePlayerCorpse(p)));
		zs::AuraStateRecord a;
		a.aura_spell_id = 1;
		TEST_ASSERT(refused(zs::kSectionTraps, zs::kKindAura, zs::EncodeAura(a)));
		zs::EncounterRecord e;
		e.entity_id = 3;
		TEST_ASSERT(refused(zs::kSectionTraps, zs::kKindEncounter, zs::EncodeEncounter(e)));
		// A field of the wrong wire type (the corpse name as a varint), a loot list of the wrong nested kind.
		zs::Fields bad;
		bad.Varint(zs::kTagNpcCorpseName, 5);
		TEST_ASSERT(refused(zs::kSectionCorpses, zs::kKindNpcCorpse, bad));
		zs::NestedList l;
		zs::Fields item;
		item.Varint(zs::kTagNpcLootItemItemId, 1);
		l.Add(zs::kKindCorpseEntityVariable, item);
		zs::Fields wrong_kind;
		wrong_kind.Nested(zs::kTagNpcCorpseLootItems, l);
		TEST_ASSERT(refused(zs::kSectionCorpses, zs::kKindNpcCorpse, wrong_kind));
		// A bad looter list.
		zs::Fields looters;
		looters.Bytes(zs::kTagNpcCorpseLooters, std::string("\x05\x00", 2));
		TEST_ASSERT(refused(zs::kSectionCorpses, zs::kKindNpcCorpse, looters));
		// An entity variable twice.
		zs::NestedList vars;
		zs::Fields v1;
		v1.Bytes(zs::kTagNpcEntityVariableName, "a").Bytes(zs::kTagNpcEntityVariableValue, "1");
		vars.Add(zs::kKindCorpseEntityVariable, v1).Add(zs::kKindCorpseEntityVariable, v1);
		zs::Fields twice;
		twice.Nested(zs::kTagNpcCorpseEntityVariables, vars);
		TEST_ASSERT(refused(zs::kSectionCorpses, zs::kKindNpcCorpse, twice));
		// Two player corpse records (two uids) naming the same corpse DB id.
		{
			zs::PlayerCorpseRecord pc;
			pc.corpse_db_id = 77;
			pc.character_id = 5;
			zs::StateBuilder b;
			b.Add(zs::kSectionCorpses, 11, zs::kKindPlayerCorpse, zs::EncodePlayerCorpse(pc));
			b.Add(zs::kSectionCorpses, 12, zs::kKindPlayerCorpse, zs::EncodePlayerCorpse(pc));
			std::string e;
			const std::string blob = b.Finish(TestHeader(), e);
			TEST_ASSERT_MSG(!blob.empty(), e.c_str());
			TEST_ASSERT(!Load(blob, back, error));
			TEST_ASSERT(error.find("twice") != std::string::npos);
			pc.corpse_db_id = 78;
			zs::StateBuilder b2;
			b2.Add(zs::kSectionCorpses, 11, zs::kKindPlayerCorpse, zs::EncodePlayerCorpse(pc));
			pc.corpse_db_id = 77;
			b2.Add(zs::kSectionCorpses, 12, zs::kKindPlayerCorpse, zs::EncodePlayerCorpse(pc));
			const std::string blob2 = b2.Finish(TestHeader(), e);
			TEST_ASSERT_MSG(Load(blob2, back, error), error.c_str());
			TEST_ASSERT_EQUALS(back.player_corpses.size(), size_t(2));
		}
		// A well-formed NPC corpse reads.
		zs::NpcCorpseRecord n;
		n.name = "a_rat";
		TEST_ASSERT(!refused(zs::kSectionCorpses, zs::kKindNpcCorpse, zs::EncodeNpcCorpse(n)));
	}

	void UnknownKindSkippedTest()
	{
		namespace zs = hs::zone_state;
		// A later build's corpse kind (section 9 kind 3) is skipped and named; a section 12 kind of another slice is
		// left to ReadZoneLevel, not named here.
		zs::StateBuilder b;
		zs::Fields f;
		f.Varint(1, 5);
		b.Add(zs::kSectionCorpses, 9, 3, f);
		b.Add(zs::kSectionTraps, 10, zs::kKindTrap, f);
		std::string error;
		const std::string blob = b.Finish(TestHeader(), error);
		TEST_ASSERT_MSG(!blob.empty(), error.c_str());
		ShortLivedState back;
		std::vector<std::string> skipped;
		TEST_ASSERT_MSG(Load(blob, back, error, &skipped), error.c_str());
		TEST_ASSERT_EQUALS(skipped.size(), 1u);
		TEST_ASSERT(skipped[0].find("corpses") != std::string::npos);
		TEST_ASSERT(back.npc_corpses.empty() && back.beacons.empty());
	}

	void SizesTest()
	{
		namespace zs = hs::zone_state;
		const ShortLivedState s = Sample();
		const size_t npc    = zs::EncodeNpcCorpse(s.npc_corpses.begin()->second).bytes().size();
		const size_t player = zs::EncodePlayerCorpse(s.player_corpses.begin()->second).bytes().size();
		const size_t beacon = zs::EncodeBeacon(s.beacons.begin()->second).bytes().size();
		const size_t aura   = zs::EncodeAura(s.auras.begin()->second).bytes().size();
		std::cout << "\n  S5-6 record sizes: NPC corpse (2 loot items, 2 variables, looters, a looter) " << npc
			<< " bytes, player corpse " << player << ", beacon " << beacon << ", aura (2 targets) " << aura << "\n";
		TEST_ASSERT(npc < 300);
		TEST_ASSERT(player < 200);
		TEST_ASSERT(beacon < 100);
		TEST_ASSERT(aura < 200);
	}
};
