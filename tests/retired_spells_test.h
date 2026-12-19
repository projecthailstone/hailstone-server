#pragma once

// Slice R7 of the content registry (docs/server/content-registry.md 9.2; the owner's option A): running buffs keep
// the spell data they were cast with. hs::content::RetiredSpells pins every running buff at a registry swap, keeps
// the outgoing record of each changed spell a buff still reads, answers a buff's record by its generation (what
// BuffSpell in zone/common.h reads) and sweeps records no buff reads any more.

#include "common/retired_spells.h"
#include "common/spdat.h"
#include "cppunit/cpptest.h"

#include <cstring>
#include <map>
#include <memory>
#include <unordered_set>
#include <vector>

class RetiredSpellTest : public Test::Suite {
public:
	RetiredSpellTest()
	{
		TEST_ADD(RetiredSpellTest::OlderBuffReadsRetiredTest);
		TEST_ADD(RetiredSpellTest::TwoVersionsOnOneMobTest);
		TEST_ADD(RetiredSpellTest::SweepTest);
		TEST_ADD(RetiredSpellTest::AllChangedTest);
		TEST_ADD(RetiredSpellTest::UnchangedAndUnusedTest);
		TEST_ADD(RetiredSpellTest::RecordOverloadsTest);
		TEST_ADD(RetiredSpellTest::GoneFromVersionTest);
	}

private:
	using Retired = hs::content::RetiredSpells;

	// A buff as the zone holds it: its spell id and spell_version.
	struct Buff {
		int32  spell_id      = 0;
		uint32 spell_version = 0;
	};

	// The served records by id (the registry's current version), each a full record so the copies can be compared.
	struct Served {
		std::map<int32, std::unique_ptr<SPDat_Spell_Struct>> recs;

		void Set(int32 id, int32 hp)
		{
			auto r = std::make_unique<SPDat_Spell_Struct>();
			std::memset(r.get(), 0, sizeof(SPDat_Spell_Struct));
			r->id = id;
			std::strncpy(r->player_1, "BLUE_TRAIL", sizeof(r->player_1) - 1);
			r->effect_id[0]  = SpellEffect::TotalHP;
			r->base_value[0] = hp;
			recs[id]         = std::move(r);
		}

		const SPDat_Spell_Struct& Get(int32 id) const { return *recs.at(id); }

		// The outgoing version's lookup as the zone hands it to Swap: a copy of the records as they were.
		static Retired::Outgoing Snapshot(const Served& s, std::map<int32, SPDat_Spell_Struct>& keep)
		{
			keep.clear();
			for (const auto& [id, r] : s.recs) {
				keep[id] = *r;
			}
			return [&keep](int32 id) -> const SPDat_Spell_Struct& { return keep.at(id); };
		}
	};

	static Retired::EachBuff Buffs(std::vector<Buff>& buffs)
	{
		return [&buffs](const Retired::BuffVisitor& visit) {
			for (auto& b : buffs) {
				visit(b.spell_id, b.spell_version);
			}
		};
	}

	// What BuffSpell reads for a buff: the kept record, else the served one.
	static int32 HpOf(const Retired& t, const Served& s, const Buff& b)
	{
		const auto* kept = t.Find(b.spell_id, b.spell_version);
		return (kept ? *kept : s.Get(b.spell_id)).base_value[0];
	}

