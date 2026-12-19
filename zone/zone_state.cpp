#include "zone/zone_state.h"
#include "common/zone_state/cold.h"

#include "common/eqemu_logsys.h"
#include "common/hs_ground_items.h"
#include "common/hs_world_container.h"
#include "common/hs_build_id.h"
#include "common/content_registry.h"
#include "common/eq_packet_structs.h"
#include "common/linked_list.h"
#include "common/strings.h"
#include "common/races.h"
#include "common/retired_spells.h"
#include "common/rulesys.h"
#include "zone/aa.h"
#include "zone/client.h"
#include "zone/doors.h"
#include "zone/entity.h"
#include "zone/npc.h"
#include "zone/object.h"
#include "zone/questmgr.h"
#include "zone/water_map.h"
#include "zone/zonedb.h"
#include "zone/spawn2.h"
#include "zone/trap.h"
#include "zone/zone.h"
#include "zone/zone_content_feed.h"
#include "zone/zone_state_systems.h"
#include "common/zone_state/quest_records.h"
#include "common/zone_state/lua_records.h"
#include "common/zone_state/addon_records.h"
#ifdef LUA_EQEMU
#include "zone/addon_host.h"
#include "zone/lua_parser.h"
#include "zone/zone_owner.h"
#include "zone/zone_move.h"
#include "zone/reload_generations.h"
#include "common/hs_zone_move.h"
#endif

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>
#include <type_traits>
#include <unordered_set>

#include "zone/zone_globals.h"

