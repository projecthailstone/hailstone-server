#pragma once

// NPC combat and AI state (common/zone_state/npc_ai_records.h, docs/server/zone-state.md 3.2, 5.2, 16.4; slice
// S5-4): buffs with their casters and the retired spell records they read (section 2), hate lists with the character
// ids of players on them and feign memory, and the AI record (timers, special ability and proc limit timers, AI
// spells' next casts, can-move and don't-buff times, a cast in progress, waypoints, roambox, flee and fear, the
// movement goal). NPCs cannot be built in a unit test: the tests run the records, the reference resolution
// (ResolveRef, PlanHateList), the retired-record adoption (RetiredSpells::Adopt) and the timers the zone code uses.

#include "common/retired_spells.h"
#include "common/spdat.h"
#include "common/timer.h"
#include "common/zone_state/format.h"
#include "common/zone_state/npc_ai_records.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"

#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

class ZoneStateNpcAiTest : public Test::Suite {
public:
	ZoneStateNpcAiTest()
	{
		TEST_ADD(ZoneStateNpcAiTest::RecordsRoundTripTest);
		TEST_ADD(ZoneStateNpcAiTest::DefaultsLeftOutTest);
		TEST_ADD(ZoneStateNpcAiTest::HateResolvesPlaceholderTest);
		TEST_ADD(ZoneStateNpcAiTest::RetiredRecordKeptTest);
		TEST_ADD(ZoneStateNpcAiTest::CastFinishesAfterLoadTest);
		TEST_ADD(ZoneStateNpcAiTest::DeadlinesTest);
		TEST_ADD(ZoneStateNpcAiTest::MalformedRefusedTest);
		TEST_ADD(ZoneStateNpcAiTest::UnknownTimerSkippedTest);
		TEST_ADD(ZoneStateNpcAiTest::SizesTest);
		TEST_ADD(ZoneStateNpcAiTest::IdleDefaultsTest);
		TEST_ADD(ZoneStateNpcAiTest::SettledTimersTest);
		TEST_ADD(ZoneStateNpcAiTest::MissingSectionsTest);
	}

private:
	using NpcCombatState = hs::zone_state::NpcCombatState;
	using TimerState     = hs::zone_state::TimerState;

	static hs::zone_state::Header TestHeader()
	{
		hs::zone_state::Header h;
		h.zone_id = 2;
		h.seq     = 4242;
		return h;
	}

	static std::string Save(const NpcCombatState &s)
	{
		hs::zone_state::StateBuilder b;
		hs::zone_state::AddNpcCombat(b, s);
		std::string error;
		const std::string blob = b.Finish(TestHeader(), error);
		if (blob.empty()) {
			throw std::runtime_error("save: " + error);
		}
		return blob;
	}

	static bool Load(const std::string &blob, NpcCombatState &out, std::string &error)
	{
		hs::zone_state::Blob parsed;
		if (!hs::zone_state::ParseBlob(blob, parsed, error)) {
			return false;
		}
		std::vector<std::string> skipped;
		return hs::zone_state::ReadNpcCombat(parsed, out, skipped, error);
	}

	static SPDat_Spell_Struct Spell(int32 id, int32 hp)
	{
		SPDat_Spell_Struct r;
		std::memset(&r, 0, sizeof(r));
		r.id = id;
		std::strncpy(r.name, "Talisman of the Test", sizeof(r.name) - 1);
		r.effect_id[0]  = SpellEffect::TotalHP; // a max-HP buff
		r.base_value[0] = hp;
		return r;
	}

	static hs::zone_state::RetiredSpellRecord RetiredOf(int32 id, const SPDat_Spell_Struct &rec)
	{
		hs::zone_state::RetiredSpellRecord r;
		r.spell_id = id;
		r.layout   = 0x1234;
		r.record.assign(reinterpret_cast<const char *>(&rec), sizeof(rec));
		return r;
	}