	void OlderBuffReadsRetiredTest()
	{
		Retired t;
		Served  s;
		s.Set(100, 10);
		std::vector<Buff> buffs{{100, 0}}; // landed before the edit
		TEST_ASSERT_EQUALS(1u, t.Generation());
		TEST_ASSERT_EQUALS(10, HpOf(t, s, buffs[0]));

		// the spell's hp goes from 10 to 50 and the zone swaps
		std::map<int32, SPDat_Spell_Struct> old;
		const auto outgoing = Served::Snapshot(s, old);
		s.Set(100, 50);
		TEST_ASSERT_EQUALS((size_t) 1, t.Swap({100}, false, outgoing, Buffs(buffs)));
		TEST_ASSERT_EQUALS(2u, t.Generation());
		TEST_ASSERT_EQUALS(1u, buffs[0].spell_version);  // pinned to the generation it was cast in
		TEST_ASSERT_EQUALS(10, HpOf(t, s, buffs[0]));    // keeps the data it was cast with

		// a buff landing after the swap reads the current record
		buffs.push_back({100, 0});
		TEST_ASSERT_EQUALS(50, HpOf(t, s, buffs[1]));
		TEST_ASSERT(t.Find(100, 0) == nullptr);

		// the kept record is a private copy (the old segment can go)
		const auto* kept = t.Find(100, 1);
		TEST_ASSERT(kept != nullptr);
		TEST_ASSERT(kept != &old.at(100));
		old.clear();
		TEST_ASSERT_EQUALS(10, t.Find(100, 1)->base_value[0]);
		TEST_ASSERT_EQUALS(100, t.Find(100, 1)->id);
	}

	void TwoVersionsOnOneMobTest()
	{
		Retired t;
		Served  s;
		s.Set(200, 10);
		std::vector<Buff> buffs{{200, 0}}; // one at hp 10

		std::map<int32, SPDat_Spell_Struct> old;
		auto outgoing = Served::Snapshot(s, old);
		s.Set(200, 20);
		t.Swap({200}, false, outgoing, Buffs(buffs));

		buffs.push_back({200, 0}); // one at hp 20, on the same mob (another caster's)
		std::map<int32, SPDat_Spell_Struct> old2;
		outgoing = Served::Snapshot(s, old2);
		s.Set(200, 30);
		TEST_ASSERT_EQUALS((size_t) 1, t.Swap({200}, false, outgoing, Buffs(buffs)));
		buffs.push_back({200, 0}); // and one at hp 30

		TEST_ASSERT_EQUALS(1u, buffs[0].spell_version);
		TEST_ASSERT_EQUALS(2u, buffs[1].spell_version);
		TEST_ASSERT_EQUALS(10, HpOf(t, s, buffs[0]));
		TEST_ASSERT_EQUALS(20, HpOf(t, s, buffs[1]));
		TEST_ASSERT_EQUALS(30, HpOf(t, s, buffs[2]));
		TEST_ASSERT_EQUALS((size_t) 2, t.Count());

		// another swap that does not touch 200 keeps every buff on its record
		std::map<int32, SPDat_Spell_Struct> old3;
		s.Set(201, 5);
		outgoing = Served::Snapshot(s, old3);
		TEST_ASSERT_EQUALS((size_t) 0, t.Swap({201}, false, outgoing, Buffs(buffs)));
		TEST_ASSERT_EQUALS(3u, buffs[2].spell_version);
		TEST_ASSERT_EQUALS(10, HpOf(t, s, buffs[0]));
		TEST_ASSERT_EQUALS(20, HpOf(t, s, buffs[1]));
		TEST_ASSERT_EQUALS(30, HpOf(t, s, buffs[2]));

		// the next change of 200 keeps hp 30 for the third, the first two keep theirs
		std::map<int32, SPDat_Spell_Struct> old4;
		outgoing = Served::Snapshot(s, old4);
		s.Set(200, 40);
		TEST_ASSERT_EQUALS((size_t) 1, t.Swap({200}, false, outgoing, Buffs(buffs)));
		TEST_ASSERT_EQUALS(10, HpOf(t, s, buffs[0]));
		TEST_ASSERT_EQUALS(20, HpOf(t, s, buffs[1]));
		TEST_ASSERT_EQUALS(30, HpOf(t, s, buffs[2]));
		TEST_ASSERT_EQUALS((size_t) 3, t.Count());
	}