namespace hs::zone_state {

namespace {

// S5-17 (zone-state.md 12): a move's state (TakeFull for_move) carries the recently freed ids with their age. Other
// takes leave them out: their ages change with the clock, so two takes of an unchanged zone would differ (verify,
// load in place and digest compare a state with the zone as it is).
thread_local bool t_carry_recent_freed = false;

std::optional<TimerState> SaveTimerPtr(const Timer *t)
{
	if (!t) {
		return std::nullopt;
	}
	return t->SaveState();
}

void LoadTimerPtr(Timer *&t, const std::optional<TimerState> &state)
{
	if (!state) {
		safe_delete(t);
		return;
	}
	if (!t) {
		t = new Timer();
	}
	t->LoadState(*state);
}

std::string Hex(uint64 v)
{
	char buf[24];
	snprintf(buf, sizeof(buf), "0x%016llx", static_cast<unsigned long long>(v));
	return buf;
}

} // namespace

// A door's quest-settable fields now, and as its content row (or its making) set them (S5-10).
DoorLook ZoneAccess::LookNow(const Doors *d)
{
	DoorLook l;
	l.name         = std::string(d->m_door_name, strnlen(d->m_door_name, sizeof(d->m_door_name)));
	l.x            = d->m_position.x;
	l.y            = d->m_position.y;
	l.z            = d->m_position.z;
	l.heading      = d->m_position.w;
	l.size         = d->m_size;
	l.incline      = d->m_incline;
	l.open_type    = d->m_open_type;
	l.invert_state = d->m_invert_state;
	l.lockpick     = d->m_lockpick;
	l.key_item     = d->m_key_item_id;
	l.no_keyring   = d->m_no_key_ring;
	return l;
}

DoorLook ZoneAccess::LookOriginal(const Doors *d)
{
	const auto &o = d->m_original;
	DoorLook    l;
	l.name         = std::string(o.name, strnlen(o.name, sizeof(o.name)));
	l.x            = o.position.x;
	l.y            = o.position.y;
	l.z            = o.position.z;
	l.heading      = o.position.w;
	l.size         = o.size;
	l.incline      = o.incline;
	l.open_type    = o.open_type;
	l.invert_state = o.invert_state;
	l.lockpick     = o.lockpick;
	l.key_item     = o.key_item;
	l.no_keyring   = o.no_key_ring;
	return l;
}

bool ZoneAccess::SetLook(Doors *d, const DoorLook &l)
{
	if (LookNow(d) == l) {
		return false;
	}
	memset(d->m_door_name, 0, sizeof(d->m_door_name));
	strn0cpy(d->m_door_name, l.name.c_str(), sizeof(d->m_door_name));
	d->m_position     = glm::vec4(l.x, l.y, l.z, l.heading);
	d->m_size         = static_cast<uint16>(l.size);
	d->m_incline      = l.incline;
	d->m_open_type    = static_cast<uint8>(l.open_type);
	d->m_invert_state = l.invert_state;
	d->m_lockpick     = static_cast<uint16>(l.lockpick);
	d->m_key_item_id  = l.key_item;
	d->m_no_key_ring  = static_cast<uint8>(l.no_keyring);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// NPCs (S5-3)

namespace {

static_assert(kSpecialAbilityMax == SpecialAbility::Max, "zone_records.h kSpecialAbilityMax");
static_assert(kSpecialAbilityParams == SpecialAbility::MaxParameters, "zone_records.h kSpecialAbilityParams");

// An entity whose id a load in place gives out (zone_state.h RekeyJob).
using IdJob = RekeyJob;

std::string CharField(const char *s, size_t n)
{
	return std::string(s, strnlen(s, n));
}

// The size an NPC of this type has right after its constructor (NPC::NPC): the type's, or the race's default.
float TypeSize(const NPCType *t)
{
	float size = t->size;
	if (size <= 0.0f) {
		size = GetRaceGenderDefaultHeight(t->race, t->gender);
	}
	if (t->race == Race::LavaDragon) {
		size = 5;
	}
	if (t->race == Race::Wurm) {
		size = 15;
	}
	return size;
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

bool EquipSlotValid(int16 slot)
{
	return slot >= EQ::invslot::EQUIPMENT_BEGIN && slot <= EQ::invslot::EQUIPMENT_END;
}

// FNV-1a over the fields of an NPC's own type data (NPC::NPCTypedata_ours) that the NPC and its record are built from.
// Stable across processes and builds (no std::hash, no padding bytes); never 0.
class TypeHasher {
public:
	template <typename T>
	TypeHasher &Add(const T &v)
	{
		static_assert(std::is_arithmetic_v<T>);
		unsigned char b[sizeof(T)];
		std::memcpy(b, &v, sizeof(T));
		return Bytes(b, sizeof(T));
	}
	TypeHasher &Text(const char *c, size_t cap)
	{
		const size_t n = strnlen(c, cap);
		Add(static_cast<uint32>(n));
		return Bytes(reinterpret_cast<const unsigned char *>(c), n);
	}
	uint64 Value() const { return h_ ? h_ : 1; }

private:
	TypeHasher &Bytes(const unsigned char *b, size_t n)
	{
		for (size_t i = 0; i < n; ++i) {
			h_ ^= b[i];
			h_ *= 1099511628211ULL;
		}
		return *this;
	}
	uint64 h_ = 14695981039346656037ULL;
};

uint64 NpcTypeHash(const NPCType *t)
{
	TypeHasher h;
	h.Text(t->name, sizeof(t->name)).Text(t->lastname, sizeof(t->lastname)).Text(t->special_abilities,
		sizeof(t->special_abilities));
	h.Add(t->npc_id).Add(t->level).Add(t->maxlevel).Add(t->scalerate).Add(t->race).Add(t->gender).Add(t->class_)
		.Add(t->bodytype).Add(t->texture).Add(t->helmtexture).Add(t->size).Add(t->runspeed).Add(t->light)
		.Add(t->max_hp).Add(t->current_hp).Add(t->Mana).Add(t->hp_regen).Add(t->mana_regen).Add(t->min_dmg)
		.Add(t->max_dmg).Add(t->attack_delay).Add(t->AC).Add(t->ATK).Add(t->STR).Add(t->STA).Add(t->DEX).Add(t->AGI)
		.Add(t->INT).Add(t->WIS).Add(t->CHA).Add(t->MR).Add(t->FR).Add(t->CR).Add(t->PR).Add(t->DR)
		.Add(t->loottable_id).Add(t->merchanttype).Add(t->npc_spells_id).Add(t->npc_faction_id).Add(t->findable)
		.Add(t->untargetable);
	return h.Value();
}

// The record's level roll (NpcRecord::rolled_level): 0 when LevelScale did not run or rolled the type's level.
uint32 RolledLevel(NPC *n, const NPCType *t)
{
	const uint8 rolled = n->GetRolledLevel();
	return rolled != 0 && rolled != t->level ? rolled : 0;
}

// What AddLootDrop sets from the items an NPC carries, set again from its loot now (a load re-equipped it): bow and
// arrow (any such item in the loot), and from the primary and secondary weapons the two-hander, facestab and the
// weapon player states (returned: Mob's player state is ZoneAccess's to set). Quiet: the player state goes out in the
// spawn packet a load in place sends again.
uint32 ReequipFlags(NPC *n, const LootItems &loot)
{
	uint32 state = 0;
	n->SetBowEquipped(false);
	n->SetArrowEquipped(false);
	n->SetTwoHanderEquipped(false);
	n->SetFacestab(false);
	for (const LootItem *i : loot) {
		const EQ::ItemData *d = i ? database.GetItem(i->item_id) : nullptr;
		if (!d) {
			continue;
		}
		if (d->ItemType == EQ::item::ItemTypeBow) {
			n->SetBowEquipped(true);
		}
		if (d->ItemType == EQ::item::ItemTypeArrow) {
			n->SetArrowEquipped(true);
		}
		if (i->equip_slot == EQ::invslot::slotPrimary) {
			if (d->Damage > 0) {
				state |= static_cast<uint32>(::PlayerState::PrimaryWeaponEquipped);
				if (!RuleB(Combat, ClassicNPCBackstab)) {
					n->SetFacestab(true);
				}
			}
			if (d->IsType2HWeapon()) {
				n->SetTwoHanderEquipped(true);
			}
		} else if (i->equip_slot == EQ::invslot::slotSecondary && d->Damage > 0) {
			state |= static_cast<uint32>(::PlayerState::SecondaryWeaponEquipped);
		}
	}
	return state;
}

// The Find window entry of an NPC under a given id (EntityList::UpdateFindableNPCState, which uses the NPC's own id).
void SendFindable(NPC *n, uint16 id, bool remove)
{
	if (!n || !n->IsFindable() || id == 0) {
		return;
	}
	EQApplicationPacket p(OP_SendFindableNPCs, sizeof(FindableNPC_Struct));
	auto *b       = reinterpret_cast<FindableNPC_Struct *>(p.pBuffer);
	b->Unknown109 = 0x16;
	b->Unknown110 = 0x06;
	b->Unknown111 = 0x24;
	b->Action     = remove ? 1 : 0;
	b->EntityID   = id;
	strn0cpy(b->Name, n->GetCleanName(), sizeof(b->Name));
	strn0cpy(b->LastName, n->GetLastName(), sizeof(b->LastName));
	b->Race  = n->GetRace();
	b->Class = n->GetClass();
	for (const auto &[cid, c] : entity_list.GetClientList()) {
		if (c) {
			c->QueuePacket(&p);
		}
	}
}

// After a load in place moved NPCs to other entity ids (or removed them), the ids other entities still hold: buffs'
// casters, pets' owners, follows, swarm pets' owners and targets, and players' extended targets (an id the load gave
// to another NPC would otherwise name that NPC). A removed NPC's own pets and swarm pets ~Mob already let go of.
void ApplyIdRemap(const EntityIdRemap &remap)
{
	if (remap.empty()) {
		return;
	}
	for (const auto &[id, m] : entity_list.GetMobList()) {
		if (!m) {
			continue;
		}
		if (Buffs_Struct *buffs = m->GetBuffs()) {
			const int slots = m->GetMaxTotalSlots();
			for (int b = 0; b < slots; ++b) {
				if (buffs[b].casterid != 0) { // an empty slot holds none
					buffs[b].casterid = remap(buffs[b].casterid);
				}
			}
		}
		if (m->GetOwnerID() != 0) {
			const uint32 owner = remap(m->GetOwnerID());
			if (owner != m->GetOwnerID() && owner != 0) {
				m->SetOwnerID(static_cast<uint16>(owner));
			}
		}
		if (m->GetFollowID() != 0) {
			m->SetFollowID(remap(m->GetFollowID()));
		}
		if (m->IsNPC()) {
			if (SwarmPet *sw = m->CastToNPC()->GetSwarmInfo()) {
				if (const uint32 owner = remap(sw->owner_id); owner != 0) {
					sw->owner_id = owner; // a removed owner's swarm pets ~Mob depopped
				}
				sw->target = remap(sw->target);
			}
		}
		if (m->IsClient()) {
			Client *c  = m->CastToClient();
			bool dirty = false;
			for (int x = 0; x < c->GetMaxXTargets(); ++x) {
				auto it = remap.moved.find(c->XTargets[x].ID); // a removed NPC ~Mob took off (RemoveFromTargets)
				if (c->XTargets[x].ID != 0 && it != remap.moved.end()) {
					c->XTargets[x].ID    = it->second;
					c->XTargets[x].dirty = true;
					dirty = true;
				}
			}
			if (dirty) {
				c->SendXTargetUpdates();
			}
		}
	}
}

} // namespace

bool ZoneAccess::CarriedNpc(NPC *n)
{
	// Not pets, swarm pets (with or without an owner), bots, mercs (S5-5), auras (S5-6) or horses: one class per NPC.
	return n && ClassifyCarried(CarryFactsOf(n)) == CarryClass::kNpc;
}

NpcRecord ZoneAccess::NpcToRecord(NPC *n, bool trap_trigger)
{
	const NPCType *t = n->NPCTypedata_ours ? n->NPCTypedata_ours : n->NPCTypedata;
	NpcRecord r;
	r.entity_id     = n->GetID();
	r.npc_type_id   = n->GetNPCTypeID();
	r.spawn2_id     = n->respawn2 ? n->respawn2->spawn2_id : 0;
	r.spawngroup_id = n->spawn_group_id;
	r.trap_trigger  = trap_trigger;
	r.name          = CharField(n->name, sizeof(n->name));
	const std::string last = CharField(n->lastname, sizeof(n->lastname));
	if (last != CharField(t->lastname, sizeof(t->lastname))) {
		r.last_name = last;
	}
	r.x       = n->m_Position.x;
	r.y       = n->m_Position.y;
	r.z       = n->m_Position.z;
	r.heading = n->m_Position.w;
	if (n->current_hp != n->max_hp) {
		r.hp = n->current_hp;
	}
	if (n->current_mana != n->max_mana) {
		r.mana = n->current_mana;
	}
	if (n->level != t->level) {
		r.level = n->level;
	}
	if (n->race != t->race) {
		r.race = n->race;
	}
	if (n->gender != t->gender) {
		r.gender = n->gender;
	}
	if (n->texture != t->texture) {
		r.texture = n->texture;
	}
	if (n->helmtexture != t->helmtexture) {
		r.helm_texture = n->helmtexture;
	}
	if (n->size != TypeSize(t)) {
		r.size = n->size;
	}
	r.appearance   = static_cast<uint32>(n->_appearance);
	r.invulnerable = n->invulnerable;
	r.targetable   = n->m_targetable;
	r.copper       = n->m_loot_copper;
	r.silver       = n->m_loot_silver;
	r.gold         = n->m_loot_gold;
	r.platinum     = n->m_loot_platinum;
	r.loot_items.reserve(n->m_loot_items.size());
	for (const LootItem *i : n->m_loot_items) {
		if (i) {
			r.loot_items.push_back(LootToRecord(*i));
		}
	}
	r.entity_variables = n->m_EntityVariables;
	SpecialAbilityTable live;
	for (int a = 0; a < SpecialAbility::Max; ++a) {
		const auto &ability = n->SpecialAbilities[a];
		// A level of zero can still carry nonzero parameters. Check both
		// before constructing a record for this normally empty slot.
		static constexpr int empty[SpecialAbility::MaxParameters] = {};
		if (!ability.level && std::memcmp(ability.params, empty, sizeof(empty)) == 0) {
			continue;
		}
		auto &e = live[a];
		e.ability = a;
		e.level = ability.level;
		std::copy_n(ability.params, SpecialAbility::MaxParameters, e.params);
	}
	r.special_abilities = DiffSpecialAbilities(ParseSpecialAbilities(t->special_abilities), live);
	r.rolled_level      = RolledLevel(n, t);
	r.type_hash         = n->NPCTypedata_ours ? NpcTypeHash(n->NPCTypedata_ours) : 0;
	return r;
}

void ZoneAccess::ApplyNpcRecord(NPC *n, uint64 uid, const NpcRecord &r, bool fresh, std::vector<std::string> &notes,
	const NpcCombatState *combat, const MobLookup *lookup)
{
	const NPCType *t = n->NPCTypedata_ours ? n->NPCTypedata_ours : n->NPCTypedata;
	n->m_uid           = uid;
	n->spawn_group_id  = r.spawngroup_id;
	if (r.name != n->name) {
		Mob *other = entity_list.GetMob(r.name.c_str());
		if (!other || other == n) {
			strn0cpy(n->name, r.name.c_str(), sizeof(n->name));
		} else {
			char unique[64];
			strn0cpy(unique, r.name.c_str(), sizeof(unique));
			EntityList::RemoveNumbers(unique);
			entity_list.MakeNameUnique(unique);
			strn0cpy(n->name, unique, sizeof(n->name));
			notes.push_back(fmt::format("NPC {} is named {} here: entity {} has the name", r.name, n->name,
				other->GetID()));
		}
	}
	strn0cpy(n->lastname, r.last_name ? r.last_name->c_str() : t->lastname, sizeof(n->lastname));

	// Entity variables quietly (no EVENT_ENTITY_VARIABLE_*), then a made NPC's runtime overrides replayed: a matched
	// NPC has the same ones already (MatchNpcs).
	n->m_EntityVariables = r.entity_variables;
	if (fresh) {
		for (const auto &[stat, value] : NpcOverrides(r.entity_variables)) {
			n->ApplyNPCStat(stat, value);
		}
	}

	n->level       = static_cast<uint8>(r.level.value_or(t->level));
	n->race        = static_cast<uint16>(r.race.value_or(t->race));
	n->gender      = static_cast<uint8>(r.gender.value_or(t->gender));
	n->texture     = static_cast<uint8>(r.texture.value_or(t->texture));
	n->helmtexture = static_cast<uint8>(r.helm_texture.value_or(t->helmtexture));
	n->size        = r.size.value_or(TypeSize(t));
	n->m_Position  = glm::vec4(r.x, r.y, r.z, r.heading);
	n->_appearance = static_cast<EmuAppearance>(r.appearance);
	n->invulnerable = r.invulnerable;
	n->m_targetable = r.targetable;

	// Special abilities: levels and parameters (their timers are S5-4's).
	const SpecialAbilityTable abilities = ApplySpecialAbilities(ParseSpecialAbilities(t->special_abilities),
		r.special_abilities);
	for (int a = 0; a < SpecialAbility::Max; ++a) {
		auto it = abilities.find(a);
		n->SpecialAbilities[a].level = it == abilities.end() ? 0 : it->second.level;
		for (int p = 0; p < SpecialAbility::MaxParameters; ++p) {
			n->SpecialAbilities[a].params[p] = it == abilities.end() ? 0 : it->second.params[p];
		}
	}

	// Loot: put back only when it differs (a matched NPC usually has the same).
	n->m_loot_copper   = r.copper;
	n->m_loot_silver   = r.silver;
	n->m_loot_gold     = r.gold;
	n->m_loot_platinum = r.platinum;
	std::vector<NpcLootItemRecord> now;
	for (const LootItem *i : n->m_loot_items) {
		if (i) {
			now.push_back(LootToRecord(*i));
		}
	}
	if (now != r.loot_items) {
		bool equipped = false;
		for (LootItem *i : n->m_loot_items) {
			if (i && EquipSlotValid(i->equip_slot)) {
				n->equipment[i->equip_slot] = 0;
				n->GetInv().DeleteItem(i->equip_slot);
				equipped = true;
			}
			safe_delete(i);
		}
		n->m_loot_items.clear();
		for (const auto &e : r.loot_items) {
			LootItem *i = RecordToLoot(e);
			if (EquipSlotValid(i->equip_slot)) {
				auto *inst = database.CreateItem(i->item_id, i->charges, i->aug_1, i->aug_2, i->aug_3, i->aug_4,
					i->aug_5, i->aug_6);
				if (inst) {
					n->equipment[i->equip_slot] = i->item_id;
					n->GetInv().PutItem(i->equip_slot, *inst);
					safe_delete(inst);
					equipped = true;
				}
			}
			n->m_loot_items.push_back(i);
		}
		const uint32 state = ReequipFlags(n, n->m_loot_items);
		n->RemovePlayerState(static_cast<uint32>(::PlayerState::PrimaryWeaponEquipped) |
			static_cast<uint32>(::PlayerState::SecondaryWeaponEquipped));
		n->AddPlayerState(state);
		if (equipped) {
			n->CalcBonuses();
		}
		n->UpdateEquipmentLight();
		n->UpdateActiveLight();
	}

	// Buffs (S5-4) before the vitals: their bonuses (a max-HP buff) are part of the maxima the vitals are held to.
	if (combat && lookup) {
		ApplyNpcBuffs(n, uid, *combat, *lookup, notes);
	}

	// Vitals last: the overrides, the level roll and the buffs set the maxima (a made NPC rolled the record's level, a
	// matched one had the same roll: MatchNpcs). A saved value above the maximum here (the content changed) is held to
	// it.
	if (r.hp && *r.hp > n->max_hp) {
		notes.push_back(fmt::format("NPC {}: hp {} is above its max hp {} here, held to it", r.name, *r.hp, n->max_hp));
	}
	if (r.mana && *r.mana > n->max_mana) {
		notes.push_back(fmt::format("NPC {}: mana {} is above its max mana {} here, held to it", r.name, *r.mana,
			n->max_mana));
	}
	n->current_hp   = std::min<int64>(r.hp.value_or(n->max_hp), n->max_hp);
	n->current_mana = std::min<int64>(r.mana.value_or(n->max_mana), n->max_mana);
	n->BumpStateGeneration();
}

void ZoneAccess::RemoveNpcQuietly(NPC *n)
{
	SendFindable(n, n->GetID(), true); // ~Mob does not take it out of the clients' Find window
	if (n->respawn2 && n->respawn2->npcthis == n) {
		n->respawn2->npcthis = nullptr;
	}
	n->respawn2 = nullptr;
	for (const auto &[eid, t] : entity_list.trap_list) {
		if (t->hiddenTrigger == n) {
			t->hiddenTrigger = nullptr;
		}
	}
	entity_list.RemoveFromHateLists(n);
	entity_list.LimitRemoveNPC(n);
	entity_list.RemoveMob(n->GetID()); // RemoveNPC (and its proximity), ~Mob tells the clients; the id to the queue
}

void ZoneAccess::AddNpcQuietly(NPC *n, uint16 id)
{
	// EntityList::AddNPC without its events (EVENT_SPAWN, spawn emotes, EVENT_SPAWN_ZONE) and packets (rule 6).
	n->SetID(id);
	entity_list.npc_list.emplace(id, n);
	entity_list.mob_list.emplace(id, n);
	entity_list.ScanCloseMobs(n);
	n->SetSpawned();
	entity_list.LimitAddNPC(n);
	if (zone && zone->HasMap() && zone->HasWaterMap()) {
		n->SetSpawnedInWater(zone->watermap->InLiquid(n->GetPosition()));
	}
	if (n->respawn2) {
		n->respawn2->npcthis = n;
	}
}

void ZoneAccess::DetachNpcId(NPC *n)
{
	const uint16 cur = n->GetID();
	entity_list.RemoveMobFromCloseLists(n);
	n->m_close_mobs.clear();
	entity_list.LimitRemoveNPC(n);
	entity_list.npc_list.erase(cur);
	entity_list.mob_list.erase(cur);
	++entity_list.mob_list_erasures; // MobProcess may be iterating (a GM command runs inside it)
}

void ZoneAccess::AttachNpcId(NPC *n, uint16 id)
{
	n->SetID(id);
	entity_list.npc_list.emplace(id, n);
	entity_list.mob_list.emplace(id, n);
	entity_list.ScanCloseMobs(n);
	entity_list.LimitAddNPC(n);
	// Its pet's owner id, like every other id held of a moved NPC, follows in ApplyIdRemap.
}

std::string ZoneAccess::Seen(NPC *n)
{
	std::string equipment;
	for (int s = EQ::invslot::EQUIPMENT_BEGIN; s <= EQ::invslot::EQUIPMENT_END; ++s) {
		equipment += fmt::format(",{}", n->equipment[s]);
	}
	return fmt::format("{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}", n->GetID(),
		CharField(n->name, sizeof(n->name)), CharField(n->lastname, sizeof(n->lastname)), n->race, n->gender,
		n->texture, n->helmtexture, n->size, n->level, n->m_Position.x, n->m_Position.y, n->m_Position.z,
		n->m_Position.w, static_cast<int>(n->_appearance), n->m_targetable, n->GetPlayerState(), n->current_hp,
		n->max_hp, equipment);
}

void ZoneAccess::DescribeNpcs(const std::string &which, NPC *target, std::vector<std::string> &lines)
{
	std::set<NPC *> triggers;
	for (const auto &[eid, t] : entity_list.trap_list) {
		if (t->hiddenTrigger) {
			triggers.insert(t->hiddenTrigger);
		}
	}
	std::vector<NPC *> picked;
	std::string var;
	if (which.rfind("var ", 0) == 0) {
		var = which.substr(4);
	}
	for (const auto &[eid, n] : entity_list.npc_list) {
		if (which.empty() ? n == target :
			!var.empty() ? n->m_EntityVariables.count(var) != 0 :
			(std::to_string(n->GetID()) == which || Strings::EqualFold(which, n->GetName()))) {
			picked.push_back(n);
		}
	}
	std::sort(picked.begin(), picked.end(), [](NPC *a, NPC *b) { return a->GetID() < b->GetID(); });
	if (picked.empty()) {
		lines.push_back(which.empty() ? "no NPC targeted" : "no NPC matches " + which);
		return;
	}
	for (NPC *n : picked) {
		const bool carried = CarriedNpc(n);
		const NpcRecord r  = NpcToRecord(n, triggers.count(n) != 0);
		const Fields f     = EncodeNpc(r);
		std::string loot;
		for (const auto &i : r.loot_items) {
			loot += fmt::format("{}{}x{}", loot.empty() ? "" : ",", i.item_id, i.charges);
		}
		const bool proximity = n->proximity && std::find(entity_list.proximity_list.begin(),
			entity_list.proximity_list.end(), n) != entity_list.proximity_list.end();
		lines.push_back(fmt::format("npc {} id {} uid {} type {} spawn2 {} generation {} carried {} record {} bytes "
			"loot [{}] coin {} vars {} overrides {} abilities {} proximity {} level {} rolled {} hp {}/{} dmg {}-{} "
			"own_type {} 2h {}", r.name, r.entity_id, Hex(n->GetUid()), r.npc_type_id, r.spawn2_id,
			n->GetStateGeneration(), carried ? "yes" : "no", f.bytes().size(), loot,
			r.copper + 10 * r.silver + 100 * r.gold + 1000 * r.platinum, r.entity_variables.size(),
			NpcOverrides(r.entity_variables).size(), r.special_abilities.size(), proximity ? "yes" : "no", n->level,
			r.rolled_level, n->current_hp, n->max_hp, n->min_dmg, n->max_dmg, r.type_hash ? "yes" : "no",
			n->HasTwoHanderEquipped() ? "yes" : "no"));
	}
}

void DescribeNpcs(const std::string &which, NPC *target, std::vector<std::string> &lines)
{
	ZoneAccess::DescribeNpcs(which, target, lines);
}

// ---------------------------------------------------------------------------------------------------------------------
// Gather

void ZoneAccess::GatherNpcCombat(NpcCombatState &out)
{
	GatherNpcs(nullptr, &out, nullptr);
}

// Capture both records while the same NPC's fields are hot. Full saves can
// still request the sections separately. Only continuous copies omit quiet IDs.
void ZoneAccess::GatherNpcs(ZoneLevelState *core, NpcCombatState *combat, const std::bitset<65536> *quiet)
{
	std::set<NPC *> triggers;
	if (core) {
		for (const auto &[eid, t] : entity_list.trap_list) {
			if (t->hiddenTrigger) {
				triggers.insert(t->hiddenTrigger);
			}
		}
	}
	if (combat) {
		*combat = NpcCombatState{};
		combat->has_buffs = combat->has_hate = combat->has_ai = true;
	}
	const bool retain = quiet && combat && hs::content::RetiredSpells::Zone().Count() != 0;
	for (const auto &[eid, n] : entity_list.npc_list) {
		if (quiet && n && (*quiet)[n->GetID()]) {
			// Even a skipped buff can be the last user of a retired spell.
			if (retain) {
				RetiredOf(n, *combat);
			}
			continue;
		}
		const bool carried = CarriedNpc(n);
		if (core && carried) {
			core->npcs.emplace(n->GetUid(), NpcToRecord(n, triggers.count(n) != 0));
		}
		if (combat && (carried || CompanionNpc(n))) {
			NpcCombatOf(n, *combat);
		}
	}
	if (!combat) {
		return;
	}
	// Bots and mercs (S5-5): their buffs, hate lists and AI under their uids, as an NPC's.
	for (const auto &[eid, b] : entity_list.GetBotList()) {
		if (CarriedMob(b)) {
			NpcCombatOf(b, *combat);
		}
	}
	for (const auto &[eid, m] : entity_list.GetMercList()) {
		if (CarriedMob(m)) {
			NpcCombatOf(m, *combat);
		}
	}
}

void ZoneAccess::Gather(ZoneLevelState &out, NpcCombatState *combat, const std::bitset<65536> *quiet)
{
	out = ZoneLevelState{};
	Zone *z = zone;
	if (!z) {
		return;
	}

	// The zone record.
	ZoneRecord &r = out.zone;
	r.variables = z->m_zone_variables;
	for (const auto &t : z->zone_timers) {
		r.timers.push_back(NamedTimer{t.name, t.timer_.SaveState()});
	}
	for (const auto &t : z->paused_zone_timers) {
		r.paused_timers.push_back(PausedTimer{t.name, t.remaining_time});
	}
	for (int s : z->m_zone_signals) {
		r.signals.push_back(s);
	}
	const TimeOfDay_Struct eq = z->zone_time.getStartEQTime();
	r.eq_hour           = eq.hour;
	r.eq_minute         = eq.minute;
	r.eq_day            = eq.day;
	r.eq_month          = eq.month;
	r.eq_year           = eq.year;
	r.eq_start_real     = static_cast<int64>(z->zone_time.getStartRealTime());
	r.eq_timezone       = static_cast<int32>(z->zone_time.getEQTimeZone());
	r.weather           = z->zone_weather;
	r.weather_intensity = z->weather_intensity;
	r.weather_next      = static_cast<int64>(z->weather_timer);

	r.weather_timer           = SaveTimerPtr(z->Weather_Timer);
	r.instance_timer          = SaveTimerPtr(z->Instance_Timer);
	r.instance_shutdown_timer = SaveTimerPtr(z->Instance_Shutdown_Timer);
	r.instance_warning_timer  = SaveTimerPtr(z->Instance_Warning_timer);

	r.autoshutdown_timer      = z->autoshutdown_timer.SaveState();
	r.clientauth_timer        = z->clientauth_timer.SaveState();
	r.initgrids_timer         = z->initgrids_timer.SaveState();
	r.qglobal_purge_timer     = z->qglobal_purge_timer.SaveState();
	r.spawn2_timer            = z->spawn2_timer.SaveState();
	r.hot_reload_timer        = z->hot_reload_timer.SaveState();
	r.fellowship_timer        = z->fellowship_timer.SaveState();
	r.fellowship_buff_timer   = z->fellowship_buff_timer.SaveState();
	r.mob_settle_timer        = z->m_mob_settle_timer.SaveState();
	r.settle_old_client_count = z->m_settle_old_client_count;

	LinkedListIterator<ZoneClientAuth_Struct *> it(z->client_auth_list);
	it.Reset();
	while (it.MoreElements()) {
		const ZoneClientAuth_Struct *a = it.GetData();
		ClientAuth c;
		c.ip                 = a->ip;
		c.wid                = a->wid;
		c.account_id         = a->accid;
		c.admin              = a->admin;
		c.character_id       = a->charid;
		c.ls_id              = a->lsid;
		c.tells_off          = a->tellsoff;
		c.character_name     = std::string(a->charname, strnlen(a->charname, sizeof(a->charname)));
		c.ls_key             = std::string(a->lskey, strnlen(a->lskey, sizeof(a->lskey)));
		c.stale              = a->stale;
		c.hailstone_protocol = a->hailstone_protocol;
		c.hailstone_caps     = a->hailstone_caps;
		c.hailstone_content  = a->hailstone_content;
		c.hailstone_zoning   = a->hailstone_zoning;
		c.hailstone_session  = a->hailstone_session;
		c.hailstone_local    = a->hailstone_local;
		r.client_auth.push_back(std::move(c));
		it.Advance();
	}

	for (const auto &[id, cond] : z->spawn_conditions.spawn_conditions) {
		r.spawn_conditions[id] = cond.value;
	}
	r.spawn_condition_minute_timer = z->spawn_conditions.minute_timer.SaveState();
	r.discovered_items             = z->discovered_items;
	r.hotzone                      = z->is_hotzone;
	r.reload_generation            = hs::reload_gen_z::StateGeneration(); // D5-8
	r.reload_done                  = hs::reload_gen_z::StateDone();

	// Ids, uids and the entity list's own timers.
	IdsRecord &ids = out.ids;
	ids.free_ids = entity_list.free_ids.Ids();
	// S5-17 (zone-state.md 12), a move's state only: the ids freed within the cooldown, with their age, and the ids
	// the players and their companions hold here: they leave with the move, and a client's stale packet names them
	// for a while
	if (t_carry_recent_freed) {
		ids.recent_freed = entity_list.free_ids.Recent(
			static_cast<uint32>(std::max(0, RuleI(ZoneState, IdCooldownSeconds))) * 1000);
		for (uint16 id : hs::zone_move_z::LeavingIds()) {
			ids.recent_freed.emplace_back(id, 0);
		}
	}
	ids.uid_era      = entity_list.m_uid_era;
	ids.uid_counter  = entity_list.m_uid_counter;
	ids.object_timer = entity_list.object_timer.SaveState();
	ids.door_timer   = entity_list.door_timer.SaveState();
	ids.corpse_timer = entity_list.corpse_timer.SaveState();
	ids.group_timer  = entity_list.group_timer.SaveState();
	ids.raid_timer   = entity_list.raid_timer.SaveState();
	ids.trap_timer   = entity_list.trap_timer.SaveState();

	// Spawn points.
	LinkedListIterator<Spawn2 *> sit(z->spawn2_list);
	sit.Reset();
	while (sit.MoreElements()) {
		Spawn2 *s = sit.GetData();
		SpawnRecord sr;
		sr.spawn2_id      = s->spawn2_id;
		sr.enabled        = s->enabled;
		sr.timer          = s->timer.SaveState();
		sr.respawn_s      = s->m_respawn_time;
		sr.variance       = s->variance_;
		sr.kill_count     = s->killcount;
		sr.current_npc_id = s->currentnpcid;
		sr.npc_up         = s->npcthis != nullptr;
		sr.despawned      = s->IsDespawned;
		if (s->npcthis && (CarriedNpc(s->npcthis) || CompanionNpc(s->npcthis))) { // a charmed NPC: a pet (S5-5)
			sr.npc_entity_id = s->npcthis->GetID();
			sr.npc_uid       = s->npcthis->GetUid();
		}
		out.spawns[SpawnUid(sr.spawn2_id)] = sr;
		sit.Advance();
	}

	// Doors.
	for (const auto &[eid, d] : entity_list.door_list) {
		DoorRecord dr;
		dr.entity_id     = static_cast<uint16>(d->m_entity_id);
		dr.door_id       = d->m_door_id;
		dr.db_id         = d->m_database_id;
		dr.open          = d->m_is_open;
		dr.close_timer   = d->m_close_timer.SaveState();
		dr.triggered     = d->triggered;
		dr.disable_timer = d->m_disable_timer;
		DoorChanges(dr, LookNow(d), LookOriginal(d), d->m_made);
		out.doors[d->GetUid()] = dr;
	}

	// Ground spawns. Dropped items are S5-11's, tradeskill containers in use S5-16's.
	for (const auto &[eid, o] : entity_list.object_list) {
		if (!o->m_ground_spawn) {
			continue;
		}
		GroundSpawnRecord g;
		g.entity_id     = o->GetID();
		g.item_id       = o->m_inst ? o->m_inst->GetID() : 0;
		g.name          = std::string(o->m_data.object_name, strnlen(o->m_data.object_name, sizeof(o->m_data.object_name)));
		g.x             = o->m_data.x;
		g.y             = o->m_data.y;
		g.z             = o->m_data.z;
		g.heading       = o->m_data.heading;
		g.respawn_timer = o->respawn_timer.SaveState();
		g.decay_timer   = o->decay_timer.SaveState();
		out.ground_spawns[o->GetUid()] = g;
	}

	// Dropped items (S5-11): a persisted one by its hs_ground_items row (the player DB holds the item), any other with
	// the item itself.
	for (const auto &[eid, o] : entity_list.object_list) {
		if (!o->IsDroppedItem()) {
			continue;
		}
		DroppedItemRecord d;
		d.entity_id   = o->GetID();
		d.ground_id   = o->m_ground_id;
		d.item_id     = o->m_inst->GetID();
		d.x           = o->m_data.x;
		d.y           = o->m_data.y;
		d.z           = o->m_data.z;
		d.heading     = o->m_data.heading;
		d.decay_timer = o->decay_timer.SaveState();
		if (!d.ground_id) {
			d.item_data = hs::ground_items::EncodeItem(hs::ground_items::FromInstance(*o->m_inst));
		}
		out.dropped_items[o->GetUid()] = d;
	}

	// World containers' last users (slice WC, zone-state.md 16.13): the character each one answers to now (its user,
	// else its last user). The contents are object_contents' (the player DB wins).
	out.has_world_containers = true;
	for (const auto &[eid, o] : entity_list.object_list) {
		if (!o->IsWorldContainer()) {
			continue;
		}
		const uint32 who = hs::world_container::Effective(o->GetUserId(), o->m_last_user_id);
		if (who) {
			out.world_containers[WorldContainerUid(o->m_id)] = WorldContainerRecord{o->m_id, who};
		}
	}

	// Traps, with their hidden trigger NPC (S5-3).
	for (const auto &[eid, t] : entity_list.trap_list) {
		TrapRecord tr;
		tr.entity_id              = t->GetID();
		tr.trap_id                = t->trap_id;
		tr.db_id                  = t->db_id;
		tr.x                      = t->m_Position.x;
		tr.y                      = t->m_Position.y;
		tr.z                      = t->m_Position.z;
		tr.respawn_timer          = t->respawn_timer.SaveState();
		tr.check_area_timer       = t->chkarea_timer.SaveState();
		tr.reset_timer            = t->reset_timer.SaveState();
		tr.detected               = t->detected;
		tr.disarmed               = t->disarmed;
		tr.times_triggered        = t->times_triggered;
		tr.character_id           = t->charid;
		tr.max_z_diff             = t->maxzdiff;
		tr.radius                 = t->radius;
		tr.chance                 = t->chance;
		tr.effect                 = t->effect;
		tr.effect_value           = t->effectvalue;
		tr.effect_value2          = t->effectvalue2;
		tr.skill                  = t->skill;
		tr.level                  = t->level;
		tr.respawn_time           = t->respawn_time;
		tr.respawn_var            = t->respawn_var;
		tr.triggered_number       = t->triggered_number;
		tr.group                  = t->group;
		tr.despawn_when_triggered = t->despawn_when_triggered;
		tr.undetectable           = t->undetectable;
		tr.message                = t->message;
		if (t->hiddenTrigger && CarriedNpc(t->hiddenTrigger)) {
			tr.trigger_entity_id = t->hiddenTrigger->GetID();
			tr.trigger_uid       = t->hiddenTrigger->GetUid();
		}
		out.traps[t->GetUid()] = tr;
	}

	// Areas (quest-made).
	for (const auto &a : entity_list.area_list) {
		AreaRecord ar;
		ar.id    = a.id;
		ar.type  = a.type;
		ar.min_x = a.min_x;
		ar.max_x = a.max_x;
		ar.min_y = a.min_y;
		ar.max_y = a.max_y;
		ar.min_z = a.min_z;
		ar.max_z = a.max_z;
		out.areas[AreaUid(a.id)] = ar;
	}

	// NPCs (S5-3) and their quest-made proximities.
	GatherNpcs(&out, combat, quiet);
	for (NPC *n : entity_list.proximity_list) {
		if (!n || !n->proximity || !out.npcs.count(n->GetUid())) {
			continue;
		}
		ProximityRecord pr;
		pr.entity_id = n->GetID();
		pr.min_x     = n->proximity->min_x;
		pr.max_x     = n->proximity->max_x;
		pr.min_y     = n->proximity->min_y;
		pr.max_y     = n->proximity->max_y;
		pr.min_z     = n->proximity->min_z;
		pr.max_z     = n->proximity->max_z;
		pr.say       = n->proximity->say;
		pr.set       = n->proximity->proximity_set;
		out.proximities[n->GetUid()] = pr;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Apply

void ZoneAccess::Apply(const ZoneLevelState &in, std::vector<std::string> &notes, LoadRefresh *refresh,
	const NpcCombatState *combat, const CompanionState *companions, const ShortLivedState *short_lived,
	const PlayerState *players, LoadKind kind)
{
	const uint64 load_started_ms = entity_list.free_ids.Now(); // S5-17: frees from here on are the load's own
	Zone *z = zone;
	if (!z) {
		notes.push_back("no zone is running");
		return;
	}

	// The zone record.
	const ZoneRecord &r = in.zone;
	z->m_zone_variables = r.variables;
	z->zone_timers.clear();
	for (const auto &t : r.timers) {
		z->zone_timers.emplace_back(t.name, t.timer.period_ms);
		z->zone_timers.back().timer_.LoadState(t.timer);
	}
	z->paused_zone_timers.clear();
	for (const auto &t : r.paused_timers) {
		z->paused_zone_timers.push_back(Zone::PausedZoneTimer{t.name, t.remaining_ms});
	}
	z->m_zone_signals.assign(r.signals.begin(), r.signals.end());

	TimeOfDay_Struct eq{};
	eq.hour   = r.eq_hour;
	eq.minute = r.eq_minute;
	eq.day    = r.eq_day;
	eq.month  = r.eq_month;
	eq.year   = r.eq_year;
	if (r.eq_start_real != 0) {
		z->zone_time.SetCurrentEQTimeOfDay(eq, static_cast<time_t>(r.eq_start_real));
	}
	z->zone_time.setEQTimeZone(r.eq_timezone);
	z->zone_weather      = r.weather;
	z->weather_intensity = r.weather_intensity;
	z->weather_timer     = static_cast<time_t>(r.weather_next);

	LoadTimerPtr(z->Weather_Timer, r.weather_timer);
	LoadTimerPtr(z->Instance_Timer, r.instance_timer);
	LoadTimerPtr(z->Instance_Shutdown_Timer, r.instance_shutdown_timer);
	LoadTimerPtr(z->Instance_Warning_timer, r.instance_warning_timer);

	z->autoshutdown_timer.LoadState(r.autoshutdown_timer);
	z->clientauth_timer.LoadState(r.clientauth_timer);
	z->initgrids_timer.LoadState(r.initgrids_timer);
	z->qglobal_purge_timer.LoadState(r.qglobal_purge_timer);
	z->spawn2_timer.LoadState(r.spawn2_timer);
	z->hot_reload_timer.LoadState(r.hot_reload_timer);
	z->fellowship_timer.LoadState(r.fellowship_timer);
	z->fellowship_buff_timer.LoadState(r.fellowship_buff_timer);
	z->m_mob_settle_timer.LoadState(r.mob_settle_timer);
	z->m_settle_old_client_count = r.settle_old_client_count;

	{
		LinkedListIterator<ZoneClientAuth_Struct *> it(z->client_auth_list);
		it.Reset();
		while (it.MoreElements()) {
			it.RemoveCurrent(true);
		}
		for (const auto &c : r.client_auth) {
			auto a = new ZoneClientAuth_Struct{};
			a->ip                 = c.ip;
			a->wid                = c.wid;
			a->accid              = c.account_id;
			a->admin              = c.admin;
			a->charid             = c.character_id;
			a->lsid               = c.ls_id;
			a->tellsoff           = c.tells_off;
			strn0cpy(a->charname, c.character_name.c_str(), sizeof(a->charname));
			strn0cpy(a->lskey, c.ls_key.c_str(), sizeof(a->lskey));
			a->stale              = c.stale;
			a->hailstone_protocol = c.hailstone_protocol;
			a->hailstone_caps     = c.hailstone_caps;
			a->hailstone_content  = c.hailstone_content;
			a->hailstone_zoning   = c.hailstone_zoning;
			a->hailstone_session  = c.hailstone_session;
			a->hailstone_local    = c.hailstone_local;
			z->client_auth_list.Append(a);
		}
	}

	// Spawn condition values are set directly: SetCondition would raise spawn changes and tell world (rule 6).
	for (const auto &[id, value] : r.spawn_conditions) {
		auto it = z->spawn_conditions.spawn_conditions.find(id);
		if (it == z->spawn_conditions.spawn_conditions.end()) {
			notes.push_back(fmt::format("spawn condition {} is not in this zone", id));
			continue;
		}
		it->second.value = value;
	}
	for (const auto &[id, cond] : z->spawn_conditions.spawn_conditions) {
		if (!r.spawn_conditions.count(id)) {
			notes.push_back(fmt::format("spawn condition {} is not in the state", id));
		}
	}
	z->spawn_conditions.minute_timer.LoadState(r.spawn_condition_minute_timer);
	z->discovered_items = r.discovered_items;
	z->is_hotzone       = r.hotzone;

	// Entities (S5-2 doors, ground spawns, traps; S5-3 NPCs and traps' hidden triggers). First everything is matched
	// without changing anything; then the NPCs the state does not have go (their ids back to the queue), the NPCs only
	// the state has are made, and every carried entity is given its entity id in one pass (IdRekeyPlan::Assign: one
	// entity's saved id is often another's id here); then each takes its record's state.
	std::vector<IdJob> jobs;

	// Doors made at runtime by quests (S5-10), as PlanMadeDoors says: a made door of the state that this zone lacks is
	// made again, and a made door of this zone the state lacks goes, before the ids are planned (making takes an id from
	// the free queue, removing gives one back). Made doors pair up by door id, in entity id order on both sides; a saved
	// made door whose id is a content door here now (#door save since) pairs with that door instead.
	MadeDoorPlan made_plan;
	{
		std::map<uint32, std::vector<const DoorRecord *>> saved;
		std::set<uint32> saved_content;
		for (const auto &[uid, d] : in.doors) {
			if (d.made) {
				saved[d.door_id].push_back(&d);
			} else {
				saved_content.insert(d.door_id);
			}
		}
		for (auto &[id, v] : saved) {
			std::sort(v.begin(), v.end(), [](const DoorRecord *a, const DoorRecord *b) { return a->entity_id < b->entity_id; });
		}
		std::map<uint32, std::vector<Doors *>> live;
		std::set<uint32> live_content;
		for (const auto &[eid, d] : entity_list.door_list) {
			if (d->m_made) {
				live[d->m_door_id].push_back(d);
			} else {
				live_content.insert(d->m_door_id);
			}
		}
		std::map<uint32, size_t> saved_n, live_n;
		for (const auto &[id, v] : saved) {
			saved_n[id] = v.size();
		}
		for (auto &[id, v] : live) {
			std::sort(v.begin(), v.end(), [](Doors *a, Doors *b) { return a->m_entity_id < b->m_entity_id; });
			live_n[id] = v.size();
		}
		made_plan = PlanMadeDoors(saved_n, saved_content, live_n, live_content);

		for (const uint32 door_id : made_plan.as_content) {
			notes.push_back(fmt::format("made door {} of the state is a content door here: not made again", door_id));
		}
		for (const auto &[door_id, n] : made_plan.remove) {
			auto &v = live[door_id];
			for (size_t i = 0; i < n && !v.empty(); ++i) {
				Doors *d = v.back();
				v.pop_back();
				const uint16 eid = static_cast<uint16>(d->m_entity_id);
				entity_list.door_list.erase(eid);
				entity_list.free_ids.push(eid);
				notes.push_back(fmt::format("made door {} (entity {}) is not in the state: removed", door_id, eid));
				safe_delete(d);
				if (refresh) {
					refresh->doors_respawn = true;
				}
			}
		}
		for (const auto &[door_id, n] : made_plan.make) {
			const auto &v = saved[door_id];
			for (size_t i = v.size() - n; i < v.size(); ++i) {
				const DoorRecord &dr = *v[i];
				const DoorLook    l  = DoorLookOf(dr, DoorLook{});
				auto d = new Doors(l.name.c_str(), glm::vec4(l.x, l.y, l.z, l.heading), static_cast<uint8>(l.open_type),
					static_cast<uint16>(l.size));
				d->m_door_id     = static_cast<uint8>(dr.door_id);
				d->m_database_id = dr.db_id;
				SetLook(d, l);
				d->RememberOriginal();
				entity_list.AddDoor(d);
				notes.push_back(fmt::format("made door {} ({}) made again", door_id, l.name));
				if (refresh) {
					refresh->doors_respawn = true;
				}
			}
		}
	}

	// Doors by door id (made doors: by door id and entity id order, as made above).
	std::vector<std::pair<Doors *, std::pair<uint64, const DoorRecord *>>> door_pairs;
	{
		using Key = std::tuple<bool, uint32, size_t>; // made, door id, the made door's place among those of its id
		std::map<Key, std::pair<uint64, const DoorRecord *>> saved;
		{
			std::map<uint32, std::vector<std::pair<uint64, const DoorRecord *>>> made;
			for (const auto &[uid, d] : in.doors) {
				if (d.made) {
					made[d.door_id].emplace_back(uid, &d);
				} else if (!saved.emplace(Key{false, d.door_id, 0}, std::make_pair(uid, &d)).second) {
					notes.push_back(fmt::format("door id {} is in the state twice", d.door_id));
				}
			}
			for (auto &[door_id, v] : made) {
				std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) {
					return a.second->entity_id < b.second->entity_id;
				});
				size_t first = 0;
				if (made_plan.as_content.count(door_id)) {
					saved.emplace(Key{false, door_id, 0}, v[0]); // the made door, a content door here now
					first = 1;
				}
				for (size_t i = first; i < v.size(); ++i) {
					saved.emplace(Key{true, door_id, i - first}, v[i]);
				}
			}
		}
		std::vector<std::pair<Key, Doors *>> live;
		{
			std::map<uint32, std::vector<Doors *>> made;
			for (const auto &[eid, d] : entity_list.door_list) {
				if (d->m_made) {
					made[d->m_door_id].push_back(d);
				} else {
					live.emplace_back(Key{false, d->m_door_id, 0}, d);
				}
			}
			for (auto &[door_id, v] : made) {
				std::sort(v.begin(), v.end(), [](Doors *a, Doors *b) { return a->m_entity_id < b->m_entity_id; });
				for (size_t i = 0; i < v.size(); ++i) {
					live.emplace_back(Key{true, door_id, i}, v[i]);
				}
			}
		}
		std::set<Key> seen;
		for (const auto &[key, d] : live) {
			auto it = saved.find(key);
			if (it == saved.end()) {
				notes.push_back(fmt::format("door {} is not in the state", d->m_door_id));
				continue;
			}
			seen.insert(key);
			door_pairs.emplace_back(d, it->second);
		}
		for (const auto &[key, p] : saved) {
			if (!seen.count(key)) {
				notes.push_back(fmt::format("door {} of the state is not in this zone", std::get<1>(key)));
			}
		}
	}

	// Ground spawns by (model name, item), in entity id order on both sides.
	struct GroundPair {
		Object                  *object;
		uint64                   uid;
		const GroundSpawnRecord *record;
		uint32                   old_drop_id;
	};
	std::vector<GroundPair> ground_pairs;
	{
		using Key = std::pair<std::string, uint32>;
		std::map<Key, std::vector<std::pair<uint64, const GroundSpawnRecord *>>> saved;
		for (const auto &[uid, g] : in.ground_spawns) {
			saved[{g.name, g.item_id}].emplace_back(uid, &g);
		}
		for (auto &[k, v] : saved) {
			std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) {
				return a.second->entity_id < b.second->entity_id;
			});
		}
		std::map<Key, std::vector<Object *>> live;
		for (const auto &[eid, o] : entity_list.object_list) {
			if (o->m_ground_spawn) {
				const std::string name(o->m_data.object_name, strnlen(o->m_data.object_name, sizeof(o->m_data.object_name)));
				live[{name, o->m_inst ? o->m_inst->GetID() : 0u}].push_back(o);
			}
		}
		for (auto &[k, v] : live) {
			std::sort(v.begin(), v.end(), [](Object *a, Object *b) { return a->GetID() < b->GetID(); });
			auto sit = saved.find(k);
			const size_t have = sit == saved.end() ? 0 : sit->second.size();
			if (have != v.size()) {
				notes.push_back(fmt::format("ground spawn {} (item {}): {} here, {} in the state", k.first, k.second,
					v.size(), have));
			}
			for (size_t i = 0; i < v.size() && i < have; ++i) {
				ground_pairs.push_back(GroundPair{v[i], sit->second[i].first, sit->second[i].second, v[i]->m_data.drop_id});
			}
		}
		for (const auto &[k, v] : saved) {
			if (!live.count(k)) {
				notes.push_back(fmt::format("ground spawn {} (item {}) of the state is not in this zone", k.first, k.second));
			}
		}
	}

	// Dropped items (S5-11) by their ground item id, the others by item id in entity id order. The player DB holds the
	// persisted ones, so a load in place neither makes nor removes a dropped item: one only the state has (picked up
	// since, or never persisted) or only the zone has (dropped since) is named and left as it is.
	struct DroppedPair {
		Object                  *object;
		uint64                   uid;
		const DroppedItemRecord *record;
		uint32                   old_drop_id;
	};
	std::vector<DroppedPair> dropped_pairs;
	{
		std::vector<Object *>     objects;
		std::vector<DroppedLive>  live;
		for (const auto &[eid, o] : entity_list.object_list) {
			if (o->IsDroppedItem()) {
				live.push_back(DroppedLive{objects.size(), o->GetID(), o->m_ground_id, o->m_inst->GetID()});
				objects.push_back(o);
			}
		}
		const DroppedPairing pairing = PairDroppedItems(in.dropped_items, live);
		for (const auto &[i, uid] : pairing.pairs) {
			dropped_pairs.push_back(DroppedPair{objects[i], uid, &in.dropped_items.at(uid), objects[i]->m_data.drop_id});
		}
		for (uint64 uid : pairing.saved_only) {
			const auto &r = in.dropped_items.at(uid);
			notes.push_back(fmt::format("dropped item {} (item {}{}) of the state is not on the ground here; a load in "
				"place does not make it", r.entity_id, r.item_id,
				r.ground_id ? fmt::format(", ground item {}", r.ground_id) : std::string()));
		}
		for (size_t i : pairing.live_only) {
			notes.push_back(fmt::format("dropped item {} (item {}) here is not in the state; it stays", objects[i]->GetID(),
				objects[i]->m_inst->GetID()));
		}
	}

	// World containers by object id (slice WC): their last users, set below with the rest.
	std::map<uint32, Object *> world_containers;
	WorldContainerPlan         container_plan;
	if (in.has_world_containers) {
		std::vector<uint32> ids;
		for (const auto &[eid, o] : entity_list.object_list) {
			if (o->IsWorldContainer() && world_containers.emplace(o->m_id, o).second) {
				ids.push_back(o->m_id);
			}
		}
		// the rows' stamps (review fix): a container with rows answers to the character the rows were written for,
		// not to an older copy's record
		std::map<uint32, uint32> stamps;
		if (!database.LoadWorldContainerLastUsers(ids, stamps)) {
			notes.push_back("world containers: object_contents' last users could not be read; the state's are used");
			stamps.clear();
		}
		container_plan = PlanWorldContainers(in.world_containers, ids, stamps);
		for (uint32 id : container_plan.not_here) {
			notes.push_back(fmt::format("world container {} of the state is not in this zone", id));
		}
		for (uint32 id : container_plan.db_wins) {
			notes.push_back(fmt::format("world container {}: its rows' last user {} is kept over the state's", id,
				container_plan.last_user.at(id)));
		}
	} else {
		notes.push_back("the state is from before world containers' last users (objects 1.1): the zone's are left as "
			"they are");
	}

	// Traps by their original trap id.
	std::vector<std::pair<Trap *, std::pair<uint64, const TrapRecord *>>> trap_pairs;
	{
		std::map<uint32, std::pair<uint64, const TrapRecord *>> saved;
		for (const auto &[uid, t] : in.traps) {
			if (!saved.emplace(t.trap_id, std::make_pair(uid, &t)).second) {
				notes.push_back(fmt::format("trap {} is in the state twice", t.trap_id));
			}
		}
		std::vector<Trap *> live;
		for (const auto &[eid, t] : entity_list.trap_list) {
			live.push_back(t);
		}
		std::sort(live.begin(), live.end(), [](Trap *a, Trap *b) { return a->trap_id < b->trap_id; });
		std::set<uint32> seen;
		for (Trap *t : live) {
			auto it = saved.find(t->trap_id);
			if (it == saved.end()) {
				notes.push_back(fmt::format("trap {} is not in the state", t->trap_id));
				continue;
			}
			seen.insert(t->trap_id);
			trap_pairs.emplace_back(t, it->second);
		}
		for (const auto &[trap_id, p] : saved) {
			if (!seen.count(trap_id)) {
				notes.push_back(fmt::format("trap {} of the state is not in this zone", trap_id));
			}
		}
	}

	// NPCs (S5-3). Live NPCs this slice carries; trap triggers apart (they follow their traps).
	std::set<NPC *> triggers_here;
	for (const auto &[eid, t] : entity_list.trap_list) {
		if (t->hiddenTrigger) {
			triggers_here.insert(t->hiddenTrigger);
		}
	}
	std::vector<NPC *>   live_npcs;
	std::vector<NpcLive> live_desc;
	{
		std::vector<NPC *> all;
		for (const auto &[eid, n] : entity_list.npc_list) {
			if (CarriedNpc(n) && !triggers_here.count(n)) {
				all.push_back(n);
			}
		}
		std::sort(all.begin(), all.end(), [](NPC *a, NPC *b) { return a->GetID() < b->GetID(); });
		for (NPC *n : all) {
			NpcLive d;
			d.uid         = n->GetUid();
			d.entity_id   = n->GetID();
			d.npc_type_id = n->GetNPCTypeID();
			d.spawn2_id   = n->respawn2 ? n->respawn2->spawn2_id : 0;
			d.overrides   = NpcOverrides(n->m_EntityVariables);
			const NPCType *t = n->NPCTypedata_ours ? n->NPCTypedata_ours : n->NPCTypedata;
			d.rolled_level = RolledLevel(n, t);
			d.type_hash    = n->NPCTypedata_ours ? NpcTypeHash(n->NPCTypedata_ours) : 0;
			live_npcs.push_back(n);
			live_desc.push_back(std::move(d));
		}
	}
	const NpcMatch match = MatchNpcs(live_desc, in.npcs);

	struct NpcPlace {
		NPC             *npc = nullptr;
		uint64           uid = 0;
		const NpcRecord *record = nullptr;
		bool             fresh = false;
		uint16           old_id = 0;
		std::string      seen_before;
		Trap            *trap = nullptr; // a hidden trigger: its trap
		bool             keep_id = false; // S5-5: a player's pet the player brought back keeps its entity id
		ptrdiff_t        companion = -1;  // S5-5: its index in the companion plan's places
	};
	std::vector<NpcPlace> places;
	std::vector<NPC *>    to_remove;
	for (const auto &[i, uid] : match.pairs) {
		NpcPlace p;
		p.npc         = live_npcs[i];
		p.uid         = uid;
		p.record      = &in.npcs.at(uid);
		p.old_id      = p.npc->GetID();
		p.seen_before = Seen(p.npc);
		places.push_back(p);
	}
	for (size_t i : match.remove) {
		to_remove.push_back(live_npcs[i]);
	}

	// Traps' hidden triggers: the live one takes the record the trap names; a trap that has none here makes one.
	std::set<uint64> trigger_records;
	std::vector<std::pair<Trap *, std::pair<uint64, const NpcRecord *>>> triggers_to_make;
	for (const auto &[t, p] : trap_pairs) {
		const TrapRecord &tr = *p.second;
		const NpcRecord *rec = nullptr;
		if (tr.trigger_uid != 0) {
			auto it = in.npcs.find(tr.trigger_uid);
			if (it == in.npcs.end() || !it->second.trap_trigger) {
				notes.push_back(fmt::format("trap {}: its hidden trigger {} is not an NPC of the state", tr.trap_id,
					tr.trigger_uid));
			} else {
				rec = &it->second;
				trigger_records.insert(tr.trigger_uid);
			}
		}
		NPC *live = t->hiddenTrigger;
		if (rec && live) {
			NpcPlace np;
			np.npc         = live;
			np.uid         = tr.trigger_uid;
			np.record      = rec;
			np.old_id      = live->GetID();
			np.seen_before = Seen(live);
			np.trap        = t;
			places.push_back(np);
		} else if (rec) {
			triggers_to_make.emplace_back(t, std::make_pair(tr.trigger_uid, rec));
		} else if (live) {
			to_remove.push_back(live);
		}
	}
	for (const auto &[uid, r] : in.npcs) {
		if (r.trap_trigger && !trigger_records.count(uid)) {
			notes.push_back(fmt::format("NPC {} ({}) is a hidden trigger of no trap here", r.name, uid));
		}
	}

	// Pets, swarm pets, bots and mercs (S5-5): paired before any NPC goes, so an owner the load removes does not take
	// its pets along; the ones the state does not have go now too.
	EntityIdRemap id_remap;
	CompanionPlan companion_plan;
	std::map<uint64, NPC *> npc_by_record;
	for (const auto &p : places) {
		npc_by_record[p.uid] = p.npc;
	}
	if (companions) {
		PlanCompanions(*companions, npc_by_record, companion_plan, notes);
		for (uint16 id : companion_plan.removed) {
			id_remap.removed.insert(id);
		}
	}

	// The NPCs the state does not have go now, quietly (their ids go back to the queue before it is read below).
	for (NPC *n : to_remove) {
		id_remap.removed.insert(n->GetID());
		RemoveNpcQuietly(n);
	}
	if (!to_remove.empty()) {
		notes.push_back(fmt::format("{} NPC(s) not in the state removed", to_remove.size()));
	}

	// The NPCs only the state has, made (not yet in the entity list).
	std::map<uint32, Spawn2 *> spawn_points;
	{
		LinkedListIterator<Spawn2 *> sit(z->spawn2_list);
		sit.Reset();
		while (sit.MoreElements()) {
			spawn_points[sit.GetData()->spawn2_id] = sit.GetData();
			sit.Advance();
		}
	}
	size_t made = 0;
	for (uint64 uid : match.create) {
		const NpcRecord &r = in.npcs.at(uid);
		Spawn2 *s = nullptr;
		if (r.spawn2_id != 0) {
			auto it = spawn_points.find(r.spawn2_id);
			if (it == spawn_points.end()) {
				notes.push_back(fmt::format("NPC {}: its spawn point {} is not in this zone", r.name, r.spawn2_id));
			} else {
				s = it->second;
			}
		}
		if (r.type_hash != 0) {
			// Its own type data (eq.create_npc and the like) is not in the state, and the content type of the same id
			// is another NPC: it is not made (the NPCs a zone makes itself, like the zone controller, pair above).
			notes.push_back(fmt::format("NPC {} (type {}) runs on quest-made type data, which is not carried: not made",
				r.name, r.npc_type_id));
			continue;
		}
		const NPCType *type = content_db.LoadNPCTypesData(r.npc_type_id);
		if (!type) {
			notes.push_back(fmt::format("NPC {}: NPC type {} is not in the content", r.name, r.npc_type_id));
			continue;
		}
		NpcPlace p;
		// The saved level roll (none: the type's level), so the rolled stats come out as they were (NPC::LevelScale).
		NPC::forced_level_roll = static_cast<uint8>(r.rolled_level ? r.rolled_level : type->level);
		p.npc    = new NPC(type, s, glm::vec4(r.x, r.y, r.z, r.heading), GravityBehavior::Water);
		NPC::forced_level_roll = 0;
		if (r.rolled_level && p.npc->GetRolledLevel() != r.rolled_level) {
			notes.push_back(fmt::format("NPC {}: rolled level {} is outside its type's range here (rolled {})", r.name,
				r.rolled_level, p.npc->GetRolledLevel()));
		}
		p.uid    = uid;
		p.record = &r;
		p.fresh  = true;
		places.push_back(p);
		++made;
	}
	for (const auto &[t, p] : triggers_to_make) {
		NpcPlace np;
		np.npc    = t->MakeHiddenTrigger();
		np.uid    = p.first;
		np.record = p.second;
		np.fresh  = true;
		np.trap   = t;
		places.push_back(np);
		++made;
	}
	if (made) {
		notes.push_back(fmt::format("{} NPC(s) of the state made", made));
	}
	if (companions) {
		for (const auto &p : places) {
			npc_by_record[p.uid] = p.npc;
		}
		MakeCompanions(*companions, npc_by_record, companion_plan, notes);
		for (size_t k = 0; k < companion_plan.places.size(); ++k) {
			const CompanionPlace &c = companion_plan.places[k];
			NpcPlace p;
			p.npc         = c.npc;
			p.uid         = c.uid;
			p.record      = c.core;
			p.fresh       = c.fresh;
			p.old_id      = c.fresh ? 0 : c.npc->GetID();
			p.seen_before = c.fresh ? std::string() : Seen(c.npc);
			p.keep_id     = c.keep_id;
			p.companion   = static_cast<ptrdiff_t>(k);
			places.push_back(p);
		}
	}

	// Corpses, beacons, auras and encounters (S5-6): paired, the live ones the state lacks removed and the ones only the
	// state has made, before the free queue is read below.
	std::vector<RekeyJob> short_lived_jobs;
	ShortLivedLoadPtr     short_lived_load;
	if (short_lived) {
		short_lived_load = PrepareShortLived(*short_lived, notes, id_remap, refresh, short_lived_jobs);
	}

	// Entity ids for every carried entity at once.
	std::vector<uint16> queue_now;
	{
		queue_now = entity_list.free_ids.Ids();
	}
	IdRekeyPlan plan(std::move(queue_now));
	for (const auto &[d, p] : door_pairs) {
		Doors *door = d;
		jobs.push_back(IdJob{"door", static_cast<uint16>(door->m_entity_id), p.second->entity_id,
			[door, cur = static_cast<uint16>(door->m_entity_id)] { entity_list.door_list.erase(cur); },
			[door](uint16 id) {
				door->m_entity_id = id;
				entity_list.door_list.emplace(id, door);
			}});
	}
	for (const auto &g : ground_pairs) {
		Object *o = g.object;
		jobs.push_back(IdJob{"ground spawn", o->GetID(), g.record->entity_id,
			[o, cur = o->GetID()] { entity_list.object_list.erase(cur); },
			[o](uint16 id) {
				o->SetID(id); // Object::SetID keeps drop_id equal
				entity_list.object_list.emplace(id, o);
			}});
	}
	for (const auto &g : dropped_pairs) {
		Object *o = g.object;
		jobs.push_back(IdJob{"dropped item", o->GetID(), g.record->entity_id,
			[o, cur = o->GetID()] { entity_list.object_list.erase(cur); },
			[o](uint16 id) {
				o->SetID(id);
				entity_list.object_list.emplace(id, o);
			}});
	}
	for (const auto &[t, p] : trap_pairs) {
		Trap *trap = t;
		jobs.push_back(IdJob{"trap", trap->GetID(), p.second->entity_id,
			[trap, cur = trap->GetID()] { entity_list.trap_list.erase(cur); },
			[trap](uint16 id) {
				static_cast<Entity *>(trap)->SetID(id);
				entity_list.trap_list.emplace(id, trap);
			}});
	}
	const size_t first_npc_job = jobs.size();
	std::vector<ptrdiff_t> job_of(places.size(), -1);
	for (size_t k = 0; k < places.size(); ++k) {
		const auto &p = places[k];
		NPC *n = p.npc;
		if (p.keep_id) {
			continue; // a player's pet keeps its id, as the player does
		}
		job_of[k] = static_cast<ptrdiff_t>(jobs.size());
		if (p.fresh) {
			jobs.push_back(IdJob{"NPC", 0, p.record->entity_id, [] {}, [n](uint16 id) { AddNpcQuietly(n, id); }});
		} else {
			jobs.push_back(IdJob{"NPC", n->GetID(), p.record->entity_id,
				[n] { DetachNpcId(n); }, [n](uint16 id) { AttachNpcId(n, id); }});
		}
	}
	// S5-6's after the NPCs': their moves are in id_remap too (a buff an aura cast names the aura as its caster).
	const size_t first_short_lived_job = jobs.size();
	for (auto &j : short_lived_jobs) {
		jobs.push_back(std::move(j));
	}
	std::vector<IdRekeyPlan::Request> requests;
	for (const auto &j : jobs) {
		requests.push_back(IdRekeyPlan::Request{j.cur, j.want});
	}
	const auto results = plan.Assign(requests);
	std::vector<bool> placed(jobs.size(), true);
	for (size_t i = 0; i < jobs.size(); ++i) {
		const auto &j = jobs[i];
		const auto &r = results[i];
		if (r.got == IdRekeyPlan::Got::kKept && j.want != 0 && j.want != j.cur) {
			notes.push_back(fmt::format("{} keeps entity id {}: the saved id {} is held here", j.what, j.cur, j.want));
		} else if (r.got == IdRekeyPlan::Got::kOther) {
			notes.push_back(fmt::format("{} takes entity id {}: the saved id {} is held here", j.what, r.id, j.want));
		} else if (r.got == IdRekeyPlan::Got::kNone) {
			notes.push_back(fmt::format("{}: no free entity id is left", j.what));
			placed[i] = false;
		}
	}
	for (size_t i = 0; i < jobs.size(); ++i) {
		if (jobs[i].cur != 0 && results[i].id != jobs[i].cur) {
			jobs[i].erase();
		}
	}
	for (size_t i = 0; i < jobs.size(); ++i) {
		if (placed[i] && results[i].id != jobs[i].cur) {
			jobs[i].insert(results[i].id);
		}
	}
	for (size_t i = first_npc_job; i < jobs.size(); ++i) {
		if (jobs[i].cur != 0 && placed[i] && results[i].id != jobs[i].cur) {
			id_remap.moved[jobs[i].cur] = results[i].id;
		}
	}
	for (size_t k = 0; k < places.size(); ++k) {
		if (job_of[k] >= 0 && !placed[static_cast<size_t>(job_of[k])]) {
			if (places[k].fresh) {
				safe_delete(places[k].npc);
			}
			places[k].npc = nullptr;
			if (places[k].companion >= 0) {
				companion_plan.places[static_cast<size_t>(places[k].companion)].npc = nullptr;
			}
		}
	}
	for (size_t k = first_short_lived_job; k < jobs.size(); ++k) {
		if (!placed[k]) {
			ShortLivedUnplaced(*short_lived_load, k - first_short_lived_job, notes);
		}
	}
	ApplyIdRemap(id_remap);
	if (!id_remap.empty()) {
		notes.push_back(fmt::format("{} NPC(s) moved to other entity ids, {} removed: the ids others held of them "
			"(buff casters, owners, follows, swarm pets, extended targets) follow", id_remap.moved.size(),
			id_remap.removed.size()));
	}

	// Doors.
	for (const auto &[d, p] : door_pairs) {
		const DoorRecord &dr = *p.second;
		if (refresh && d->m_is_open != dr.open) {
			refresh->doors.push_back(d);
		}
		d->m_uid           = p.first;
		d->m_is_open       = dr.open;
		d->m_close_timer.LoadState(dr.close_timer);
		d->triggered       = dr.triggered;
		d->m_disable_timer = dr.disable_timer;
		// Runtime changes (S5-10): the state's, over the door's content row (a change made since the save is undone).
		if (SetLook(d, DoorLookOf(dr, LookOriginal(d))) && refresh) {
			refresh->doors_respawn = true;
		}
	}

	// Ground spawns.
	for (size_t k = 0; k < ground_pairs.size(); ++k) {
		const auto &[o, uid, g, old_drop_id] = ground_pairs[k];
		const bool   was_shown   = !o->respawn_timer.Enabled();
		const float  old_x = o->m_data.x, old_y = o->m_data.y, old_z = o->m_data.z, old_h = o->m_data.heading;
		o->m_uid           = uid;
		o->m_data.x        = g->x;
		o->m_data.y        = g->y;
		o->m_data.z        = g->z;
		o->m_data.heading  = g->heading;
		o->respawn_timer.LoadState(g->respawn_timer);
		o->decay_timer.LoadState(g->decay_timer);
		const bool changed = o->m_data.drop_id != old_drop_id || was_shown == o->respawn_timer.Enabled() ||
			o->m_data.x != old_x || o->m_data.y != old_y || o->m_data.z != old_z || o->m_data.heading != old_h;
		if (refresh && changed) {
			refresh->ground_spawns.push_back(LoadRefresh::GroundSpawn{o, old_drop_id, was_shown});
		}
	}

	// Dropped items: the saved uid, place and decay timer (the item is the one on the ground).
	for (const auto &[o, uid, d, old_drop_id] : dropped_pairs) {
		const float old_x = o->m_data.x, old_y = o->m_data.y, old_z = o->m_data.z, old_h = o->m_data.heading;
		o->m_uid          = uid;
		o->m_data.x       = d->x;
		o->m_data.y       = d->y;
		o->m_data.z       = d->z;
		o->m_data.heading = d->heading;
		o->decay_timer.LoadState(d->decay_timer);
		const bool changed = o->m_data.drop_id != old_drop_id || o->m_data.x != old_x || o->m_data.y != old_y ||
			o->m_data.z != old_z || o->m_data.heading != old_h;
		if (refresh && changed) {
			refresh->ground_spawns.push_back(LoadRefresh::GroundSpawn{o, old_drop_id, true});
		}
	}

	// World containers: the last user of their rows' stamp, else the one the state names, none when it names none.
	// The user of an open one stays (its Client is this zone's; S5-16 carries the users of containers in use).
	for (const auto &[id, who] : container_plan.last_user) {
		world_containers.at(id)->m_last_user_id = who;
	}

	// Traps.
	for (const auto &[t, p] : trap_pairs) {
		const TrapRecord &tr = *p.second;
		t->m_uid                   = p.first;
		t->db_id                   = tr.db_id;
		t->m_Position              = glm::vec3(tr.x, tr.y, tr.z);
		t->respawn_timer.LoadState(tr.respawn_timer);
		t->chkarea_timer.LoadState(tr.check_area_timer);
		t->reset_timer.LoadState(tr.reset_timer);
		t->detected                = tr.detected;
		t->disarmed                = tr.disarmed;
		t->times_triggered         = static_cast<uint8>(tr.times_triggered);
		t->charid                  = tr.character_id;
		t->maxzdiff                = tr.max_z_diff;
		t->radius                  = tr.radius;
		t->chance                  = static_cast<uint8>(tr.chance);
		t->effect                  = static_cast<uint8>(tr.effect);
		t->effectvalue             = tr.effect_value;
		t->effectvalue2            = tr.effect_value2;
		t->skill                   = static_cast<uint8>(tr.skill);
		t->level                   = static_cast<uint8>(tr.level);
		t->respawn_time            = tr.respawn_time;
		t->respawn_var             = tr.respawn_var;
		t->triggered_number        = static_cast<uint8>(tr.triggered_number);
		t->group                   = static_cast<uint8>(tr.group);
		t->despawn_when_triggered  = tr.despawn_when_triggered;
		t->undetectable            = tr.undetectable;
		t->message                 = tr.message;
		if (tr.trigger_uid == 0) {
			t->hiddenTrigger = nullptr; // removed above
		}
	}

	// NPCs: names first cleared where they change, so two NPCs can swap names; then every record put in.
	for (auto &p : places) {
		if (p.npc && p.record->name != p.npc->name) {
			p.npc->name[0] = '\0';
		}
	}
	// S5-16: the players here whose characters the state has take their saved uids first, as the NPCs below do.
	std::map<uint64, Client *> placed_players;
	if (players && players->has_players) {
		PlacePlayers(*players, placed_players, notes);
	}
	// Every carried NPC takes its uid first, so the references the combat state holds (a buff's caster, a hate entry,
	// a target: S5-4) find one another whatever the order below.
	for (auto &p : places) {
		if (p.npc) {
			p.npc->m_uid = p.uid;
		}
	}
	std::optional<MobLookup> lookup;
	if (combat || companions) {
		lookup = MakeLookup();
	}
	std::map<uint64, NPC *> npcs_by_uid;
	for (auto &p : places) {
		if (!p.npc) {
			continue;
		}
		ApplyNpcRecord(p.npc, p.uid, *p.record, p.fresh, notes, combat, lookup ? &*lookup : nullptr);
		npcs_by_uid[p.uid] = p.npc;
		if (p.trap) {
			p.trap->hiddenTrigger = p.npc;
		}
		if (refresh && (p.fresh || Seen(p.npc) != p.seen_before)) {
			refresh->npcs.push_back(LoadRefresh::Npc{p.npc, p.old_id});
		}
	}

	// Spawn links: each NPC to the spawn point its record names (a spawn point holds one NPC).
	for (auto &p : places) {
		if (!p.npc || p.trap) {
			continue;
		}
		NPC    *n = p.npc;
		Spawn2 *s = nullptr;
		if (p.record->spawn2_id != 0) {
			auto it = spawn_points.find(p.record->spawn2_id);
			if (it != spawn_points.end()) {
				s = it->second;
			} else if (!p.fresh) {
				notes.push_back(fmt::format("NPC {}: its spawn point {} is not in this zone", p.record->name,
					p.record->spawn2_id));
			}
		}
		if (n->respawn2 == s && (!s || s->npcthis == n)) {
			continue;
		}
		if (n->respawn2 && n->respawn2->npcthis == n) {
			n->respawn2->npcthis = nullptr;
		}
		n->respawn2 = s;
		if (s) {
			if (s->npcthis && s->npcthis != n) {
				s->npcthis->respawn2 = nullptr;
			}
			s->npcthis = n;
		}
	}

	// Pets' owners and fields, bots and mercs (S5-5), then the bots' heal rotations.
	if (companions) {
		LinkCompanions(*companions, companion_plan, *lookup, combat, refresh, npcs_by_uid, notes);
		ApplyHealRotations(*companions, *lookup, notes);
	}

	// Hate lists, feign memory and AI (S5-4): they name other mobs, so they go in once every carried NPC is placed.
	if (combat) {
		for (const auto &[uid, n] : npcs_by_uid) {
			ApplyNpcCombat(n, uid, *combat, *lookup, notes, refresh);
		}
		for (const auto &[uid, b] : combat->buffs) {
			// a player's buffs (S5-16) and those of a companion held for its owner are put in with them
			const bool other = players && (players->players.count(uid) ||
				(companions && (companions->bots.count(uid) || companions->mercs.count(uid) ||
				companions->pets.count(uid))));
			if (!npcs_by_uid.count(uid) && !other) {
				notes.push_back(fmt::format("the buffs of uid {} name no NPC of the state here", Hex(uid)));
			}
		}
	}

	// Corpses, beacons, auras and encounters (S5-6): an aura's owner, a beacon's caster and a looter are found now that
	// every carried NPC has its id and uid.
	if (short_lived_load) {
		ApplyShortLived(*short_lived_load, lookup ? *lookup : MakeLookup(), notes, refresh);
	}

	// Players (S5-16): the records into the players here (their targets, pets and duels name mobs that now have their
	// ids and uids), groups, raids and trades; what the state has of a player who is not here is held.
	if (players && players->has_players) {
		if (!lookup) {
			lookup = MakeLookup();
		}
		// verify's load in place (no refresh) leaves the hold of a real load alone
		ApplyPlayers(*players, kind, placed_players, companions, combat, *lookup, notes, refresh != nullptr);
	}

	// Proximities (quest-made): each carried NPC's is the record's, or none.
	{
		bool say = false;
		for (const auto &[uid, n] : npcs_by_uid) {
			auto it = in.proximities.find(uid);
			const bool listed = std::find(entity_list.proximity_list.begin(), entity_list.proximity_list.end(), n) !=
				entity_list.proximity_list.end();
			if (it == in.proximities.end()) {
				if (listed || n->proximity) {
					entity_list.RemoveProximity(n->GetID());
					safe_delete(n->proximity);
				}
				continue;
			}
			const ProximityRecord &pr = it->second;
			if (pr.entity_id != n->GetID()) {
				notes.push_back(fmt::format("proximity of NPC {}: entity id {} in the state, {} here", n->GetName(),
					pr.entity_id, n->GetID()));
			}
			if (!listed || !n->proximity) {
				entity_list.AddProximity(n); // (re)allocates NPC::proximity
			}
			n->proximity->min_x         = pr.min_x;
			n->proximity->max_x         = pr.max_x;
			n->proximity->min_y         = pr.min_y;
			n->proximity->max_y         = pr.max_y;
			n->proximity->min_z         = pr.min_z;
			n->proximity->max_z         = pr.max_z;
			n->proximity->say           = pr.say;
			n->proximity->proximity_set = pr.set;
			say = say || pr.say;
		}
		for (const auto &[uid, pr] : in.proximities) {
			if (!npcs_by_uid.count(uid)) {
				notes.push_back(fmt::format("the proximity of uid {} names no NPC of the state here", uid));
			}
		}
		if (say) {
			quest_manager.enable_proximity_say();
		}
	}

	// The free-id queue: the saved order first (the ids free here too), then the ids free here that the state did not
	// list free (held there by an entity this slice does not carry), then the ids the re-keying above gave back.
	{
		const IdsRecord &ids = in.ids;
		size_t held = 0;
		const std::vector<uint16> order = plan.BuildQueue(ids.free_ids, held);
		if (held) {
			notes.push_back(fmt::format("{} id(s) free in the state are held here (by players, not carried yet, or "
				"by a pet, bot or merc that keeps its id)", held));
		}
		entity_list.free_ids.Replace(order);
		// the ids this load freed itself (entities removed and made again) are no frees of the game: forgotten
		entity_list.free_ids.ForgetSince(load_started_ms);
		// S5-17 (zone-state.md 12): ids freed moments before the snapshot wait out the rest of their cooldown
		const auto cool = hs::zone_move::CooldownAfterLoad(ids.recent_freed,
			static_cast<uint32>(std::max(0, RuleI(ZoneState, IdCooldownSeconds))) * 1000);
		if (!cool.empty()) {
			entity_list.free_ids.Cool(cool);
			notes.push_back(fmt::format("{} recently freed id(s) wait out their cooldown", cool.size()));
		}

		// Never back (rule 1): the file's counter may be behind uids already handed out, here or by the process that
		// wrote it. Restored entities keep their saved uids.
		const UidCursor now{entity_list.m_uid_era, entity_list.m_uid_counter};
		const UidCursor after = UidCursorAfterLoad(now, UidCursor{ids.uid_era, ids.uid_counter});
		if (after.era != ids.uid_era || after.counter != ids.uid_counter) {
			notes.push_back(fmt::format("uids continue at era {} counter {} (the state's era {} counter {} is not "
				"wound back to)", after.era, after.counter, ids.uid_era, ids.uid_counter));
		}
		entity_list.m_uid_era     = after.era;
		entity_list.m_uid_counter = after.counter;
		entity_list.object_timer.LoadState(ids.object_timer);
		entity_list.door_timer.LoadState(ids.door_timer);
		entity_list.corpse_timer.LoadState(ids.corpse_timer);
		if (!entity_list.corpse_list.empty() && !entity_list.corpse_timer.Enabled()) {
			// Saved with no corpses (CorpseProcess turned it off): the corpses here now (player corpses the load keeps,
			// corpses of a state from before S5-6) need it, and only AddCorpse starts it again.
			entity_list.corpse_timer.Start();
		}
		entity_list.group_timer.LoadState(ids.group_timer);
		entity_list.raid_timer.LoadState(ids.raid_timer);
		entity_list.trap_timer.LoadState(ids.trap_timer);
	}

	// Spawn points by spawn2 id. Their NPCs were linked above (S5-3); a spawn point whose NPC is not the one the state
	// names is a note.
	{
		std::set<uint64> seen;
		LinkedListIterator<Spawn2 *> sit(z->spawn2_list);
		sit.Reset();
		while (sit.MoreElements()) {
			Spawn2 *s = sit.GetData();
			sit.Advance();
			const uint64 uid = SpawnUid(s->spawn2_id);
			auto it = in.spawns.find(uid);
			if (it == in.spawns.end()) {
				notes.push_back(fmt::format("spawn point {} is not in the state", s->spawn2_id));
				continue;
			}
			seen.insert(uid);
			const SpawnRecord &sr = it->second;
			s->enabled        = sr.enabled;
			s->timer.LoadState(sr.timer);
			s->m_respawn_time = sr.respawn_s;
			s->variance_      = sr.variance;
			s->killcount      = sr.kill_count;
			s->IsDespawned    = sr.despawned;
			const bool up = s->npcthis != nullptr;
			if (up == sr.npc_up) {
				s->currentnpcid = sr.current_npc_id;
			} else {
				notes.push_back(fmt::format("spawn point {}: NPC {} here, {} in the state", s->spawn2_id,
					up ? "up" : "down", sr.npc_up ? "up" : "down"));
			}
			if (sr.npc_uid != 0 && (!s->npcthis || s->npcthis->GetUid() != sr.npc_uid)) {
				notes.push_back(fmt::format("spawn point {}: its NPC {} of the state is not linked to it here",
					s->spawn2_id, Hex(sr.npc_uid)));
			}
		}
		for (const auto &[uid, sr] : in.spawns) {
			if (!seen.count(uid)) {
				notes.push_back(fmt::format("spawn point {} of the state is not in this zone", sr.spawn2_id));
			}
		}
	}

	// Areas: replaced.
	entity_list.area_list.clear();
	for (const auto &[uid, a] : in.areas) {
		EntityList::Area area{};
		area.id    = a.id;
		area.type  = a.type;
		area.min_x = a.min_x;
		area.max_x = a.max_x;
		area.min_y = a.min_y;
		area.max_y = a.max_y;
		area.min_z = a.min_z;
		area.max_z = a.max_z;
		entity_list.area_list.push_back(area);
	}
}

void ZoneAccess::SendLoadRefresh(const LoadRefresh &refresh)
{
	// NPCs: every old id is removed before any NPC is sent again, so two NPCs that swapped ids are both shown.
	for (const auto &n : refresh.npcs) {
		if (n.old_id == 0) {
			continue;
		}
		auto app = new EQApplicationPacket(OP_DeleteSpawn, sizeof(DeleteSpawn_Struct));
		auto ds  = reinterpret_cast<DeleteSpawn_Struct *>(app->pBuffer);
		ds->spawn_id = n.old_id;
		ds->Decay    = 0;
		entity_list.QueueClients(nullptr, app, false);
		safe_delete(app);
		SendFindable(n.npc, n.old_id, true);
	}
	SendShortLivedRemovals(refresh); // S5-6: corpses' and auras' old ids, before anything is sent under a new id
	for (const auto &g : refresh.ground_spawns) {
		if (g.was_shown) {
			auto app = new EQApplicationPacket(OP_ClickObject, sizeof(ClickObject_Struct));
			auto co  = reinterpret_cast<ClickObject_Struct *>(app->pBuffer);
			co->drop_id = g.old_drop_id;
			entity_list.QueueClients(nullptr, app, false);
			safe_delete(app);
		}
		if (!g.object->respawn_timer.Enabled()) {
			EQApplicationPacket app;
			g.object->CreateSpawnPacket(&app);
			entity_list.QueueClients(nullptr, &app, true);
		}
	}
	if (refresh.doors_respawn) {
		// A door moved, resized, renamed, made or removed: every client gets the door list again (as the quest setters
		// do), which also carries each door's open state.
		entity_list.DespawnAllDoors();
		entity_list.RespawnAllDoors();
	}
	// (The NPCs below were skipped when the door list went out again, before S5-6.)
	for (Doors *d : refresh.doors) {
		if (refresh.doors_respawn) {
			break; // the door list above carries each door's open state
		}
		auto app = new EQApplicationPacket(OP_MoveDoor, sizeof(MoveDoor_Struct));
		auto md  = reinterpret_cast<MoveDoor_Struct *>(app->pBuffer);
		md->doorid = static_cast<uint8>(d->m_door_id);
		// zone/doors.cpp: OPEN_DOOR and CLOSE_INVDOOR are 2, CLOSE_DOOR and OPEN_INVDOOR 3.
		md->action = d->m_is_open == (d->m_invert_state == 0) ? 0x02 : 0x03;
		entity_list.QueueClients(nullptr, app, false);
		safe_delete(app);
	}
	for (const auto &n : refresh.npcs) {
		auto app = new EQApplicationPacket;
		n.npc->CreateSpawnPacket(app, n.npc);
		entity_list.QueueClients(n.npc, app);
		safe_delete(app);
		n.npc->SendArmorAppearance();
		if (!n.npc->IsTargetable()) {
			n.npc->SendTargetable(false);
		}
		// AddNPC's SetAppearance(GetGuardPointAnim()) is left out on purpose: the spawn packet carries the saved
		// appearance (NpcRecord::appearance), which the guard point animation would overwrite.
		SendFindable(n.npc, n.npc->GetID(), false);
	}
	SendShortLivedSpawns(refresh); // S5-6: corpses made or re-keyed, aura windows
}

// ---------------------------------------------------------------------------------------------------------------------
// The driver

Header CurrentHeader()
{
	Header h;
	if (zone) {
		h.zone_id          = zone->GetZoneID();
		h.instance_id      = zone->GetInstanceID();
		h.instance_version = zone->GetInstanceVersion();
		h.seq              = zone->GetStateSeq();
		zone->NoteSnapshotSeq(); // S5-12: effects written after this snapshot are above its seq
	}
	h.epoch              = ZoneOwner::Epoch(); // the zone's ownership epoch (hs_zone_owner, S5-13; 0: none held)
	h.content_set_id     = ZoneContentFeed::SetId();
	h.content_version    = ZoneContentFeed::Version();
	h.content_build_hash = hs::content::Now().BuildHash();
	SetBuildShaHex(h, hs::BuildId()); // stays zero for a local build whose id is not a full sha
	h.wall_ms = static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count());
	return h;
}