	// An engaged NPC: two players and a pet hate it, three buffs on it (one cast with spell data since changed), it
	// is casting at a player, with timers, proc limits, AI spells, waypoints, a roambox and a movement goal.
	static NpcCombatState Engaged()
	{
		namespace zs = hs::zone_state;
		NpcCombatState s;
		s.has_buffs = s.has_hate = s.has_ai = true;
		const uint64 npc = (uint64(7) << 32) | 10;

		const auto rr = RetiredOf(1234, Spell(1234, 500));
		const uint64 hash = zs::RetiredHash(rr.record);
		s.retired[hash] = rr;

		zs::BuffsRecord br;
		zs::BuffRecord b;
		b.slot = 0; b.spell_id = 1234; b.caster_level = 60;
		b.caster = zs::MobRef{301, (uint64(7) << 32) | 301, 77};
		b.caster_name = "Gmtest"; b.tics_remaining = 40; b.initial_duration = 60; b.client = true;
		b.retired_hash = hash;
		br.buffs.push_back(b);
		zs::BuffRecord d;
		d.slot = 3; d.spell_id = 1100; d.caster_level = 55; d.caster = zs::MobRef{302, (uint64(7) << 32) | 302, 78};
		d.caster_name = "Druid"; d.tics_remaining = 5; d.initial_duration = 10; d.counters = 4; d.client = true;
		d.caston_x = -100; d.caston_y = 200; d.caston_z = -3; d.virus_spread_time = 12;
		br.buffs.push_back(d);
		zs::BuffRecord r;
		r.slot = 7; r.spell_id = 278; r.caster_level = 50; r.melee_rune = 900; r.root_break_chance = -5;
		r.instrument_mod = 10; r.persistent = true;
		br.buffs.push_back(r);
		br.tic_timer = Timer::DefaultState(6000);
		br.tic_timer.remaining_ms = 2500;
		s.buffs[npc] = br;

		zs::HateRecord hr;
		hr.entries.push_back(zs::HateEntryRecord{zs::MobRef{301, (uint64(7) << 32) | 301, 77}, 1500, 4200, false, 0, 300});
		hr.entries.push_back(zs::HateEntryRecord{zs::MobRef{302, (uint64(7) << 32) | 302, 78}, 0, 900, true, 2, 4100});
		hr.entries.push_back(zs::HateEntryRecord{zs::MobRef{350, (uint64(7) << 32) | 350, 0}, 250, 250, false, -1, 0});
		hr.feign_memory = {79, 80};
		s.hate[npc] = hr;

		zs::AiRecord a;
		a.target = zs::MobRef{301, (uint64(7) << 32) | 301, 77};
		TimerState attack = Timer::DefaultState(2000);
		attack.period_ms = 1500; attack.set_at_trigger_ms = 1500; attack.remaining_ms = -40; // due, not yet checked
		a.timers[zs::kAiTimerAttack] = attack;
		TimerState spellend = Timer::DefaultState(3000);
		spellend.remaining_ms = 1250;
		a.timers[zs::kAiTimerSpellEnd] = spellend;
		TimerState class_attack = Timer::DefaultState(10000);
		class_attack.remaining_ms = 8000;
		a.timers[zs::kAiTimerNpcClassAttack] = class_attack;
		a.ability_timers[1] = Timer::DefaultState(6000);   // summon's cooldown
		a.ability_timers[2] = hs::zone_state::DisabledTimer(0);
		a.proc_limits.push_back(zs::ProcLimitRecord{1, 0, 5500, Timer::DefaultState(4000)});
		a.ai_spells.push_back(zs::AiSpellRecord{0, 1100, 12000});
		a.ai_spells.push_back(zs::AiSpellRecord{3, 278, -800});
		zs::CastRecord c;
		c.spell_id = 1100; c.target = zs::MobRef{301, (uint64(7) << 32) | 301, 77}; c.slot = 10; c.mana = 120;
		c.inventory_slot = 0; c.resist_adjust = -20; c.checks = true; c.x = 10.5f; c.y = -20.25f; c.z = 3.0f;
		c.ai_index = 0;
		a.cast = c;
		a.can_move_ms = 900; a.dont_buff_ms = 1500; a.dont_cure_ms = 20;
		a.follow = zs::MobRef{350, (uint64(7) << 32) | 350, 0}; a.follow_dist = 100; a.follow_run = true;
		a.grid = 12; a.cur_wp = 3; a.cur_wp_pause = 15; a.max_wp = 8; a.save_wp = 2; a.wander_type = 2; a.pause_type = 1;
		a.patrol = 1; a.roamer = true; a.waypoint_x = 1.5f; a.waypoint_y = 2.5f; a.waypoint_z = -3.5f; a.waypoint_heading = 128.0f;
		a.guard_own = true; a.guard_x = 100.0f; a.guard_y = 200.0f; a.guard_z = 3.0f; a.guard_heading = 64.0f; a.guard_anim = 1;
		a.distracted = true; a.roambox_distance = 50.0f; a.roambox_min_x = -10.0f; a.roambox_max_x = 10.0f;
		a.roambox_min_y = -20.0f; a.roambox_max_y = 20.0f; a.roambox_delay = 2500; a.roambox_min_delay = 1000;
		a.flee_mode = true; a.fleeing = true; a.fear_x = 5.0f; a.fear_y = 6.0f; a.fear_z = 7.0f;
		a.nav = zs::NavGoal{100.25, -200.5, 3.125, 0.0};
		a.combat_event = true; a.stunned = true; a.assist_cap = 2; a.primary_aggro = true;
		s.ai[npc] = a;
		return s;
	}