	void SweepTest()
	{
		Retired t;
		Served  s;
		s.Set(300, 10);
		s.Set(301, 10);
		std::vector<Buff> buffs{{300, 0}, {301, 0}};

		std::map<int32, SPDat_Spell_Struct> old;
		const auto outgoing = Served::Snapshot(s, old);
		s.Set(300, 11);
		s.Set(301, 12);
		TEST_ASSERT_EQUALS((size_t) 2, t.Swap({300, 301}, false, outgoing, Buffs(buffs)));
		TEST_ASSERT_EQUALS((size_t) 2, t.Count());

		// every record still read: nothing dropped
		TEST_ASSERT_EQUALS((size_t) 0, t.Sweep(Buffs(buffs)));

		// the buff of 300 fades (its slot is reused by a fresh buff): 300's record goes, 301's stays
		buffs[0] = {300, 0};
		TEST_ASSERT_EQUALS((size_t) 1, t.Sweep(Buffs(buffs)));
		TEST_ASSERT_EQUALS((size_t) 1, t.Count());
		TEST_ASSERT(t.Find(300, 1) == nullptr);
		TEST_ASSERT_EQUALS(10, HpOf(t, s, buffs[1]));
		TEST_ASSERT_EQUALS(11, HpOf(t, s, buffs[0]));

		// no buff left: the table is empty
		buffs.clear();
		TEST_ASSERT_EQUALS((size_t) 1, t.Sweep(Buffs(buffs)));
		TEST_ASSERT_EQUALS((size_t) 0, t.Count());
	}

	void AllChangedTest()
	{
		Retired t;
		Served  s;
		s.Set(400, 10);
		s.Set(401, 20);
		std::vector<Buff> buffs{{400, 0}, {401, 0}};

		// a new base (or another set): every spell counts as changed, only the ones a buff reads are kept
		std::map<int32, SPDat_Spell_Struct> old;
		const auto outgoing = Served::Snapshot(s, old);
		s.Set(400, 15);
		s.Set(401, 25);
		s.Set(402, 1);
		TEST_ASSERT_EQUALS((size_t) 2, t.Swap({}, true, outgoing, Buffs(buffs)));
		TEST_ASSERT_EQUALS(10, HpOf(t, s, buffs[0]));
		TEST_ASSERT_EQUALS(20, HpOf(t, s, buffs[1]));
		TEST_ASSERT(t.Find(402, 1) == nullptr);

		// a later change of one id after the "all": the buffs pinned before still read the oldest data
		buffs.push_back({400, 0}); // at 15
		std::map<int32, SPDat_Spell_Struct> old2;
		const auto outgoing2 = Served::Snapshot(s, old2);
		s.Set(400, 99);
		TEST_ASSERT_EQUALS((size_t) 1, t.Swap({400}, false, outgoing2, Buffs(buffs)));
		TEST_ASSERT_EQUALS(10, HpOf(t, s, buffs[0]));
		TEST_ASSERT_EQUALS(15, HpOf(t, s, buffs[2]));
	}

	void UnchangedAndUnusedTest()
	{
		Retired t;
		Served  s;
		s.Set(500, 10);
		s.Set(501, 10);
		std::vector<Buff> buffs{{500, 0}};

		// 501 changed but no buff reads it; 500 is read but unchanged: nothing kept
		std::map<int32, SPDat_Spell_Struct> old;
		const auto outgoing = Served::Snapshot(s, old);
		s.Set(501, 77);
		TEST_ASSERT_EQUALS((size_t) 0, t.Swap({501}, false, outgoing, Buffs(buffs)));
		TEST_ASSERT_EQUALS((size_t) 0, t.Count());
		TEST_ASSERT_EQUALS(1u, buffs[0].spell_version); // pinned anyway

		// 500 changes later: the buff pinned at generation 1 keeps the record current then (unchanged since)
		std::map<int32, SPDat_Spell_Struct> old2;
		const auto outgoing2 = Served::Snapshot(s, old2);
		s.Set(500, 60);
		TEST_ASSERT_EQUALS((size_t) 1, t.Swap({500}, false, outgoing2, Buffs(buffs)));
		TEST_ASSERT_EQUALS(10, HpOf(t, s, buffs[0]));

		// a cleared table starts again at generation 1
		t.Clear();
		TEST_ASSERT_EQUALS(1u, t.Generation());
		TEST_ASSERT_EQUALS((size_t) 0, t.Count());
	}