namespace {

// S5-8: the quest scripts' state (zone/zone_state_lua.cpp). A build without Lua has none.
void GatherLua(LuaState &out)
{
	out = LuaState{};
#ifdef LUA_EQEMU
	LuaParser::Instance()->GatherZoneState(out);
#endif
}

void ApplyLua(const LuaState &in, std::vector<std::string> &notes, bool reset_in_place)
{
#ifdef LUA_EQEMU
	LuaParser::Instance()->ApplyZoneState(in, notes, reset_in_place);
#else
	if (!in.scripts.empty()) {
		notes.push_back("lua: this build has no Lua; the scripts' state is dropped");
	}
#endif
}

// S5-9: the server add-ons (hs.state, timers; AddonHost::GatherZoneState). `now` is the add-on host's clock, taken once
// per save (Verify takes it once for its three saves, so the timers' ms left compare equal).
std::int64_t AddonNow()
{
#ifdef LUA_EQEMU
	return hs::AddonHost::NowMs();
#else
	return 0;
#endif
}

void GatherAddons(AddonState &out, std::int64_t now)
{
	out = AddonState{};
#ifdef LUA_EQEMU
	if (auto *host = hs::ZoneAddons()) {
		host->GatherZoneState(out, now);
	}
#endif
}

void ApplyAddons(const AddonState &in, std::vector<std::string> &notes, std::int64_t now)
{
	if (in.addons.empty()) {
		return;
	}
#ifdef LUA_EQEMU
	if (auto *host = hs::ZoneAddons()) {
		host->ApplyZoneState(in, notes, now);
		return;
	}
#endif
	notes.push_back(fmt::format("addons: no add-on host here; the state of {} add-on(s) is dropped", in.addons.size()));
}

std::string Build(const Header &h, const ZoneLevelState &s, const SystemsState &sys, const QuestState &quest,
	const NpcCombatState &combat, const CompanionState &companions, const ShortLivedState &short_lived,
	const LuaState &lua, const AddonState &addons, const PlayerState &players,
	std::string &error, bool compress = false)
{
	StateBuilder b;
	AddZoneLevel(b, s);
	AddPlayers(b, players);
	AddCompanions(b, companions);
	AddShortLived(b, short_lived);
	AddQuest(b, quest);
	AddLua(b, lua);
	AddAddons(b, addons);
	AddSystems(b, sys);
	AddNpcCombat(b, combat);
	return b.Finish(h, error, compress);
}

// A load clears a trade's accept marks (3.7): verify compares the state with them cleared, as its load leaves it.
void SettleTradesForVerify(PlayerState &players)
{
	for (auto &[uid, t] : players.trades) {
		TradeRecord out;
		TradeAfterLoad(LoadKind::kInPlace, t, out);
		t = out;
	}
}

} // namespace

