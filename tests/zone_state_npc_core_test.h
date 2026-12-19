#pragma once

// NPC core state (common/zone_state/zone_records.h, docs/server/zone-state.md 3.2, 5.2; slice S5-3): NPC records
// (vitals, position, appearance, loot, entity variables, special abilities and runtime overrides, spawn link), a
// trap's hidden trigger NPC, quest-made proximities. A scripted zone of NPCs saved, loaded into a freshly booted zone
// (other uids, other entity ids, other loot rolled, an NPC too many and a quest-made one missing) and saved again
// gives the same bytes; matching, id assignment, special ability defaults and malformed records.
//
// NPCs cannot be built in a unit test, so the scripted zone below holds plain NPC-like objects made from NPC "types"
// the way NPC::NPC makes them, and reads and writes them the way zone/zone_state.cpp (ZoneAccess::NpcToRecord,
// ApplyNpcRecord, Apply) does.

#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <iostream>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

class ZoneStateNpcCoreTest : public Test::Suite {
public:
	ZoneStateNpcCoreTest()
	{
		TEST_ADD(ZoneStateNpcCoreTest::RecordsRoundTripTest);
		TEST_ADD(ZoneStateNpcCoreTest::DefaultsLeftOutTest);
		TEST_ADD(ZoneStateNpcCoreTest::SpecialAbilitiesTest);
		TEST_ADD(ZoneStateNpcCoreTest::OverridesTest);
		TEST_ADD(ZoneStateNpcCoreTest::MatchTest);
		TEST_ADD(ZoneStateNpcCoreTest::AssignTest);
		TEST_ADD(ZoneStateNpcCoreTest::RollAndOwnTypeMatchTest);
		TEST_ADD(ZoneStateNpcCoreTest::IdRemapTest);
		TEST_ADD(ZoneStateNpcCoreTest::ScriptedZoneRoundTripTest);
		TEST_ADD(ZoneStateNpcCoreTest::LoadOwnStateTest);
		TEST_ADD(ZoneStateNpcCoreTest::OlderSpawnAndTrapRecordsTest);
		TEST_ADD(ZoneStateNpcCoreTest::MalformedRefusedTest);
		TEST_ADD(ZoneStateNpcCoreTest::SizesTest);
	}

private:
	using NpcRecord = hs::zone_state::NpcRecord;

	// -----------------------------------------------------------------------------------------------------------------
	// NPC "types" and NPC-like live objects.

	struct TypeData {
		std::string lastname;
		uint32      level = 10;
		uint32      race = 1;
		uint32      gender = 0;
		uint32      texture = 0;
		uint32      helm = 0;
		float       size = 6.0f;
		int64       max_hp = 1000;
		int64       max_mana = 0;
		std::string abilities;
	};

	static const std::map<uint32, TypeData> &Types()
	{
		static const std::map<uint32, TypeData> types = {
			{1001, TypeData{"", 5, 37, 2, 0, 0, 3.0f, 200, 0, ""}},                       // a rat
			{1002, TypeData{"Guard of Qeynos", 40, 1, 0, 3, 1, 6.0f, 9000, 2000, "1,1^7,1^21,1"}},
			{1003, TypeData{"", 20, 54, 2, 1, 0, 5.0f, 1500, 300, "19,1^24,1"}},           // quest-made
			{500, TypeData{"", 1, 127, 0, 0, 0, 6.0f, 100000, 0, "19,1^20,1^24,1^25,1"}}, // a trap's trigger
		};
		return types;
	}

	struct LiveNpc {
		uint64 uid = 0;
		uint16 id = 0;
		uint32 type = 0;
		uint32 spawn2 = 0;
		uint32 spawngroup = 0;
		bool   trigger = false;
		std::string name;
		std::string lastname;
		float  x = 0, y = 0, z = 0, h = 0;
		int64  hp = 0, max_hp = 0, mana = 0, max_mana = 0;
		uint32 level = 0, race = 0, gender = 0, texture = 0, helm = 0;
		float  size = 0;
		uint32 appearance = 0;
		bool   invulnerable = false;
		bool   targetable = true;
		int32  ac = 0;
		uint32 coin[4] = {};
		std::vector<hs::zone_state::NpcLootItemRecord> loot;
		std::map<std::string, std::string>             vars;
		hs::zone_state::SpecialAbilityTable            abilities;
		std::optional<hs::zone_state::ProximityRecord> proximity;
	};

	struct NpcZone {
		std::vector<LiveNpc>     npcs;
		std::queue<uint16>       free_ids;
		uint32                   uid_era = 0;
		uint32                   uid_counter = 0;
		std::map<uint32, uint64> spawn_links;  // spawn2 id -> its NPC's uid (0: none up)
		uint32                   trap_id = 77; // the zone's one trap
		uint64                   trap_uid = 0;
		uint64                   trigger_uid = 0;

		NpcZone()
		{
			for (uint16 i = 1; i <= 1500; ++i) {
				free_ids.push(i);
			}
		}
		uint16 TakeId()
		{
			const uint16 id = free_ids.front();
			free_ids.pop();
			return id;
		}
		uint64 NextUid() { return (static_cast<uint64>(uid_era) << 32) | ++uid_counter; }

		LiveNpc *Find(uint64 uid)
		{
			for (auto &n : npcs) {
				if (n.uid == uid) {
					return &n;
				}
			}
			return nullptr;
		}

		// NPC::NPC from a type: everything at the type's values, full vitals, the type's special abilities.
		static LiveNpc Make(uint32 type, uint64 uid, float x, float y)
		{
			const TypeData &t = Types().at(type);
			LiveNpc n;
			n.uid       = uid;
			n.type      = type;
			n.name      = "npc_" + std::to_string(type);
			n.lastname  = t.lastname;
			n.x         = x;
			n.y         = y;
			n.max_hp    = n.hp = t.max_hp;
			n.max_mana  = n.mana = t.max_mana;
			n.level     = t.level;
			n.race      = t.race;
			n.gender    = t.gender;
			n.texture   = t.texture;
			n.helm      = t.helm;
			n.size      = t.size;
			n.abilities = hs::zone_state::ParseSpecialAbilities(t.abilities);
			return n;
		}

