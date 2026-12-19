// Pets, swarm pets, bots, mercenaries and bot heal rotations in the zone state (docs/server/zone-state.md 3.3,
// 16.7; slice S5-5). The records and the pairing rules are common/zone_state/companion_records.h; ZoneAccess::Apply
// (zone/zone_state.cpp) calls the load steps below at their places in its order. A pet's and a swarm pet's NPC core,
// and every companion's buffs, hate list and AI, go through S5-3's and S5-4's code under the companion's uid.

#include "zone/zone_state.h"

#include "common/classes.h"
#include "common/emu_constants.h"
#include "common/spdat.h"
#include "common/strings.h"
#include "zone/aa.h"
#include "zone/bot.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/heal_rotation.h"
#include "zone/merc.h"
#include "zone/mob.h"
#include "zone/npc.h"
#include "zone/spawn2.h"

#include <algorithm>
#include <memory>
#include <set>

#include "zone/zone_globals.h"

namespace hs::zone_state {

static_assert(kPetTypeCharmed == PetType::Charmed, "companion_records.h kPetTypeCharmed");
static_assert(kPetTypeNone == PetType::None, "companion_records.h kPetTypeNone");
static_assert(kHealRotationArmorTypes == ARMOR_TYPE_COUNT, "companion_records.h kHealRotationArmorTypes");

namespace {

MobRef RefOf(Mob *m)
{
	MobRef r;
	if (!m) {
		return r;
	}
	r.entity_id    = m->GetID();
	r.uid          = m->GetUid();
	r.character_id = m->IsClient() ? m->CastToClient()->CharacterID() : 0;
	return r;
}

MobRef RefOfId(uint32 id)
{
	if (id == 0 || id > 0xFFFF) {
		return {};
	}
	return RefOf(entity_list.GetMob(static_cast<uint16>(id)));
}

Mob *Find(const MobLookup &lookup, const MobRef &ref)
{
	uint16 id = 0;
	if (ref.empty() || ResolveRef(ref, lookup, id) == RefFound::kNone) {
		return nullptr;
	}
	return entity_list.GetMob(id);
}

uint16 IdOf(const MobLookup &lookup, const MobRef &ref)
{
	Mob *m = Find(lookup, ref);
	return m ? m->GetID() : 0;
}

OwnerKind KindOf(Mob *o)
{
	if (!o) {
		return OwnerKind::kNpc;
	}
	if (o->IsClient()) {
		return OwnerKind::kClient;
	}
	if (o->IsBot()) {
		return OwnerKind::kBot;
	}
	if (o->IsMerc()) {
		return OwnerKind::kMerc;
	}
	return OwnerKind::kNpc;
}

const char *KindName(OwnerKind k)
{
	switch (k) {
		case OwnerKind::kClient: return "client";
		case OwnerKind::kBot:    return "bot";
		case OwnerKind::kMerc:   return "merc";
		default:                 return "npc";
	}
}

bool PlayerSide(Mob *owner, uint8 pet_type)
{
	return owner && (owner->IsClient() || owner->IsBot() || owner->IsMerc()) && pet_type != PetType::Charmed;
}

std::string CharField(const char *s, size_t n)
{
	return std::string(s, strnlen(s, n));
}

std::string Hex(uint64 v)
{
	return fmt::format("{:#x}", v);
}

// A process-clock deadline as "ms remaining" while still ahead; passed or unset: none (0).
int32 Remaining(uint32 deadline, uint32 now)
{
	const int32 left = static_cast<int32>(deadline - now);
	return deadline == 0 || left <= 0 ? 0 : left;
}

// The mob a pet record's owner is in the loading zone before any uid is put back: an NPC by the NPC load's pairing
// (record uid -> live NPC), a player by character id, else the mob holding the uid (a bot or merc, which took its
// saved uid first; or this boot's own mob).
Mob *OwnerBeforeUids(const MobRef &owner, const std::map<uint64, NPC *> &npc_by_record)
{
	if (owner.empty()) {
		return nullptr;
	}
	if (owner.uid != 0) {
		auto it = npc_by_record.find(owner.uid);
		if (it != npc_by_record.end()) {
			return it->second;
		}
	}
	if (owner.character_id != 0) {
		if (Client *c = entity_list.GetClientByCharID(owner.character_id)) {
			return c;
		}
	}
	if (owner.uid != 0) {
		for (const auto &[id, m] : entity_list.GetMobList()) {
			if (m && m->GetUid() == owner.uid) {
				return m;
			}
		}
	}
	return nullptr;
}

std::vector<Bot *> BotsHere()
{
	std::vector<Bot *> out;
	for (const auto &[id, b] : entity_list.GetBotList()) {
		if (b && b->GetID() != 0) {
			out.push_back(b);
		}
	}
	std::sort(out.begin(), out.end(), [](Bot *a, Bot *b) { return a->GetID() < b->GetID(); });
	return out;
}

std::vector<Merc *> MercsHere()
{
	std::vector<Merc *> out;
	for (const auto &[id, m] : entity_list.GetMercList()) {
		if (m && m->GetID() != 0 && !m->IsSuspended()) {
			out.push_back(m);
		}
	}
	std::sort(out.begin(), out.end(), [](Merc *a, Merc *b) { return a->GetID() < b->GetID(); });
	return out;
}

Bot *BotById(uint32 bot_id)
{
	for (Bot *b : BotsHere()) {
		if (b->GetBotID() == bot_id) {
			return b;
		}
	}
	return nullptr;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// What is carried

CarryFacts ZoneAccess::CarryFactsOf(NPC *n)
{
	CarryFacts f;
	f.usable      = n->GetID() != 0 && !n->GetDepop() && !n->IsQueuedForCorpse();
	// Bots and mercs are not in the NPC list; auras are S5-6's, horses are their rider's.
	f.excluded    = n->IsBot() || n->IsMerc() || n->IsAura() || n->IsHorse();
	f.type_data   = n->NPCTypedata_ours || n->NPCTypedata;
	f.npc_type_id = n->GetNPCTypeID() != 0;
	f.pet         = n->IsPet();
	f.owner       = n->GetOwnerID() != 0;
	f.swarm_info  = n->GetSwarmInfo() != nullptr;
	f.swarm_owner = n->GetSwarmOwner() != 0;
	return f;
}

bool ZoneAccess::DetachedPet(NPC *n)
{
	return n->GetOwnerID() == 0 && !n->GetSwarmInfo() && n->GetPetType() != PetType::None &&
		n->GetPetType() != PetType::Charmed;
}

bool ZoneAccess::CompanionNpc(NPC *n)
{
	return n && ClassifyCarried(CarryFactsOf(n)) == CarryClass::kCompanion;
}

size_t ZoneAccess::AiSpellCount(NPC *n)
{
	return n->IsBot() ? n->CastToBot()->AIBot_spells.size() : n->AIspells.size();
}

int32 ZoneAccess::AiSpellIdAt(NPC *n, size_t index)
{
	if (n->IsBot()) {
		const auto &list = n->CastToBot()->AIBot_spells;
		return index < list.size() ? list[index].spellid : -1;
	}
	return index < n->AIspells.size() ? n->AIspells[index].spellid : -1;
}

bool ZoneAccess::CarriedMob(Mob *m)
{
	if (!m || m->GetID() == 0) {
		return false;
	}
	if (m->IsBot()) {
		return true;
	}
	if (m->IsMerc()) {
		return !m->CastToMerc()->IsSuspended();
	}
	if (m->IsNPC()) {
		NPC *n = m->CastToNPC();
		return CarriedNpc(n) || CompanionNpc(n);
	}
	return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// Gather

PetRecord ZoneAccess::PetToRecord(NPC *n)
{
	PetRecord r;
	r.core               = NpcToRecord(n, false);
	Mob *owner           = n->GetOwnerID() ? entity_list.GetMob(n->GetOwnerID()) : nullptr;
	r.owner              = RefOf(owner);
	r.owner_kind         = KindOf(owner);
	r.pet_type           = n->type_of_pet;
	r.pet_power          = n->petpower;
	r.spell_id           = n->pet_spell_id;
	r.pet_order          = n->m_pet_order;
	r.previous_pet_order = n->m_previous_pet_order;
	r.taunting           = n->taunting;
	r.held               = n->held;
	r.gheld              = n->gheld;
	r.nocast             = n->nocast;
	r.focused            = n->focused;
	r.pet_stop           = n->pet_stop;
	r.pet_regroup        = n->pet_regroup;
	r.target_lock        = RefOfId(n->pet_targetlock_id);
	return r;
}

SwarmPetRecord ZoneAccess::SwarmToRecord(NPC *n)
{
	SwarmPetRecord r;
	r.core = NpcToRecord(n, false);
	if (SwarmPet *s = n->GetSwarmInfo()) {
		r.owner  = RefOfId(s->owner_id);
		r.target = RefOfId(s->target);
		if (s->duration) {
			r.duration = Settled(s->duration->SaveState());
		}
	}
	r.swarm_timer = Settled(n->swarm_timer.SaveState());
	r.target_lock = RefOfId(n->pet_targetlock_id);
	return r;
}

namespace {

template <typename T>
CompanionCore CoreOf(T *m)
{
	CompanionCore c;
	c.entity_id        = m->GetID();
	c.name             = CharField(m->GetName(), 64);
	c.x                = m->GetX();
	c.y                = m->GetY();
	c.z                = m->GetZ();
	c.heading          = m->GetHeading();
	c.hp               = m->GetHP();
	c.mana             = m->GetMana();
	c.endurance        = m->GetEndurance();
	c.appearance       = static_cast<uint32>(m->GetAppearance());
	return c;
}

} // namespace

BotRecord ZoneAccess::BotToRecord(Bot *b, uint32 now)
{
	BotRecord r;
	r.bot_id                  = b->GetBotID();
	r.owner_character_id      = b->GetBotOwnerCharacterID();
	r.core                    = CoreOf(b);
	r.core.entity_variables   = b->m_EntityVariables;
	r.guard                   = b->m_guard_flag;
	r.hold                    = b->m_hold_flag;
	r.attack                  = b->m_attack_flag;
	r.pull                    = b->m_pull_flag;
	r.pulling                 = b->m_pulling_flag;
	r.returning               = b->m_returning_flag;
	r.pause_ai                = b->_pauseAI;
	for (const BotTimer &t : b->bot_timers) {
		const int32 left = Remaining(t.timer_value, now);
		if (left <= 0) {
			continue; // passed: the same as no timer (every check compares the deadline with now)
		}
		BotTimerRecord tr;
		tr.timer_id     = t.timer_id;
		tr.remaining_ms = left;
		tr.recast_ms    = t.recast_time;
		tr.is_spell     = t.is_spell;
		tr.is_disc      = t.is_disc;
		tr.spell_id     = t.spell_id;
		tr.is_item      = t.is_item;
		tr.item_id      = t.item_id;
		r.timers.push_back(tr);
	}
	for (size_t i = 0; i < b->AIBot_spells.size(); ++i) {
		const BotSpells &s = b->AIBot_spells[i];
		if (const int32 left = Remaining(s.time_cancast, now); left > 0) {
			r.spells.push_back(CompanionSpellRecord{static_cast<uint32>(i), s.spellid, left});
		}
	}
	return r;
}

MercRecord ZoneAccess::MercToRecord(Merc *m, uint32 now)
{
	MercRecord r;
	r.merc_id                = m->GetMercenaryID();
	r.owner_character_id     = m->GetMercenaryCharacterID();
	r.core                   = CoreOf(m);
	r.core.entity_variables  = m->m_EntityVariables;
	for (size_t i = 0; i < m->merc_spells.size(); ++i) {
		const MercSpell &s = m->merc_spells[i];
		if (const int32 left = Remaining(s.time_cancast, now); left > 0) {
			r.spells.push_back(CompanionSpellRecord{static_cast<uint32>(i), s.spellid, left});
		}
	}
	for (const auto &[id, t] : m->timers) {
		if (const int32 left = Remaining(t.time_cancast, now); left > 0) {
			r.timers.push_back(MercTimerRecord{id, t.timertype, t.spellid, left});
		}
	}
	return r;
}

HealRotationRecord ZoneAccess::HealRotationToRecord(HealRotation *hr, uint32 now)
{
	HealRotationRecord r;
	for (Bot *b : hr->m_member_pool) {
		if (b) {
			r.members.push_back(b->GetBotID());
		}
	}
	for (Bot *b : hr->m_cycle_pool) {
		if (b) {
			r.cycle.push_back(b->GetBotID());
		}
	}
	for (Mob *m : hr->m_target_pool) {
		if (m) {
			r.targets.push_back(RefOf(m));
		}
	}
	r.hot_target          = RefOf(hr->m_hot_target);
	r.interval_ms         = hr->m_interval_ms;
	r.fast_heals          = hr->m_fast_heals;
	r.adaptive_targeting  = hr->m_adaptive_targeting;
	r.casting_override    = hr->m_casting_override;
	r.casting_target_poke = hr->m_casting_target_poke;
	r.active_heal_target  = hr->m_active_heal_target;
	r.active              = hr->m_is_active;
	r.hot_active          = hr->m_hot_active;
	r.consumed            = hr->m_consumed;
	r.creation_age_ms     = now - hr->m_creation_time_ms;
	r.last_heal_age_ms    = now - hr->m_last_heal_time_ms;
	r.next_cast_ms        = Remaining(hr->m_next_cast_time_ms, now);
	r.next_poke_ms        = Remaining(hr->m_next_poke_time_ms, now);
	r.stats_begin_age_ms  = now - hr->m_healing_stats_begin_ms;
	for (uint32 a = 0; a < ARMOR_TYPE_COUNT; ++a) {
		r.ratios.push_back(HealRotationRatio{a, hr->m_safe_hp_ratio[a], hr->m_critical_hp_ratio[a]});
	}
	return r;
}

void ZoneAccess::GatherCompanions(CompanionState &out)
{
	out = CompanionState{};
	const uint32 now = Timer::GetCurrentTime();
	for (const auto &[id, n] : entity_list.npc_list) {
		if (!CompanionNpc(n)) {
			continue;
		}
		if (n->GetSwarmInfo()) {
			out.swarm_pets[n->GetUid()] = SwarmToRecord(n);
		} else {
			out.pets[n->GetUid()] = PetToRecord(n);
		}
	}
	std::set<HealRotation *> rotations;
	for (Bot *b : BotsHere()) {
		out.bots[b->GetUid()] = BotToRecord(b, now);
		if (b->IsHealRotationMember()) {
			rotations.insert(b->m_member_of_heal_rotation.get());
		}
	}
	for (Merc *m : MercsHere()) {
		out.mercs[m->GetUid()] = MercToRecord(m, now);
	}
	for (HealRotation *hr : rotations) {
		HealRotationRecord r = HealRotationToRecord(hr, now);
		if (!r.members.empty()) {
			out.heal_rotations[HealRotationUid(r.members.front())] = std::move(r);
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Load

void ZoneAccess::PlanCompanions(const CompanionState &in, const std::map<uint64, NPC *> &npc_by_record,
	CompanionPlan &plan, std::vector<std::string> &notes)
{
	plan = CompanionPlan{};

	// Bots and mercs by their ids; each takes its saved uid now, so pets, hate lists and buffs that name it find it.
	{
		const std::vector<Bot *> bots = BotsHere();
		std::vector<uint32> ids;
		for (Bot *b : bots) {
			ids.push_back(b->GetBotID());
		}
		std::map<uint64, uint32> records;
		for (const auto &[uid, r] : in.bots) {
			records[uid] = r.bot_id;
		}
		const IdMatch m = MatchById(ids, records);
		for (const auto &[i, uid] : m.pairs) {
			bots[i]->m_uid = uid;
			plan.bots.emplace_back(bots[i], uid);
		}
		for (uint64 uid : m.missing) {
			const BotRecord &r = in.bots.at(uid);
			notes.push_back(fmt::format("bot {} (bot id {}, character {}) is not in the zone: not made (its owner spawns "
				"it from the player DB)", r.core.name, r.bot_id, r.owner_character_id));
		}
		for (size_t i : m.extra) {
			notes.push_back(fmt::format("bot {} (bot id {}) here is not in the state; it stays", bots[i]->GetCleanName(),
				bots[i]->GetBotID()));
		}
	}
	{
		const std::vector<Merc *> mercs = MercsHere();
		std::vector<uint32> ids;
		for (Merc *m : mercs) {
			ids.push_back(m->GetMercenaryID());
		}
		std::map<uint64, uint32> records;
		for (const auto &[uid, r] : in.mercs) {
			records[uid] = r.merc_id;
		}
		const IdMatch m = MatchById(ids, records);
		for (const auto &[i, uid] : m.pairs) {
			mercs[i]->m_uid = uid;
			plan.mercs.emplace_back(mercs[i], uid);
		}
		for (uint64 uid : m.missing) {
			const MercRecord &r = in.mercs.at(uid);
			notes.push_back(fmt::format("merc {} (merc id {}, character {}) is not in the zone: not made (its owner "
				"spawns it from the player DB)", r.core.name, r.merc_id, r.owner_character_id));
		}
		for (size_t i : m.extra) {
			notes.push_back(fmt::format("merc {} (merc id {}) here is not in the state; it stays",
				mercs[i]->GetCleanName(), mercs[i]->GetMercenaryID()));
		}
	}

	// Pets and swarm pets.
	std::vector<NPC *> live;
	std::vector<CompanionLive> desc;
	{
		for (const auto &[eid, n] : entity_list.npc_list) {
			if (CompanionNpc(n)) {
				live.push_back(n);
			}
		}
		std::sort(live.begin(), live.end(), [](NPC *a, NPC *b) { return a->GetID() < b->GetID(); });
		for (NPC *n : live) {
			CompanionLive d;
			d.uid  = n->GetUid();
			const bool swarm = n->GetSwarmInfo() != nullptr;
			d.kind = swarm ? kKindSwarmPet : kKindPet;
			Mob *owner = swarm ? entity_list.GetMob(static_cast<uint16>(n->GetSwarmInfo()->owner_id)) :
				entity_list.GetMob(n->GetOwnerID());
			d.owner_uid   = owner ? owner->GetUid() : 0;
			d.player_side = !swarm && PlayerSide(owner, n->type_of_pet);
			desc.push_back(d);
		}
	}
	std::map<uint64, uint64> owner_here;
	for (const auto &[uid, r] : in.pets) {
		Mob *o = OwnerBeforeUids(r.owner, npc_by_record);
		owner_here[uid] = o ? o->GetUid() : 0;
	}
	const CompanionMatch match = MatchCompanions(desc, in, owner_here);

	std::vector<NPC *> detach;
	for (const auto &[i, uid] : match.pairs) {
		CompanionPlace p;
		p.npc     = live[i];
		p.uid     = uid;
		p.keep_id = desc[i].player_side;
		if (desc[i].kind == kKindPet) {
			p.pet  = &in.pets.at(uid);
			p.core = &p.pet->core;
		} else {
			p.swarm = &in.swarm_pets.at(uid);
			p.core  = &p.swarm->core;
		}
		plan.places.push_back(p);
		if (!p.keep_id) {
			detach.push_back(live[i]);
		}
	}
	for (size_t i : match.keep) {
		Mob *owner = entity_list.GetMob(live[i]->GetOwnerID());
		notes.push_back(fmt::format("pet {} of {} here is not in the state; it stays", live[i]->GetCleanName(),
			owner ? owner->GetCleanName() : "none"));
	}
	// The NPC-side ones the load keeps or removes are let go of their owners first, directly (Mob::SetOwnerID(0) would
	// depop a pet, with its events), so an owner the NPC load removes does not take them along (~Mob: SetPet(0),
	// DestroyTempPets); LinkCompanions ties them to their owners again.
	for (size_t i : match.remove) {
		detach.push_back(live[i]);
	}
	for (NPC *n : detach) {
		if (Mob *o = n->GetOwnerID() ? entity_list.GetMob(n->GetOwnerID()) : nullptr) {
			if (o->petid == n->GetID()) {
				o->petid = 0;
			}
		}
		n->ownerid = 0;
		if (SwarmPet *s = n->GetSwarmInfo()) {
			s->owner_id = 0;
		}
	}
	for (size_t i : match.remove) {
		plan.removed.push_back(live[i]->GetID());
		RemoveNpcQuietly(live[i]);
	}
	if (!match.remove.empty()) {
		notes.push_back(fmt::format("{} pet(s) and swarm pet(s) not in the state removed", match.remove.size()));
	}
	plan.create = match.create;
}

void ZoneAccess::MakeCompanions(const CompanionState &in, const std::map<uint64, NPC *> &npc_by_record,
	CompanionPlan &plan, std::vector<std::string> &notes)
{
	std::map<uint32, Spawn2 *> spawn_points;
	if (zone) {
		LinkedListIterator<Spawn2 *> sit(zone->spawn2_list);
		sit.Reset();
		while (sit.MoreElements()) {
			spawn_points[sit.GetData()->spawn2_id] = sit.GetData();
			sit.Advance();
		}
	}
	// An NPC of a content type at the record's place (a charmed NPC with its spawn point and level roll, as S5-3 makes
	// NPCs; a swarm pet, or an NPC's pet, with no spawn point). The own type data a pet ran on is not carried: the copy
	// of the content type gets the record's name, and S5-3's record puts the rest back.
	auto from_type = [&](const NpcRecord &r, bool own_copy, bool spawn_linked) -> NPC * {
		const NPCType *type = content_db.LoadNPCTypesData(r.npc_type_id);
		if (!type) {
			notes.push_back(fmt::format("{}: NPC type {} is not in the content: not made", r.name, r.npc_type_id));
			return nullptr;
		}
		Spawn2 *s = nullptr;
		if (spawn_linked && r.spawn2_id != 0) {
			auto it = spawn_points.find(r.spawn2_id);
			if (it != spawn_points.end()) {
				s = it->second;
			} else {
				notes.push_back(fmt::format("{}: its spawn point {} is not in this zone", r.name, r.spawn2_id));
			}
		}
		NPCType *copy = nullptr;
		if (own_copy) {
			copy = new NPCType;
			std::memcpy(copy, type, sizeof(NPCType));
			strn0cpy(copy->name, r.name.c_str(), sizeof(copy->name));
		}
		NPC::forced_level_roll = static_cast<uint8>(r.rolled_level ? r.rolled_level : (copy ? copy->level : type->level));
		NPC *n = new NPC(copy ? copy : type, s, glm::vec4(r.x, r.y, r.z, r.heading), GravityBehavior::Water);
		NPC::forced_level_roll = 0;
		if (copy) {
			n->GiveNPCTypeData(copy);
		}
		return n;
	};

	size_t made = 0;
	for (uint64 uid : plan.create) {
		CompanionPlace p;
		p.uid   = uid;
		p.fresh = true;
		if (auto sw = in.swarm_pets.find(uid); sw != in.swarm_pets.end()) {
			p.swarm = &sw->second;
			p.core  = &sw->second.core;
			p.npc   = from_type(sw->second.core, sw->second.core.type_hash != 0, false);
			if (p.npc) {
				auto *info     = new SwarmPet;
				info->duration = new Timer(0);
				p.npc->SetSwarmInfo(info);
			}
		} else {
			const PetRecord &r = in.pets.at(uid);
			p.pet  = &r;
			p.core = &r.core;
			if (r.charmed()) {
				// Not when its owner has another pet here (a player who summoned one since): that pet stays, and the
				// charmed NPC is not made, as its charm would have ended.
				Mob *owner = OwnerBeforeUids(r.owner, npc_by_record);
				if (owner && owner->GetPet()) {
					notes.push_back(fmt::format("charmed pet {}: its owner {} has another pet here: not made",
						r.core.name, owner->GetCleanName()));
				} else {
					p.npc = from_type(r.core, false, true);
				}
			} else if (r.owner_kind == OwnerKind::kNpc) {
				auto o = npc_by_record.find(r.owner.uid);
				if (r.owner.uid == 0 || o == npc_by_record.end()) {
					notes.push_back(fmt::format("pet {}: its owner NPC is not in the state: not made", r.core.name));
				} else {
					p.npc = from_type(r.core, true, false);
				}
			} else {
				// A player's pet the player did not bring back (dismissed, or suspended since): made by the owner as
				// MakePoweredPet makes it, then added quietly.
				Mob *owner = OwnerBeforeUids(r.owner, npc_by_record);
				if (!owner) {
					notes.push_back(fmt::format("pet {}: its owner ({} {}) is not here: not made", r.core.name,
						KindName(r.owner_kind), r.owner.character_id));
				} else if (owner->GetPet()) {
					notes.push_back(fmt::format("pet {}: its owner {} has another pet here: not made", r.core.name,
						owner->GetCleanName()));
				} else if (!IsValidSpell(r.spell_id)) {
					notes.push_back(fmt::format("pet {}: spell {} is not a spell here: not made", r.core.name,
						r.spell_id));
				} else {
					p.npc = owner->BuildPoweredPet(r.spell_id, spells[r.spell_id].teleport_zone,
						static_cast<int16>(r.pet_power), r.core.name.c_str(), r.core.size.value_or(0.0f));
					if (!p.npc) {
						notes.push_back(fmt::format("pet {}: its owner cannot make pet type {} here: not made",
							r.core.name, spells[r.spell_id].teleport_zone));
					}
				}
			}
		}
		if (p.npc) {
			plan.places.push_back(p);
			++made;
		}
	}
	if (made) {
		notes.push_back(fmt::format("{} pet(s) and swarm pet(s) of the state made", made));
	}
}

void ZoneAccess::LinkCompanions(const CompanionState &in, const CompanionPlan &plan, const MobLookup &lookup,
	const NpcCombatState *combat, LoadRefresh *refresh, std::map<uint64, NPC *> &combat_mobs,
	std::vector<std::string> &notes)
{
	const uint32 now = Timer::GetCurrentTime();

	// Pets and swarm pets: their owners, and what only a pet has.
	for (const CompanionPlace &p : plan.places) {
		NPC *n = p.npc;
		if (!n) {
			continue;
		}
		combat_mobs[p.uid] = n;
		if (p.pet) {
			const PetRecord &r = *p.pet;
			Mob *owner = Find(lookup, r.owner);
			if (!owner) {
				notes.push_back(fmt::format("pet {}: its owner ({} {}) is not here: it has none", n->GetCleanName(),
					KindName(r.owner_kind), r.owner.character_id));
			} else if (Mob *had = owner->petid ? entity_list.GetMob(owner->petid) : nullptr; had && had != n &&
				had->GetOwnerID() == owner->GetID()) {
				// The owner's live pet wins (it is never made ownerless): this one is not tied to it.
				notes.push_back(fmt::format("pet {}: its owner {} has pet {} here, which it keeps: this one has no "
					"owner", n->GetCleanName(), owner->GetCleanName(), had->GetCleanName()));
				owner = nullptr;
			} else {
				n->ownerid    = owner->GetID();
				owner->petid  = n->GetID();
			}
			n->type_of_pet          = static_cast<uint8>(r.pet_type);
			n->petpower             = static_cast<int16>(r.pet_power);
			n->pet_spell_id         = r.spell_id;
			n->m_pet_order          = static_cast<uint8>(r.pet_order);
			n->m_previous_pet_order = static_cast<uint8>(r.previous_pet_order);
			n->taunting             = r.taunting;
			n->held                 = r.held;
			n->gheld                = r.gheld;
			n->nocast               = r.nocast;
			n->focused              = r.focused;
			n->pet_stop             = r.pet_stop;
			n->pet_regroup          = r.pet_regroup;
			n->pet_targetlock_id    = IdOf(lookup, r.target_lock);
			if (owner && !r.charmed()) {
				// As NPC::PetOnSpawn sets them (a load into a zone with no client sends no spawn packet).
				n->SetPetOwnerClient(owner->IsClient());
				n->SetPetOwnerBot(owner->IsBot());
				n->SetPetOwnerNPC(!owner->IsClient() && !owner->IsBot() && !owner->IsMerc());
			}
			if (owner && r.charmed() && p.fresh) {
				n->ModifyStatsOnCharm(false, owner); // the charm's stat changes, as the charm spell made them
			}
			if (combat && n->GetOwnerID() != 0 && !r.charmed()) {
				// ApplyNpcBuffs left the bonuses of a pet held apart from its owner (DetachedPet); with the owner
				// back they are worked out, and the vitals put in again against the max they give.
				n->CalcBonuses();
				n->current_hp   = std::min<int64>(r.core.hp.value_or(n->max_hp), n->max_hp);
				n->current_mana = std::min<int64>(r.core.mana.value_or(n->max_mana), n->max_mana);
			}
		} else if (p.swarm) {
			const SwarmPetRecord &r = *p.swarm;
			SwarmPet *s = n->GetSwarmInfo();
			if (!s) {
				s = new SwarmPet;
				n->SetSwarmInfo(s);
			}
			Mob *owner = Find(lookup, r.owner);
			if (!owner && !r.owner.empty()) {
				notes.push_back(fmt::format("swarm pet {}: its owner (character {}) is not here", n->GetCleanName(),
					r.owner.character_id));
			}
			s->owner_id = owner ? owner->GetID() : 0;
			s->target   = IdOf(lookup, r.target);
			if (!s->duration) {
				s->duration = new Timer(0);
			}
			s->duration->LoadState(r.duration);
			n->swarm_timer.LoadState(r.swarm_timer);
			n->pet_targetlock_id = IdOf(lookup, r.target_lock);
			n->SetTempPet(true);
			if (owner) {
				owner->SetTempPetsActive(true);
				n->SetPetOwnerClient(owner->IsClient());
				n->SetPetOwnerBot(owner->IsBot());
				n->SetPetOwnerNPC(!owner->IsClient() && !owner->IsBot() && !owner->IsMerc());
				if (owner->IsClient()) {
					n->SetAllowBeneficial(true);
					n->no_target_hotkey = true;
				}
			}
		}
		n->BumpStateGeneration();
	}

	// Bots and mercs: the record's core, buffs (before the vitals: a max-HP buff), vitals and timers.
	auto core = [&](NPC *m, uint64 uid, const CompanionCore &c) {
		const std::string seen = Seen(m);
		m->m_EntityVariables = c.entity_variables;
		m->m_Position        = glm::vec4(c.x, c.y, c.z, c.heading);
		m->_appearance       = static_cast<EmuAppearance>(c.appearance);
		if (combat) {
			ApplyNpcBuffs(m, uid, *combat, lookup, notes);
		}
		if (c.hp > m->max_hp || c.mana > m->max_mana) {
			notes.push_back(fmt::format("{}: hp {} or mana {} is above its max {} / {} here, held to it",
				m->GetCleanName(), c.hp, c.mana, m->max_hp, m->max_mana));
		}
		m->current_hp   = std::min<int64>(c.hp, m->max_hp);
		m->current_mana = std::min<int64>(c.mana, m->max_mana);
		if (c.entity_id != m->GetID()) {
			notes.push_back(fmt::format("{} keeps entity id {} (entity id {} in the state), as players do",
				m->GetCleanName(), m->GetID(), c.entity_id));
		}
		combat_mobs[uid] = m;
		return seen;
	};
	for (const auto &[b, uid] : plan.bots) {
		const BotRecord &r = in.bots.at(uid);
		const std::string seen = core(b, uid, r.core);
		b->cur_end           = std::min<int64>(r.core.endurance, b->max_end);
		b->m_guard_flag      = r.guard;
		b->m_hold_flag       = r.hold;
		b->m_attack_flag     = r.attack;
		b->m_pull_flag       = r.pull;
		b->m_pulling_flag    = r.pulling;
		b->m_returning_flag  = r.returning;
		b->_pauseAI          = r.pause_ai;
		// The state's timers replace the bot's (a bot spawned from the player DB loaded its own, older ones).
		b->bot_timers.clear();
		for (const BotTimerRecord &t : r.timers) {
			BotTimer bt{};
			bt.timer_id    = t.timer_id;
			bt.timer_value = now + static_cast<uint32>(std::max<int32>(t.remaining_ms, 0));
			bt.recast_time = t.recast_ms;
			bt.is_spell    = t.is_spell;
			bt.is_disc     = t.is_disc;
			bt.spell_id    = t.spell_id;
			bt.is_item     = t.is_item;
			bt.item_id     = t.item_id;
			b->bot_timers.push_back(bt);
		}
		for (BotSpells &s : b->AIBot_spells) {
			s.time_cancast = 0;
		}
		for (const CompanionSpellRecord &s : r.spells) {
			if (s.index < b->AIBot_spells.size() && b->AIBot_spells[s.index].spellid == s.spell_id) {
				b->AIBot_spells[s.index].time_cancast = now + static_cast<uint32>(s.remaining_ms);
			} else {
				notes.push_back(fmt::format("bot {}: spell {} is not at {} in its list here: its next cast is dropped",
					b->GetCleanName(), s.spell_id, s.index));
			}
		}
		if (refresh && Seen(b) != seen) {
			refresh->npcs.push_back(LoadRefresh::Npc{b, b->GetID()});
		}
		b->BumpStateGeneration();
	}
	for (const auto &[m, uid] : plan.mercs) {
		const MercRecord &r = in.mercs.at(uid);
		const std::string seen = core(m, uid, r.core);
		m->cur_end = std::min<int64>(r.core.endurance, m->max_end);
		for (MercSpell &s : m->merc_spells) {
			s.time_cancast = 0;
		}
		for (const CompanionSpellRecord &s : r.spells) {
			if (s.index < m->merc_spells.size() && m->merc_spells[s.index].spellid == s.spell_id) {
				m->merc_spells[s.index].time_cancast = now + static_cast<uint32>(s.remaining_ms);
			} else {
				notes.push_back(fmt::format("merc {}: spell {} is not at {} in its list here: its next cast is "
					"dropped", m->GetCleanName(), s.spell_id, s.index));
			}
		}
		m->timers.clear();
		for (const MercTimerRecord &t : r.timers) {
			MercTimer mt{};
			mt.timerid      = static_cast<uint16>(t.timer_id);
			mt.timertype    = static_cast<uint8>(t.type);
			mt.spellid      = t.spell_id;
			mt.time_cancast = now + static_cast<uint32>(std::max<int32>(t.remaining_ms, 0));
			m->timers[t.timer_id] = mt;
		}
		if (refresh && Seen(m) != seen) {
			refresh->npcs.push_back(LoadRefresh::Npc{m, m->GetID()});
		}
		m->BumpStateGeneration();
	}
}

void ZoneAccess::ApplyHealRotations(const CompanionState &in, const MobLookup &lookup, std::vector<std::string> &notes)
{
	const uint32 now = Timer::GetCurrentTime();
	for (const auto &[uid, r] : in.heal_rotations) {
		Bot *lead = BotById(r.members.front());
		if (!lead) {
			notes.push_back(fmt::format("heal rotation of bot {}: that bot is not here: not made", r.members.front()));
			continue;
		}
		std::vector<Bot *> members;
		for (uint32 id : r.members) {
			if (Bot *b = BotById(id)) {
				members.push_back(b);
			} else {
				notes.push_back(fmt::format("heal rotation of bot {}: member bot {} is not here", r.members.front(),
					id));
			}
		}
		if (!lead->IsHealRotationMember() &&
			!lead->CreateHealRotation(r.interval_ms, r.fast_heals, r.adaptive_targeting, r.casting_override)) {
			notes.push_back(fmt::format("heal rotation of bot {}: the bot cannot lead one here", r.members.front()));
			continue;
		}
		std::shared_ptr<HealRotation> *shared = lead->MemberOfHealRotation();
		HealRotation *hr = shared->get();
		// Members: the state's, in its order. A member of another rotation leaves it first; a member here the state
		// does not list leaves this one.
		for (Bot *b : members) {
			if (b->IsHealRotationMember() && b->m_member_of_heal_rotation.get() != hr) {
				b->LeaveHealRotationMemberPool();
			}
			if (!b->IsHealRotationMember() && !b->JoinHealRotationMemberPool(shared)) {
				notes.push_back(fmt::format("heal rotation of bot {}: bot {} cannot join it here", r.members.front(),
					b->GetBotID()));
			}
		}
		std::vector<Bot *> leaving;
		for (Bot *b : hr->m_member_pool) {
			if (b && std::find(members.begin(), members.end(), b) == members.end()) {
				leaving.push_back(b);
			}
		}
		for (Bot *b : leaving) {
			b->LeaveHealRotationMemberPool();
		}
		std::list<Bot *> pool, cycle;
		for (Bot *b : members) {
			if (b->m_member_of_heal_rotation.get() == hr) {
				pool.push_back(b);
			}
		}
		for (uint32 id : r.cycle) {
			Bot *b = BotById(id);
			if (b && std::find(pool.begin(), pool.end(), b) != pool.end()) {
				cycle.push_back(b);
			}
		}
		// Targets, before the member and cycle pools are set (a target pool change runs HealRotation::valid_state,
		// which refreshes the cycle). Each one leaves through its own link (HealRotation::ClearTargetPool erases from
		// the list it walks), then joins through Mob::JoinHealRotationTargetPool, so the target knows its rotation and
		// ~Mob takes it out.
		const std::list<Mob *> old_targets = hr->m_target_pool;
		for (Mob *m : old_targets) {
			if (m && m->IsHealRotationTarget() && m->TargetOfHealRotation()->get() == hr) {
				m->LeaveHealRotationTargetPool();
			}
		}
		hr->m_target_pool.clear(); // anything left was not linked to its target
		hr->m_hot_target = nullptr;
		hr->m_hot_active = false;
		for (const MobRef &t : r.targets) {
			Mob *m = Find(lookup, t);
			if (m && m->IsHealRotationTarget() && m->TargetOfHealRotation()->get() != hr) {
				m->LeaveHealRotationTargetPool(); // a mob is the target of one rotation at a time
			}
			if (!m || !m->JoinHealRotationTargetPool(shared)) {
				notes.push_back(fmt::format("heal rotation of bot {}: target (character {}) is not here or not "
					"healable", r.members.front(), t.character_id));
			}
		}
		hr->m_member_pool = pool;
		hr->m_cycle_pool  = cycle;
		hr->m_member_is_casting.clear();

		Mob *hot = Find(lookup, r.hot_target);
		if (hot && std::find(hr->m_target_pool.begin(), hr->m_target_pool.end(), hot) == hr->m_target_pool.end()) {
			hot = nullptr; // a HoT target is one of the pool's (HealRotation::SetHOTTarget)
		}
		hr->m_hot_target          = hot;
		hr->m_interval_ms         = r.interval_ms;
		hr->m_fast_heals          = r.fast_heals;
		hr->m_adaptive_targeting  = r.adaptive_targeting;
		hr->m_casting_override    = r.casting_override;
		hr->m_casting_target_poke = r.casting_target_poke;
		hr->m_active_heal_target  = r.active_heal_target;
		hr->m_is_active           = r.active;
		hr->m_hot_active          = r.hot_active && hr->m_hot_target != nullptr;
		hr->m_consumed            = r.consumed;
		hr->m_creation_time_ms    = now - r.creation_age_ms;
		hr->m_last_heal_time_ms   = now - r.last_heal_age_ms;
		hr->m_next_cast_time_ms   = now + static_cast<uint32>(r.next_cast_ms);
		hr->m_next_poke_time_ms   = now + static_cast<uint32>(r.next_poke_ms);
		hr->m_healing_stats_begin_ms = now - r.stats_begin_age_ms;
		hr->m_target_healing_stats_1.clear(); // rebuilt as the rotation heals (they reset every 60 s anyway)
		hr->m_target_healing_stats_2.clear();
		for (const HealRotationRatio &a : r.ratios) {
			if (a.armor_type < ARMOR_TYPE_COUNT) {
				hr->m_safe_hp_ratio[a.armor_type]     = a.safe;
				hr->m_critical_hp_ratio[a.armor_type] = a.critical;
			}
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// #zonestate pets

void ZoneAccess::DescribeCompanions(const std::string &which, Mob *target, std::vector<std::string> &lines)
{
	const uint32 now = Timer::GetCurrentTime();
	auto picked = [&](Mob *m) {
		if (which.empty()) {
			return true;
		}
		if (which == "target") {
			return m == target;
		}
		return std::to_string(m->GetID()) == which || Strings::EqualFold(which, m->GetCleanName()) ||
			Strings::EqualFold(which, m->GetName());
	};
	auto engaged = [](Mob *m) {
		Mob *t = m->GetTarget();
		return fmt::format("engaged {} target {} hate {} buffs {} hp {}/{}", m->IsEngaged() ? "yes" : "no",
			t ? t->GetCleanName() : "none", m->hate_list.GetHateList().size(), m->GetBuffs() ? m->BuffCount() : 0,
			m->GetHP(), m->GetMaxHP());
	};
	std::vector<NPC *> pets;
	for (const auto &[id, n] : entity_list.npc_list) {
		if (CompanionNpc(n) && picked(n)) {
			pets.push_back(n);
		}
	}
	std::sort(pets.begin(), pets.end(), [](NPC *a, NPC *b) { return a->GetID() < b->GetID(); });
	size_t count = 0;
	for (NPC *n : pets) {
		++count;
		if (n->GetSwarmInfo()) {
			const SwarmPetRecord r = SwarmToRecord(n);
			Mob *o = entity_list.GetMob(static_cast<uint16>(n->GetSwarmInfo()->owner_id));
			lines.push_back(fmt::format("pets swarm {} id {} uid {} owner {} left {} ms {} record {} bytes",
				n->GetCleanName(), n->GetID(), Hex(n->GetUid()), o ? o->GetCleanName() : "none",
				r.duration.enabled ? r.duration.remaining_ms : 0, engaged(n), EncodeSwarmPet(r).bytes().size()));
		} else {
			const PetRecord r = PetToRecord(n);
			Mob *o = entity_list.GetMob(n->GetOwnerID());
			lines.push_back(fmt::format("pets pet {} id {} uid {} owner {} ({}) type {} power {} spell {} order {} "
				"taunt {} hold {} {} record {} bytes", n->GetCleanName(), n->GetID(), Hex(n->GetUid()),
				o ? o->GetCleanName() : "none", KindName(r.owner_kind), r.pet_type, r.pet_power, r.spell_id,
				r.pet_order, r.taunting ? "yes" : "no", r.held ? "yes" : "no", engaged(n),
				EncodePet(r).bytes().size()));
		}
	}
	std::set<HealRotation *> rotations;
	for (Bot *b : BotsHere()) {
		if (b->IsHealRotationMember()) {
			rotations.insert(b->m_member_of_heal_rotation.get());
		}
		if (!picked(b)) {
			continue;
		}
		++count;
		const BotRecord r = BotToRecord(b, now);
		std::string timers;
		for (const auto &t : r.timers) {
			timers += fmt::format("{}{}:{}", timers.empty() ? "" : ",", t.is_spell ? t.spell_id :
				t.is_disc ? t.spell_id : static_cast<int32>(t.item_id), t.remaining_ms);
		}
		std::string next;
		for (const auto &s : r.spells) {
			next += fmt::format("{}{}:{}", next.empty() ? "" : ",", s.spell_id, s.remaining_ms);
		}
		lines.push_back(fmt::format("pets bot {} id {} uid {} bot_id {} owner {} {} endurance {} timers [{}] next "
			"[{}] guard {} hold {} record {} bytes", b->GetCleanName(), b->GetID(), Hex(b->GetUid()), r.bot_id,
			r.owner_character_id, engaged(b), r.core.endurance, timers, next, r.guard ? "yes" : "no",
			r.hold ? "yes" : "no", EncodeBot(r).bytes().size()));
	}
	for (Merc *m : MercsHere()) {
		if (!picked(m)) {
			continue;
		}
		++count;
		const MercRecord r = MercToRecord(m, now);
		std::string timers;
		for (const auto &t : r.timers) {
			timers += fmt::format("{}{}:{}", timers.empty() ? "" : ",", t.timer_id, t.remaining_ms);
		}
		std::string next;
		for (const auto &s : r.spells) {
			next += fmt::format("{}{}:{}", next.empty() ? "" : ",", s.spell_id, s.remaining_ms);
		}
		lines.push_back(fmt::format("pets merc {} id {} uid {} merc_id {} owner {} {} endurance {} timers [{}] next "
			"[{}] record {} bytes", m->GetCleanName(), m->GetID(), Hex(m->GetUid()), r.merc_id, r.owner_character_id,
			engaged(m), r.core.endurance, timers, next, EncodeMerc(r).bytes().size()));
	}
	for (HealRotation *hr : rotations) {
		const HealRotationRecord r = HealRotationToRecord(hr, now);
		std::string members;
		for (uint32 id : r.members) {
			members += fmt::format("{}{}", members.empty() ? "" : ",", id);
		}
		lines.push_back(fmt::format("pets heal_rotation members [{}] targets {} active {} interval {} ms next cast "
			"{} ms", members, r.targets.size(), r.active ? "yes" : "no", r.interval_ms, r.next_cast_ms));
	}
	if (count == 0) {
		lines.push_back(which.empty() ? "pets: no pet, swarm pet, bot or merc here" : "pets: none matches " + which);
	}
}

} // namespace hs::zone_state