static std::string GatherFull(bool cold, std::string &error, bool compress, bool with_full, bool for_move)
{
	if (!zone) {
		error = "no zone is running";
		return {};
	}
	ZoneLevelState s;
	t_carry_recent_freed = for_move;
	ZoneAccess::Gather(s);
	t_carry_recent_freed = false;
	SystemsState sys;
	GatherSystems(sys);
	QuestState quest;
	quest_manager.GatherZoneState(quest);
	NpcCombatState combat;
	ZoneAccess::GatherNpcCombat(combat);
	CompanionState companions;
	if (!cold) {
		ZoneAccess::GatherCompanions(companions);
	}
	ShortLivedState short_lived;
	ZoneAccess::GatherShortLived(short_lived);
	LuaState lua;
	GatherLua(lua);
	AddonState addons;
	GatherAddons(addons, AddonNow());
	PlayerState players;
	auto header = CurrentHeader();
	if (cold) {
		header.flags |= kBlobCold;
		PrepareColdCombat(combat);
	} else {
		ZoneAccess::GatherPlayers(players, combat, with_full);
	}
	return Build(header, s, sys, quest, combat, companions, short_lived, lua, addons, players, error,
		compress);
}

std::string TakeFull(std::string &error, bool compress, bool with_full, bool for_move)
{
	return GatherFull(false, error, compress, with_full, for_move);
}

