// NPC combat and AI state in the zone state (docs/server/zone-state.md 3.2, 16.4; slice S5-4): buffs (with their
// casters and the retired spell records they read), hate lists and feign memory, and the AI (target, follow, combat
// timers, special ability and proc limit timers, AI spells' next casts, can-move and don't-buff times, a cast in
// progress, waypoints, roambox, flee and fear, the movement goal) of the NPCs S5-3 carries. The records are
// common/zone_state/npc_ai_records.h; ZoneAccess::Apply (zone/zone_state.cpp) calls the two applies below.

#include "zone/zone_move.h"
#include "zone/zone_state.h"

#include "common/content_build.h"
#include "common/retired_spells.h"
#include "common/spdat.h"
#include "common/strings.h"
#include "common/zone_state/system_records.h"
#include "zone/aa.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/mob.h"
#include "zone/mob_movement_manager.h"
#include "zone/npc.h"
#include "zone/spawn2.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_map>

#include "zone/zone_globals.h"

namespace hs::zone_state {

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

// A reference the game holds as an entity id (a buff's caster, a follow, a cast's target): the mob at that id, or
// none (a dangling id names nothing and is carried as none).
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

// A deadline on the process clock as "remaining ms" while it is still ahead (rule 2); passed or unset: none.
std::optional<int32> Ahead(uint32 deadline, uint32 now)
{
	const int32 left = static_cast<int32>(deadline - now);
	if (deadline == 0 || left <= 0) {
		return std::nullopt;
	}
	return left;
}

uint32 Deadline(const std::optional<int32> &remaining, uint32 now)
{
	return remaining ? DeadlineFromRemaining(*remaining, now) : 0;
}

std::string Name(Mob *m)
{
	return m ? std::string(m->GetCleanName()) : std::string("none");
}

// Whether an NPC stands at its guard point as AI_Start left it (SaveGuardSpot(GetPosition()), heading 0 kept as
// 0.0001): x and y within 0.1, z within 5 (the ground fix after a spawn moves z; the reface check allows 5), heading
// within 0.01. Such a guard point is not carried: a load puts it at the NPC's position.
bool AtGuardPoint(const glm::vec4 &guard, const glm::vec4 &pos)
{
	return std::abs(guard.x - pos.x) < 0.1f && std::abs(guard.y - pos.y) < 0.1f && std::abs(guard.z - pos.z) < 5.0f &&
		std::abs(guard.w - pos.w) < 0.01f;
}

// The appearance an NPC takes at its guard point as its spawn point gives it (Spawn2::Repop's SaveGuardPointAnim; an
// NPC with no spawn point stands). guard_anim is carried relative to it: 0 means "as its spawn point says" (the
// default, not written), otherwise the appearance plus 1. A sitting NPC at rest so writes no AI record, and a load
// gives it the anim of its own spawn point here.
uint32 SpawnGuardAnim(NPC *n)
{
	Spawn2 *sp = n->GetSpawn();
	return sp ? static_cast<uint32>(sp->GetAnimation()) : static_cast<uint32>(eaStanding);
}

// The timers only checked in a fight and restarted (Start) before their next use: once due, their period means
// nothing, so a due one is in its idle state.
bool FightOnlyTimer(uint32 id)
{
	return id == kAiTimerNpcAttacked || id == kAiTimerNpcMonkAttack || id == kAiTimerNpcClassAttack ||
		id == kAiTimerNpcKnightAttack;
}

TimerState Due(TimerState t)
{
	if (t.enabled) {
		t.remaining_ms = -1;
	}
	return t;
}

// An AI spell's next cast that a gather carries: set, and ahead or less than kAiSpellPastMs ago.
bool AiSpellCarried(const AISpells_Struct &s, uint32 now)
{
	return s.time_cancast != 0 && static_cast<int32>(s.time_cancast - now) > -kAiSpellPastMs;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Timers by id

Timer *ZoneAccess::AiTimerOf(NPC *n, uint32 id)
{
	switch (id) {
		case kAiTimerAttack:          return &n->attack_timer;
		case kAiTimerAttackDw:        return &n->attack_dw_timer;
		case kAiTimerRanged:          return &n->ranged_timer;
		case kAiTimerSpellEnd:        return &n->spellend_timer;
		case kAiTimerStunned:         return &n->stunned_timer;
		case kAiTimerSpun:            return &n->spun_timer;
		case kAiTimerForget:          return &n->forget_timer;
		case kAiTimerViral:           return &n->viral_timer;
		case kAiTimerWalking:         return n->AI_walking_timer.get();
		case kAiTimerNpcAttacked:     return &n->attacked_timer;
		case kAiTimerNpcMonkAttack:   return &n->monkattack_timer;
		case kAiTimerNpcClassAttack:  return &n->classattack_timer;
		case kAiTimerNpcKnightAttack: return &n->knightattack_timer;
		case kAiTimerNpcEnraged:      return &n->enraged_timer;
		case kAiTimerAaRampage:       return &n->aa_timers[aaTimerRampage];
		case kAiTimerAaWarcry:        return &n->aa_timers[aaTimerWarcry];
		default:                      return nullptr;
	}
}

uint64 ZoneAccess::CopyFingerprint(NPC *n)
{
	// FNV-1a folded field by field: the same hash as over the fields' bytes appended, without a buffer
	uint64 h = 0xcbf29ce484222325ull;
	const auto put = [&h](auto v) {
		char raw[sizeof(v)];
		std::memcpy(raw, &v, sizeof(v));
		for (unsigned char byte : raw) {
			h ^= byte;
			h *= 0x100000001b3ull;
		}
	};
	put(n->GetStateGeneration());
	put(n->GetHP());
	put(n->GetMaxHP());
	put(n->GetMana());
	put(n->GetEndurance());
	put(static_cast<int32>(std::floor(n->GetX() * 2.0f)));
	put(static_cast<int32>(std::floor(n->GetY() * 2.0f)));
	put(static_cast<int32>(std::floor(n->GetZ() * 2.0f)));
	put(static_cast<int32>(std::floor(n->GetHeading())));
	uint32 buffs = 0;
	int32  first = SPELL_UNKNOWN;
	if (const auto *list = n->GetBuffs()) {
		const int slots = n->GetMaxTotalSlots();
		for (int i = 0; i < slots; ++i) {
			if (list[i].spellid != SPELL_UNKNOWN && list[i].spellid != 0) {
				if (buffs++ == 0) {
					first = list[i].spellid;
				}
			}
		}
	}
	put(buffs);
	put(first);
	const uint32 haters = n->GetHateListCount();
	put(haters);
	Mob *top = haters ? n->GetHateTop() : nullptr;
	put(top ? top->GetUid() : uint64{0});
	Mob *target = n->GetTarget();
	put(target ? target->GetUid() : uint64{0});
	put(n->CastingSpellID());
	put(static_cast<uint8>(n->IsMoving()));
	put(static_cast<uint8>(n->GetAppearance()));
	put(static_cast<uint8>(n->IsPet()));
	put(n->GetOwnerID());
	// 8.2: the running-timer count (the carried AI timers that are enabled) and the flags the AI record carries, so a
	// timer started or stopped, or a flag set without a generation bump, is sent within one interval
	uint32 running = 0;
	for (uint32 id = 1; id <= kAiTimerLast; ++id) {
		if (!AiTimerCarried(id)) {
			continue;
		}
		if (const Timer *t = AiTimerOf(n, id); t && t->Enabled()) {
			++running;
		}
	}
	put(running);
	uint32 flags = 0;
	const auto flag = [&flags](int bit, bool on) {
		if (on) {
			flags |= 1u << bit;
		}
	};
	flag(0, n->combat_event);
	flag(1, n->mezzed);
	flag(2, n->stunned);
	flag(3, n->silenced);
	flag(4, n->amnesiad);
	flag(5, n->currently_fleeing);
	flag(6, n->flee_mode);
	flag(7, n->DistractedFromGrid);
	flag(8, n->pause_timer_complete);
	flag(9, n->PrimaryAggro);
	flag(10, n->AssistAggro);
	flag(11, n->IsEngaged());
	flag(12, n->GetInvul());
	put(flags);
	return h;
}

std::array<TimerState, kAiTimerLast + 1> ZoneAccess::IdleAiTimers(NPC *n)
{
	static const auto defaults = [] {
		std::array<TimerState, kAiTimerLast + 1> timers{};
		for (uint32 id = 1; id <= kAiTimerLast; ++id) {
			timers[id] = AiTimerDefault(id);
		}
		return timers;
	}();
	auto idle = defaults;
	// The attack timers as NPC::SetAttackTimer sets them now (attack delay, haste: the constructor's CalcBonuses calls
	// it, and so does a load's after the buffs), due: they are checked without a reset every AI tick, so outside a
	// fight they are overdue. Worked out on the live timers and put back.
	const Timer attack = n->attack_timer;
	const Timer dw     = n->attack_dw_timer;
	const Timer ranged = n->ranged_timer;
	n->SetAttackTimer();
	idle[kAiTimerAttack]   = Settled(Due(n->attack_timer.SaveState()));
	idle[kAiTimerAttackDw] = Settled(Due(n->attack_dw_timer.SaveState()));
	idle[kAiTimerRanged]   = Settled(Due(n->ranged_timer.SaveState()));
	n->attack_timer    = attack;
	n->attack_dw_timer = dw;
	n->ranged_timer    = ranged;
	// NPC::NPC starts these and only a fight checks them: due once their first period is over.
	idle[kAiTimerNpcAttacked]     = Due(Timer::DefaultState(CombatEventTimer_expire));
	idle[kAiTimerNpcMonkAttack]   = Due(Timer::DefaultState(1000));
	idle[kAiTimerNpcClassAttack]  = Due(Timer::DefaultState(1000));
	idle[kAiTimerNpcKnightAttack] = Due(Timer::DefaultState(1000));
	return idle;
}

TimerState ZoneAccess::CarriedAiTimer(uint32 id, const TimerState &now, const TimerState &idle)
{
	const TimerState s = Settled(now);
	if (FightOnlyTimer(id) && s.enabled && s.remaining_ms < 0) {
		return idle;
	}
	return s;
}

// ---------------------------------------------------------------------------------------------------------------------
// Gather

// A mob's buffs as its section 6 record (an NPC's, a companion's, and S5-16's players'), with the retired records the
// buffs read (section 2). No record when it has none. Skip the empty-slot sentinel before looking
// up retired or current spell data, including in RetiredOf for the NPCs skipped by a delta.
void ZoneAccess::BuffsOf(Mob *n, NpcCombatState &out)
{
	const uint64 uid = n->GetUid();
	if (Buffs_Struct *buffs = n->GetBuffs()) {
		BuffsRecord br;
		const int slots = n->GetMaxTotalSlots();
		for (int s = 0; s < slots; ++s) {
			const Buffs_Struct &b = buffs[s];
			if (b.spellid == SPELL_UNKNOWN || !IsValidBuff(b)) {
				continue;
			}
			BuffRecord r;
			r.slot              = static_cast<uint32>(s);
			r.spell_id          = b.spellid;
			r.caster_level      = b.casterlevel;
			r.caster            = RefOfId(b.casterid);
			r.caster_name       = std::string(b.caster_name, strnlen(b.caster_name, sizeof(b.caster_name)));
			r.tics_remaining    = b.ticsremaining;
			r.initial_duration  = b.initialduration;
			r.counters          = b.counters;
			r.hit_number        = b.hit_number;
			r.melee_rune        = b.melee_rune;
			r.magic_rune        = b.magic_rune;
			r.dot_rune          = b.dot_rune;
			r.caston_x          = b.caston_x;
			r.caston_y          = b.caston_y;
			r.caston_z          = b.caston_z;
			r.extra_di_chance   = b.ExtraDIChance;
			r.root_break_chance = b.RootBreakChance;
			r.instrument_mod    = b.instrument_mod;
			r.virus_spread_time = b.virus_spread_time;
			r.persistent        = b.persistent_buff;
			r.client            = b.client;
			if (const auto *kept = hs::content::RetiredSpells::Zone().Find(b.spellid, b.spell_version)) {
				RetiredSpellRecord rr;
				rr.spell_id = b.spellid;
				rr.layout   = hs::content::kContentLayoutHash;
				rr.record.assign(reinterpret_cast<const char *>(kept), sizeof(SPDat_Spell_Struct));
				r.retired_hash = RetiredHash(rr.record);
				out.retired.emplace(r.retired_hash, std::move(rr));
			}
			br.buffs.push_back(std::move(r));
		}
		if (!br.buffs.empty()) {
			br.tic_timer = Settled(n->tic_timer.SaveState());
			out.buffs[uid] = std::move(br);
		}
	}

}

void ZoneAccess::RetiredOf(Mob *n, NpcCombatState &out)
{
	Buffs_Struct *buffs = n->GetBuffs();
	if (!buffs) {
		return;
	}
	const int slots = n->GetMaxTotalSlots();
	for (int s = 0; s < slots; ++s) {
		const Buffs_Struct &b = buffs[s];
		if (b.spellid == SPELL_UNKNOWN || !IsValidBuff(b)) {
			continue;
		}
		if (const auto *kept = hs::content::RetiredSpells::Zone().Find(b.spellid, b.spell_version)) {
			RetiredSpellRecord rr;
			rr.spell_id = b.spellid;
			rr.layout   = hs::content::kContentLayoutHash;
			rr.record.assign(reinterpret_cast<const char *>(kept), sizeof(SPDat_Spell_Struct));
			const uint64 hash = RetiredHash(rr.record);
			out.retired.emplace(hash, std::move(rr));
		}
	}
}

void ZoneAccess::NpcCombatOf(NPC *n, NpcCombatState &out)
{
	const uint64 uid = n->GetUid();
	const uint32 now = Timer::GetCurrentTime();

	// Buffs, with the retired records they read (section 2).
	BuffsOf(n, out);

	// Hate list, in list order, and feign memory (the game keeps entity ids; a player's character id is carried).
	HateRecord hr;
	hr.entries.reserve(n->hate_list.list.size());
	for (const struct_HateList *e : n->hate_list.list) {
		if (!e || !e->entity_on_hatelist) {
			continue;
		}
		HateEntryRecord h;
		h.who       = RefOf(e->entity_on_hatelist);
		h.damage    = e->hatelist_damage;
		h.hate      = e->stored_hate_amount;
		h.frenzy    = e->is_entity_frenzy;
		h.oor_count = e->oor_count;
		h.age_ms    = now - e->last_modified;
		hr.entries.push_back(h);
	}
	for (uint32 id : n->feign_memory_list) {
		Mob *m = id <= 0xFFFF ? entity_list.GetMob(static_cast<uint16>(id)) : nullptr;
		if (m && m->IsClient()) {
			hr.feign_memory.insert(m->CastToClient()->CharacterID());
		}
	}
	if (!hr.empty()) {
		out.hate[uid] = std::move(hr);
	}

	// AI and combat.
	AiRecord a;
	a.target = RefOf(n->target);
	const auto idle = IdleAiTimers(n);
	for (uint32 id = 1; id <= kAiTimerLast; ++id) {
		if (!AiTimerCarried(id)) {
			continue;
		}
		if (Timer *t = AiTimerOf(n, id)) {
			const TimerState st = CarriedAiTimer(id, t->SaveState(), idle[id]);
			if (st != idle[id]) {
				a.timers[id] = st;
			}
		}
	}
	for (int ab = 0; ab < SpecialAbility::Max; ++ab) {
		if (const Timer *t = n->SpecialAbilities[ab].timer) {
			a.ability_timers[ab] = Settled(t->SaveState());
		}
	}
	const auto procs = [&](uint32 kind, const Timer *timers, const int32 *spell_ids, int count) {
		for (int i = 0; i < count; ++i) {
			if (spell_ids[i] != 0) {
				a.proc_limits.push_back(
					ProcLimitRecord{kind, static_cast<uint32>(i), spell_ids[i], Settled(timers[i].SaveState())});
			}
		}
	};
	procs(0, n->focusproclimit_timer, n->focusproclimit_spellid, MAX_FOCUS_PROC_LIMIT_TIMERS);
	procs(1, n->spell_proclimit_timer, n->spell_proclimit_spellid, MAX_PROC_LIMIT_TIMERS);
	procs(2, n->ranged_proclimit_timer, n->ranged_proclimit_spellid, MAX_PROC_LIMIT_TIMERS);
	procs(3, n->def_proclimit_timer, n->def_proclimit_spellid, MAX_PROC_LIMIT_TIMERS);
	for (size_t i = 0; i < n->AIspells.size(); ++i) {
		const AISpells_Struct &s = n->AIspells[i];
		if (AiSpellCarried(s, now)) {
			a.ai_spells.push_back(AiSpellRecord{static_cast<uint32>(i), s.spellid,
				static_cast<int32>(s.time_cancast - now)});
		}
	}
	if (n->casting_spell_id != 0) {
		CastRecord c;
		c.spell_id       = n->casting_spell_id;
		c.target         = RefOfId(n->casting_spell_targetid);
		c.slot           = static_cast<uint32>(n->casting_spell_slot);
		c.mana           = n->casting_spell_mana;
		c.inventory_slot = n->casting_spell_inventory_slot;
		c.timer_id       = n->casting_spell_timer;
		c.timer_duration = n->casting_spell_timer_duration;
		c.resist_adjust  = n->casting_spell_resist_adjust;
		c.aa_id          = n->casting_spell_aa_id;
		c.recast_adjust  = n->casting_spell_recast_adjust;
		c.checks         = n->casting_spell_checks;
		c.x              = n->m_SpellLocation.x;
		c.y              = n->m_SpellLocation.y;
		c.z              = n->m_SpellLocation.z;
		const uint32 ai  = n->casting_spell_AIindex; // a bot's points into AIBot_spells (S5-5)
		c.ai_index       = ai < AiSpellCount(n) && AiSpellIdAt(n, ai) == static_cast<int32>(n->casting_spell_id) ?
			ai : kCastNotAiSpell;
		a.cast = c;
	}
	a.can_move_ms   = Ahead(n->time_until_can_move, now);
	a.dont_heal_ms  = Ahead(n->m_dont_heal_me_before, now);
	a.dont_buff_ms  = Ahead(n->m_dont_buff_me_before, now);
	a.dont_dot_ms   = Ahead(n->m_dont_dot_me_before, now);
	a.dont_root_ms  = Ahead(n->m_dont_root_me_before, now);
	a.dont_snare_ms = Ahead(n->m_dont_snare_me_before, now);
	a.dont_cure_ms  = Ahead(n->m_dont_cure_me_before, now);
	a.follow        = RefOfId(n->follow_id);
	a.follow_dist   = n->follow_dist;
	a.follow_run    = n->follow_run;
	a.grid          = n->grid;
	a.cur_wp        = n->cur_wp;
	a.cur_wp_pause  = n->cur_wp_pause;
	a.max_wp        = n->max_wp;
	a.save_wp       = n->save_wp;
	a.wander_type   = n->wandertype;
	a.pause_type    = n->pausetype;
	a.patrol        = n->patrol;
	a.roamer        = n->roamer;
	a.waypoint_x          = n->m_CurrentWayPoint.x;
	a.waypoint_y          = n->m_CurrentWayPoint.y;
	a.waypoint_z          = n->m_CurrentWayPoint.z;
	a.waypoint_heading    = n->m_CurrentWayPoint.w;
	a.guard_own           = !AtGuardPoint(n->m_GuardPoint, n->GetPosition());
	if (a.guard_own) {
		a.guard_x       = n->m_GuardPoint.x;
		a.guard_y       = n->m_GuardPoint.y;
		a.guard_z       = n->m_GuardPoint.z;
		a.guard_heading = n->m_GuardPoint.w;
	}
	a.guard_saved_x       = n->m_GuardPointSaved.x;
	a.guard_saved_y       = n->m_GuardPointSaved.y;
	a.guard_saved_z       = n->m_GuardPointSaved.z;
	a.guard_saved_heading = n->m_GuardPointSaved.w;
	a.guard_anim          = static_cast<uint32>(n->guard_anim) == SpawnGuardAnim(n) ? 0 :
		static_cast<uint32>(n->guard_anim) + 1;
	a.distracted          = n->DistractedFromGrid;
	a.pause_complete      = n->pause_timer_complete;
	a.roambox_distance    = n->m_roambox.distance;
	a.roambox_min_x       = n->m_roambox.min_x;
	a.roambox_max_x       = n->m_roambox.max_x;
	a.roambox_min_y       = n->m_roambox.min_y;
	a.roambox_max_y       = n->m_roambox.max_y;
	a.roambox_dest_x      = n->m_roambox.dest_x;
	a.roambox_dest_y      = n->m_roambox.dest_y;
	a.roambox_dest_z      = n->m_roambox.dest_z;
	a.roambox_delay       = n->m_roambox.delay;
	a.roambox_min_delay   = n->m_roambox.min_delay;
	a.flee_mode           = n->flee_mode;
	a.fleeing             = n->currently_fleeing;
	a.fear_x              = n->m_FearWalkTarget.x;
	a.fear_y              = n->m_FearWalkTarget.y;
	a.fear_z              = n->m_FearWalkTarget.z;
	if (n->mMovementManager) {
		NavGoal g;
		if (n->mMovementManager->NavigationGoal(n, g.x, g.y, g.z, g.heading)) {
			a.nav = g;
		}
	}
	a.combat_event  = n->combat_event;
	a.mezzed        = n->mezzed;
	a.stunned       = n->stunned;
	a.silenced      = n->silenced;
	a.amnesiad      = n->amnesiad;
	a.delay_timer   = n->delaytimer;
	a.assist_cap    = n->npc_assist_cap;
	a.primary_aggro = n->PrimaryAggro;
	a.assist_aggro  = n->AssistAggro;
	if (!EncodeAi(a).empty()) {
		out.ai[uid] = std::move(a);
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Apply

MobLookup ZoneAccess::MakeLookup()
{
	auto by_uid = std::make_shared<std::unordered_map<uint64, uint16>>();
	for (const auto &[id, m] : entity_list.GetMobList()) {
		if (m && m->GetUid() != 0) {
			(*by_uid)[m->GetUid()] = id;
		}
	}
	MobLookup l;
	l.by_uid = [by_uid](uint64 uid) -> uint16 {
		auto it = by_uid->find(uid);
		return it == by_uid->end() ? 0 : it->second;
	};
	l.by_character = [](uint32 cid) -> uint16 {
		Client *c = entity_list.GetClientByCharID(cid);
		return c ? c->GetID() : 0;
	};
	return l;
}

void ZoneAccess::ApplyNpcBuffs(NPC *n, uint64 uid, const NpcCombatState &in, const MobLookup &lookup,
	std::vector<std::string> &notes)
{
	ApplyMobBuffs(n, uid, in, lookup, notes);
}

bool ZoneAccess::ApplyMobBuffs(Mob *n, uint64 uid, const NpcCombatState &in, const MobLookup &lookup,
	std::vector<std::string> &notes)
{
	Buffs_Struct *buffs = n->GetBuffs();
	if (!buffs || !in.has_buffs) {
		return false; // a state from before S5-4 (no section 6): the NPC keeps its own buffs
	}
	const int slots = n->GetMaxTotalSlots();
	auto it = in.buffs.find(uid);
	bool had = false;
	for (int s = 0; s < slots; ++s) {
		had = had || IsValidBuff(buffs[s]);
	}
	if (!had && it == in.buffs.end()) {
		return false; // none before, none after: the bonuses stand
	}
	// A player's buffs carry effects outside the bonuses (an illusion, a mount, levitate, invisibility, procs, size,
	// bind sight, root and mez). A buff it holds that the record does not have in that slot fades the normal way
	// (BuffFadeBySlot: its effects undone, its fade event), and a saved buff it did not hold there has the effects a
	// zone-in puts back run once it is in (Client::ReapplyBuffEffects, after the bonuses). A buff the same in both
	// keeps its running effects. An NPC's are only bonuses: emptied quietly.
	std::vector<int> fresh;
	if (n->IsClient()) {
		std::map<uint32, int32> saved; // slot: spell id
		if (it != in.buffs.end()) {
			for (const BuffRecord &r : it->second.buffs) {
				saved[r.slot] = r.spell_id;
			}
		}
		for (int s = 0; s < slots; ++s) {
			auto f = saved.find(static_cast<uint32>(s));
			const bool same = f != saved.end() && IsValidBuff(buffs[s]) &&
				static_cast<int32>(buffs[s].spellid) == f->second;
			if (IsValidBuff(buffs[s]) && !same) {
				notes.push_back(fmt::format("{}: buff {} in slot {} is not in the state: it fades", n->GetCleanName(),
					buffs[s].spellid, s));
				n->BuffFadeBySlot(s, false);
			}
			if (f != saved.end() && !same) {
				fresh.push_back(s);
			}
		}
	}
	// Every slot emptied quietly (no fade event, no packet), then the saved buffs put in their slots.
	for (int s = 0; s < slots; ++s) {
		buffs[s]              = Buffs_Struct{};
		buffs[s].spellid      = SPELL_UNKNOWN;
		buffs[s].UpdateClient = false;
	}
	if (it != in.buffs.end()) {
		for (const BuffRecord &r : it->second.buffs) {
			if (r.slot >= static_cast<uint32>(slots)) {
				notes.push_back(fmt::format("{}: buff {} in slot {} is beyond its {} slots here: dropped",
					n->GetCleanName(), r.spell_id, r.slot, slots));
				continue;
			}
			// A buff whose id the current version lacks still runs on the retired record it was cast with (IsValidBuff,
			// content-registry.md 9.2) when that record can be read here.
			const RetiredSpellRecord *kept = nullptr;
			if (r.retired_hash != 0) {
				const RetiredSpellRecord &rr = in.retired.at(r.retired_hash); // ReadNpcCombat checked it is there
				if (rr.layout == hs::content::kContentLayoutHash && rr.record.size() == sizeof(SPDat_Spell_Struct)) {
					kept = &rr;
				}
			}
			if (!IsValidSpell(r.spell_id) && !kept) {
				notes.push_back(fmt::format("{}: buff {} is not a spell here: dropped", n->GetCleanName(), r.spell_id));
				continue;
			}
			Buffs_Struct &b = buffs[r.slot];
			b.spellid     = r.spell_id;
			b.casterlevel = static_cast<uint8>(r.caster_level);
			b.casterid    = 0;
			if (!r.caster.empty()) {
				if (Mob *c = Find(lookup, r.caster)) {
					b.casterid = c->GetID();
				} else {
					notes.push_back(fmt::format("{}: the caster of buff {} ({}) is not here", n->GetCleanName(),
						r.spell_id, r.caster_name));
				}
			}
			strn0cpy(b.caster_name, r.caster_name.c_str(), sizeof(b.caster_name));
			b.ticsremaining     = r.tics_remaining;
			b.initialduration   = r.initial_duration;
			b.counters          = r.counters;
			b.hit_number        = r.hit_number;
			b.melee_rune        = r.melee_rune;
			b.magic_rune        = r.magic_rune;
			b.dot_rune          = r.dot_rune;
			b.caston_x          = r.caston_x;
			b.caston_y          = r.caston_y;
			b.caston_z          = r.caston_z;
			b.ExtraDIChance     = r.extra_di_chance;
			b.RootBreakChance   = static_cast<int16>(r.root_break_chance);
			b.instrument_mod    = r.instrument_mod;
			b.virus_spread_time = r.virus_spread_time;
			b.persistent_buff   = r.persistent;
			b.client            = r.client;
			b.UpdateClient      = false;
			b.spell_version     = 0;
			if (kept) {
				SPDat_Spell_Struct rec;
				std::memcpy(&rec, kept->record.data(), sizeof(rec));
				b.spell_version = hs::content::RetiredSpells::Zone().Adopt(r.spell_id, rec);
			} else if (r.retired_hash != 0) {
				notes.push_back(fmt::format("{}: buff {} was cast with spell data of another layout: it reads "
					"the current record", n->GetCleanName(), r.spell_id));
			}
		}
	}
	// The bonuses the buffs give (a max-HP buff's hit points among them): before the vitals, which ApplyNpcRecord
	// puts in after this. Not for a pet the load holds apart from its owner (PlanCompanions set its owner id to 0):
	// NPC::CalcBonuses asks GetOwner, which depops an ownerless pet (Mob::SetOwnerID(0)); LinkCompanions works its
	// bonuses and vitals out once its owner is back.
	if (!(n->IsNPC() && DetachedPet(n->CastToNPC()))) {
		n->CalcBonuses();
	}
	if (it != in.buffs.end()) {
		n->tic_timer.LoadState(it->second.tic_timer);
	}
	if (n->IsClient()) {
		for (int s : fresh) {
			if (IsValidBuff(buffs[s])) {
				n->CastToClient()->ReapplyBuffEffects(static_cast<uint32>(s), true);
			}
		}
	}
	return true;
}

void ZoneAccess::ApplyNpcCombat(NPC *n, uint64 uid, const NpcCombatState &in, const MobLookup &lookup,
	std::vector<std::string> &notes, LoadRefresh *refresh)
{
	const uint32 now = Timer::GetCurrentTime();

	// Hate list, quietly (no hate list event): the saved entries whose mob is here, in the saved order. Players who
	// come onto or leave the list have their aggro count kept right (the rest state they see). A state with no
	// section 7 (from before S5-4) leaves the NPC's own.
	if (in.has_hate) {
		static const HateRecord kNone;
		auto it = in.hate.find(uid);
		const HateRecord &hr = it == in.hate.end() ? kNone : it->second;
		std::vector<HateEntryRecord> dropped;
		const auto planned = PlanHateList(hr, lookup, dropped);
		uint32 order = 0;
		for (const auto &d : dropped) {
			// S5-17 (zone-state.md 7.6 step 6): a move parks the entry until its player (or the player's pet) arrives
			if (hs::zone_move_z::ParkHate(uid, d.who.character_id, d.who.uid, d.who.entity_id, d.hate, d.damage,
				d.frenzy, d.oor_count, d.age_ms, order++)) {
				notes.push_back(fmt::format("NPC {}: hate entry {} (character {}) is not here: parked for its arrival",
					n->GetCleanName(), d.who.entity_id, d.who.character_id));
				continue;
			}
			notes.push_back(fmt::format("NPC {}: hate entry {} (character {}) is not here: dropped", n->GetCleanName(),
				d.who.entity_id, d.who.character_id));
		}
		std::set<Client *> before, after;
		for (struct_HateList *e : n->hate_list.list) {
			if (e && e->entity_on_hatelist && e->entity_on_hatelist->IsClient()) {
				before.insert(e->entity_on_hatelist->CastToClient());
			}
			delete e;
		}
		n->hate_list.list.clear();
		for (const auto &p : planned) {
			Mob *m = entity_list.GetMob(p.entity_id);
			if (!m) {
				continue;
			}
			auto *e = new struct_HateList;
			e->entity_on_hatelist = m;
			e->hatelist_damage    = p.entry.damage;
			e->stored_hate_amount = p.entry.hate;
			e->is_entity_frenzy   = p.entry.frenzy;
			e->oor_count          = static_cast<int8>(p.entry.oor_count);
			e->last_modified      = now - p.entry.age_ms;
			n->hate_list.list.push_back(e);
			if (m->IsClient()) {
				after.insert(m->CastToClient());
			}
		}
		for (Client *c : before) {
			if (!after.count(c)) {
				c->DecrementAggroCount();
			}
		}
		for (Client *c : after) {
			if (!before.count(c)) {
				c->IncrementAggroCount(n->IsRaidTarget());
			}
		}
		const bool had_feign = !n->feign_memory_list.empty();
		n->feign_memory_list.clear();
		for (uint32 cid : hr.feign_memory) {
			if (Client *c = entity_list.GetClientByCharID(cid)) {
				n->feign_memory_list.insert(c->GetID());
			} else if (hs::zone_move_z::ParkFeign(uid, cid)) {
				notes.push_back(fmt::format("NPC {}: feign memory of character {}: parked for its arrival",
					n->GetCleanName(), cid));
			} else {
				notes.push_back(fmt::format("NPC {}: feign memory of character {}: not here", n->GetCleanName(), cid));
			}
		}
		// The remember timer runs while the list is not empty (Mob::AddFeignMemory, RemoveFromFeignMemory): the AI
		// walks the list only when it fires.
		Timer *remember = n->AI_feign_remember_timer.get();
		if (!n->feign_memory_list.empty()) {
			if (remember && !remember->Enabled()) {
				remember->Start(AIfeignremember_delay);
			}
		} else {
			if (remember) {
				remember->Disable();
			}
			if (had_feign) {
				n->minLastFightingDelayMoving = RuleI(NPC, LastFightingDelayMovingMin);
				n->maxLastFightingDelayMoving = RuleI(NPC, LastFightingDelayMovingMax);
			}
		}
	}

	if (!in.has_ai) {
		if (in.has_hate) {
			n->BumpStateGeneration();
		}
		return; // a state from before S5-4 (no section 8): the NPC keeps its own AI state
	}

	static const AiRecord kDefault;
	auto ait = in.ai.find(uid);
	const AiRecord &a = ait == in.ai.end() ? kDefault : ait->second;

	// Target (set directly: Mob::SetTarget would tell the clients' HoTT; a load in place does that below).
	Mob *target = nullptr;
	if (!a.target.empty()) {
		target = Find(lookup, a.target);
		if (!target) {
			const bool parked = hs::zone_move_z::ParkTarget(uid, a.target.character_id, a.target.uid,
				a.target.entity_id);
			notes.push_back(fmt::format("NPC {}: its target (character {}) is not here{}", n->GetCleanName(),
				a.target.character_id, parked ? ": parked for its arrival" : ""));
		}
	}
	const bool target_changed = n->target != target;
	n->target = target;

	// Cast in progress, before the timers (the spell end timer is one of them).
	if (a.cast) {
		const CastRecord &c = *a.cast;
		n->casting_spell_id     = c.spell_id;
		n->casting_spell_targetid = 0;
		if (!c.target.empty()) {
			if (Mob *t = Find(lookup, c.target)) {
				n->casting_spell_targetid = t->GetID();
			} else {
				notes.push_back(fmt::format("NPC {}: the target of its cast {} is not here", n->GetCleanName(),
					c.spell_id));
			}
		}
		n->casting_spell_slot             = static_cast<EQ::spells::CastingSlot>(c.slot);
		n->casting_spell_mana             = c.mana;
		n->casting_spell_inventory_slot   = c.inventory_slot;
		n->casting_spell_timer            = c.timer_id;
		n->casting_spell_timer_duration   = c.timer_duration;
		n->casting_spell_resist_adjust    = static_cast<int16>(c.resist_adjust);
		n->casting_spell_aa_id            = c.aa_id;
		n->casting_spell_recast_adjust    = c.recast_adjust;
		n->casting_spell_checks           = c.checks;
		n->m_SpellLocation                = glm::vec3(c.x, c.y, c.z);
		// The AI spell the cast was, only when the list here has the same spell at that index: its end sets that
		// spell's recast delay (NPC::AI_Event_SpellCastFinished).
		// (Bot::AI_Bot_Event_SpellCastFinished for a bot, whose list is AIBot_spells.)
		const bool ai_spell = c.ai_index != kCastNotAiSpell && c.ai_index < AiSpellCount(n) &&
			AiSpellIdAt(n, c.ai_index) == static_cast<int32>(c.spell_id);
		n->casting_spell_AIindex = static_cast<uint8>(ai_spell ? c.ai_index : AiSpellCount(n));
		if (c.ai_index != kCastNotAiSpell && !ai_spell) {
			notes.push_back(fmt::format("NPC {}: its cast {} was AI spell {}, which its spell list here does not have "
				"there: no recast delay is set when it ends", n->GetCleanName(), c.spell_id, c.ai_index));
		}
	} else {
		n->casting_spell_id               = 0;
		n->casting_spell_targetid         = 0;
		n->casting_spell_slot             = EQ::spells::CastingSlot::Gem1;
		n->casting_spell_mana             = 0;
		n->casting_spell_inventory_slot   = 0;
		n->casting_spell_timer            = 0;
		n->casting_spell_timer_duration   = 0;
		n->casting_spell_resist_adjust    = 0;
		n->casting_spell_aa_id            = 0;
		n->casting_spell_recast_adjust    = 0;
		n->casting_spell_checks           = false;
		n->casting_spell_AIindex          = static_cast<uint8>(AiSpellCount(n));
	}

	// Timers: the saved ones, every other one at the NPC's idle state (after the buffs: haste sets the attack delay).
	const auto idle = IdleAiTimers(n);
	for (uint32 id = 1; id <= kAiTimerLast; ++id) {
		if (!AiTimerCarried(id)) {
			continue; // the loading NPC keeps its own
		}
		auto t = a.timers.find(id);
		Timer *timer = AiTimerOf(n, id);
		if (!timer) {
			if (t != a.timers.end()) {
				notes.push_back(fmt::format("NPC {}: its {} timer has no timer here (the AI is not running)",
					n->GetCleanName(), AiTimerName(id)));
			}
			continue;
		}
		timer->LoadState(t == a.timers.end() ? idle[id] : t->second);
	}
	for (int ab = 0; ab < SpecialAbility::Max; ++ab) {
		auto t = a.ability_timers.find(ab);
		if (t == a.ability_timers.end()) {
			safe_delete(n->SpecialAbilities[ab].timer);
			continue;
		}
		if (!n->SpecialAbilities[ab].timer) {
			n->SpecialAbilities[ab].timer = new Timer();
		}
		n->SpecialAbilities[ab].timer->LoadState(t->second);
	}
	for (const auto &[ab, t] : a.ability_timers) {
		if (ab < 0 || ab >= SpecialAbility::Max) {
			notes.push_back(fmt::format("NPC {}: a timer of special ability {}, which this build does not have",
				n->GetCleanName(), ab));
		}
	}
	{
		const auto reset = [](Timer *timers, int32 *spell_ids, int count) {
			for (int i = 0; i < count; ++i) {
				spell_ids[i] = 0;
				timers[i].LoadState(DisabledTimer(0));
			}
		};
		reset(n->focusproclimit_timer, n->focusproclimit_spellid, MAX_FOCUS_PROC_LIMIT_TIMERS);
		reset(n->spell_proclimit_timer, n->spell_proclimit_spellid, MAX_PROC_LIMIT_TIMERS);
		reset(n->ranged_proclimit_timer, n->ranged_proclimit_spellid, MAX_PROC_LIMIT_TIMERS);
		reset(n->def_proclimit_timer, n->def_proclimit_spellid, MAX_PROC_LIMIT_TIMERS);
		for (const auto &p : a.proc_limits) {
			Timer *timers = nullptr;
			int32 *ids    = nullptr;
			uint32 count  = MAX_PROC_LIMIT_TIMERS;
			switch (p.kind) {
				case 0: timers = n->focusproclimit_timer; ids = n->focusproclimit_spellid; count = MAX_FOCUS_PROC_LIMIT_TIMERS; break;
				case 1: timers = n->spell_proclimit_timer; ids = n->spell_proclimit_spellid; break;
				case 2: timers = n->ranged_proclimit_timer; ids = n->ranged_proclimit_spellid; break;
				case 3: timers = n->def_proclimit_timer; ids = n->def_proclimit_spellid; break;
				default: break;
			}
			if (!timers || p.index >= count) {
				notes.push_back(fmt::format("NPC {}: proc limit {}/{} has no slot here", n->GetCleanName(), p.kind,
					p.index));
				continue;
			}
			ids[p.index] = p.spell_id;
			timers[p.index].LoadState(p.timer);
		}
	}

	// AI spells' next casts, on the same spell only.
	for (auto &s : n->AIspells) {
		s.time_cancast = 0;
	}
	for (const auto &s : a.ai_spells) {
		if (s.index >= n->AIspells.size() || n->AIspells[s.index].spellid != s.spell_id) {
			notes.push_back(fmt::format("NPC {}: AI spell {} (spell {}) is not in its spell list here", n->GetCleanName(),
				s.index, s.spell_id));
			continue;
		}
		n->AIspells[s.index].time_cancast = DeadlineFromRemaining(s.remaining_ms, now);
	}

	n->time_until_can_move   = Deadline(a.can_move_ms, now);
	n->m_dont_heal_me_before  = Deadline(a.dont_heal_ms, now);
	n->m_dont_buff_me_before  = Deadline(a.dont_buff_ms, now);
	n->m_dont_dot_me_before   = Deadline(a.dont_dot_ms, now);
	n->m_dont_root_me_before  = Deadline(a.dont_root_ms, now);
	n->m_dont_snare_me_before = Deadline(a.dont_snare_ms, now);
	n->m_dont_cure_me_before  = Deadline(a.dont_cure_ms, now);

	n->follow_id = 0;
	if (!a.follow.empty()) {
		if (Mob *f = Find(lookup, a.follow)) {
			n->follow_id = f->GetID();
		} else {
			notes.push_back(fmt::format("NPC {}: the mob it follows (character {}) is not here", n->GetCleanName(),
				a.follow.character_id));
		}
	}
	n->follow_dist = a.follow_dist;
	n->follow_run  = a.follow_run;

	// Waypoints: the grid's waypoints are content, built again when the NPC is on another grid here.
	if (a.grid != n->grid) {
		if (a.grid > 0) {
			n->AssignWaypoints(a.grid, 0);
			if (n->grid != a.grid) {
				notes.push_back(fmt::format("NPC {}: grid {} is not in this zone", n->GetCleanName(), a.grid));
			}
			// AssignWaypoints starts the pause at waypoint 0 (SetWaypointPause): the walking timer loaded above is put
			// back (found live in wave 4: a made NPC on a grid had a fresh pause after the load)
			if (Timer *walking = AiTimerOf(n, kAiTimerWalking)) {
				auto t = a.timers.find(kAiTimerWalking);
				walking->LoadState(t == a.timers.end() ? idle[kAiTimerWalking] : t->second);
			}
		} else {
			n->Waypoints.clear();
		}
		n->grid = a.grid;
	}
	n->cur_wp            = a.cur_wp;
	n->cur_wp_pause      = a.cur_wp_pause;
	n->max_wp            = a.max_wp;
	n->save_wp           = a.save_wp;
	n->wandertype        = a.wander_type;
	n->pausetype         = a.pause_type;
	n->patrol            = a.patrol;
	n->roamer            = a.roamer;
	n->m_CurrentWayPoint = glm::vec4(a.waypoint_x, a.waypoint_y, a.waypoint_z, a.waypoint_heading);
	if (a.guard_own) {
		n->m_GuardPoint = glm::vec4(a.guard_x, a.guard_y, a.guard_z, a.guard_heading);
	} else {
		n->SaveGuardSpot(n->GetPosition()); // at its guard point (S5-3 put the position in)
	}
	n->m_GuardPointSaved = glm::vec4(a.guard_saved_x, a.guard_saved_y, a.guard_saved_z, a.guard_saved_heading);
	n->guard_anim        = static_cast<EmuAppearance>(a.guard_anim == 0 ? SpawnGuardAnim(n) : a.guard_anim - 1);
	n->DistractedFromGrid   = a.distracted;
	n->pause_timer_complete = a.pause_complete;
	n->m_roambox.distance  = a.roambox_distance;
	n->m_roambox.min_x     = a.roambox_min_x;
	n->m_roambox.max_x     = a.roambox_max_x;
	n->m_roambox.min_y     = a.roambox_min_y;
	n->m_roambox.max_y     = a.roambox_max_y;
	n->m_roambox.dest_x    = a.roambox_dest_x;
	n->m_roambox.dest_y    = a.roambox_dest_y;
	n->m_roambox.dest_z    = a.roambox_dest_z;
	n->m_roambox.delay     = a.roambox_delay;
	n->m_roambox.min_delay = a.roambox_min_delay;
	if (static_cast<int>(n->Waypoints.size()) != n->max_wp && n->grid > 0) {
		notes.push_back(fmt::format("NPC {}: grid {} has {} waypoints here, {} in the state", n->GetCleanName(), n->grid,
			n->Waypoints.size(), n->max_wp));
	}

	n->flee_mode         = a.flee_mode;
	n->currently_fleeing = a.fleeing;
	n->m_FearWalkTarget  = glm::vec3(a.fear_x, a.fear_y, a.fear_z);

	// The movement goal: the pathfinder is asked again (the commands are not carried), not here but from
	// MobMovementManager::Process a few NPCs a tick (QueueNavigateTo), so a load of many moving NPCs does not run every
	// path search inside it. A mob moving now that was not at the save stops.
	if (n->mMovementManager) {
		NavGoal now_goal;
		const bool moving = n->mMovementManager->NavigationGoal(n, now_goal.x, now_goal.y, now_goal.z,
			now_goal.heading);
		if (a.nav) {
			if (!moving || !(now_goal == *a.nav)) {
				n->mMovementManager->QueueNavigateTo(n, a.nav->x, a.nav->y, a.nav->z, a.nav->heading,
					n->IsRunning() ? MovementRunning : MovementWalking);
			}
		} else if (moving) {
			n->mMovementManager->StopNavigation(n);
		}
	}

	n->combat_event   = a.combat_event;
	n->mezzed         = a.mezzed;
	n->stunned        = a.stunned;
	n->silenced       = a.silenced;
	n->amnesiad       = a.amnesiad;
	n->delaytimer     = a.delay_timer;
	n->npc_assist_cap = a.assist_cap;
	n->PrimaryAggro   = a.primary_aggro;
	n->AssistAggro    = a.assist_aggro;

	if (refresh && target_changed) {
		entity_list.UpdateHoTT(n);
	}
	n->BumpStateGeneration();
}

// ---------------------------------------------------------------------------------------------------------------------
// #zonestate combat

namespace {

// The tag names of a record's fields (what makes an idle NPC write it).
std::string FieldNames(uint16 section, uint32 kind, const Fields &f)
{
	FieldView v;
	std::string error;
	std::string out;
	if (!v.Parse(f.bytes(), error)) {
		return "?";
	}
	for (const auto &[tag, field] : v.all()) {
		out += (out.empty() ? "" : ",") + TagName(section, kind, tag);
	}
	return out;
}

} // namespace

// #zonestate combat idle: whether NPCs at rest write combat records (they should not: rule 4) and whether those
// records stay byte-equal between two looks (a record that changes by itself would be sent by every delta). An NPC is
// at rest when it is carried, not engaged, has no buffs, hate, cast, follow, grid, roambox or queued movement, no AI
// spell waiting on its recast, and its attacked timer is due (not spawned or hit in the last 12 s). The second look compares with the first (the records of the NPCs at rest both times).
void ZoneAccess::DescribeIdleCombat(std::vector<std::string> &lines)
{
	thread_local static std::map<uint64, std::string> last; // uid -> the records of an NPC at rest at the last look
	std::map<uint64, std::string> now_records;
	const uint32 now = Timer::GetCurrentTime();
	size_t carried = 0;
	size_t idle    = 0;
	size_t writing = 0;
	size_t changed = 0;
	size_t both    = 0;
	std::vector<std::string> examples;
	for (const auto &[eid, n] : entity_list.npc_list) {
		if (!CarriedNpc(n)) {
			continue;
		}
		++carried;
		bool buffed = false;
		if (Buffs_Struct *b = n->GetBuffs()) {
			for (int s = 0; s < n->GetMaxTotalSlots(); ++s) {
				buffed = buffed || IsValidBuff(b[s]);
			}
		}
		bool recast = false;
		for (const auto &sp : n->AIspells) {
			recast = recast || AiSpellCarried(sp, now);
		}
		double x, y, z, h;
		const bool moving = n->mMovementManager && n->mMovementManager->NavigationGoal(n, x, y, z, h);
		// In its first 12 s (or 12 s after a hit) attacked_timer still runs: real state, carried.
		const TimerState attacked = n->attacked_timer.SaveState();
		const bool recent = attacked.enabled && attacked.remaining_ms > 0;
		if (n->IsEngaged() || buffed || !n->hate_list.list.empty() || n->casting_spell_id != 0 || n->follow_id != 0 ||
			n->grid != 0 || n->roamer || n->m_roambox.distance > 0 || moving || recast || recent) {
			continue;
		}
		++idle;
		NpcCombatState st;
		NpcCombatOf(n, st);
		const uint64 uid = n->GetUid();
		std::string bytes;
		std::string why;
		if (auto it = st.buffs.find(uid); it != st.buffs.end()) {
			const Fields f = EncodeBuffs(it->second);
			bytes += f.bytes();
			why += " buffs:" + FieldNames(kSectionBuffs, kKindBuffs, f);
		}
		if (auto it = st.hate.find(uid); it != st.hate.end()) {
			const Fields f = EncodeHate(it->second);
			bytes += f.bytes();
			why += " hate:" + FieldNames(kSectionHate, kKindHate, f);
		}
		if (auto it = st.ai.find(uid); it != st.ai.end()) {
			const Fields f = EncodeAi(it->second);
			bytes += f.bytes();
			std::string timers;
			for (const auto &[id, t] : it->second.timers) {
				timers += (timers.empty() ? "" : ",") + std::string(AiTimerName(id));
			}
			why += " ai:" + FieldNames(kSectionAi, kKindAi, f) + (timers.empty() ? "" : " timers:" + timers);
		}
		if (!bytes.empty()) {
			++writing;
			if (examples.size() < 5) {
				examples.push_back(fmt::format("{} ({} bytes){}", n->GetName(), bytes.size(), why));
			}
		}
		if (auto it = last.find(uid); it != last.end()) {
			++both;
			if (it->second != bytes) {
				++changed;
			}
		}
		now_records[uid] = std::move(bytes);
	}
	const bool first_look = last.empty();
	lines.push_back(fmt::format("combat idle: {} carried, {} at rest, {} at rest write a record, {} of {} at rest both "
		"times changed{}", carried, idle, writing, changed, both, first_look ? " (first look)" : ""));
	for (const auto &e : examples) {
		lines.push_back("combat idle writes: " + e);
	}
	last = std::move(now_records);
}

void ZoneAccess::DescribeNpcCombat(const std::string &which, NPC *target, std::vector<std::string> &lines)
{
	if (which == "idle") {
		DescribeIdleCombat(lines);
		return;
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
		NpcCombatState st;
		NpcCombatOf(n, st);
		const uint64 uid = n->GetUid();
		std::string hate;
		for (const struct_HateList *e : n->hate_list.list) {
			if (e && e->entity_on_hatelist) {
				hate += fmt::format("{}{}:{}", hate.empty() ? "" : ",", e->entity_on_hatelist->GetCleanName(),
					e->stored_hate_amount > 0 ? "hate" : "zero");
			}
		}
		std::string buffs;
		if (auto it = st.buffs.find(uid); it != st.buffs.end()) {
			for (const auto &b : it->second.buffs) {
				buffs += fmt::format("{}{}:{}{}", buffs.empty() ? "" : ",", b.spell_id,
					b.caster_name.empty() ? std::string("?") : b.caster_name, b.retired_hash ? ":retired" : "");
			}
		}
		const auto ai = st.ai.find(uid);
		const size_t ai_bytes = ai == st.ai.end() ? 0 : EncodeAi(ai->second).bytes().size();
		lines.push_back(fmt::format("combat {} engaged {} target {} hate [{}] feign {} buffs [{}] casting {} on {} "
			"hp {}/{} ai {} bytes", n->GetName(), n->IsEngaged() ? "yes" : "no", Name(n->target), hate,
			n->feign_memory_list.size(), buffs, n->casting_spell_id,
			Name(n->casting_spell_targetid ? entity_list.GetMob(n->casting_spell_targetid) : nullptr), n->current_hp,
			n->max_hp, ai_bytes));
	}
}

void DescribeNpcCombat(const std::string &which, NPC *target, std::vector<std::string> &lines)
{
	ZoneAccess::DescribeNpcCombat(which, target, lines);
}

} // namespace hs::zone_state