		// EntityList::AddNPC: an id and a unique name.
		LiveNpc &Add(LiveNpc n)
		{
			n.id   = TakeId();
			n.name = n.name + std::to_string(100 + n.id);
			npcs.push_back(n);
			return npcs.back();
		}

		// NPC::ApplyNPCStat for the stats this test uses.
		static void ApplyStat(LiveNpc &n, const std::string &stat, const std::string &value)
		{
			if (stat == "max_hp") {
				n.max_hp = std::stoll(value);
			} else if (stat == "level") {
				n.level = static_cast<uint32>(std::stoul(value));
			} else if (stat == "ac") {
				n.ac = std::stoi(value);
			}
		}
		// NPC::ModifyNPCStat: the entity variable, then the stat.
		static void ModifyStat(LiveNpc &n, const std::string &stat, const std::string &value)
		{
			n.vars["modify_stat_" + stat] = value;
			ApplyStat(n, stat, value);
		}

		// ZoneAccess::NpcToRecord.
		static NpcRecord ToRecord(const LiveNpc &n)
		{
			namespace zs = hs::zone_state;
			const TypeData &t = Types().at(n.type);
			NpcRecord r;
			r.entity_id     = n.id;
			r.npc_type_id   = n.type;
			r.spawn2_id     = n.spawn2;
			r.spawngroup_id = n.spawngroup;
			r.trap_trigger  = n.trigger;
			r.name          = n.name;
			if (n.lastname != t.lastname) {
				r.last_name = n.lastname;
			}
			r.x = n.x;
			r.y = n.y;
			r.z = n.z;
			r.heading = n.h;
			if (n.hp != n.max_hp) {
				r.hp = n.hp;
			}
			if (n.mana != n.max_mana) {
				r.mana = n.mana;
			}
			if (n.level != t.level) {
				r.level = n.level;
			}
			if (n.race != t.race) {
				r.race = n.race;
			}
			if (n.gender != t.gender) {
				r.gender = n.gender;
			}
			if (n.texture != t.texture) {
				r.texture = n.texture;
			}
			if (n.helm != t.helm) {
				r.helm_texture = n.helm;
			}
			if (n.size != t.size) {
				r.size = n.size;
			}
			r.appearance       = n.appearance;
			r.invulnerable     = n.invulnerable;
			r.targetable       = n.targetable;
			r.copper           = n.coin[0];
			r.silver           = n.coin[1];
			r.gold             = n.coin[2];
			r.platinum         = n.coin[3];
			r.loot_items       = n.loot;
			r.entity_variables = n.vars;
			r.special_abilities = zs::DiffSpecialAbilities(zs::ParseSpecialAbilities(t.abilities), n.abilities);
			return r;
		}

		// ZoneAccess::ApplyNpcRecord.
		static void FromRecord(LiveNpc &n, uint64 uid, const NpcRecord &r, bool fresh)
		{
			namespace zs = hs::zone_state;
			const TypeData &t = Types().at(n.type);
			n.uid        = uid;
			n.spawngroup = r.spawngroup_id;
			n.name       = r.name;
			n.lastname   = r.last_name.value_or(t.lastname);
			n.vars       = r.entity_variables;
			if (fresh) {
				for (const auto &[stat, value] : zs::NpcOverrides(r.entity_variables)) {
					ApplyStat(n, stat, value);
				}
			}
			n.level        = r.level.value_or(t.level);
			n.race         = r.race.value_or(t.race);
			n.gender       = r.gender.value_or(t.gender);
			n.texture      = r.texture.value_or(t.texture);
			n.helm         = r.helm_texture.value_or(t.helm);
			n.size         = r.size.value_or(t.size);
			n.x            = r.x;
			n.y            = r.y;
			n.z            = r.z;
			n.h            = r.heading;
			n.appearance   = r.appearance;
			n.invulnerable = r.invulnerable;
			n.targetable   = r.targetable;
			n.abilities    = zs::ApplySpecialAbilities(zs::ParseSpecialAbilities(t.abilities), r.special_abilities);
			n.coin[0]      = r.copper;
			n.coin[1]      = r.silver;
			n.coin[2]      = r.gold;
			n.coin[3]      = r.platinum;
			n.loot         = r.loot_items;
			n.hp           = r.hp.value_or(n.max_hp);
			n.mana         = r.mana.value_or(n.max_mana);
		}

		void Gather(hs::zone_state::ZoneLevelState &s) const
		{
			namespace zs = hs::zone_state;
			s = zs::ZoneLevelState{};
			std::queue<uint16> q = free_ids;
			while (!q.empty()) {
				s.ids.free_ids.push_back(q.front());
				q.pop();
			}
			s.ids.uid_era     = uid_era;
			s.ids.uid_counter = uid_counter;
			for (const auto &n : npcs) {
				s.npcs[n.uid] = ToRecord(n);
				if (n.proximity) {
					zs::ProximityRecord p = *n.proximity;
					p.entity_id = n.id;
					s.proximities[n.uid] = p;
				}
			}
			for (const auto &[spawn2, uid] : spawn_links) {
				zs::SpawnRecord r;
				r.spawn2_id = spawn2;
				r.respawn_s = 600;
				for (const auto &n : npcs) {
					if (n.uid == uid && uid != 0) {
						r.npc_up        = true;
						r.npc_entity_id = n.id;
						r.npc_uid       = n.uid;
					}
				}
				s.spawns[zs::SpawnUid(spawn2)] = r;
			}
			zs::TrapRecord t;
			t.entity_id = 1400;
			t.trap_id   = trap_id;
			t.db_id     = trap_id;
			for (const auto &n : npcs) {
				if (n.uid == trigger_uid && n.trigger) {
					t.trigger_entity_id = n.id;
					t.trigger_uid       = n.uid;
				}
			}
			s.traps[trap_uid] = t;
		}