	// The whole state survives bytes -> state -> bytes, byte for byte (rule 5), and the state comes back equal.
	void RecordsRoundTripTest()
	{
		const NpcCombatState s = Engaged();
		const std::string a = Save(s);
		NpcCombatState back;
		std::string error;
		TEST_ASSERT_MSG(Load(a, back, error), error.c_str());
		TEST_ASSERT(back.buffs == s.buffs);
		TEST_ASSERT(back.hate == s.hate);
		TEST_ASSERT(back.ai == s.ai);
		TEST_ASSERT(back.retired == s.retired);
		TEST_ASSERT(back == s);
		TEST_ASSERT(Save(back) == a);

		// the sections are the design's (5.2): content 2, buffs 6, hate 7, ai 8, records under the NPC's uid
		hs::zone_state::Blob blob;
		TEST_ASSERT(hs::zone_state::ParseBlob(a, blob, error));
		std::vector<uint16> ids;
		for (const auto &sec : blob.sections) {
			ids.push_back(sec.id);
		}
		TEST_ASSERT(ids == (std::vector<uint16>{2, 6, 7, 8}));
		TEST_ASSERT_EQUALS(blob.header.record_count, 4u);
	}

	// Rule 4: an idle NPC writes no combat record at all; only what differs from a default is written.
	void DefaultsLeftOutTest()
	{
		namespace zs = hs::zone_state;
		TEST_ASSERT(zs::EncodeAi(zs::AiRecord{}).empty());
		TEST_ASSERT(zs::EncodeHate(zs::HateRecord{}).empty());
		TEST_ASSERT(zs::EncodeBuffs(zs::BuffsRecord{}).empty());

		NpcCombatState s;
		s.ai[1]    = zs::AiRecord{};
		s.hate[1]  = zs::HateRecord{};
		s.buffs[1] = zs::BuffsRecord{};
		zs::StateBuilder b;
		zs::AddNpcCombat(b, s);
		TEST_ASSERT_EQUALS(b.count(), 0u);

		// an NPC whose only difference is its attack speed writes one small AI record
		zs::AiRecord a;
		TimerState attack = zs::AiTimerDefault(zs::kAiTimerAttack);
		attack.period_ms = 3000;
		attack.set_at_trigger_ms = 3000;
		attack.remaining_ms = 1200;
		a.timers[zs::kAiTimerAttack] = attack;
		const size_t bytes = zs::EncodeAi(a).bytes().size();
		TEST_ASSERT(bytes > 0 && bytes < 24);

		// a timer at its default is not written by the zone (gather filters it); the default table covers every id
		for (uint32 id = 1; id <= zs::kAiTimerLast; ++id) {
			TEST_ASSERT(std::string(zs::AiTimerName(id)) != "?");
		}
	}

	// A hate list naming a player who is now a placeholder (S5-15: another uid, another entity id, the same character)
	// resolves to it; an NPC found by its uid keeps its place; a pet that did not come back is dropped; a second entry
	// for one mob is dropped. The saved order is kept.
	void HateResolvesPlaceholderTest()
	{
		namespace zs = hs::zone_state;
		const uint64 old_era = uint64(7) << 32;
		zs::HateRecord hr;
		hr.entries.push_back(zs::HateEntryRecord{zs::MobRef{301, old_era | 301, 77}, 10, 400, false, 0, 0}); // player
		hr.entries.push_back(zs::HateEntryRecord{zs::MobRef{20, old_era | 20, 0}, 0, 300, false, 0, 0});     // an NPC
		hr.entries.push_back(zs::HateEntryRecord{zs::MobRef{350, old_era | 350, 0}, 0, 200, false, 0, 0});   // a pet
		hr.entries.push_back(zs::HateEntryRecord{zs::MobRef{0, 0, 77}, 0, 100, false, 0, 0});                // twice

		zs::MobLookup look;
		look.by_uid = [&](uint64 uid) -> uint16 { return uid == (old_era | 20) ? 25 : 0; }; // the NPC kept its uid
		look.by_character = [](uint32 cid) -> uint16 { return cid == 77 ? 412 : 0; };        // the placeholder

		std::vector<zs::HateEntryRecord> dropped;
		const auto planned = zs::PlanHateList(hr, look, dropped);
		TEST_ASSERT_EQUALS(planned.size(), (size_t) 2);
		TEST_ASSERT_EQUALS(planned[0].entity_id, (uint16) 412);
		TEST_ASSERT(planned[0].found == zs::RefFound::kByCharacter);
		TEST_ASSERT_EQUALS(planned[0].entry.hate, (int64) 400);
		TEST_ASSERT_EQUALS(planned[1].entity_id, (uint16) 25);
		TEST_ASSERT(planned[1].found == zs::RefFound::kByUid);
		TEST_ASSERT_EQUALS(dropped.size(), (size_t) 2);
		TEST_ASSERT_EQUALS(dropped[0].who.entity_id, (uint16) 350);
		TEST_ASSERT_EQUALS(dropped[1].who.character_id, 77u);

		// the uid wins over the character id (the same process: the player is still the same entity)
		look.by_uid = [&](uint64 uid) -> uint16 { return uid == (old_era | 301) ? 301 : 0; };
		uint16 id = 0;
		TEST_ASSERT(zs::ResolveRef(hr.entries[0].who, look, id) == zs::RefFound::kByUid);
		TEST_ASSERT_EQUALS(id, (uint16) 301);
		TEST_ASSERT(zs::ResolveRef(zs::MobRef{}, look, id) == zs::RefFound::kNone);
		TEST_ASSERT_EQUALS(id, (uint16) 0);
	}