	// The record overloads the buff sites call (common/spdat.h) answer as the id forms do, and a zeroed record (the
	// one an empty buff slot reads) is not valid.
	void RecordOverloadsTest()
	{
		SPDat_Spell_Struct zero;
		std::memset(&zero, 0, sizeof(zero));
		TEST_ASSERT(!IsValidSpellRecord(zero));
		TEST_ASSERT(!IsEffectInSpell(zero, SpellEffect::CurrentHP)); // effect 0 must not match an empty slot
		TEST_ASSERT(!IsBeneficialSpell(zero));
		TEST_ASSERT(IsDetrimentalSpell(zero));
		TEST_ASSERT_EQUALS(0, CalculatePoisonCounters(zero));

		Served s;
		s.Set(600, 10);
		auto& r           = *s.recs.at(600);
		r.effect_id[1]    = SpellEffect::PoisonCounter;
		r.base_value[1]   = 4;
		r.good_effect     = BENEFICIAL_EFFECT;
		r.target_type     = ST_Self;
		TEST_ASSERT(IsValidSpellRecord(r));
		TEST_ASSERT(IsEffectInSpell(r, SpellEffect::TotalHP));
		TEST_ASSERT(!IsEffectInSpell(r, SpellEffect::CurrentMana));
		TEST_ASSERT_EQUALS(4, CalculatePoisonCounters(r));
		TEST_ASSERT(IsBeneficialSpell(r));
		TEST_ASSERT(!IsDetrimentalSpell(r));
		TEST_ASSERT(!IsBlankSpellEffect(r, 0));
		r.good_effect = DETRIMENTAL_EFFECT;
		TEST_ASSERT(IsDetrimentalSpell(r));
	}

	// A swap to another set or build whose version lacks a running buff's id: the buff keeps its record, and the buff
	// gates (IsValidBuff, zone/common.h: IsValidSpellRecord of what BuffSpell reads) and the record-taking functions
	// (IsValidSpellOrRecord) judge that record, not the id, so the buff goes on ticking, giving bonuses and fading.
	void GoneFromVersionTest()
	{
		Retired t;
		Served  s;
		s.Set(44980, 10);
		std::vector<Buff> buffs{{44980, 0}};

		std::map<int32, SPDat_Spell_Struct> old;
		const auto outgoing = Served::Snapshot(s, old);
		s.recs.erase(44980); // the incoming version has no such id
		TEST_ASSERT_EQUALS((size_t) 1, t.Swap({}, true, outgoing, Buffs(buffs)));

		const auto* kept = t.Find(44980, buffs[0].spell_version);
		TEST_ASSERT(kept != nullptr);
		TEST_ASSERT(IsValidSpellRecord(*kept));
		TEST_ASSERT(IsValidSpellOrRecord(44980, kept));
		TEST_ASSERT_EQUALS(10, kept->base_value[0]);

		// with no record the id is judged as IsValidSpell does; a zeroed record (an empty slot) is not valid
		TEST_ASSERT_EQUALS(IsValidSpell(44980), IsValidSpellOrRecord(44980, nullptr));
		SPDat_Spell_Struct zero;
		std::memset(&zero, 0, sizeof(zero));
		TEST_ASSERT(!IsValidSpellOrRecord(44980, &zero));

		// a buff landing after the swap has no record kept: it reads the (empty) current data
		TEST_ASSERT(t.Find(44980, 0) == nullptr);
	}
};