		// ZoneAccess::Apply's NPC part: match, remove, make, ids for all at once, records in, links, proximities.
		void Apply(const hs::zone_state::ZoneLevelState &s)
		{
			namespace zs = hs::zone_state;
			std::vector<zs::NpcLive> live;
			std::vector<size_t>      live_index;
			for (size_t i = 0; i < npcs.size(); ++i) {
				if (npcs[i].trigger) {
					continue;
				}
				zs::NpcLive d;
				d.uid         = npcs[i].uid;
				d.entity_id   = npcs[i].id;
				d.npc_type_id = npcs[i].type;
				d.spawn2_id   = npcs[i].spawn2;
				d.overrides   = zs::NpcOverrides(npcs[i].vars);
				live.push_back(d);
				live_index.push_back(i);
			}
			const zs::NpcMatch m = zs::MatchNpcs(live, s.npcs);

			struct Place {
				uint64 live_uid;  // 0: made
				uint64 uid;
				bool   fresh;
			};
			std::vector<Place> places;
			for (const auto &[i, uid] : m.pairs) {
				places.push_back(Place{npcs[live_index[i]].uid, uid, false});
			}
			// The trap's trigger follows the trap.
			const zs::TrapRecord &tr = s.traps.begin()->second;
			uint64 live_trigger = 0;
			for (const auto &n : npcs) {
				if (n.trigger) {
					live_trigger = n.uid;
				}
			}
			std::set<uint64> drop;
			if (tr.trigger_uid && live_trigger) {
				places.push_back(Place{live_trigger, tr.trigger_uid, false});
			} else if (tr.trigger_uid) {
				places.push_back(Place{0, tr.trigger_uid, true});
			} else if (live_trigger) {
				drop.insert(live_trigger);
			}
			for (size_t i : m.remove) {
				drop.insert(npcs[live_index[i]].uid);
			}
			// Removed: their ids back to the queue.
			for (auto it = npcs.begin(); it != npcs.end();) {
				if (drop.count(it->uid)) {
					free_ids.push(it->id);
					it = npcs.erase(it);
				} else {
					++it;
				}
			}
			for (uint64 uid : m.create) {
				places.push_back(Place{0, uid, true});
			}

			std::vector<uint16> queue_now;
			while (!free_ids.empty()) {
				queue_now.push_back(free_ids.front());
				free_ids.pop();
			}
			zs::IdRekeyPlan plan(queue_now);
			std::vector<zs::IdRekeyPlan::Request> requests;
			for (const auto &p : places) {
				const LiveNpc *n = p.live_uid ? Find(p.live_uid) : nullptr;
				requests.push_back(zs::IdRekeyPlan::Request{n ? n->id : uint16(0), s.npcs.at(p.uid).entity_id});
			}
			const auto results = plan.Assign(requests);
			std::vector<LiveNpc> next;
			for (size_t k = 0; k < places.size(); ++k) {
				const NpcRecord &r = s.npcs.at(places[k].uid);
				LiveNpc n = places[k].fresh ? Make(r.npc_type_id, 0, r.x, r.y) : *Find(places[k].live_uid);
				n.id      = results[k].id;
				n.spawn2  = r.trap_trigger ? 0 : r.spawn2_id;
				n.trigger = r.trap_trigger;
				FromRecord(n, places[k].uid, r, places[k].fresh);
				auto p = s.proximities.find(places[k].uid);
				n.proximity.reset();
				if (p != s.proximities.end()) {
					n.proximity = p->second;
				}
				next.push_back(n);
			}
			npcs = next;
			trigger_uid = tr.trigger_uid;
			spawn_links.clear();
			for (const auto &[uid, sr] : s.spawns) {
				spawn_links[sr.spawn2_id] = sr.npc_uid;
			}

			size_t held = 0;
			std::queue<uint16> q;
			for (uint16 id : plan.BuildQueue(s.ids.free_ids, held)) {
				q.push(id);
			}
			free_ids.swap(q);
			uid_era     = s.ids.uid_era; // a load into a fresh shell takes the state's era (zone-state.md 6.2 step 3)
			uid_counter = s.ids.uid_counter;
			trap_uid    = s.traps.begin()->first;
		}
	};

	static hs::zone_state::Header MakeHeader()
	{
		hs::zone_state::Header h;
		h.zone_id         = 2;
		h.seq             = 99;
		h.content_set_id  = 3;
		h.content_version = 17;
		return h;
	}

	static std::string Save(const hs::zone_state::ZoneLevelState &s)
	{
		hs::zone_state::StateBuilder b;
		hs::zone_state::AddZoneLevel(b, s);
		std::string error;
		std::string blob = b.Finish(MakeHeader(), error);
		if (blob.empty()) {
			throw std::runtime_error("save failed: " + error);
		}
		return blob;
	}

	static bool Load(const std::string &bytes, hs::zone_state::ZoneLevelState &s, std::string &error)
	{
		hs::zone_state::Blob blob;
		std::vector<std::string> skipped;
		std::vector<std::string> dropped;
		return hs::zone_state::ParseBlob(bytes, blob, error) && hs::zone_state::CheckSections(blob, dropped, error) &&
			hs::zone_state::ReadZoneLevel(blob, s, skipped, error);
	}

	static hs::zone_state::NpcLootItemRecord Loot(uint32 item, uint16 charges, uint32 lootdrop, int16 slot = -1)
	{
		hs::zone_state::NpcLootItemRecord i;
		i.item_id     = item;
		i.charges     = charges;
		i.lootdrop_id = lootdrop;
		i.equip_slot  = slot;
		return i;
	}