	// A buff at an older spell version keeps its record: the writer's retired record travels in section 2 under its
	// hash, and the loader (another process: other generations, other buffs) adopts it so the buff reads exactly that
	// record, while its own buffs keep reading theirs. A second adoption of the same bytes (a load of the zone's own
	// state) reuses it; a later registry swap in the loader leaves the adopted buff on its record.
	void RetiredRecordKeptTest()
	{
		namespace zs = hs::zone_state;
		using Retired = hs::content::RetiredSpells;

		// The writer: spell 900 was hp 10 when the buff landed, the registry changed it to hp 50 since.
		Retired writer;
		std::vector<std::pair<int32, uint32>> wbuffs{{900, 0}};
		std::map<int32, SPDat_Spell_Struct> served{{900, Spell(900, 10)}};
		const auto each = [](std::vector<std::pair<int32, uint32>> &v) {
			return Retired::EachBuff([&v](const Retired::BuffVisitor &visit) {
				for (auto &b : v) {
					visit(b.first, b.second);
				}
			});
		};
		std::map<int32, SPDat_Spell_Struct> old = served;
		served[900] = Spell(900, 50);
		writer.Swap({900}, false, [&old](int32 id) -> const SPDat_Spell_Struct & { return old.at(id); }, each(wbuffs));
		const SPDat_Spell_Struct *kept = writer.Find(900, wbuffs[0].second);
		TEST_ASSERT(kept != nullptr);
		TEST_ASSERT_EQUALS(kept->base_value[0], 10);

		// Gathered (as ZoneAccess::NpcCombatOf does) and through bytes.
		NpcCombatState s;
		s.has_buffs = s.has_hate = s.has_ai = true;
		zs::RetiredSpellRecord rr;
		rr.spell_id = 900;
		rr.layout   = 0xABCD;
		rr.record.assign(reinterpret_cast<const char *>(kept), sizeof(*kept));
		const uint64 hash = zs::RetiredHash(rr.record);
		s.retired[hash] = rr;
		zs::BuffsRecord br;
		zs::BuffRecord b;
		b.spell_id     = 900;
		b.retired_hash = hash;
		br.buffs.push_back(b);
		s.buffs[5] = br;
		NpcCombatState back;
		std::string error;
		TEST_ASSERT_MSG(Load(Save(s), back, error), error.c_str());
		TEST_ASSERT(back == s);

		// The loader: its own buffs on spell 900 (one pinned at generation 1, one current), after a swap of its own.
		Retired loader;
		std::vector<std::pair<int32, uint32>> lbuffs{{900, 0}};
		std::map<int32, SPDat_Spell_Struct> lold{{900, Spell(900, 70)}};
		loader.Swap({900}, false, [&lold](int32 id) -> const SPDat_Spell_Struct & { return lold.at(id); }, each(lbuffs));
		lbuffs.push_back({900, 0});
		TEST_ASSERT_EQUALS(lbuffs[0].second, 1u);

		SPDat_Spell_Struct rec;
		std::memcpy(&rec, back.retired.at(hash).record.data(), sizeof(rec));
		const uint32 v = loader.Adopt(900, rec);
		TEST_ASSERT(v != 0);
		const SPDat_Spell_Struct *read = loader.Find(900, v);
		TEST_ASSERT(read != nullptr);
		TEST_ASSERT(std::memcmp(read, kept, sizeof(SPDat_Spell_Struct)) == 0);
		TEST_ASSERT_EQUALS(read->base_value[0], 10);
		// the loader's own buffs read what they read before
		TEST_ASSERT_EQUALS(loader.Find(900, lbuffs[0].second)->base_value[0], 70);
		TEST_ASSERT(loader.Find(900, lbuffs[1].second) == nullptr);
		// the same bytes again: the same version
		TEST_ASSERT_EQUALS(loader.Adopt(900, rec), v);
		// a later swap: the adopted buff stays on its record, the current buff is pinned and kept as it is
		lbuffs.push_back({900, v});
		std::map<int32, SPDat_Spell_Struct> lold2{{900, Spell(900, 90)}};
		loader.Swap({900}, false, [&lold2](int32 id) -> const SPDat_Spell_Struct & { return lold2.at(id); }, each(lbuffs));
		TEST_ASSERT_EQUALS(loader.Find(900, v)->base_value[0], 10);
		TEST_ASSERT_EQUALS(loader.Find(900, lbuffs[1].second)->base_value[0], 90);
		TEST_ASSERT_EQUALS(loader.Find(900, lbuffs[0].second)->base_value[0], 70);
		// a sweep keeps what buffs read
		loader.Sweep(each(lbuffs));
		TEST_ASSERT_EQUALS(loader.Find(900, v)->base_value[0], 10);
	}