std::string TakeCold(std::string &error)
{
	return GatherFull(true, error, true, false, false);
}

bool CaptureForCopy(const CopyGather &g, CopySnapshot &out, std::string &error)
{
	if (!zone) {
		error = "no zone is running";
		return false;
	}
	out = CopySnapshot{};
	ZoneAccess::Gather(out.zone, &out.combat, g.quiet_npcs);
	GatherSystems(out.systems);
	out.with_quest = g.quest;
	if (g.quest) {
		quest_manager.GatherZoneState(out.quest);
	}
	ZoneAccess::GatherCompanions(out.companions);
	ZoneAccess::GatherShortLived(out.short_lived);
#ifdef LUA_EQEMU
	if (g.lua_cache) {
		LuaParser::Instance()->GatherZoneStateForCopy(out.lua, *g.lua_cache, g.lua_all, g.lua_due);
	}
	else {
		GatherLua(out.lua);
	}
#endif
	out.with_addons = g.addons;
	if (g.addons) {
		GatherAddons(out.addons, AddonNow());
	}
	ZoneAccess::GatherPlayers(out.players, out.combat, false);
	return true;
}

bool ParseForThisZone(std::string_view bytes, Blob &out, std::vector<std::string> &dropped, std::string &error)
{
	if (!ParseBlob(bytes, out, error)) {
		return false;
	}
	if (out.header.delta) {
		error = "a delta (HSZD) is not a whole state";
		return false;
	}
	if (!CheckSections(out, dropped, error)) {
		return false;
	}
	if (zone && (out.header.zone_id != zone->GetZoneID() || out.header.instance_id != zone->GetInstanceID())) {
		error = fmt::format("the state is of zone {} instance {}, this is zone {} instance {}", out.header.zone_id,
			out.header.instance_id, zone->GetZoneID(), zone->GetInstanceID());
		return false;
	}
	StateDigest d;
	for (const auto &s : out.sections) {
		for (const auto &r : s.records) {
			if (r.op == kOpUpsert) {
				d.Upsert(s.id, r.uid, r.kind, r.fields);
			}
		}
	}
	if (d.digest() != out.header.state_digest || d.count() != out.header.record_count) {
		error = fmt::format("digest {} with {} records, the header says {} with {}", Hex(d.digest()), d.count(),
			Hex(out.header.state_digest), out.header.record_count);
		return false;
	}
	return true;
}