	// The boot: the spawn points spawn their NPCs (the loot rolled), the zone controller, the trap and its trigger.
	static void Boot(NpcZone &z, uint32 era, uint32 loot_roll)
	{
		z.uid_era = era;
		for (uint32 i = 0; i < 8; ++i) {
			const uint32 spawn2 = 5000 + i;
			const uint32 type   = i < 6 ? 1001 : 1002;
			LiveNpc &n = z.Add(NpcZone::Make(type, z.NextUid(), 10.0f * i, -4.0f * i));
			n.spawn2     = spawn2;
			n.spawngroup = 700 + i;
			n.loot.push_back(Loot(13000 + (i + loot_roll) % 5, 1, 40 + i));
			n.coin[0] = 5 + loot_roll;
			z.spawn_links[spawn2] = n.uid;
		}
		z.Add(NpcZone::Make(1001, z.NextUid(), 0, 0)).name = "zone_controller";
		LiveNpc &t = z.Add(NpcZone::Make(500, z.NextUid(), 50, 50));
		t.trigger     = true;
		z.trigger_uid = t.uid;
		z.trap_uid    = z.NextUid();
	}

	// What zs_npc.quest does live, and more: a quest-made NPC with loot, an entity variable, an override, special
	// abilities and a proximity; a spawn's NPC with its loot changed and hurt; a guard renamed and resized; one rat
	// killed (its spawn point waits).
	static void Script(NpcZone &z)
	{
		LiveNpc &q = z.Add(NpcZone::Make(1003, z.NextUid(), 100, 200));
		q.loot.push_back(Loot(1001, 1, 0));
		q.loot.push_back(Loot(9990, 5, 0, 13));
		q.vars["zs_npc"] = "s5-3";
		NpcZone::ModifyStat(q, "ac", "1234");
		NpcZone::ModifyStat(q, "max_hp", "5000");
		q.hp = 4321;
		q.abilities[35].ability = 35; // SetSpecialAbility(35, 1)
		q.abilities[35].level   = 1;
		q.abilities.erase(24);       // SetSpecialAbility(24, 0)
		q.abilities[19].params[0] = 80; // SetSpecialAbilityParam(19, 0, 80)
		q.proximity = hs::zone_state::ProximityRecord{0, 90, 110, 190, 210, -5, 5, true, true};

		LiveNpc &rat = z.npcs[2];
		rat.loot.push_back(Loot(13005, 2, 0));
		rat.vars["zs_npc"] = "rat";
		rat.hp   = 17;
		rat.coin[3] = 3;
		rat.appearance = 1;

		LiveNpc &guard = z.npcs[6];
		guard.lastname     = "the Changed";
		guard.size         = 9.5f;
		guard.texture      = 2;
		guard.invulnerable = true;
		guard.targetable   = false;
		guard.mana         = 10;

		// The rat of spawn point 5004 dies: its spawn point waits, its id goes back to the queue.
		auto dead = std::find_if(z.npcs.begin(), z.npcs.end(), [](const LiveNpc &n) { return n.spawn2 == 5004; });
		z.free_ids.push(dead->id);
		z.spawn_links[5004] = 0;
		z.npcs.erase(dead);
	}

	// -----------------------------------------------------------------------------------------------------------------

	void RecordsRoundTripTest()
	{
		namespace zs = hs::zone_state;
		zs::ZoneLevelState s;
		s.ids.uid_era = 1;
		NpcRecord r;
		r.entity_id     = 321;
		r.npc_type_id   = 1003;
		r.spawn2_id     = 5005;
		r.spawngroup_id = 77;
		r.trap_trigger  = true;
		r.name          = "a_rat007";
		r.last_name     = std::string("x\0y", 3);
		r.x = -1.5f;
		r.y = 2.25f;
		r.z = 1e9f;
		r.heading = 511.0f;
		r.hp = -5;
		r.mana = 0;
		r.level = 70;
		r.race = 0;
		r.gender = 2;
		r.texture = 255;
		r.helm_texture = 7;
		r.size = 0.0f;
		r.appearance = 4;
		r.invulnerable = true;
		r.targetable = false;
		r.copper = 1;
		r.silver = 2;
		r.gold = 3;
		r.platinum = 4000000000u;
		zs::NpcLootItemRecord i;
		i.item_id = 1;
		i.charges = 65535;
		i.equip_slot = 22;
		i.lootslot = 3;
		for (int k = 0; k < 6; ++k) {
			i.aug[k] = 100 + k;
		}
		i.attuned = true;
		i.custom_data = "a=b";
		i.ornament_icon = 9;
		i.ornament_idfile = 10;
		i.ornament_hero_model = 11;
		i.trivial_min_level = 12;
		i.trivial_max_level = 13;
		i.npc_min_level = 14;
		i.npc_max_level = 15;
		i.lootdrop_id = 16;
		r.loot_items = {i, Loot(2, 0, 0)};
		r.entity_variables = {{"", "empty name"}, {"modify_stat_ac", "5"}, {"z", ""}};
		zs::SpecialAbilityRecord a;
		a.ability = 3;
		a.level = -2;
		a.params[0] = -7;
		a.params[8] = 2147483647;
		zs::SpecialAbilityRecord b;
		b.ability = 57;
		r.special_abilities = {a, b};
		r.rolled_level = 14;
		r.type_hash    = 0xfedcba9876543210ull;
		s.npcs[0x0000000100000005ull] = r;
		s.npcs[0x0000000100000006ull] = NpcRecord{};
		s.npcs[0x0000000100000006ull].entity_id   = 1;
		s.npcs[0x0000000100000006ull].npc_type_id = 1;
		s.proximities[0x0000000100000005ull] = zs::ProximityRecord{321, -1, 1, -2, 2, -3, 3, true, false};
		zs::SpawnRecord sp;
		sp.spawn2_id     = 5005;
		sp.npc_up        = true;
		sp.npc_entity_id = 321;
		sp.npc_uid       = 0x0000000100000005ull;
		s.spawns[zs::SpawnUid(5005)] = sp;
		zs::TrapRecord t;
		t.trap_id           = 4;
		t.trigger_entity_id = 321;
		t.trigger_uid       = 0x0000000100000005ull;
		s.traps[0x0000000100000009ull] = t;

		zs::ZoneLevelState read;
		std::string error;
		TEST_ASSERT_MSG(Load(Save(s), read, error), error.c_str());
		TEST_ASSERT(read.npcs == s.npcs);
		TEST_ASSERT(read.proximities == s.proximities);
		TEST_ASSERT(read.spawns == s.spawns);
		TEST_ASSERT(read.traps == s.traps);
		TEST_ASSERT(read == s);
	}