	// A cast in progress finishes after a load: the cast record and the spell end timer come back, the timer counts the
	// time left against the loading process's clock, and the cast's target (a player, another entity id there) is
	// found by character id.
	void CastFinishesAfterLoadTest()
	{
		namespace zs = hs::zone_state;
		current_time = 100000;
		Timer spellend(0);
		spellend.Start(3000); // a 3 s cast
		current_time += 1800;

		zs::NpcCombatState s;
		zs::AiRecord a;
		zs::CastRecord c;
		c.spell_id = 1100;
		c.target   = zs::MobRef{301, (uint64(7) << 32) | 301, 77};
		c.mana     = 120;
		c.checks   = true;
		a.cast     = c;
		a.timers[zs::kAiTimerSpellEnd] = spellend.SaveState();
		s.ai[9] = a;

		zs::NpcCombatState back;
		std::string error;
		TEST_ASSERT_MSG(Load(Save(s), back, error), error.c_str());
		const zs::AiRecord &l = back.ai.at(9);
		TEST_ASSERT(l.cast.has_value());
		TEST_ASSERT_EQUALS(l.cast->spell_id, 1100);
		TEST_ASSERT(l.cast->checks);

		current_time = 9000000; // the loading process
		Timer loaded(0);
		loaded.LoadState(l.timers.at(zs::kAiTimerSpellEnd));
		TEST_ASSERT(loaded.Enabled());
		TEST_ASSERT_EQUALS(loaded.GetRemainingTime(), 1200u);
		current_time += 1199;
		TEST_ASSERT(!loaded.Check(false));
		current_time += 2;
		TEST_ASSERT(loaded.Check(false)); // Mob::SpellProcess finishes the cast now

		zs::MobLookup look;
		look.by_uid       = [](uint64) -> uint16 { return 0; };
		look.by_character = [](uint32 cid) -> uint16 { return cid == 77 ? 412 : 0; };
		uint16 id = 0;
		TEST_ASSERT(zs::ResolveRef(l.cast->target, look, id) == zs::RefFound::kByCharacter);
		TEST_ASSERT_EQUALS(id, (uint16) 412);
	}

	// Process-clock deadlines (can-move, don't-buff, AI spells' next casts) travel as remaining ms (rule 2); an absent
	// one stays absent; an AI spell deadline a little in the past is carried as negative.
	void DeadlinesTest()
	{
		namespace zs = hs::zone_state;
		zs::NpcCombatState s;
		zs::AiRecord a;
		a.can_move_ms  = 700;
		a.dont_heal_ms = 1;
		a.ai_spells.push_back(zs::AiSpellRecord{2, 55, 4000});
		a.ai_spells.push_back(zs::AiSpellRecord{4, 56, -1500});
		s.ai[3] = a;
		zs::NpcCombatState back;
		std::string error;
		TEST_ASSERT_MSG(Load(Save(s), back, error), error.c_str());
		const zs::AiRecord &l = back.ai.at(3);
		TEST_ASSERT(l.can_move_ms == std::optional<int32>(700));
		TEST_ASSERT(l.dont_heal_ms == std::optional<int32>(1));
		TEST_ASSERT(!l.dont_buff_ms.has_value());
		TEST_ASSERT_EQUALS(l.ai_spells[0].remaining_ms, 4000);
		TEST_ASSERT_EQUALS(l.ai_spells[1].remaining_ms, -1500); // passed, within kAiSpellPastMs: still carried
		TEST_ASSERT(-1500 > -hs::zone_state::kAiSpellPastMs);
	}