bool Verify(std::vector<std::string> &lines, bool apply_in_place)
{
	if (!zone) {
		lines.push_back("no zone is running");
		return false;
	}
	std::string error;
	const Header h = CurrentHeader();

	ZoneLevelState first;
	ZoneAccess::Gather(first);
	SystemsState first_sys;
	GatherSystems(first_sys);
	QuestState first_quest;
	quest_manager.GatherZoneState(first_quest);
	NpcCombatState first_combat;
	ZoneAccess::GatherNpcCombat(first_combat);
	CompanionState first_companions;
	ZoneAccess::GatherCompanions(first_companions);
	ShortLivedState first_short;
	ZoneAccess::GatherShortLived(first_short);
	LuaState first_lua;
	GatherLua(first_lua);
	const std::int64_t addon_now = AddonNow();
	AddonState first_addons;
	GatherAddons(first_addons, addon_now);
	PlayerState first_players;
	ZoneAccess::GatherPlayers(first_players, first_combat, false);
	SettleTradesForVerify(first_players);
	const std::string a = Build(h, first, first_sys, first_quest, first_combat, first_companions, first_short, first_lua,
		first_addons, first_players, error);
	if (a.empty()) {
		lines.push_back("save failed: " + error);
		return false;
	}
	Blob blob;
	std::vector<std::string> dropped;
	if (!ParseForThisZone(a, blob, dropped, error)) {
		lines.push_back("the saved state does not read back: " + error);
		return false;
	}
	lines.push_back(fmt::format("saved {} bytes, {} records, digest {}", a.size(), blob.header.record_count,
		Hex(blob.header.state_digest)));

	ZoneLevelState read;
	std::vector<std::string> skipped;
	if (!ReadZoneLevel(blob, read, skipped, error)) {
		lines.push_back("the records do not decode: " + error);
		return false;
	}
	SystemsState read_sys;
	if (!ReadSystems(blob, read_sys, skipped, error)) {
		lines.push_back("the system records do not decode: " + error);
		return false;
	}
	QuestState read_quest;
	if (!ReadQuest(blob, read_quest, skipped, error)) {
		lines.push_back("the quest records do not decode: " + error);
		return false;
	}
	NpcCombatState read_combat;
	if (!ReadNpcCombat(blob, read_combat, skipped, error)) {
		lines.push_back("the combat records do not decode: " + error);
		return false;
	}
	CompanionState read_companions;
	if (!ReadCompanions(blob, read_companions, error)) {
		lines.push_back("the pet, bot and merc records do not decode: " + error);
		return false;
	}
	ShortLivedState read_short;
	if (!ReadShortLived(blob, read_short, skipped, error)) {
		lines.push_back("the corpse, beacon, aura and encounter records do not decode: " + error);
		return false;
	}
	LuaState read_lua;
	if (!ReadLua(blob, read_lua, skipped, error)) {
		lines.push_back("the lua records do not decode: " + error);
		return false;
	}
	AddonState read_addons;
	if (!ReadAddons(blob, read_addons, skipped, error)) {
		lines.push_back("the add-on records do not decode: " + error);
		return false;
	}
	PlayerState read_players;
	if (!ReadPlayers(blob, read_players, skipped, error)) {
		lines.push_back("the player records do not decode: " + error);
		return false;
	}
	for (const auto &s : skipped) {
		lines.push_back("skipped " + s);
	}
	const std::string b = Build(h, read, read_sys, read_quest, read_combat, read_companions, read_short, read_lua,
		read_addons, read_players, error);
	if (b != a) {
		lines.push_back("records -> state -> records changed the bytes:");
		Blob bb;
		if (ParseBlob(b, bb, error)) {
			for (const auto &l : DiffBlobs(blob, bb, 10)) {
				lines.push_back("  " + l);
			}
		}
		return false;
	}
	lines.push_back("records -> state -> records: bytes equal");
	if (!apply_in_place) {
		lines.push_back("load in place, save again: skipped (it loads into the live zone; ZoneState:AllowLoadCommand "
			"is off)");
		return true;
	}

	std::vector<std::string> notes;
	quest_manager.SetQuiet(true); // NPCs the entity load removes stop their timers without EVENT_TIMER_STOP (rule 6)
	ZoneAccess::Apply(read, notes, nullptr, &read_combat, &read_companions, &read_short, &read_players);
	quest_manager.ApplyZoneState(read_quest, notes);
	quest_manager.SetQuiet(false);
	ApplyLua(read_lua, notes, false);
	ApplyAddons(read_addons, notes, addon_now);
	ApplySystems(read_sys, notes);
	for (const auto &n : notes) {
		lines.push_back("load: " + n);
	}
	ZoneLevelState after;
	ZoneAccess::Gather(after);
	SystemsState after_sys;
	GatherSystems(after_sys);
	QuestState after_quest;
	quest_manager.GatherZoneState(after_quest);
	NpcCombatState after_combat;
	ZoneAccess::GatherNpcCombat(after_combat);
	CompanionState after_companions;
	ZoneAccess::GatherCompanions(after_companions);
	ShortLivedState after_short;
	ZoneAccess::GatherShortLived(after_short);
	LuaState after_lua;
	GatherLua(after_lua);
	AddonState after_addons;
	GatherAddons(after_addons, addon_now);
	PlayerState after_players;
	ZoneAccess::GatherPlayers(after_players, after_combat, false);
	SettleTradesForVerify(after_players);
	const std::string c = Build(h, after, after_sys, after_quest, after_combat, after_companions, after_short, after_lua,
		after_addons, after_players, error);
	if (c != a) {
		lines.push_back("load into this zone, then save: the state changed:");
		Blob cb;
		if (ParseBlob(c, cb, error)) {
			for (const auto &l : DiffBlobs(blob, cb, 10)) {
				lines.push_back("  " + l);
			}
		}
		// A pet or swarm pet the save carried and the second save did not: what became of it here.
		auto gone = [&](uint64 uid) {
			for (const auto &[id, m] : entity_list.GetMobList()) {
				if (m && m->GetUid() == uid) {
					NPC *n = m->IsNPC() ? m->CastToNPC() : nullptr;
					return fmt::format("  {:#x} is {} (entity {}): owner id {}, pet {}, swarm {}, depop {}, for corpse {}",
						uid, m->GetCleanName(), m->GetID(), m->GetOwnerID(), m->IsPet() ? 1 : 0,
						n && n->GetSwarmInfo() ? 1 : 0, n && n->GetDepop() ? 1 : 0,
						n && n->IsQueuedForCorpse() ? 1 : 0);
				}
			}
			return fmt::format("  {:#x} is not in the zone any more", uid);
		};
		for (const auto &[uid, r] : first_companions.pets) {
			if (!after_companions.pets.count(uid)) {
				lines.push_back(gone(uid));
			}
		}
		for (const auto &[uid, r] : first_companions.swarm_pets) {
			if (!after_companions.swarm_pets.count(uid)) {
				lines.push_back(gone(uid));
			}
		}
		return false;
	}
	lines.push_back("load in place, save again: bytes equal");
	return true;
}