	// An NPC as its type made it writes its id, type, name and position only; a field equal to the type's is absent
	// and comes back as "the type's".
	void DefaultsLeftOutTest()
	{
		namespace zs = hs::zone_state;
		const LiveNpc n = NpcZone::Make(1002, 1, 12.0f, 34.0f);
		NpcRecord r = NpcZone::ToRecord(n);
		TEST_ASSERT(!r.last_name && !r.hp && !r.mana && !r.level && !r.race && !r.gender && !r.texture &&
			!r.helm_texture && !r.size);
		TEST_ASSERT(r.special_abilities.empty());
		zs::FieldView v;
		std::string error;
		const zs::Fields f = zs::EncodeNpc(r);
		TEST_ASSERT(v.Parse(f.bytes(), error));
		std::set<uint32> tags;
		for (const auto &[tag, field] : v.all()) {
			tags.insert(tag);
		}
		const std::set<uint32> expect = {zs::kTagNpcEntityId, zs::kTagNpcNpcTypeId, zs::kTagNpcName, zs::kTagNpcX,
			zs::kTagNpcY, zs::kTagNpcZ, zs::kTagNpcHeading};
		TEST_ASSERT(tags == expect);

		// Hurt, then at full again: the hp field comes and goes.
		LiveNpc hurt = n;
		hurt.hp = 1;
		TEST_ASSERT(NpcZone::ToRecord(hurt).hp == std::optional<int64>(1));
		// A loaded NPC that is "as its type" takes the type's values, whatever it had.
		LiveNpc other = NpcZone::Make(1002, 2, 0, 0);
		other.level = 99;
		other.size = 1.0f;
		other.lastname = "x";
		NpcZone::FromRecord(other, 1, r, false);
		TEST_ASSERT_EQUALS(other.level, Types().at(1002).level);
		TEST_ASSERT(other.size == Types().at(1002).size);
		TEST_ASSERT(other.lastname == Types().at(1002).lastname);
	}

	void SpecialAbilitiesTest()
	{
		namespace zs = hs::zone_state;
		// Mob::ProcessSpecialAbilities: levels, parameters, quadruple attack sets triple attack, junk skipped.
		auto t = zs::ParseSpecialAbilities("1,1^7,1^19,1,50,2^99,1^x,1^3,^12,0,0,0,0,0,0,0,0,0,0,9^14,2,a,4");
		TEST_ASSERT(t.count(1) && t.at(1).level == 1);
		TEST_ASSERT(t.count(7) && t.at(6).level == 1); // triple from quadruple
		TEST_ASSERT(t.at(19).params[0] == 50 && t.at(19).params[1] == 2);
		TEST_ASSERT(!t.count(99) && !t.count(3));
		TEST_ASSERT(!t.count(12)); // the tenth parameter and on are dropped; all zero otherwise
		TEST_ASSERT(t.at(14).level == 2 && t.at(14).params[0] == 0 && t.at(14).params[1] == 4);
		// An explicit triple attack after the quadruple wins, as in the mob.
		TEST_ASSERT(zs::ParseSpecialAbilities("7,1^6,0").count(6) == 0);
		TEST_ASSERT(zs::ParseSpecialAbilities("").empty());

		// Diff and apply: unchanged abilities are not written; a removed one is an all-zero entry; changed params.
		auto live = t;
		live.erase(1);
		live[19].params[0] = 51;
		live[40].ability = 40;
		live[40].level = 3;
		const auto diff = zs::DiffSpecialAbilities(t, live);
		TEST_ASSERT_EQUALS(diff.size(), static_cast<size_t>(3));
		TEST_ASSERT(diff[0].ability == 1 && diff[0].Zero());
		TEST_ASSERT(diff[1].ability == 19 && diff[1].params[0] == 51);
		TEST_ASSERT(diff[2].ability == 40 && diff[2].level == 3);
		TEST_ASSERT(zs::ApplySpecialAbilities(t, diff) == live);
		TEST_ASSERT(zs::DiffSpecialAbilities(t, t).empty());
	}

	void OverridesTest()
	{
		namespace zs = hs::zone_state;
		const std::map<std::string, std::string> vars = {{"a", "1"}, {"modify_stat_ac", "7"},
			{"modify_stat_max_hp", "900"}, {"modify_stat", "no"}, {"modify_stats_x", "no"}, {"z", "2"}};
		const auto o = zs::NpcOverrides(vars);
		TEST_ASSERT(o == (std::map<std::string, std::string>{{"ac", "7"}, {"max_hp", "900"}}));
		TEST_ASSERT(zs::NpcOverrides({}).empty());
	}