	// Malformed records are refused: a buff naming a retired record the state does not hold, a retired record whose
	// hash is not its bytes', a timer twice, two casts, a field of the wrong wire type, an id list not ascending.
	void MalformedRefusedTest()
	{
		namespace zs = hs::zone_state;
		std::string error;
		const auto refused = [&](uint16 section, uint64 uid, uint32 kind, const zs::Fields &f) {
			zs::StateBuilder b;
			b.Add(section, uid, kind, f);
			const std::string blob = b.Finish(TestHeader(), error);
			NpcCombatState out;
			error.clear();
			return !blob.empty() && !Load(blob, out, error) && !error.empty();
		};

		{ // a buff naming a retired record that is not there
			zs::BuffsRecord br;
			zs::BuffRecord b;
			b.spell_id = 5;
			b.retired_hash = 99;
			br.buffs.push_back(b);
			TEST_ASSERT(refused(zs::kSectionBuffs, 1, zs::kKindBuffs, zs::EncodeBuffs(br)));
		}
		{ // a retired record whose hash is not its bytes'
			zs::NestedList l;
			zs::Fields e;
			e.Varint(zs::kTagRetiredSpellSpellId, 5).Fixed64(zs::kTagRetiredSpellHash, 1234)
				.Fixed64(zs::kTagRetiredSpellLayout, 1).Bytes(zs::kTagRetiredSpellRecord, "abc");
			l.Add(zs::kKindRetiredSpell, e);
			zs::Fields f;
			f.Nested(zs::kTagContentRetiredSpells, l);
			TEST_ASSERT(refused(zs::kSectionContent, 0, zs::kKindContent, f));
		}
		{ // a timer twice
			zs::NestedList l;
			for (int i = 0; i < 2; ++i) {
				zs::Fields e;
				e.Varint(zs::kTagAiTimerId, zs::kAiTimerAttack);
				l.Add(zs::kKindAiTimer, e);
			}
			zs::Fields f;
			f.Nested(zs::kTagAiTimers, l);
			TEST_ASSERT(refused(zs::kSectionAi, 1, zs::kKindAi, f));
		}
		{ // two casts
			zs::NestedList l;
			for (int i = 0; i < 2; ++i) {
				zs::Fields e;
				e.Sint(zs::kTagAiCastSpellId, 10 + i);
				l.Add(zs::kKindAiCast, e);
			}
			zs::Fields f;
			f.Nested(zs::kTagAiCast, l);
			TEST_ASSERT(refused(zs::kSectionAi, 1, zs::kKindAi, f));
		}
		{ // the wrong wire type (the grid is a zigzag varint)
			zs::Fields f;
			f.Bytes(zs::kTagAiGrid, "x");
			TEST_ASSERT(refused(zs::kSectionAi, 1, zs::kKindAi, f));
		}
		{ // feign memory not ascending (a zero delta after the first)
			std::string packed;
			zs::PutVarint(packed, 5);
			zs::PutVarint(packed, 0);
			zs::Fields f;
			f.Bytes(zs::kTagHateFeignMemory, packed);
			TEST_ASSERT(refused(zs::kSectionHate, 1, zs::kKindHate, f));
		}
		{ // a hate entry list holding a record of another kind
			zs::NestedList l;
			zs::Fields e;
			e.Varint(1, 1);
			l.Add(zs::kKindBuff + 1, e);
			zs::Fields f;
			f.Nested(zs::kTagHateEntries, l);
			TEST_ASSERT(refused(zs::kSectionHate, 1, zs::kKindHate, f));
		}
	}

	// An AI timer id this build does not know (a newer build's, a minor bump) is skipped, not refused; an unknown record
	// kind in the three sections is skipped and named.
	void UnknownTimerSkippedTest()
	{
		namespace zs = hs::zone_state;
		zs::NestedList l;
		zs::Fields e;
		e.Varint(zs::kTagAiTimerId, zs::kAiTimerLast + 7);
		l.Add(zs::kKindAiTimer, e);
		zs::Fields enraged; // a timer no longer carried: read and left out
		enraged.Varint(zs::kTagAiTimerId, zs::kAiTimerNpcEnraged);
		l.Add(zs::kKindAiTimer, enraged);
		zs::Fields f;
		f.Nested(zs::kTagAiTimers, l).Sint(zs::kTagAiGrid, 4);
		zs::StateBuilder b;
		b.Add(zs::kSectionAi, 1, zs::kKindAi, f);
		zs::Fields g;
		g.Varint(1, 1);
		b.Add(zs::kSectionHate, 2, 9, g);
		std::string error;
		const std::string blob = b.Finish(TestHeader(), error);
		zs::Blob parsed;
		TEST_ASSERT(zs::ParseBlob(blob, parsed, error));
		NpcCombatState out;
		std::vector<std::string> skipped;
		TEST_ASSERT_MSG(zs::ReadNpcCombat(parsed, out, skipped, error), error.c_str());
		TEST_ASSERT(out.ai.at(1).timers.empty());
		TEST_ASSERT_EQUALS(out.ai.at(1).grid, 4);
		TEST_ASSERT_EQUALS(skipped.size(), (size_t) 1);
		TEST_ASSERT(out.hate.empty());
	}