namespace {
bool LoadImpl(std::string_view bytes, LoadKind kind, std::vector<std::string> &lines, MoveLoad *move);
}

bool LoadCold(std::string_view bytes, std::vector<std::string> &lines)
{
	Header h;
	std::string why;
	if (!PeekHeader(bytes, h, why) || !(h.flags & kBlobCold) || !zone ||
	    h.instance_version != zone->GetInstanceVersion() ||
	    (ZoneOwner::Epoch() && h.epoch != ZoneOwner::Epoch() - 1)) {
		lines.push_back("refused cold state: wrong format, instance version or previous owner epoch " + why);
		return false;
	}
	return LoadImpl(bytes, LoadKind::kInPlace, lines, nullptr);
}

bool LoadInPlace(std::string_view bytes, std::vector<std::string> &lines)
{
	return LoadImpl(bytes, LoadKind::kInPlace, lines, nullptr);
}

bool LoadForMove(std::string_view bytes, MoveLoad &out)
{
	out = MoveLoad{};
	const auto started = std::chrono::steady_clock::now();
	const bool ok      = LoadImpl(bytes, LoadKind::kMove, out.lines, &out);
	out.apply_ms = static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now() - started).count());
	return ok && out.loaded;
}

bool LoadForTakeover(std::string_view bytes, MoveLoad &out)
{
	out = MoveLoad{};
	const auto started = std::chrono::steady_clock::now();
	const bool ok      = LoadImpl(bytes, LoadKind::kTakeover, out.lines, &out);
	out.apply_ms = static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now() - started).count());
	return ok && out.loaded;
}