	void MatchTest()
	{
		namespace zs = hs::zone_state;
		auto rec = [](uint16 id, uint32 type, uint32 spawn2, bool trigger = false) {
			NpcRecord r;
			r.entity_id    = id;
			r.npc_type_id  = type;
			r.spawn2_id    = spawn2;
			r.trap_trigger = trigger;
			r.name         = "n" + std::to_string(id);
			return r;
		};
		std::map<uint64, NpcRecord> recs;
		recs[10] = rec(5, 1001, 0);        // same uid as live 0
		recs[11] = rec(6, 1001, 5001);     // spawn 5001: live 1
		recs[12] = rec(7, 1002, 5002);     // spawn 5002 holds a 1001 here: rebuilt
		recs[13] = rec(3, 1003, 0);        // unlinked 1003s in id order: live 4 (id 30), then live 3 (id 40)
		recs[14] = rec(8, 1003, 0);
		recs[15] = rec(9, 1003, 0);        // a third 1003: made
		recs[16] = rec(4, 500, 0, true);   // a trigger: not matched here
		recs[17] = rec(2, 1001, 5009);     // spawn 5009 has no NPC here: made
		recs[18] = rec(1, 1001, 0);        // same uid as live 6 but its overrides differ: rebuilt
		recs[18].entity_variables["modify_stat_ac"] = "9";
		std::vector<zs::NpcLive> live = {
			{10, 50, 1001, 0, {}},
			{90, 51, 1001, 5001, {}},
			{91, 52, 1001, 5002, {}},
			{92, 40, 1003, 0, {}},
			{93, 30, 1003, 0, {}},
			{94, 60, 1001, 5003, {}}, // spawn 5003 is not in the state: removed
			{18, 61, 1001, 0, {{"ac", "8"}}},
		};
		const zs::NpcMatch m = zs::MatchNpcs(live, recs);
		const std::vector<std::pair<size_t, uint64>> pairs = {{0, 10}, {1, 11}, {4, 13}, {3, 14}};
		TEST_ASSERT(m.pairs == pairs);
		TEST_ASSERT(m.remove == (std::vector<size_t>{2, 5, 6}));
		TEST_ASSERT(m.create == (std::vector<uint64>{12, 15, 17, 18}));
	}

	// The level roll and an NPC's own type data take part in matching (review of S5-3): a live NPC of another roll is
	// rebuilt (its rolled max hp and damage are not the record's); a record on its own type data pairs only with a live
	// NPC on the same data, never with a content NPC of the same type id, and the reverse.
	void RollAndOwnTypeMatchTest()
	{
		namespace zs = hs::zone_state;
		auto rec = [](uint16 id, uint32 type, uint32 spawn2, uint32 rolled, uint64 hash) {
			NpcRecord r;
			r.entity_id    = id;
			r.npc_type_id  = type;
			r.spawn2_id    = spawn2;
			r.rolled_level = rolled;
			r.type_hash    = hash;
			r.name         = "n" + std::to_string(id);
			return r;
		};
		std::map<uint64, NpcRecord> recs;
		recs[20] = rec(5, 1001, 5001, 14, 0); // spawn 5001 holds a 1001 that rolled 11: rebuilt
		recs[21] = rec(6, 1001, 5002, 14, 0); // spawn 5002 holds a 1001 that rolled 14: kept
		recs[22] = rec(7, 1, 0, 0, 0xAAAA);   // eq.create_npc (type 1): no live type-1 NPC on its data: made (refused)
		recs[23] = rec(8, 10, 0, 0, 0xBBBB);  // the zone controller: pairs with the live one on the same data
		recs[24] = rec(9, 1, 0, 0, 0);        // a content type-1 NPC: not the quest-made type-1 one
		std::vector<zs::NpcLive> live = {
			{90, 50, 1001, 5001, {}, 11, 0},
			{91, 51, 1001, 5002, {}, 14, 0},
			{92, 52, 1, 0, {}, 0, 0},          // content type 1
			{93, 53, 10, 0, {}, 0, 0xBBBB},    // zone controller
			{94, 54, 1, 0, {}, 0, 0xCCCC},     // another quest-made type-1 NPC: removed
		};
		const zs::NpcMatch m = zs::MatchNpcs(live, recs);
		const std::vector<std::pair<size_t, uint64>> pairs = {{1, 21}, {3, 23}, {2, 24}};
		TEST_ASSERT(m.pairs == pairs);
		TEST_ASSERT(m.remove == (std::vector<size_t>{0, 4}));
		TEST_ASSERT(m.create == (std::vector<uint64>{20, 22}));

		// The same uid with another roll (cannot happen in one boot, but the rule holds): rebuilt.
		std::map<uint64, NpcRecord> one;
		one[90] = rec(5, 1001, 0, 12, 0);
		const zs::NpcMatch m2 = zs::MatchNpcs({{90, 5, 1001, 0, {}, 13, 0}}, one);
		TEST_ASSERT(m2.pairs.empty());
		TEST_ASSERT(m2.remove == (std::vector<size_t>{0}));
		TEST_ASSERT(m2.create == (std::vector<uint64>{90}));
	}

	// The ids others hold of NPCs a load moved or removed (review of S5-3): two NPCs that swapped ids, one moved to a
	// free id, one removed; an id nobody moved stays.
	void IdRemapTest()
	{
		namespace zs = hs::zone_state;
		zs::EntityIdRemap remap;
		TEST_ASSERT(remap.empty());
		remap.moved   = {{5, 6}, {6, 5}, {20, 7}};
		remap.removed = {30};
		TEST_ASSERT(!remap.empty());
		TEST_ASSERT_EQUALS(remap(5), 6u);
		TEST_ASSERT_EQUALS(remap(6), 5u);
		TEST_ASSERT_EQUALS(remap(20), 7u);
		TEST_ASSERT_EQUALS(remap(30), 0u);
		TEST_ASSERT_EQUALS(remap(7), 7u);  // 7 was free: nothing held it
		TEST_ASSERT_EQUALS(remap(0), 0u);
		TEST_ASSERT_EQUALS(remap(70000), 70000u); // not an entity id
	}

	void AssignTest()
	{
		namespace zs = hs::zone_state;
		using Got = zs::IdRekeyPlan::Got;
		// Free here: 7, 8, 9. Two entities swap ids (5 <-> 6); one wants 100, held by something not carried (it keeps
		// its own); a new one wants 6... taken, so it gets the first free id; a new one wants 9 (free).
		zs::IdRekeyPlan plan({7, 8, 9});
		const std::vector<zs::IdRekeyPlan::Request> req = {{5, 6}, {6, 5}, {20, 100}, {0, 6}, {0, 9}, {21, 21}};
		const auto res = plan.Assign(req);
		TEST_ASSERT(res[0].id == 6 && res[0].got == Got::kWanted);
		TEST_ASSERT(res[1].id == 5 && res[1].got == Got::kWanted);
		TEST_ASSERT(res[2].id == 20 && res[2].got == Got::kKept);
		TEST_ASSERT(res[3].id == 7 && res[3].got == Got::kOther);
		TEST_ASSERT(res[4].id == 9 && res[4].got == Got::kWanted);
		TEST_ASSERT(res[5].id == 21 && res[5].got == Got::kWanted);
		size_t held = 0;
		TEST_ASSERT(plan.BuildQueue({8, 7}, held) == std::vector<uint16>{8});
		TEST_ASSERT_EQUALS(held, static_cast<size_t>(1));

		// Nothing left: kNone.
		zs::IdRekeyPlan empty({});
		const auto none = empty.Assign({{0, 3}});
		TEST_ASSERT(none[0].id == 0 && none[0].got == Got::kNone);
	}