	// Sizes for zone-state.md 5.5: an engaged raid NPC (40 haters, 10 buffs, a cast, AI state).
	void SizesTest()
	{
		namespace zs = hs::zone_state;
		NpcCombatState s;
		const uint64 npc = (uint64(7) << 32) | 10;
		zs::BuffsRecord br;
		for (uint32 i = 0; i < 10; ++i) {
			zs::BuffRecord b;
			b.slot = i;
			b.spell_id = 1000 + int32(i) * 37;
			b.caster_level = 65;
			b.caster = zs::MobRef{uint16(300 + i), (uint64(7) << 32) | (300 + i), 1000 + i};
			b.caster_name = "Raider" + std::to_string(i);
			b.tics_remaining = 30 + int32(i);
			b.initial_duration = 60;
			b.client = true;
			br.buffs.push_back(b);
		}
		br.tic_timer.remaining_ms = 3100;
		s.buffs[npc] = br;
		zs::HateRecord hr;
		for (uint32 i = 0; i < 40; ++i) {
			hr.entries.push_back(zs::HateEntryRecord{zs::MobRef{uint16(300 + i), (uint64(7) << 32) | (300 + i), 1000 + i},
				int64(i) * 1500, int64(i) * 2200 + 17, false, 0, i * 97});
		}
		s.hate[npc] = hr;
		zs::AiRecord a = Engaged().ai.begin()->second;
		s.ai[npc] = a;
		const size_t buffs = zs::EncodeBuffs(br).bytes().size();
		const size_t hate  = zs::EncodeHate(hr).bytes().size();
		const size_t ai    = zs::EncodeAi(a).bytes().size();
		std::cout << "  S5-4 sizes: engaged raid NPC buffs (10) " << buffs << " bytes, hate (40) " << hate
			<< " bytes, ai " << ai << " bytes, total " << (buffs + hate + ai) << std::endl;
		TEST_ASSERT(buffs + hate + ai < 2500);
	}
	// The AI record's defaults are an NPC's state once NPC::NPC ran (AI_Init, AI_Start): follow distance 100 and run
	// (Mob::Mob), the roambox as AI_Init leaves it (all 0, delays 2500), the fear point unset, standing at its guard
	// point (guard_own false). Such an NPC writes no AI field. A guard point away from the NPC is written, and a guard
	// point of 0,0,0,0 (cleared) is still told from "at the NPC's position". A cast that is not an AI spell carries
	// kCastNotAiSpell through bytes.
	void IdleDefaultsTest()
	{
		namespace zs = hs::zone_state;
		zs::AiRecord a;
		TEST_ASSERT_EQUALS(a.follow_dist, 100u);
		TEST_ASSERT(a.follow_run);
		TEST_ASSERT_EQUALS(a.roambox_delay, 2500u);
		TEST_ASSERT_EQUALS(a.roambox_min_delay, 2500u);
		TEST_ASSERT_EQUALS(a.roambox_distance, 0.0f);
		TEST_ASSERT_EQUALS(a.fear_x, -999999.0f);
		TEST_ASSERT(!a.guard_own);
		TEST_ASSERT(zs::EncodeAi(a).empty());

		// guard fields are not written (nor read) while guard_own is false
		a.guard_x = 5.0f;
		TEST_ASSERT(zs::EncodeAi(a).empty());

		NpcCombatState s;
		s.has_ai = true;
		zs::AiRecord cleared;
		cleared.guard_own = true; // SaveGuardSpot(true): 0,0,0,0
		s.ai[1] = cleared;
		zs::AiRecord away;
		away.guard_own = true;
		away.guard_x = 10.0f; away.guard_y = -4.0f; away.guard_z = 2.5f; away.guard_heading = 0.0001f;
		s.ai[2] = away;
		zs::AiRecord quest_cast;
		zs::CastRecord c;
		c.spell_id = 278;
		c.ai_index = zs::kCastNotAiSpell;
		quest_cast.cast = c;
		s.ai[3] = quest_cast;
		NpcCombatState back;
		std::string error;
		TEST_ASSERT_MSG(Load(Save(s), back, error), error.c_str());
		TEST_ASSERT(back.ai.at(1).guard_own);
		TEST_ASSERT_EQUALS(back.ai.at(1).guard_x, 0.0f);
		TEST_ASSERT(back.ai.at(2) == away);
		TEST_ASSERT_EQUALS(back.ai.at(3).cast->ai_index, zs::kCastNotAiSpell);
		TEST_ASSERT(back.ai == s.ai);
	}