namespace {
bool LoadImpl(std::string_view bytes, LoadKind kind, std::vector<std::string> &lines, MoveLoad *move)
{
	std::string error;
	Blob file;
	std::vector<std::string> dropped;
	if (!ParseForThisZone(bytes, file, dropped, error)) {
		lines.push_back("refused: " + error);
		return false;
	}
	for (const auto &d : dropped) {
		lines.push_back("dropped " + d);
	}
	ZoneLevelState state;
	std::vector<std::string> skipped;
	if (!ReadZoneLevel(file, state, skipped, error)) {
		lines.push_back("refused: " + error);
		return false;
	}
	SystemsState systems;
	if (!ReadSystems(file, systems, skipped, error)) {
		lines.push_back("refused: " + error);
		return false;
	}
	QuestState quest;
	if (!ReadQuest(file, quest, skipped, error)) {
		lines.push_back("refused: " + error);
		return false;
	}
	NpcCombatState combat;
	if (!ReadNpcCombat(file, combat, skipped, error)) {
		lines.push_back("refused: " + error);
		return false;
	}
	CompanionState companions;
	if (!ReadCompanions(file, companions, error)) {
		lines.push_back("refused: " + error);
		return false;
	}
	ShortLivedState short_lived;
	if (!ReadShortLived(file, short_lived, skipped, error)) {
		lines.push_back("refused: " + error);
		return false;
	}
	LuaState lua;
	if (!ReadLua(file, lua, skipped, error)) {
		lines.push_back("refused: " + error);
		return false;
	}
	AddonState addons;
	if (!ReadAddons(file, addons, skipped, error)) {
		lines.push_back("refused: " + error);
		return false;
	}
	PlayerState players;
	if (!ReadPlayers(file, players, skipped, error)) {
		lines.push_back("refused: " + error);
		return false;
	}
	for (const auto &s : skipped) {
		lines.push_back("skipped " + s);
	}

	// zone-state.md 6.2: the entities first, then the quest timers (step 7: they name their owners by uid), then the
	// phase-one systems (they name entities by id and uid).
	std::vector<std::string> notes;
	LoadRefresh refresh;
	quest_manager.SetQuiet(true); // NPCs the entity load removes stop their timers without EVENT_TIMER_STOP (rule 6)
	if (move) {
		move->digest = file.header.state_digest;
		for (const auto &[uid, p] : players.players) {
			move->characters.emplace_back(p.character_id, p.name);
		}
		hs::zone_move_z::BeginMoveLoad(); // S5-17: references to players who are not here are parked, not dropped
	}
	ZoneAccess::Apply(state, notes, &refresh, &combat, &companions, &short_lived, &players, kind);
	quest_manager.ApplyZoneState(quest, notes);
	quest_manager.SetQuiet(false);
	ApplyLua(lua, notes, true); // 6.2 step 7: after the quest timers; quest objects name entities by uid
	ApplyAddons(addons, notes, AddonNow()); // 6.2 step 7: then the add-ons (on_reload(old_state))
	ApplySystems(systems, notes);
	ZoneAccess::SendLoadRefresh(refresh);
	if (move) {
		hs::zone_move_z::EndMoveLoad();
		move->loaded = true;
	}
	// D5-8: the zone's entities are as of the state's reload generation; the reloads above it run after the load (a
	// move's target: at its commit)
	hs::reload_gen_z::OnStateLoaded(state.zone.reload_generation, state.zone.reload_done);
	if (refresh.doors_respawn) {
		lines.push_back(fmt::format("clients here were sent {} ground spawn(s), the whole door list, {} NPC(s) and {} "
			"corpse(s) again", refresh.ground_spawns.size(), refresh.npcs.size(), refresh.corpses.size()));
	} else if (!refresh.ground_spawns.empty() || !refresh.doors.empty() || !refresh.npcs.empty() ||
		!refresh.corpses.empty()) {
		lines.push_back(fmt::format("clients here were sent {} ground spawn(s), {} door(s), {} NPC(s) and {} corpse(s) "
			"again", refresh.ground_spawns.size(), refresh.doors.size(), refresh.npcs.size(), refresh.corpses.size()));
	}
	LogInfo("zonestate: loaded a state of seq [{}] digest [{}] in place ([{}] note(s))", file.header.seq,
		Hex(file.header.state_digest), notes.size());
	for (const auto &n : notes) {
		lines.push_back("note: " + n);
	}

	if (file.header.flags & kBlobCold) {
		return true; // a cold load does not need the GM command's diagnostic second capture
	}
	const std::string now = TakeFull(error);
	Blob current;
	if (now.empty() || !ParseBlob(now, current, error)) {
		lines.push_back("the state after the load does not save: " + error);
		return false;
	}
	std::map<uint16, SectionSize> before;
	for (const auto &s : SizeReport(file)) {
		before[s.section] = s;
	}
	bool all_equal = true;
	for (const auto &s : SizeReport(current)) {
		auto it = before.find(s.section);
		const bool equal = it != before.end() && it->second.digest == s.digest && it->second.records == s.records;
		all_equal = all_equal && equal;
		lines.push_back(fmt::format("section {}: {} ({} record(s), digest {})", SectionName(s.section),
			equal ? "equal" : "differs", s.records, Hex(s.digest)));
		if (move) {
			move->now_sections[s.section] = s.digest;
		}
	}
	if (move) {
		for (const auto &[id, sz] : before) {
			move->sent_sections[id] = sz.digest;
		}
		move->now_digest = current.header.state_digest;
		move->fidelity   = hs::zone_move::FidelityDiff(move->sent_sections, move->now_sections);
		return true; // a move compares the zone's own sections only (the players are not here yet)
	}
	lines.push_back(fmt::format("whole state: file {} now {}", Hex(file.header.state_digest),
		Hex(current.header.state_digest)));
	if (!all_equal) {
		for (const auto &l : DiffBlobs(file, current, 20)) {
			lines.push_back("  " + l);
		}
	}
	return all_equal;
}
} // namespace

bool ValidStateFileName(std::string_view name)
{
	if (name.empty() || name.size() > 64 || name.front() == '.') {
		return false;
	}
	for (char c : name) {
		const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
			c == '-' || c == '.';
		if (!ok) {
			return false;
		}
	}
	return true;
}

std::string StateFilePath(std::string_view name)
{
	return "zone_state/" + std::string(name);
}

bool WriteStateFile(std::string_view name, const std::string &bytes, std::string &error)
{
	if (!ValidStateFileName(name)) {
		error = "a state file name is 1-64 characters of A-Z a-z 0-9 _ . - and does not start with a dot";
		return false;
	}
	std::error_code ec;
	std::filesystem::create_directories("zone_state", ec);
	const std::string path = StateFilePath(name);
	const std::string tmp  = path + ".tmp";
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		if (!f) {
			error = "cannot write " + tmp;
			return false;
		}
		f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
		if (!f) {
			error = "cannot write " + tmp;
			return false;
		}
	}
	std::filesystem::rename(tmp, path, ec);
	if (ec) {
		error = "cannot rename " + tmp + ": " + ec.message();
		return false;
	}
	return true;
}

bool ReadStateFile(std::string_view name, std::string &bytes, std::string &error)
{
	if (!ValidStateFileName(name)) {
		error = "a state file name is 1-64 characters of A-Z a-z 0-9 _ . - and does not start with a dot";
		return false;
	}
	const std::string path = StateFilePath(name);
	std::ifstream f(path, std::ios::binary);
	if (!f) {
		error = "cannot read " + path;
		return false;
	}
	std::ostringstream ss;
	ss << f.rdbuf();
	bytes = ss.str();
	return true;
}

} // namespace hs::zone_state