	// Save the scripted zone, load it into a freshly booted zone (other uids and ids, other loot rolled, the dead rat
	// up again, no quest-made NPC, an extra NPC), save again: same bytes.
	void ScriptedZoneRoundTripTest()
	{
		NpcZone z;
		Boot(z, 1765584, 0);
		Script(z);
		hs::zone_state::ZoneLevelState saved;
		z.Gather(saved);
		const std::string first = Save(saved);
		TEST_ASSERT_EQUALS(saved.npcs.size(), static_cast<size_t>(10));
		TEST_ASSERT_EQUALS(saved.proximities.size(), static_cast<size_t>(1));

		hs::zone_state::ZoneLevelState read;
		std::string error;
		TEST_ASSERT_MSG(Load(first, read, error), error.c_str());
		TEST_ASSERT(read == saved);

		NpcZone fresh;
		fresh.free_ids.push(fresh.TakeId()); // the boot hands ids out in another order
		fresh.free_ids.push(fresh.TakeId());
		Boot(fresh, 1765999, 3);
		fresh.Add(NpcZone::Make(1001, fresh.NextUid(), 1, 1)); // a quest spawn the state does not have
		fresh.Apply(read);
		hs::zone_state::ZoneLevelState again;
		fresh.Gather(again);
		TEST_ASSERT(again.npcs == saved.npcs);
		TEST_ASSERT(again.proximities == saved.proximities);
		TEST_ASSERT(again.spawns == saved.spawns);
		TEST_ASSERT(again.traps == saved.traps);
		TEST_ASSERT(again == saved);
		TEST_ASSERT(Save(again) == first);

		// The quest-made NPC came back with its override replayed (ac is not saved itself) and its loot.
		const LiveNpc *q = nullptr;
		for (const auto &n : fresh.npcs) {
			if (n.type == 1003) {
				q = &n;
			}
		}
		TEST_ASSERT(q && q->ac == 1234 && q->max_hp == 5000 && q->hp == 4321 && q->loot.size() == 2 && q->proximity);
	}

	// A load of the zone's own state (verify, a load in the same boot): every NPC is matched by uid, nothing is made
	// or removed, and no id moves.
	void LoadOwnStateTest()
	{
		namespace zs = hs::zone_state;
		NpcZone z;
		Boot(z, 42, 0);
		Script(z);
		zs::ZoneLevelState s;
		z.Gather(s);
		std::vector<zs::NpcLive> live;
		for (const auto &n : z.npcs) {
			if (!n.trigger) {
				live.push_back(zs::NpcLive{n.uid, n.id, n.type, n.spawn2, zs::NpcOverrides(n.vars)});
			}
		}
		const zs::NpcMatch m = zs::MatchNpcs(live, s.npcs);
		TEST_ASSERT_EQUALS(m.pairs.size(), live.size());
		TEST_ASSERT(m.remove.empty() && m.create.empty());
		std::vector<uint16> before;
		for (const auto &n : z.npcs) {
			before.push_back(n.id);
		}
		const std::string first = Save(s);
		z.Apply(s);
		zs::ZoneLevelState again;
		z.Gather(again);
		TEST_ASSERT(Save(again) == first);
		std::vector<uint16> after;
		for (const auto &n : z.npcs) {
			after.push_back(n.id);
		}
		std::sort(before.begin(), before.end());
		std::sort(after.begin(), after.end());
		TEST_ASSERT(before == after);
	}

	// A state S5-2 wrote (spawns and traps without the NPC fields, no npcs section) still reads: the links are empty.
	void OlderSpawnAndTrapRecordsTest()
	{
		namespace zs = hs::zone_state;
		zs::StateBuilder b;
		zs::AddZoneLevel(b, zs::ZoneLevelState{});
		zs::Fields sf;
		sf.Varint(zs::kTagSpawnRespawnS, 60).Bool(zs::kTagSpawnNpcUp, true);
		b.Add(zs::kSectionSpawns, zs::SpawnUid(5), zs::kKindSpawn, sf);
		zs::Fields tf;
		tf.Varint(zs::kTagTrapEntityId, 9).Varint(zs::kTagTrapTrapId, 3);
		b.Add(zs::kSectionTraps, 7, zs::kKindTrap, tf);
		std::string error;
		const std::string blob = b.Finish(MakeHeader(), error);
		TEST_ASSERT_MSG(!blob.empty(), error.c_str());
		zs::ZoneLevelState s;
		TEST_ASSERT_MSG(Load(blob, s, error), error.c_str());
		TEST_ASSERT(s.spawns.at(zs::SpawnUid(5)).npc_up);
		TEST_ASSERT(s.spawns.at(zs::SpawnUid(5)).npc_uid == 0 && s.spawns.at(zs::SpawnUid(5)).npc_entity_id == 0);
		TEST_ASSERT(s.traps.at(7).trigger_uid == 0 && s.traps.at(7).trigger_entity_id == 0);
		TEST_ASSERT(s.npcs.empty() && s.proximities.empty());
		// This build writes spawns at minor 1 (1.1: S5-3's fields) and traps at 1.1 or later (1.2: S5-6's beacons,
		// auras and encounters).
		TEST_ASSERT(zs::FindSection(zs::kSectionSpawns)->minor == 1);
		TEST_ASSERT(zs::FindSection(zs::kSectionTraps)->minor >= 1);
	}

