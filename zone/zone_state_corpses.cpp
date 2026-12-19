// Corpses and short-lived entities in the zone state (docs/server/zone-state.md 3.4, 3.5, 16.8; slice S5-6): NPC
// corpses (loot, coin, look, decay and unlock timers, who may loot, the looter now, the uid of the NPC that died), the
// runtime fields of player corpses (the player DB holds the rest), beacons, auras and encounters (the C++ entity; the
// Lua side is S5-9's). The records are common/zone_state/corpse_records.h; ZoneAccess::Apply (zone/zone_state.cpp)
// calls PrepareShortLived before it gives out entity ids and ApplyShortLived once the NPCs have theirs.

#include "zone/zone_state.h"

#include "common/eq_packet_structs.h"
#include "common/strings.h"
#include "zone/aura.h"
#include "zone/beacon.h"
#include "zone/client.h"
#include "zone/corpse.h"
#include "zone/encounter.h"
#include "zone/entity.h"
#include "zone/mob.h"
#include "zone/npc.h"
#include "zone/questmgr.h"
#include "zone/zonedb.h"
#ifdef LUA_EQEMU
#include "zone/lua_encounter_state.h"
#endif

#include <algorithm>
#include <cstring>
#include <set>

#include "zone/zone_globals.h"

namespace hs::zone_state {

static_assert(kCorpseLooterSlots == MAX_LOOTERS, "corpse_records.h kCorpseLooterSlots");
static_assert(kBeaconNoSpell == UINT16_MAX, "corpse_records.h kBeaconNoSpell (Beacon::Beacon)");

// The steps of a load in place between PrepareShortLived and ApplyShortLived.
struct ShortLivedLoad {
	struct CorpsePlace {
		Corpse                   *corpse = nullptr;
		uint64                    uid = 0;
		const NpcCorpseRecord    *npc = nullptr;    // an NPC corpse's record
		const PlayerCorpseRecord *player = nullptr; // or a player corpse's
		bool                      fresh = false;
		uint16                    old_id = 0;
	};
	struct BeaconPlace {
		Beacon             *beacon = nullptr;
		uint64              uid = 0;
		const BeaconRecord *record = nullptr;
		bool                fresh = false;
	};
	struct AuraPlace {
		Aura                  *aura = nullptr;
		uint64                 uid = 0;
		const AuraStateRecord *record = nullptr;
		bool                   fresh = false;
		uint16                 old_id = 0;
	};
	struct EncounterPlace {
		Encounter             *encounter = nullptr;
		uint64                 uid = 0;
		const EncounterRecord *record = nullptr;
		bool                   fresh = false;
	};
	std::vector<CorpsePlace>    corpses;
	std::vector<BeaconPlace>    beacons;
	std::vector<AuraPlace>      auras;
	std::vector<EncounterPlace> encounters;
	enum class Kind : uint8 { kCorpse, kBeacon, kAura, kEncounter };
	std::vector<std::pair<Kind, size_t>> jobs; // per RekeyJob given out: what it places
};

void ShortLivedLoadDeleter::operator()(ShortLivedLoad *p) const
{
	delete p;
}

namespace {

constexpr uint32 kNotLooted = 0xFFFFFFFF; // Corpse::m_being_looted_by_entity_id when nobody loots

std::string Hex(uint64 v)
{
	return fmt::format("0x{:016x}", v);
}

std::string CharField(const char *s, size_t n)
{
	return std::string(s, strnlen(s, n));
}

MobRef RefOf(Mob *m)
{
	MobRef r;
	if (!m) {
		return r;
	}
	r.entity_id = m->GetID();
	r.uid       = m->GetUid();
	if (m->IsClient()) {
		r.character_id = m->CastToClient()->CharacterID();
	}
	return r;
}

NpcLootItemRecord LootToRecord(const LootItem &i)
{
	NpcLootItemRecord r;
	r.item_id             = i.item_id;
	r.charges             = i.charges;
	r.equip_slot          = i.equip_slot;
	r.lootslot            = i.lootslot;
	r.aug[0]              = i.aug_1;
	r.aug[1]              = i.aug_2;
	r.aug[2]              = i.aug_3;
	r.aug[3]              = i.aug_4;
	r.aug[4]              = i.aug_5;
	r.aug[5]              = i.aug_6;
	r.attuned             = i.attuned;
	r.custom_data         = i.custom_data;
	r.ornament_icon       = i.ornamenticon;
	r.ornament_idfile     = i.ornamentidfile;
	r.ornament_hero_model = i.ornament_hero_model;
	r.trivial_min_level   = i.trivial_min_level;
	r.trivial_max_level   = i.trivial_max_level;
	r.npc_min_level       = i.npc_min_level;
	r.npc_max_level       = i.npc_max_level;
	r.lootdrop_id         = i.lootdrop_id;
	return r;
}

LootItem *RecordToLoot(const NpcLootItemRecord &r)
{
	auto i = new LootItem{};
	i->item_id             = r.item_id;
	i->charges             = r.charges;
	i->equip_slot          = r.equip_slot;
	i->lootslot            = r.lootslot;
	i->aug_1               = r.aug[0];
	i->aug_2               = r.aug[1];
	i->aug_3               = r.aug[2];
	i->aug_4               = r.aug[3];
	i->aug_5               = r.aug[4];
	i->aug_6               = r.aug[5];
	i->attuned             = r.attuned;
	i->custom_data         = r.custom_data;
	i->ornamenticon        = r.ornament_icon;
	i->ornamentidfile      = r.ornament_idfile;
	i->ornament_hero_model = r.ornament_hero_model;
	i->trivial_min_level   = r.trivial_min_level;
	i->trivial_max_level   = r.trivial_max_level;
	i->npc_min_level       = r.npc_min_level;
	i->npc_max_level       = r.npc_max_level;
	i->lootdrop_id         = r.lootdrop_id;
	return i;
}

} // namespace

// Corpse::m_allowed_looters as slots and back (zone/zone_state.h; zone/zone_effects.cpp uses them too).
LooterSlots LootersOf(const int *slots)
{
	LooterSlots out;
	for (size_t i = 0; i < MAX_LOOTERS; ++i) {
		out.push_back(slots[i] > 0 ? static_cast<uint32>(slots[i]) : 0u);
	}
	while (!out.empty() && out.back() == 0) {
		out.pop_back();
	}
	return out;
}

void SetLooters(int *slots, const LooterSlots &in)
{
	for (size_t i = 0; i < MAX_LOOTERS; ++i) {
		slots[i] = i < in.size() ? static_cast<int>(in[i]) : 0;
	}
}

namespace {

// The mob a saved reference names here (ResolveRef), or nullptr.
Mob *Resolve(const MobRef &ref, const MobLookup &lookup)
{
	uint16 id = 0;
	if (ref.empty() || ResolveRef(ref, lookup, id) == RefFound::kNone) {
		return nullptr;
	}
	return entity_list.GetMob(id);
}

// An aura's owner as the live zone names it before the load re-keys anything: a mob with the saved uid, else the
// player with the saved character id (for the pairing key).
uint16 OwnerHereBeforeLoad(const MobRef &owner)
{
	if (owner.uid != 0) {
		for (const auto &[id, m] : entity_list.GetMobList()) {
			if (m && m->GetUid() == owner.uid) {
				return id;
			}
		}
	}
	if (owner.character_id != 0) {
		Client *c = entity_list.GetClientByCharID(owner.character_id);
		return c ? c->GetID() : 0;
	}
	return 0;
}

std::string TimerLeft(const Timer &t)
{
	if (!t.Enabled()) {
		return "off";
	}
	return fmt::format("{}s", t.GetRemainingTime() / 1000);
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Gather

void ZoneAccess::GatherShortLived(ShortLivedState &out)
{
	out                 = ShortLivedState{};
	out.has_corpses     = true;
	out.has_short_lived = true;

	for (const auto &[id, c] : entity_list.corpse_list) {
		if (!c || c->m_player_corpse_depop) {
			continue; // on its way out (buried, summoned away, deleted)
		}
		MobRef looter;
		if (c->m_being_looted_by_entity_id != kNotLooted) {
			looter = RefOf(entity_list.GetClientByID(static_cast<uint16>(c->m_being_looted_by_entity_id)));
		}
		if (c->IsPlayerCorpse()) {
			if (c->m_corpse_db_id == 0) {
				continue; // not in the player DB (yet): nothing a load could find it by
			}
			PlayerCorpseRecord r;
			r.entity_id         = id;
			r.corpse_db_id      = c->m_corpse_db_id;
			r.character_id      = c->m_character_id;
			r.decay_timer       = Settled(c->m_corpse_decay_timer.SaveState());
			r.rez_timer         = Settled(c->m_corpse_rezzable_timer.SaveState());
			r.graveyard_timer   = Settled(c->m_corpse_graveyard_timer.SaveState());
			r.unlock_timer      = Settled(c->m_corpse_delay_timer.SaveState());
			r.looters           = LootersOf(c->m_allowed_looters);
			r.locked            = c->m_is_locked;
			r.looter            = looter;
			r.loot_request_type = looter.empty() ? 0 : static_cast<uint32>(c->m_loot_request_type);
			r.rezzed            = c->m_rez;
			r.remaining_rez_ms  = c->m_remaining_rez_time;
			r.owner_online      = c->m_is_owner_online;
			r.consent_group_id  = c->m_consented_group_id;
			r.consent_raid_id   = c->m_consented_raid_id;
			r.consent_guild_id  = c->m_consented_guild_id;
			r.consent_names     = c->m_consented_player_names;
			out.player_corpses[c->GetUid()] = std::move(r);
			continue;
		}
		NpcCorpseRecord r;
		r.entity_id    = id;
		r.npc_type_id  = c->npctype_id;
		r.npc_uid      = c->m_npc_uid;
		r.name         = CharField(c->corpse_name, sizeof(c->corpse_name));
		r.x            = c->m_Position.x;
		r.y            = c->m_Position.y;
		r.z            = c->m_Position.z;
		r.heading      = c->m_Position.w;
		r.race         = c->race;
		r.gender       = c->gender;
		r.class_id     = c->class_;
		r.deity        = c->deity;
		r.level        = c->level;
		r.texture      = c->texture;
		r.helm_texture = c->helmtexture;
		r.size         = c->size;
		r.use_model    = c->use_model;
		for (const LootItem *i : c->m_item_list) {
			if (i) {
				r.loot_items.push_back(LootToRecord(*i));
			}
		}
		r.copper            = c->m_copper;
		r.silver            = c->m_silver;
		r.gold              = c->m_gold;
		r.platinum          = c->m_platinum;
		r.decay_timer       = Settled(c->m_corpse_decay_timer.SaveState());
		r.unlock_timer      = Settled(c->m_corpse_delay_timer.SaveState());
		r.looters           = LootersOf(c->m_allowed_looters);
		r.locked            = c->m_is_locked;
		r.player_kill_item  = c->m_player_kill_item;
		r.looter            = looter;
		r.loot_request_type = looter.empty() ? 0 : static_cast<uint32>(c->m_loot_request_type);
		r.entity_variables  = c->m_EntityVariables;
		out.npc_corpses[c->GetUid()] = std::move(r);
	}

	for (const auto &[id, b] : entity_list.beacon_list) {
		if (!b || b->remove_me) {
			continue;
		}
		BeaconRecord r;
		r.entity_id     = id;
		r.x             = b->m_Position.x;
		r.y             = b->m_Position.y;
		r.z             = b->m_Position.z;
		r.heading       = b->m_Position.w;
		r.remove_timer  = Settled(b->remove_timer.SaveState());
		r.spell_id      = b->spell_id;
		r.resist_adjust = b->resist_adjust;
		r.iterations    = b->spell_iterations;
		r.spell_timer   = Settled(b->spell_timer.SaveState());
		r.max_targets   = b->max_targets;
		if (b->caster_id != 0) {
			r.caster = RefOf(entity_list.GetMob(b->caster_id));
		}
		out.beacons[b->GetUid()] = r;
	}

	for (const auto &[id, n] : entity_list.npc_list) {
		if (!n || !n->IsAura() || n->GetDepop()) {
			continue;
		}
		auto *a     = static_cast<Aura *>(n);
		Mob  *owner = entity_list.GetMob(static_cast<uint16>(a->m_owner));
		if (!owner) {
			continue; // Aura::Process depops it at its next tick
		}
		AuraStateRecord r;
		r.entity_id     = id;
		r.aura_spell_id = a->aura_id;
		r.spell_id      = a->spell_id;
		r.owner         = RefOf(owner);
		for (int i = 0; i < owner->trap_mgr.count && i < AURA_HARDCAP; ++i) {
			if (owner->trap_mgr.auras[i].aura == a) {
				r.trap = true;
				r.icon = owner->trap_mgr.auras[i].icon;
			}
		}
		for (int i = 0; i < owner->aura_mgr.count && i < AURA_HARDCAP; ++i) {
			if (owner->aura_mgr.auras[i].aura == a) {
				r.icon = owner->aura_mgr.auras[i].icon;
			}
		}
		r.x            = a->m_Position.x;
		r.y            = a->m_Position.y;
		r.z            = a->m_Position.z;
		r.heading      = a->m_Position.w;
		r.remove_timer = Settled(a->remove_timer.SaveState());
		r.cast_timer   = Settled(a->cast_timer.SaveState());
		for (int target : a->casted_on) {
			if (Mob *m = entity_list.GetMob(static_cast<uint16>(target))) {
				r.casted_on.push_back(RefOf(m));
			}
		}
		r.name = CharField(a->name, sizeof(a->name));
		out.auras[a->GetUid()] = std::move(r);
	}

	for (const auto &[id, e] : entity_list.encounter_list) {
		if (!e || e->remove_me) {
			continue;
		}
		EncounterRecord r;
		r.entity_id = id;
		r.name      = e->GetEncounterName();
		out.encounters[e->GetUid()] = r;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Load, first half: pair, remove, make; one job per carried entity.

namespace {

// Takes an aura out of a mob's aura or trap list (by pointer), keeping the others in order. True when it was there.
bool DropFromAuraList(Mob::AuraMgr &mgr, Aura *a)
{
	for (int i = 0; i < mgr.count && i < AURA_HARDCAP; ++i) {
		if (mgr.auras[i].aura != a) {
			continue;
		}
		for (int k = i; k + 1 < mgr.count && k + 1 < AURA_HARDCAP; ++k) {
			mgr.auras[k] = mgr.auras[k + 1];
		}
		mgr.auras[mgr.count - 1] = Mob::AuraInfo();
		--mgr.count;
		return true;
	}
	return false;
}

// Closes the loot window of each client looting the corpse that held `old_id` (its window and its OP_EndLootRequest
// name that id, which a load may give to another corpse or to nothing), except the client `keep_id`.
void CloseLootWindows(uint16 old_id, uint32 keep_id)
{
	if (old_id == 0) {
		return;
	}
	for (const auto &[id, cl] : entity_list.GetClientList()) {
		if (cl && cl->IsLooting() == old_id && cl->GetID() != keep_id) {
			Corpse::SendEndLootErrorPacket(cl);
			cl->SetLooting(0);
		}
	}
}

} // namespace

ShortLivedLoadPtr ZoneAccess::PrepareShortLived(const ShortLivedState &in, std::vector<std::string> &notes,
	EntityIdRemap &remap, LoadRefresh *refresh, std::vector<RekeyJob> &jobs)
{
	ShortLivedLoadPtr load(new ShortLivedLoad);
	using Kind = ShortLivedLoad::Kind;

	if (!in.has_corpses) {
		notes.push_back("the state has no corpses section (written before S5-6): the corpses here stay as they are");
	} else {
		// NPC corpses: uid, then NPC type and name in entity id order.
		std::vector<Corpse *>         live;
		std::vector<ShortLivedLive>   live_desc;
		std::map<uint32, Corpse *>    players_here;
		for (const auto &[id, c] : entity_list.corpse_list) {
			if (!c || c->m_player_corpse_depop) {
				continue;
			}
			if (c->IsPlayerCorpse()) {
				if (c->m_corpse_db_id != 0) {
					players_here[c->m_corpse_db_id] = c;
				}
				continue;
			}
			live.push_back(c);
			live_desc.push_back(ShortLivedLive{c->GetUid(), id,
				NpcCorpseKey(c->npctype_id, CharField(c->corpse_name, sizeof(c->corpse_name)))});
		}
		std::vector<ShortLivedSaved> saved;
		for (const auto &[uid, r] : in.npc_corpses) {
			saved.push_back(ShortLivedSaved{uid, r.entity_id, NpcCorpseKey(r.npc_type_id, r.name)});
		}
		const ShortLivedPairing pairing = PairShortLived(live_desc, saved);
		for (const auto &[i, uid] : pairing.pairs) {
			ShortLivedLoad::CorpsePlace p;
			p.corpse = live[i];
			p.uid    = uid;
			p.npc    = &in.npc_corpses.at(uid);
			p.old_id = live[i]->GetID();
			load->corpses.push_back(p);
		}
		for (size_t i : pairing.remove) {
			Corpse      *c  = live[i];
			const uint16 id = c->GetID();
			notes.push_back(fmt::format("NPC corpse {} (entity {}) is not in the state: removed", c->GetName(), id));
			CloseLootWindows(id, kNotLooted);
			remap.removed.insert(id);
			entity_list.corpse_list.erase(id);
			entity_list.free_ids.push(id);
			safe_delete(c); // ~Mob tells the clients
		}
		for (uint64 uid : pairing.create) {
			const NpcCorpseRecord &r = in.npc_corpses.at(uid);
			ShortLivedLoad::CorpsePlace p;
			p.corpse = new Corpse(r.npc_type_id, glm::vec4(r.x, r.y, r.z, r.heading), static_cast<uint8>(r.gender),
				static_cast<uint16>(r.race), static_cast<uint8>(r.class_id), static_cast<uint8>(r.deity),
				static_cast<uint8>(r.level), r.size, static_cast<uint8>(r.texture), static_cast<uint8>(r.helm_texture),
				static_cast<uint16>(r.use_model));
			strn0cpy(p.corpse->corpse_name, r.name.c_str(), sizeof(p.corpse->corpse_name));
			p.uid   = uid;
			p.npc   = &r;
			p.fresh = true;
			load->corpses.push_back(p);
		}
		if (!pairing.create.empty()) {
			notes.push_back(fmt::format("{} NPC corpse(s) of the state made", pairing.create.size()));
		}

		// Player corpses: the zone loaded them from the player DB; each record finds its corpse by corpse DB id.
		std::set<uint32> seen;
		for (const auto &[uid, r] : in.player_corpses) {
			auto it = players_here.find(r.corpse_db_id);
			if (it == players_here.end()) {
				notes.push_back(fmt::format("player corpse {} (character {}) of the state is not in this zone: the "
					"player DB holds where it is", r.corpse_db_id, r.character_id));
				continue;
			}
			if (!seen.insert(r.corpse_db_id).second) {
				// ReadShortLived refuses this; kept so one live corpse never goes under two ids.
				notes.push_back(fmt::format("player corpse {} is in the state twice: the second record is skipped",
					r.corpse_db_id));
				continue;
			}
			ShortLivedLoad::CorpsePlace p;
			p.corpse = it->second;
			p.uid    = uid;
			p.player = &r;
			p.old_id = it->second->GetID();
			load->corpses.push_back(p);
		}
		for (const auto &[db_id, c] : players_here) {
			if (!seen.count(db_id)) {
				notes.push_back(fmt::format("player corpse {} ({}) here is not in the state: it stays as the player DB "
					"has it", db_id, c->GetName()));
			}
		}
	}

	if (!in.has_short_lived) {
		notes.push_back("the state's traps section is older than S5-6: the beacons, auras and encounters here stay as "
			"they are");
	} else {
		// Beacons: uid, then spell.
		{
			std::vector<Beacon *>       live;
			std::vector<ShortLivedLive> live_desc;
			for (const auto &[id, b] : entity_list.beacon_list) {
				if (b && !b->remove_me) {
					live.push_back(b);
					live_desc.push_back(ShortLivedLive{b->GetUid(), id, BeaconKey(b->spell_id)});
				}
			}
			std::vector<ShortLivedSaved> saved;
			for (const auto &[uid, r] : in.beacons) {
				saved.push_back(ShortLivedSaved{uid, r.entity_id, BeaconKey(r.spell_id)});
			}
			const ShortLivedPairing pairing = PairShortLived(live_desc, saved);
			for (const auto &[i, uid] : pairing.pairs) {
				load->beacons.push_back(ShortLivedLoad::BeaconPlace{live[i], uid, &in.beacons.at(uid), false});
			}
			for (size_t i : pairing.remove) {
				Beacon      *b  = live[i];
				const uint16 id = b->GetID();
				remap.removed.insert(id);
				entity_list.beacon_list.erase(id);
				entity_list.free_ids.push(id);
				safe_delete(b);
			}
			if (!pairing.remove.empty()) {
				notes.push_back(fmt::format("{} beacon(s) not in the state removed", pairing.remove.size()));
			}
			for (uint64 uid : pairing.create) {
				const BeaconRecord &r = in.beacons.at(uid);
				auto b = new Beacon(glm::vec4(r.x, r.y, r.z, r.heading), 0);
				load->beacons.push_back(ShortLivedLoad::BeaconPlace{b, uid, &r, true});
			}
		}

		// Auras: uid, then owner (as the zone names it now) and aura spell.
		{
			std::vector<Aura *>         live;
			std::vector<ShortLivedLive> live_desc;
			for (const auto &[id, n] : entity_list.npc_list) {
				if (n && n->IsAura() && !n->GetDepop()) {
					auto *a = static_cast<Aura *>(n);
					live.push_back(a);
					live_desc.push_back(ShortLivedLive{a->GetUid(), id,
						AuraKey(entity_list.GetMob(static_cast<uint16>(a->m_owner)) ? static_cast<uint16>(a->m_owner) : 0,
							a->aura_id)});
				}
			}
			std::vector<ShortLivedSaved> saved;
			for (const auto &[uid, r] : in.auras) {
				saved.push_back(ShortLivedSaved{uid, r.entity_id, AuraKey(OwnerHereBeforeLoad(r.owner), r.aura_spell_id)});
			}
			const ShortLivedPairing pairing = PairShortLived(live_desc, saved);
			for (const auto &[i, uid] : pairing.pairs) {
				load->auras.push_back(ShortLivedLoad::AuraPlace{live[i], uid, &in.auras.at(uid), false, live[i]->GetID()});
			}
			for (size_t i : pairing.remove) {
				Aura *a = live[i];
				if (Mob *owner = entity_list.GetMob(static_cast<uint16>(a->m_owner))) {
					const bool listed = DropFromAuraList(owner->aura_mgr, a);
					DropFromAuraList(owner->trap_mgr, a);
					if (listed && refresh && owner->IsClient()) {
						refresh->aura_windows.push_back(owner->CastToClient());
					}
				}
				notes.push_back(fmt::format("aura {} (entity {}) is not in the state: removed; buffs it cast stay until "
					"they fade", a->GetName(), a->GetID()));
				a->casted_on.clear();
				remap.removed.insert(a->GetID());
				RemoveNpcQuietly(a);
			}
			for (uint64 uid : pairing.create) {
				const AuraStateRecord &r = in.auras.at(uid);
				AuraRecord content{};
				if (!content_db.GetAuraEntry(r.aura_spell_id, content)) {
					notes.push_back(fmt::format("aura {}: aura spell {} has no auras row here: not made", r.name,
						r.aura_spell_id));
					continue;
				}
				const NPCType *base = content_db.LoadNPCTypesData(content.npc_type);
				if (!base) {
					notes.push_back(fmt::format("aura {}: NPC type {} is not in the content: not made", r.name,
						content.npc_type));
					continue;
				}
				auto type = new NPCType;
				memcpy(type, base, sizeof(NPCType));
				strn0cpy(type->name, content.name, sizeof(type->name));
				auto a = new Aura(type, glm::vec4(r.x, r.y, r.z, r.heading), 0, content);
				a->SetAuraID(r.aura_spell_id);
				load->auras.push_back(ShortLivedLoad::AuraPlace{a, uid, &r, true, 0});
			}
		}

		// Encounters: uid, then name.
		{
			std::vector<Encounter *>    live;
			std::vector<ShortLivedLive> live_desc;
			for (const auto &[id, e] : entity_list.encounter_list) {
				if (e && !e->remove_me) {
					live.push_back(e);
					live_desc.push_back(ShortLivedLive{e->GetUid(), id, EncounterKey(e->GetEncounterName())});
				}
			}
			std::vector<ShortLivedSaved> saved;
			for (const auto &[uid, r] : in.encounters) {
				saved.push_back(ShortLivedSaved{uid, r.entity_id, EncounterKey(r.name)});
			}
			const ShortLivedPairing pairing = PairShortLived(live_desc, saved);
			for (const auto &[i, uid] : pairing.pairs) {
				load->encounters.push_back(ShortLivedLoad::EncounterPlace{live[i], uid, &in.encounters.at(uid), false});
			}
			for (size_t i : pairing.remove) {
				Encounter *e  = live[i];
				const uint16 id = e->GetID();
				notes.push_back(fmt::format("encounter {} (entity {}) is not in the state: removed with its event "
					"registrations", e->GetEncounterName(), id));
				remap.removed.insert(id);
				RemoveEncounterQuietly(e);
			}
			// An encounter only the state has is made here; its Lua side (the script's state and its registrations)
			// is put in by the Lua step (6.2 step 7, LuaParser::ApplyZoneState), which removes it again when that
			// side does not carry: made without it, it would be marked loaded with no events registered, and the
			// script's own eq.load_encounter would then return early, leaving the fight unscripted.
			for (uint64 uid : pairing.create) {
#ifdef LUA_EQEMU
				const EncounterRecord &r = in.encounters.at(uid);
				load->encounters.push_back(ShortLivedLoad::EncounterPlace{new Encounter(r.name.c_str()), uid, &r, true});
#else
				notes.push_back(fmt::format("encounter {} of the state is not made: this build has no Lua",
					in.encounters.at(uid).name));
#endif
			}
		}
	}

	// One job per carried entity.
	for (size_t k = 0; k < load->corpses.size(); ++k) {
		auto        &p    = load->corpses[k];
		Corpse      *c    = p.corpse;
		const uint16 want = p.npc ? p.npc->entity_id : p.player->entity_id;
		// The entity name ends in the id ("a_rat`s_corpse12", CalcCorpseName): made again from corpse_name.
		auto insert = [c](uint16 id) {
			static_cast<Entity *>(c)->SetID(id);
			strn0cpy(c->name, c->corpse_name, sizeof(c->name));
			c->CalcCorpseName();
			entity_list.corpse_list.emplace(id, c);
		};
		if (p.fresh) {
			jobs.push_back(RekeyJob{"NPC corpse", 0, want, [] {}, insert});
		} else {
			jobs.push_back(RekeyJob{p.npc ? "NPC corpse" : "player corpse", c->GetID(), want,
				[c, cur = c->GetID()] { entity_list.corpse_list.erase(cur); }, insert});
		}
		load->jobs.emplace_back(Kind::kCorpse, k);
	}
	for (size_t k = 0; k < load->beacons.size(); ++k) {
		Beacon *b = load->beacons[k].beacon;
		auto insert = [b](uint16 id) {
			static_cast<Entity *>(b)->SetID(id);
			entity_list.beacon_list.emplace(id, b);
		};
		if (load->beacons[k].fresh) {
			jobs.push_back(RekeyJob{"beacon", 0, load->beacons[k].record->entity_id, [] {}, insert});
		} else {
			jobs.push_back(RekeyJob{"beacon", b->GetID(), load->beacons[k].record->entity_id,
				[b, cur = b->GetID()] { entity_list.beacon_list.erase(cur); }, insert});
		}
		load->jobs.emplace_back(Kind::kBeacon, k);
	}
	for (size_t k = 0; k < load->auras.size(); ++k) {
		Aura *a = load->auras[k].aura;
		if (load->auras[k].fresh) {
			jobs.push_back(RekeyJob{"aura", 0, load->auras[k].record->entity_id, [] {},
				[a](uint16 id) { AddNpcQuietly(a, id); }});
		} else {
			jobs.push_back(RekeyJob{"aura", a->GetID(), load->auras[k].record->entity_id, [a] { DetachNpcId(a); },
				[a](uint16 id) { AttachNpcId(a, id); }});
		}
		load->jobs.emplace_back(Kind::kAura, k);
	}
	for (size_t k = 0; k < load->encounters.size(); ++k) {
		Encounter *e = load->encounters[k].encounter;
		auto insert = [e](uint16 id) {
			static_cast<Entity *>(e)->SetID(id);
			entity_list.encounter_list.emplace(id, e);
		};
		if (load->encounters[k].fresh) {
			jobs.push_back(RekeyJob{"encounter", 0, load->encounters[k].record->entity_id, [] {}, insert});
		} else {
			jobs.push_back(RekeyJob{"encounter", e->GetID(), load->encounters[k].record->entity_id,
				[e, cur = e->GetID()] { entity_list.encounter_list.erase(cur); }, insert});
		}
		load->jobs.emplace_back(Kind::kEncounter, k);
	}
	return load;
}

void ZoneAccess::ShortLivedUnplaced(ShortLivedLoad &load, size_t job, std::vector<std::string> &notes)
{
	if (job >= load.jobs.size()) {
		return;
	}
	using Kind = ShortLivedLoad::Kind;
	const auto [kind, k] = load.jobs[job];
	switch (kind) {
		case Kind::kCorpse:
			if (load.corpses[k].fresh) {
				safe_delete(load.corpses[k].corpse);
				notes.push_back("an NPC corpse of the state is not made: no entity id is free");
			}
			break;
		case Kind::kBeacon:
			if (load.beacons[k].fresh) {
				safe_delete(load.beacons[k].beacon);
			}
			break;
		case Kind::kAura:
			if (load.auras[k].fresh) {
				safe_delete(load.auras[k].aura);
			}
			break;
		case Kind::kEncounter:
			if (load.encounters[k].fresh) {
				safe_delete(load.encounters[k].encounter);
			}
			break;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Load, second half: each record into its entity.

void ZoneAccess::ApplyShortLived(ShortLivedLoad &load, const MobLookup &lookup, std::vector<std::string> &notes,
	LoadRefresh *refresh)
{
	// Corpses.
	for (auto &p : load.corpses) {
		Corpse *c = p.corpse;
		if (!c) {
			continue;
		}
		c->m_uid = p.uid;
		const bool rekeyed = !p.fresh && c->GetID() != p.old_id;
		const auto looter_of = [&](const MobRef &ref, uint32 request_type) {
			Mob *m = Resolve(ref, lookup);
			if (!ref.empty() && (!m || !m->IsClient())) {
				notes.push_back(fmt::format("corpse {}: its looter {} is not here: nobody loots it now", c->GetName(),
					ref.character_id));
			}
			if (m && m->IsClient()) {
				c->m_being_looted_by_entity_id = m->GetID();
				c->m_loot_request_type         = static_cast<LootRequestType>(request_type);
			} else {
				c->m_being_looted_by_entity_id = kNotLooted;
				c->m_loot_request_type         = LootRequestType::Forbidden;
			}
		};
		// The loot windows open on it name its old id. Re-keyed, every one closes (and the lock with the looter's own);
		// kept, all but the looter the state names close.
		const auto settle_windows = [&]() {
			if (p.fresh) {
				return;
			}
			if (!rekeyed) {
				CloseLootWindows(p.old_id, c->m_being_looted_by_entity_id);
				return;
			}
			Client *looter = c->IsBeingLooted() ?
				entity_list.GetClientByID(static_cast<uint16>(c->m_being_looted_by_entity_id)) : nullptr;
			if (looter && looter->IsLooting() == p.old_id) {
				c->ResetLooter();
			}
			CloseLootWindows(p.old_id, kNotLooted);
		};
		if (p.player) {
			const PlayerCorpseRecord &r = *p.player;
			c->m_corpse_decay_timer.LoadState(r.decay_timer);
			c->m_corpse_rezzable_timer.LoadState(r.rez_timer);
			c->m_corpse_graveyard_timer.LoadState(r.graveyard_timer);
			c->m_corpse_delay_timer.LoadState(r.unlock_timer);
			SetLooters(c->m_allowed_looters, r.looters);
			c->m_is_locked              = r.locked;
			c->m_rez                    = r.rezzed;
			c->m_remaining_rez_time     = r.remaining_rez_ms;
			c->m_is_owner_online        = r.owner_online;
			c->m_consented_group_id     = r.consent_group_id;
			c->m_consented_raid_id      = r.consent_raid_id;
			c->m_consented_guild_id     = r.consent_guild_id;
			c->m_consented_player_names = r.consent_names;
			looter_of(r.looter, r.loot_request_type);
			settle_windows();
			if (r.character_id != c->m_character_id) {
				notes.push_back(fmt::format("player corpse {}: character {} in the state, {} here (the player DB's "
					"kept)", r.corpse_db_id, r.character_id, c->m_character_id));
			}
			if (refresh && rekeyed) {
				refresh->corpses.push_back(LoadRefresh::CorpseShown{c, p.old_id});
			}
			continue;
		}
		const NpcCorpseRecord &r = *p.npc;
		const std::string before = fmt::format("{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}", c->m_Position.x, c->m_Position.y,
			c->m_Position.z, c->m_Position.w, c->race, c->gender, c->texture, c->helmtexture, c->size, c->level,
			c->m_item_list.size());
		c->m_npc_uid  = r.npc_uid;
		c->npctype_id = r.npc_type_id;
		if (CharField(c->corpse_name, sizeof(c->corpse_name)) != r.name) {
			strn0cpy(c->corpse_name, r.name.c_str(), sizeof(c->corpse_name));
			strn0cpy(c->name, c->corpse_name, sizeof(c->name));
			c->CalcCorpseName();
		}
		c->m_Position  = glm::vec4(r.x, r.y, r.z, r.heading);
		c->race        = static_cast<uint16>(r.race);
		c->gender      = static_cast<uint8>(r.gender);
		c->class_      = static_cast<uint8>(r.class_id);
		c->deity       = static_cast<uint16>(r.deity);
		c->level       = static_cast<uint8>(r.level);
		c->texture     = static_cast<uint8>(r.texture);
		c->helmtexture = static_cast<uint8>(r.helm_texture);
		c->size        = r.size;
		c->use_model   = static_cast<uint16>(r.use_model);
		for (LootItem *i : c->m_item_list) {
			safe_delete(i);
		}
		c->m_item_list.clear();
		for (const auto &i : r.loot_items) {
			c->m_item_list.push_back(RecordToLoot(i));
		}
		c->m_copper   = r.copper;
		c->m_silver   = r.silver;
		c->m_gold     = r.gold;
		c->m_platinum = r.platinum;
		c->m_corpse_decay_timer.LoadState(r.decay_timer);
		c->m_corpse_delay_timer.LoadState(r.unlock_timer);
		SetLooters(c->m_allowed_looters, r.looters);
		c->m_is_locked        = r.locked;
		c->m_player_kill_item = r.player_kill_item;
		looter_of(r.looter, r.loot_request_type);
		settle_windows();
		c->m_EntityVariables = r.entity_variables;
		c->BumpStateGeneration();
		c->UpdateEquipmentLight();
		c->UpdateActiveLight();
		const std::string after = fmt::format("{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}", c->m_Position.x, c->m_Position.y,
			c->m_Position.z, c->m_Position.w, c->race, c->gender, c->texture, c->helmtexture, c->size, c->level,
			c->m_item_list.size());
		if (refresh && (p.fresh || rekeyed || before != after)) {
			refresh->corpses.push_back(LoadRefresh::CorpseShown{c, static_cast<uint16>(p.fresh ? 0 : p.old_id)});
		}
	}

	// Beacons.
	for (auto &p : load.beacons) {
		Beacon *b = p.beacon;
		if (!b) {
			continue;
		}
		const BeaconRecord &r = *p.record;
		b->m_uid           = p.uid;
		b->m_Position      = glm::vec4(r.x, r.y, r.z, r.heading);
		b->remove_timer.LoadState(r.remove_timer);
		b->spell_id         = r.spell_id;
		b->resist_adjust    = static_cast<int16>(r.resist_adjust);
		b->spell_iterations = r.iterations;
		b->spell_timer.LoadState(r.spell_timer);
		b->max_targets      = r.max_targets;
		Mob *caster         = Resolve(r.caster, lookup);
		b->caster_id        = caster ? caster->GetID() : 0;
		if (!caster && !r.caster.empty()) {
			notes.push_back(fmt::format("beacon {}: its caster is not here: its spell ends at its next wave", b->GetID()));
		}
	}

	// Auras: each with its owner, in the owner's aura or trap list.
	for (auto &p : load.auras) {
		Aura *a = p.aura;
		if (!a) {
			continue;
		}
		const AuraStateRecord &r = *p.record;
		Mob *owner = Resolve(r.owner, lookup);
		Mob *was   = p.fresh ? nullptr : entity_list.GetMob(static_cast<uint16>(a->m_owner));
		if (was && was != owner) {
			const bool listed = DropFromAuraList(was->aura_mgr, a);
			DropFromAuraList(was->trap_mgr, a);
			if (listed && refresh && was->IsClient()) {
				refresh->aura_windows.push_back(was->CastToClient());
			}
		}
		Mob::AuraMgr *mgr = owner ? (r.trap ? &owner->trap_mgr : &owner->aura_mgr) : nullptr;
		if (owner) {
			DropFromAuraList(r.trap ? owner->aura_mgr : owner->trap_mgr, a); // listed in the other list before
		}
		int slot = -1;
		if (mgr) {
			for (int i = 0; i < mgr->count && i < AURA_HARDCAP; ++i) {
				if (mgr->auras[i].aura == a) {
					slot = i;
				}
			}
			if (slot < 0 && mgr->count < AURA_HARDCAP) {
				slot = mgr->count++;
				mgr->auras[slot]      = Mob::AuraInfo();
				mgr->auras[slot].aura = a;
				mgr->auras[slot].icon = r.icon;
				strn0cpy(mgr->auras[slot].name, a->GetCleanName(), sizeof(mgr->auras[slot].name));
			}
		}
		if (slot < 0) {
			// Left with no owner: Aura::Process depops it at its next tick and its id goes back to the queue then (the
			// queue is rebuilt from the id plan after this, so it is not removed here).
			notes.push_back(fmt::format("aura {}: {}: it goes at the next tick", r.name,
				owner ? "its owner has no free aura slot" : "its owner is not here"));
			a->m_uid   = p.uid;
			a->m_owner = 0;
			a->casted_on.clear();
			a->spawned_for.clear();
			p.aura = nullptr;
			continue;
		}
		const bool listed_changed = mgr->auras[slot].spawn_id != a->GetID() || mgr->auras[slot].icon != r.icon;
		mgr->auras[slot].spawn_id = a->GetID();
		mgr->auras[slot].icon     = r.icon;
		if (listed_changed && refresh && owner->IsClient() && !r.trap) {
			refresh->aura_windows.push_back(owner->CastToClient());
		}

		a->m_uid      = p.uid;
		a->m_owner    = owner->GetID();
		a->aura_id    = r.aura_spell_id;
		a->spell_id   = r.spell_id;
		a->m_Position = glm::vec4(r.x, r.y, r.z, r.heading);
		a->remove_timer.LoadState(r.remove_timer);
		a->cast_timer.LoadState(r.cast_timer);
		a->casted_on.clear();
		for (const auto &m : r.casted_on) {
			if (Mob *t = Resolve(m, lookup)) {
				a->casted_on.insert(t->GetID());
			}
		}
		const std::string now = CharField(a->name, sizeof(a->name));
		if (now != r.name && !r.name.empty()) {
			Mob *holder = entity_list.GetMob(r.name.c_str());
			if (!holder || holder == a) {
				strn0cpy(a->name, r.name.c_str(), sizeof(a->name));
			} else {
				notes.push_back(fmt::format("aura {}: the name is taken here, it keeps {}", r.name, now));
			}
		}
		if (p.fresh || a->GetID() != p.old_id || now != CharField(a->name, sizeof(a->name))) {
			// The clients it was shown to see it again under its id now (Aura::ProcessSpawns).
			if (refresh && !p.fresh) {
				refresh->aura_old_ids.push_back(p.old_id);
			}
			a->spawned_for.clear();
		}
	}

	// Encounters: the entity, in this zone's encounter map. Its Lua side (the script's state and registrations) is
	// the Lua step's (S5-9): an encounter made here is marked for it, and set up or removed there.
	for (auto &p : load.encounters) {
		Encounter *e = p.encounter;
		if (!e) {
			continue;
		}
		e->m_uid = p.uid;
#ifdef LUA_EQEMU
		auto &st = LuaEncounters();
		st.encounters[p.record->name] = e;
		st.loaded[p.record->name]     = true;
		if (p.fresh) {
			st.made_by_load.insert(p.record->name);
		}
#endif
	}
}

void ZoneAccess::RemoveEncounterQuietly(Encounter *e)
{
	if (!e) {
		return;
	}
	const uint16      id   = e->GetID();
	const std::string name = e->GetEncounterName();
#ifdef LUA_EQEMU
	// unload_encounter without its EVENT_ENCOUNTER_UNLOAD (rule 6): the registrations go with it.
	auto &st = LuaEncounters();
	for (auto it = st.events_registered.begin(); it != st.events_registered.end();) {
		it->second.remove_if([&](const lua_registered_event &ev) { return ev.encounter_name == name; });
		it = it->second.empty() ? st.events_registered.erase(it) : std::next(it);
	}
	if (st.encounters.count(name) && st.encounters[name] == e) {
		st.encounters.erase(name);
		st.loaded.erase(name);
	}
	st.made_by_load.erase(name);
#endif
	const bool quiet = quest_manager.IsQuiet();
	quest_manager.SetQuiet(true);
	quest_manager.stopalltimers(e); // its quest timers, without EVENT_TIMER_STOP
	quest_manager.SetQuiet(quiet);
	auto it = entity_list.encounter_list.find(id);
	if (it != entity_list.encounter_list.end() && it->second == e) {
		entity_list.encounter_list.erase(it);
		entity_list.free_ids.push(id);
	}
	safe_delete(e);
}

// ---------------------------------------------------------------------------------------------------------------------
// Clients in the zone (a load in place)

void ZoneAccess::SendShortLivedRemovals(const LoadRefresh &refresh)
{
	std::vector<uint16> ids;
	// Every corpse sent again goes first, its id kept or not (as SendLoadRefresh does for NPCs): a NewSpawn for an id
	// the client holds would leave a ghost or be ignored.
	for (const auto &c : refresh.corpses) {
		if (c.old_id != 0) {
			ids.push_back(c.old_id);
		}
	}
	ids.insert(ids.end(), refresh.aura_old_ids.begin(), refresh.aura_old_ids.end());
	for (uint16 id : ids) {
		auto app = new EQApplicationPacket(OP_DeleteSpawn, sizeof(DeleteSpawn_Struct));
		auto ds  = reinterpret_cast<DeleteSpawn_Struct *>(app->pBuffer);
		ds->spawn_id = id;
		ds->Decay    = 0;
		entity_list.QueueClients(nullptr, app, false);
		safe_delete(app);
	}
}

void ZoneAccess::SendShortLivedSpawns(const LoadRefresh &refresh)
{
	for (const auto &c : refresh.corpses) {
		c.corpse->Spawn();
	}
	std::set<Client *> windows(refresh.aura_windows.begin(), refresh.aura_windows.end());
	for (Client *c : windows) {
		if (!entity_list.IsMobInZone(c)) {
			continue;
		}
		// The aura window again: cleared (as Mob::RemoveAllAuras does), then each aura (as Mob::AddAura does).
		EQApplicationPacket reset(OP_UpdateAura, 4);
		reset.WriteUInt32(2);
		c->QueuePacket(&reset);
		for (int i = 0; i < c->aura_mgr.count && i < AURA_HARDCAP; ++i) {
			auto outapp      = new EQApplicationPacket(OP_UpdateAura, sizeof(AuraCreate_Struct));
			auto aura_create = reinterpret_cast<AuraCreate_Struct *>(outapp->pBuffer);
			aura_create->action    = 0;
			aura_create->type      = 1;
			strn0cpy(aura_create->aura_name, c->aura_mgr.auras[i].name, sizeof(aura_create->aura_name));
			aura_create->entity_id = c->aura_mgr.auras[i].spawn_id;
			aura_create->icon      = c->aura_mgr.auras[i].icon;
			c->FastQueuePacket(&outapp);
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// #zonestate corpses

void ZoneAccess::DescribeShortLived(const std::string &which, std::vector<std::string> &lines)
{
	const auto wants = [&](const char *kind) { return which.empty() || which == kind; };
	const auto who = [](uint32 id) -> std::string {
		if (id == 0 || id == kNotLooted) {
			return "none";
		}
		Mob *m = entity_list.GetMob(static_cast<uint16>(id));
		return m ? std::string(m->GetCleanName()) : fmt::format("#{}", id);
	};
	size_t npc_n = 0, player_n = 0;
	std::vector<std::pair<uint16, Corpse *>> corpses(entity_list.corpse_list.begin(), entity_list.corpse_list.end());
	std::sort(corpses.begin(), corpses.end());
	for (const auto &[id, c] : corpses) {
		if (!c || c->m_player_corpse_depop) {
			continue;
		}
		std::string looters;
		for (uint32 l : LootersOf(c->m_allowed_looters)) {
			looters += fmt::format("{}{}", looters.empty() ? "" : ",", l);
		}
		if (c->IsPlayerCorpse()) {
			++player_n;
			if (wants("player")) {
				lines.push_back(fmt::format("corpse player {} {} uid {} db {} char {} decay {} rez {} rezzed {} "
					"looters [{}] locked {} looter {}", id, c->GetName(), Hex(c->GetUid()), c->m_corpse_db_id,
					c->m_character_id, TimerLeft(c->m_corpse_decay_timer), TimerLeft(c->m_corpse_rezzable_timer),
					c->m_rez ? 1 : 0, looters, c->m_is_locked ? 1 : 0, who(c->m_being_looted_by_entity_id)));
			}
			continue;
		}
		++npc_n;
		if (!wants("npc")) {
			continue;
		}
		std::string loot;
		for (const LootItem *i : c->m_item_list) {
			if (i) {
				loot += fmt::format("{}{}x{}", loot.empty() ? "" : ",", i->item_id, i->charges);
			}
		}
		std::string vars;
		for (const auto &[k, v] : c->m_EntityVariables) {
			vars += fmt::format("{}{}={}", vars.empty() ? "" : ",", k, v);
		}
		lines.push_back(fmt::format("corpse npc {} {} uid {} npc_uid {} type {} at {:.1f},{:.1f},{:.1f} loot [{}] coin "
			"{}p{}g{}s{}c decay {} unlock {} looters [{}] locked {} looter {} vars [{}]", id, c->GetName(),
			Hex(c->GetUid()), Hex(c->m_npc_uid), c->npctype_id, c->m_Position.x, c->m_Position.y, c->m_Position.z, loot,
			c->m_platinum, c->m_gold, c->m_silver, c->m_copper, TimerLeft(c->m_corpse_decay_timer),
			TimerLeft(c->m_corpse_delay_timer), looters, c->m_is_locked ? 1 : 0, who(c->m_being_looted_by_entity_id),
			vars));
	}
	size_t beacon_n = 0;
	std::vector<std::pair<uint16, Beacon *>> beacons(entity_list.beacon_list.begin(), entity_list.beacon_list.end());
	std::sort(beacons.begin(), beacons.end());
	for (const auto &[id, b] : beacons) {
		if (!b || b->remove_me) {
			continue;
		}
		++beacon_n;
		if (wants("beacon")) {
			lines.push_back(fmt::format("beacon {} uid {} spell {} waves {} caster {} remove {} next {}", id,
				Hex(b->GetUid()), b->spell_id, b->spell_iterations, who(b->caster_id), TimerLeft(b->remove_timer),
				TimerLeft(b->spell_timer)));
		}
	}
	size_t aura_n = 0;
	std::vector<std::pair<uint16, NPC *>> npcs(entity_list.npc_list.begin(), entity_list.npc_list.end());
	std::sort(npcs.begin(), npcs.end());
	for (const auto &[id, n] : npcs) {
		if (!n || !n->IsAura() || n->GetDepop()) {
			continue;
		}
		++aura_n;
		auto *a = static_cast<Aura *>(n);
		if (!wants("aura")) {
			continue;
		}
		std::string on;
		for (int t : a->casted_on) {
			on += fmt::format("{}{}", on.empty() ? "" : ",", who(static_cast<uint32>(t)));
		}
		Mob *owner = entity_list.GetMob(static_cast<uint16>(a->m_owner));
		std::string listed = "none";
		if (owner) {
			for (int i = 0; i < owner->aura_mgr.count && i < AURA_HARDCAP; ++i) {
				if (owner->aura_mgr.auras[i].aura == a) {
					listed = fmt::format("aura:{}", owner->aura_mgr.auras[i].spawn_id);
				}
			}
			for (int i = 0; i < owner->trap_mgr.count && i < AURA_HARDCAP; ++i) {
				if (owner->trap_mgr.auras[i].aura == a) {
					listed = fmt::format("trap:{}", owner->trap_mgr.auras[i].spawn_id);
				}
			}
		}
		lines.push_back(fmt::format("aura {} {} uid {} owner {} listed {} aura_spell {} spell {} remove {} cast {} "
			"casted_on [{}]", id, a->GetName(), Hex(a->GetUid()), owner ? owner->GetCleanName() : "none", listed,
			a->aura_id, a->spell_id, TimerLeft(a->remove_timer), TimerLeft(a->cast_timer), on));
	}
	size_t encounter_n = 0;
	std::vector<std::pair<uint16, Encounter *>> encounters(entity_list.encounter_list.begin(),
		entity_list.encounter_list.end());
	std::sort(encounters.begin(), encounters.end());
	for (const auto &[id, e] : encounters) {
		if (!e || e->remove_me) {
			continue;
		}
		++encounter_n;
		if (wants("encounter")) {
			lines.push_back(fmt::format("encounter {} {} uid {}", id, e->GetEncounterName(), Hex(e->GetUid())));
		}
	}
	lines.insert(lines.begin(), fmt::format("corpses npc {} player {} beacons {} auras {} encounters {}", npc_n,
		player_n, beacon_n, aura_n, encounter_n));
}

void DescribeShortLived(const std::string &which, std::vector<std::string> &lines)
{
	ZoneAccess::DescribeShortLived(which, lines);
}

NpcLootItemRecord LootItemRecordOf(const LootItem &i)
{
	return LootToRecord(i);
}

LootItem *NewLootItem(const NpcLootItemRecord &r)
{
	return RecordToLoot(r);
}

} // namespace hs::zone_state