	// A timer only checked in a fight goes on falling past due between saves; carried Settled, every overdue
	// remaining_ms of a non-accurate timer is one state (-1), so two saves a second apart are byte-equal, and a load of
	// it fires at the next check as the live timer would. An accurate timer keeps its lateness (it catches up).
	void SettledTimersTest()
	{
		namespace zs = hs::zone_state;
		current_time = 500000;
		Timer attacked(12000); // NPC::NPC: attacked_timer(CombatEventTimer_expire), never checked outside a fight
		current_time += 20000;
		const TimerState first = zs::Settled(attacked.SaveState());
		current_time += 1000;
		const TimerState second = zs::Settled(attacked.SaveState());
		TEST_ASSERT_EQUALS(first.remaining_ms, (int64) -1);
		TEST_ASSERT(first == second);
		NpcCombatState a, b;
		zs::AiRecord r;
		r.timers[zs::kAiTimerNpcAttacked] = first;
		a.ai[1] = r;
		r.timers[zs::kAiTimerNpcAttacked] = second;
		b.ai[1] = r;
		TEST_ASSERT(Save(a) == Save(b));

		Timer loaded(0);
		current_time = 42;
		loaded.LoadState(first);
		TEST_ASSERT(loaded.Check(false)); // due now, as the live timer was

		// not yet due, disabled, accurate: unchanged
		Timer running(3000);
		TEST_ASSERT(zs::Settled(running.SaveState()) == running.SaveState());
		Timer off(0);
		TEST_ASSERT(zs::Settled(off.SaveState()) == off.SaveState());
		Timer accurate(1000, true);
		current_time += 2500;
		TEST_ASSERT_EQUALS(zs::Settled(accurate.SaveState()).remaining_ms, (int64) -1500);

		// the enrage poll is not carried; every other id is
		for (uint32 id = 1; id <= zs::kAiTimerLast; ++id) {
			TEST_ASSERT(zs::AiTimerCarried(id) == (id != zs::kAiTimerNpcEnraged));
		}
		TEST_ASSERT(!zs::AiTimerCarried(0));
		TEST_ASSERT(!zs::AiTimerCarried(zs::kAiTimerLast + 1));
	}

	// A state that speaks for sections 6, 7 and 8 writes them even with no record (an empty section: "none"), and a
	// reader sees it (has_*); a state from before S5-4 has none of the three, and a reader's has_* stay false, so a load
	// leaves the NPCs' own buffs, hate and AI alone (rule 4) instead of clearing them to defaults.
	void MissingSectionsTest()
	{
		namespace zs = hs::zone_state;
		NpcCombatState stated;
		stated.has_buffs = stated.has_hate = stated.has_ai = true;
		const std::string a = Save(stated);
		zs::Blob blob;
		std::string error;
		TEST_ASSERT(zs::ParseBlob(a, blob, error));
		std::vector<uint16> ids;
		for (const auto &sec : blob.sections) {
			ids.push_back(sec.id);
			TEST_ASSERT(sec.records.empty());
		}
		TEST_ASSERT(ids == (std::vector<uint16>{6, 7, 8}));
		TEST_ASSERT_EQUALS(blob.header.record_count, 0u);
		NpcCombatState back;
		TEST_ASSERT_MSG(Load(a, back, error), error.c_str());
		TEST_ASSERT(back.has_buffs && back.has_hate && back.has_ai);
		TEST_ASSERT(back == stated);
		TEST_ASSERT(Save(back) == a);

		// a wave-3 (S5-3) state: no section 6, 7 or 8
		zs::StateBuilder old;
		zs::Fields f;
		f.Varint(zs::kTagNpcNpcTypeId, 1234);
		old.Add(zs::kSectionNpcs, 5, zs::kKindNpc, f);
		const std::string legacy = old.Finish(TestHeader(), error);
		TEST_ASSERT(!legacy.empty());
		NpcCombatState none;
		TEST_ASSERT_MSG(Load(legacy, none, error), error.c_str());
		TEST_ASSERT(!none.has_buffs && !none.has_hate && !none.has_ai);
		TEST_ASSERT(none.ai.empty() && none.hate.empty() && none.buffs.empty());

		// one section alone (a state that holds only hate): only it is spoken for
		NpcCombatState hate_only;
		hate_only.has_hate = true;
		NpcCombatState back2;
		TEST_ASSERT_MSG(Load(Save(hate_only), back2, error), error.c_str());
		TEST_ASSERT(!back2.has_buffs && back2.has_hate && !back2.has_ai);
	}
};