	void MalformedRefusedTest()
	{
		namespace zs = hs::zone_state;
		auto load_npc = [](const zs::Fields &f, std::string &error) {
			zs::StateBuilder b;
			zs::AddZoneLevel(b, zs::ZoneLevelState{});
			b.Add(zs::kSectionNpcs, 5, zs::kKindNpc, f);
			const std::string blob = b.Finish(MakeHeader(), error);
			zs::ZoneLevelState s;
			return !blob.empty() && Load(blob, s, error);
		};
		std::string error;
		zs::Fields ok;
		ok.Varint(zs::kTagNpcEntityId, 4).Varint(zs::kTagNpcNpcTypeId, 9);
		TEST_ASSERT_MSG(load_npc(ok, error), error.c_str());

		zs::Fields no_type;
		no_type.Varint(zs::kTagNpcEntityId, 4);
		TEST_ASSERT(!load_npc(no_type, error));
		zs::Fields no_id;
		no_id.Varint(zs::kTagNpcNpcTypeId, 9);
		TEST_ASSERT(!load_npc(no_id, error));

		zs::Fields wrong_wire;
		wrong_wire.Varint(zs::kTagNpcEntityId, 4).Varint(zs::kTagNpcNpcTypeId, 9).Varint(zs::kTagNpcName, 3);
		TEST_ASSERT(!load_npc(wrong_wire, error));

		auto abilities = [](std::vector<std::pair<uint32, std::string>> list) {
			zs::NestedList l;
			for (const auto &[a, params] : list) {
				zs::Fields e;
				e.Varint(zs::kTagNpcSpecialAbilityAbility, a);
				if (!params.empty()) {
					e.Bytes(zs::kTagNpcSpecialAbilityParams, params);
				}
				l.Add(zs::kKindNpcSpecialAbility, e);
			}
			zs::Fields f;
			f.Varint(zs::kTagNpcEntityId, 4).Varint(zs::kTagNpcNpcTypeId, 9).Nested(zs::kTagNpcSpecialAbilities, l);
			return f;
		};
		TEST_ASSERT_MSG(load_npc(abilities({{3, ""}, {5, std::string(9, '\x02')}}), error), error.c_str());
		TEST_ASSERT(!load_npc(abilities({{5, ""}, {3, ""}}), error));                // out of order
		TEST_ASSERT(!load_npc(abilities({{58, ""}}), error));                        // out of range
		TEST_ASSERT(!load_npc(abilities({{3, std::string(10, '\x02')}}), error));    // ten parameters
		TEST_ASSERT(!load_npc(abilities({{3, std::string(1, '\x80')}}), error));     // a cut varint

		// A loot list holding another kind.
		zs::NestedList bad;
		bad.Add(zs::kKindNpcEntityVariable, zs::Fields{});
		zs::Fields f;
		f.Varint(zs::kTagNpcEntityId, 4).Varint(zs::kTagNpcNpcTypeId, 9).Nested(zs::kTagNpcLootItems, bad);
		TEST_ASSERT(!load_npc(f, error));

		// A proximity of the wrong wire type.
		zs::StateBuilder b;
		zs::AddZoneLevel(b, zs::ZoneLevelState{});
		zs::Fields p;
		p.Bytes(zs::kTagProximityEntityId, "x");
		b.Add(zs::kSectionTraps, 5, zs::kKindProximity, p);
		zs::ZoneLevelState s;
		TEST_ASSERT(!Load(b.Finish(MakeHeader(), error), s, error));
	}

	// The sizes zone-state.md 5.5 estimated, measured on records like the live ones (field bytes of one record).
	void SizesTest()
	{
		namespace zs = hs::zone_state;
		LiveNpc idle = NpcZone::Make(1002, 1, 1234.5f, -567.25f);
		idle.id   = 412;
		idle.name = "Guard_Hezlan000";
		idle.loot.push_back(Loot(13005, 1, 12345));
		idle.coin[0] = 12;
		const size_t idle_bytes = zs::EncodeNpc(NpcZone::ToRecord(idle)).bytes().size();
		std::cout << "zone_state_npc_core: idle NPC record " << idle_bytes << " field bytes" << std::endl;
		TEST_ASSERT(idle_bytes <= 80);

		LiveNpc busy = idle;
		busy.hp = 4000;
		busy.loot.push_back(Loot(9990, 5, 0, 13));
		busy.loot.push_back(Loot(1001, 1, 777));
		busy.vars = {{"zs_npc", "s5-3"}, {"modify_stat_ac", "1234"}, {"phase", "2"}};
		busy.abilities.erase(1);
		const size_t busy_bytes = zs::EncodeNpc(NpcZone::ToRecord(busy)).bytes().size();
		std::cout << "zone_state_npc_core: quest-touched NPC record " << busy_bytes << " field bytes" << std::endl;
		TEST_ASSERT(busy_bytes <= 200);

		// A zone of 300 idle NPCs (a large outdoor zone), whole blob, uncompressed and at zlib level 1.
		zs::ZoneLevelState s;
		for (uint16 i = 1; i <= 300; ++i) {
			NpcRecord r = NpcZone::ToRecord(idle);
			r.entity_id = i;
			r.name      = "Guard_Hezlan" + std::to_string(100 + i);
			r.x += i;
			s.npcs[(uint64(7) << 32) | i] = r;
		}
		zs::StateBuilder b;
		zs::AddZoneLevel(b, s);
		std::string error;
		const size_t raw = b.Finish(MakeHeader(), error).size();
		const size_t packed = b.Finish(MakeHeader(), error, true, 1).size();
		std::cout << "zone_state_npc_core: 300 idle NPCs " << raw << " bytes, " << packed << " at zlib 1" << std::endl;
		TEST_ASSERT(raw > 0 && packed > 0 && packed < raw);
	}
};
