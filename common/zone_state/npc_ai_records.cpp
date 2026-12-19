/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#include "common/zone_state/npc_ai_records.h"

#include <algorithm>

namespace hs::zone_state {

namespace timer_default {
TimerState MobTic() { return Timer::DefaultState(6000); }
} // namespace timer_default

bool AiTimerCarried(uint32 id)
{
	return id >= 1 && id <= kAiTimerLast && id != kAiTimerNpcEnraged;
}

TimerState Settled(const TimerState &t)
{
	TimerState s = t;
	if (s.enabled && !s.accurate && s.remaining_ms < 0) {
		s.remaining_ms = -1;
	}
	if (!s.enabled) {
		s.remaining_ms = 0;
	}
	return s;
}

TimerState AiTimerDefault(uint32 id)
{
	// The encoding baseline of a carried timer's fields (zone-side idle states decide whether it is carried). Only the
	// size of a record depends on these.
	switch (id) {
		case kAiTimerAttack:          return Timer::DefaultState(2000);
		case kAiTimerAttackDw:        return DisabledTimer(2000);  // NPC::NPC disables it
		case kAiTimerRanged:          return DisabledTimer(2000);  // NPC::NPC disables it
		case kAiTimerSpellEnd:        return DisabledTimer(0);
		case kAiTimerStunned:         return DisabledTimer(0);
		case kAiTimerSpun:            return DisabledTimer(0);
		case kAiTimerForget:          return DisabledTimer(0);
		case kAiTimerViral:           return DisabledTimer(0);
		case kAiTimerWalking:         return DisabledTimer(0);     // Mob::AI_Start: Timer(0)
		case kAiTimerNpcAttacked:     return Timer::DefaultState(12000); // CombatEventTimer_expire
		case kAiTimerNpcMonkAttack:   return Timer::DefaultState(1000);
		case kAiTimerNpcClassAttack:  return Timer::DefaultState(1000);
		case kAiTimerNpcKnightAttack: return Timer::DefaultState(1000);
		case kAiTimerNpcEnraged:      return Timer::DefaultState(1000);
		case kAiTimerAaRampage:       return DisabledTimer(0);
		case kAiTimerAaWarcry:        return DisabledTimer(0);
		default:                      return DisabledTimer(0);
	}
}

const char *AiTimerName(uint32 id)
{
	switch (id) {
		case kAiTimerAttack:          return "attack";
		case kAiTimerAttackDw:        return "attack_dw";
		case kAiTimerRanged:          return "ranged";
		case kAiTimerSpellEnd:        return "spellend";
		case kAiTimerStunned:         return "stunned";
		case kAiTimerSpun:            return "spun";
		case kAiTimerForget:          return "forget";
		case kAiTimerViral:           return "viral";
		case kAiTimerWalking:         return "walking";
		case kAiTimerNpcAttacked:     return "attacked";
		case kAiTimerNpcMonkAttack:   return "monk_attack";
		case kAiTimerNpcClassAttack:  return "class_attack";
		case kAiTimerNpcKnightAttack: return "knight_attack";
		case kAiTimerNpcEnraged:      return "enraged";
		case kAiTimerAaRampage:       return "aa_rampage";
		case kAiTimerAaWarcry:        return "aa_warcry";
		default:                      return "?";
	}
}

RefFound ResolveRef(const MobRef &ref, const MobLookup &lookup, uint16 &entity_id)
{
	entity_id = 0;
	if (ref.uid != 0 && lookup.by_uid) {
		if (const uint16 id = lookup.by_uid(ref.uid)) {
			entity_id = id;
			return RefFound::kByUid;
		}
	}
	if (ref.character_id != 0 && lookup.by_character) {
		if (const uint16 id = lookup.by_character(ref.character_id)) {
			entity_id = id;
			return RefFound::kByCharacter;
		}
	}
	return RefFound::kNone;
}

uint64 RetiredHash(const std::string &record_bytes)
{
	const uint64 h = Fnv1a64(record_bytes);
	return h ? h : 1;
}

std::vector<HateLoadEntry> PlanHateList(const HateRecord &saved, const MobLookup &lookup,
	std::vector<HateEntryRecord> &dropped)
{
	std::vector<HateLoadEntry> out;
	std::set<uint16>           seen;
	for (const auto &e : saved.entries) {
		HateLoadEntry l;
		l.entry = e;
		l.found = ResolveRef(e.who, lookup, l.entity_id);
		if (l.found == RefFound::kNone || !seen.insert(l.entity_id).second) {
			dropped.push_back(e);
			continue;
		}
		out.push_back(std::move(l));
	}
	return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Encoders

namespace {

void PutTimer(Fields &f, uint32 tag, const TimerState &t, const TimerState &def)
{
	if (t == def) {
		return;
	}
	NestedList list;
	list.Add(kKindTimer, EncodeTimer(t, def));
	f.Nested(tag, list);
}

void PutRef(Fields &f, uint32 tag_id, uint32 tag_uid, uint32 tag_char, const MobRef &r)
{
	f.VarintIf(tag_id, r.entity_id, 0);
	if (r.uid != 0) {
		f.Fixed64(tag_uid, r.uid);
	}
	f.VarintIf(tag_char, r.character_id, 0);
}

void PutOptMs(Fields &f, uint32 tag, const std::optional<int32> &v)
{
	if (v) {
		f.Sint(tag, *v);
	}
}

std::string PackIds(const std::set<uint32> &ids)
{
	std::string out;
	uint32 prev = 0;
	for (uint32 id : ids) {
		PutVarint(out, id - prev); // ascending: deltas
		prev = id;
	}
	return out;
}

bool UnpackIds(std::string_view in, std::set<uint32> &out, std::string &error)
{
	out.clear();
	uint64 prev = 0;
	bool first = true;
	while (!in.empty()) {
		uint64 d = 0;
		if (!GetVarint(in, d)) {
			error = "a packed id list is cut short";
			return false;
		}
		const uint64 v = prev + d;
		if ((!first && d == 0) || v > 0xFFFFFFFFull) {
			error = "a packed id list is not ascending";
			return false;
		}
		out.insert(static_cast<uint32>(v));
		prev  = v;
		first = false;
	}
	return true;
}

} // namespace

Fields EncodeBuffs(const BuffsRecord &r)
{
	Fields f;
	if (!r.buffs.empty()) {
		NestedList list;
		for (const auto &b : r.buffs) {
			Fields e;
			e.VarintIf(kTagBuffSlot, b.slot, 0);
			e.SintIf(kTagBuffSpellId, b.spell_id, 0);
			e.VarintIf(kTagBuffCasterLevel, b.caster_level, 0);
			PutRef(e, kTagBuffCasterEntityId, kTagBuffCasterUid, kTagBuffCasterCharacterId, b.caster);
			e.BytesIf(kTagBuffCasterName, b.caster_name, "");
			e.SintIf(kTagBuffTicsRemaining, b.tics_remaining, 0);
			e.SintIf(kTagBuffInitialDuration, b.initial_duration, 0);
			e.VarintIf(kTagBuffCounters, b.counters, 0);
			e.VarintIf(kTagBuffHitNumber, b.hit_number, 0);
			e.VarintIf(kTagBuffMeleeRune, b.melee_rune, 0);
			e.VarintIf(kTagBuffMagicRune, b.magic_rune, 0);
			e.VarintIf(kTagBuffDotRune, b.dot_rune, 0);
			e.SintIf(kTagBuffCastonX, b.caston_x, 0);
			e.SintIf(kTagBuffCastonY, b.caston_y, 0);
			e.SintIf(kTagBuffCastonZ, b.caston_z, 0);
			e.SintIf(kTagBuffExtraDiChance, b.extra_di_chance, 0);
			e.SintIf(kTagBuffRootBreakChance, b.root_break_chance, 0);
			e.VarintIf(kTagBuffInstrumentMod, b.instrument_mod, 0);
			e.SintIf(kTagBuffVirusSpreadTime, b.virus_spread_time, 0);
			e.BoolIf(kTagBuffPersistent, b.persistent, false);
			e.BoolIf(kTagBuffClient, b.client, false);
			if (b.retired_hash != 0) {
				e.Fixed64(kTagBuffRetiredHash, b.retired_hash);
			}
			list.Add(kKindBuff, e);
		}
		f.Nested(kTagBuffsBuffs, list);
	}
	PutTimer(f, kTagBuffsTicTimer, r.tic_timer, timer_default::MobTic());
	return f;
}

Fields EncodeHate(const HateRecord &r)
{
	Fields f;
	if (!r.entries.empty()) {
		NestedList list;
		for (const auto &h : r.entries) {
			Fields e;
			PutRef(e, kTagHateEntryEntityId, kTagHateEntryUid, kTagHateEntryCharacterId, h.who);
			e.SintIf(kTagHateEntryDamage, h.damage, 0);
			e.SintIf(kTagHateEntryHate, h.hate, 0);
			e.BoolIf(kTagHateEntryFrenzy, h.frenzy, false);
			e.SintIf(kTagHateEntryOorCount, h.oor_count, 0);
			e.VarintIf(kTagHateEntryAgeMs, h.age_ms, 0);
			list.Add(kKindHateEntry, e);
		}
		f.Nested(kTagHateEntries, list);
	}
	if (!r.feign_memory.empty()) {
		f.Bytes(kTagHateFeignMemory, PackIds(r.feign_memory));
	}
	return f;
}

Fields EncodeAi(const AiRecord &r)
{
	const AiRecord d; // defaults
	Fields f;
	PutRef(f, kTagAiTargetEntityId, kTagAiTargetUid, kTagAiTargetCharacterId, r.target);
	if (!r.timers.empty()) {
		NestedList list;
		for (const auto &[id, t] : r.timers) {
			Fields e;
			e.Varint(kTagAiTimerId, id);
			NestedList one;
			one.Add(kKindTimer, EncodeTimer(t, AiTimerDefault(id)));
			e.Nested(kTagAiTimerTimer, one);
			list.Add(kKindAiTimer, e);
		}
		f.Nested(kTagAiTimers, list);
	}
	if (!r.ability_timers.empty()) {
		NestedList list;
		for (const auto &[ability, t] : r.ability_timers) {
			Fields e;
			e.Varint(kTagAiAbilityTimerAbility, static_cast<uint32>(ability));
			NestedList one;
			one.Add(kKindTimer, EncodeTimer(t, TimerState{}));
			e.Nested(kTagAiAbilityTimerTimer, one);
			list.Add(kKindAiAbilityTimer, e);
		}
		f.Nested(kTagAiAbilityTimers, list);
	}
	if (!r.proc_limits.empty()) {
		NestedList list;
		for (const auto &p : r.proc_limits) {
			Fields e;
			e.VarintIf(kTagAiProcLimitKind, p.kind, 0);
			e.VarintIf(kTagAiProcLimitIndex, p.index, 0);
			e.SintIf(kTagAiProcLimitSpellId, p.spell_id, 0);
			PutTimer(e, kTagAiProcLimitTimer, p.timer, DisabledTimer(0));
			list.Add(kKindAiProcLimit, e);
		}
		f.Nested(kTagAiProcLimits, list);
	}
	if (!r.ai_spells.empty()) {
		NestedList list;
		for (const auto &s : r.ai_spells) {
			Fields e;
			e.VarintIf(kTagAiSpellIndex, s.index, 0);
			e.SintIf(kTagAiSpellSpellId, s.spell_id, 0);
			e.SintIf(kTagAiSpellRemainingMs, s.remaining_ms, 0);
			list.Add(kKindAiSpell, e);
		}
		f.Nested(kTagAiAiSpells, list);
	}
	if (r.cast) {
		const CastRecord &c = *r.cast;
		Fields e;
		e.SintIf(kTagAiCastSpellId, c.spell_id, 0);
		PutRef(e, kTagAiCastTargetEntityId, kTagAiCastTargetUid, kTagAiCastTargetCharacterId, c.target);
		e.VarintIf(kTagAiCastSlot, c.slot, 0);
		e.SintIf(kTagAiCastMana, c.mana, 0);
		e.VarintIf(kTagAiCastInventorySlot, c.inventory_slot, 0);
		e.VarintIf(kTagAiCastTimerId, c.timer_id, 0);
		e.VarintIf(kTagAiCastTimerDuration, c.timer_duration, 0);
		e.SintIf(kTagAiCastResistAdjust, c.resist_adjust, 0);
		e.VarintIf(kTagAiCastAaId, c.aa_id, 0);
		e.VarintIf(kTagAiCastRecastAdjust, c.recast_adjust, 0);
		e.BoolIf(kTagAiCastChecks, c.checks, false);
		e.FloatIf(kTagAiCastX, c.x, 0.0f);
		e.FloatIf(kTagAiCastY, c.y, 0.0f);
		e.FloatIf(kTagAiCastZ, c.z, 0.0f);
		e.VarintIf(kTagAiCastAiIndex, c.ai_index, 0);
		NestedList one;
		one.Add(kKindAiCast, e);
		f.Nested(kTagAiCast, one);
	}
	PutOptMs(f, kTagAiCanMoveMs, r.can_move_ms);
	PutOptMs(f, kTagAiDontHealMs, r.dont_heal_ms);
	PutOptMs(f, kTagAiDontBuffMs, r.dont_buff_ms);
	PutOptMs(f, kTagAiDontDotMs, r.dont_dot_ms);
	PutOptMs(f, kTagAiDontRootMs, r.dont_root_ms);
	PutOptMs(f, kTagAiDontSnareMs, r.dont_snare_ms);
	PutOptMs(f, kTagAiDontCureMs, r.dont_cure_ms);
	PutRef(f, kTagAiFollowEntityId, kTagAiFollowUid, kTagAiFollowCharacterId, r.follow);
	f.VarintIf(kTagAiFollowDist, r.follow_dist, d.follow_dist);
	f.BoolIf(kTagAiFollowRun, r.follow_run, d.follow_run);
	f.SintIf(kTagAiGrid, r.grid, d.grid);
	f.SintIf(kTagAiCurWp, r.cur_wp, d.cur_wp);
	f.SintIf(kTagAiCurWpPause, r.cur_wp_pause, d.cur_wp_pause);
	f.SintIf(kTagAiMaxWp, r.max_wp, d.max_wp);
	f.SintIf(kTagAiSaveWp, r.save_wp, d.save_wp);
	f.SintIf(kTagAiWanderType, r.wander_type, d.wander_type);
	f.SintIf(kTagAiPauseType, r.pause_type, d.pause_type);
	f.SintIf(kTagAiPatrol, r.patrol, d.patrol);
	f.BoolIf(kTagAiRoamer, r.roamer, d.roamer);
	f.FloatIf(kTagAiWaypointX, r.waypoint_x, d.waypoint_x);
	f.FloatIf(kTagAiWaypointY, r.waypoint_y, d.waypoint_y);
	f.FloatIf(kTagAiWaypointZ, r.waypoint_z, d.waypoint_z);
	f.FloatIf(kTagAiWaypointHeading, r.waypoint_heading, d.waypoint_heading);
	if (r.guard_own) {
		f.FloatIf(kTagAiGuardX, r.guard_x, d.guard_x);
		f.FloatIf(kTagAiGuardY, r.guard_y, d.guard_y);
		f.FloatIf(kTagAiGuardZ, r.guard_z, d.guard_z);
		f.FloatIf(kTagAiGuardHeading, r.guard_heading, d.guard_heading);
	}
	f.FloatIf(kTagAiGuardSavedX, r.guard_saved_x, d.guard_saved_x);
	f.FloatIf(kTagAiGuardSavedY, r.guard_saved_y, d.guard_saved_y);
	f.FloatIf(kTagAiGuardSavedZ, r.guard_saved_z, d.guard_saved_z);
	f.FloatIf(kTagAiGuardSavedHeading, r.guard_saved_heading, d.guard_saved_heading);
	f.VarintIf(kTagAiGuardAnim, r.guard_anim, d.guard_anim);
	f.BoolIf(kTagAiDistracted, r.distracted, d.distracted);
	f.BoolIf(kTagAiPauseComplete, r.pause_complete, d.pause_complete);
	f.FloatIf(kTagAiRoamboxDistance, r.roambox_distance, d.roambox_distance);
	f.FloatIf(kTagAiRoamboxMinX, r.roambox_min_x, d.roambox_min_x);
	f.FloatIf(kTagAiRoamboxMaxX, r.roambox_max_x, d.roambox_max_x);
	f.FloatIf(kTagAiRoamboxMinY, r.roambox_min_y, d.roambox_min_y);
	f.FloatIf(kTagAiRoamboxMaxY, r.roambox_max_y, d.roambox_max_y);
	f.FloatIf(kTagAiRoamboxDestX, r.roambox_dest_x, d.roambox_dest_x);
	f.FloatIf(kTagAiRoamboxDestY, r.roambox_dest_y, d.roambox_dest_y);
	f.FloatIf(kTagAiRoamboxDestZ, r.roambox_dest_z, d.roambox_dest_z);
	f.VarintIf(kTagAiRoamboxDelay, r.roambox_delay, d.roambox_delay);
	f.VarintIf(kTagAiRoamboxMinDelay, r.roambox_min_delay, d.roambox_min_delay);
	f.BoolIf(kTagAiFleeMode, r.flee_mode, d.flee_mode);
	f.BoolIf(kTagAiFleeing, r.fleeing, d.fleeing);
	f.FloatIf(kTagAiFearX, r.fear_x, d.fear_x);
	f.FloatIf(kTagAiFearY, r.fear_y, d.fear_y);
	f.FloatIf(kTagAiFearZ, r.fear_z, d.fear_z);
	if (r.nav) {
		f.Bool(kTagAiMoving, true);
		f.DoubleIf(kTagAiNavX, r.nav->x, 0.0);
		f.DoubleIf(kTagAiNavY, r.nav->y, 0.0);
		f.DoubleIf(kTagAiNavZ, r.nav->z, 0.0);
		f.DoubleIf(kTagAiNavHeading, r.nav->heading, 0.0);
	}
	f.BoolIf(kTagAiCombatEvent, r.combat_event, d.combat_event);
	f.BoolIf(kTagAiMezzed, r.mezzed, d.mezzed);
	f.BoolIf(kTagAiStunned, r.stunned, d.stunned);
	f.BoolIf(kTagAiSilenced, r.silenced, d.silenced);
	f.BoolIf(kTagAiAmnesiad, r.amnesiad, d.amnesiad);
	f.BoolIf(kTagAiDelayTimer, r.delay_timer, d.delay_timer);
	f.SintIf(kTagAiAssistCap, r.assist_cap, d.assist_cap);
	f.BoolIf(kTagAiPrimaryAggro, r.primary_aggro, d.primary_aggro);
	f.BoolIf(kTagAiAssistAggro, r.assist_aggro, d.assist_aggro);
	f.BoolIf(kTagAiGuardOwn, r.guard_own, d.guard_own);
	return f;
}

void AddNpcCombat(StateBuilder &builder, const NpcCombatState &state)
{
	if (!state.retired.empty()) {
		NestedList list;
		for (const auto &[hash, r] : state.retired) {
			Fields e;
			e.VarintIf(kTagRetiredSpellSpellId, static_cast<uint32>(r.spell_id), 0);
			e.Fixed64(kTagRetiredSpellHash, hash);
			e.Fixed64(kTagRetiredSpellLayout, r.layout);
			e.Bytes(kTagRetiredSpellRecord, r.record);
			list.Add(kKindRetiredSpell, e);
		}
		Fields f;
		f.Nested(kTagContentRetiredSpells, list);
		builder.Add(kSectionContent, 0, kKindContent, f);
	}
	if (state.has_buffs) {
		builder.Touch(kSectionBuffs);
	}
	if (state.has_hate) {
		builder.Touch(kSectionHate);
	}
	if (state.has_ai) {
		builder.Touch(kSectionAi);
	}
	for (const auto &[uid, r] : state.buffs) {
		const Fields f = EncodeBuffs(r);
		if (!f.empty()) {
			builder.Add(kSectionBuffs, uid, kKindBuffs, f);
		}
	}
	for (const auto &[uid, r] : state.hate) {
		const Fields f = EncodeHate(r);
		if (!f.empty()) {
			builder.Add(kSectionHate, uid, kKindHate, f);
		}
	}
	for (const auto &[uid, r] : state.ai) {
		const Fields f = EncodeAi(r);
		if (!f.empty()) {
			builder.Add(kSectionAi, uid, kKindAi, f);
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Decoders

namespace {

bool NestedViews(const FieldView &view, uint32 tag, uint32 kind, std::vector<FieldView> &out, std::string &error)
{
	out.clear();
	if (!view.Has(tag)) {
		return true;
	}
	std::vector<FieldView::NestedRecord> list;
	if (!view.Nested(tag, list)) {
		error = "tag " + std::to_string(tag) + " is not a nested list";
		return false;
	}
	for (const auto &r : list) {
		if (r.kind != kind) {
			error = "tag " + std::to_string(tag) + " holds a record of kind " + std::to_string(r.kind) + ", not " +
				std::to_string(kind);
			return false;
		}
		FieldView v;
		if (!v.Parse(r.fields, error, 1)) {
			return false;
		}
		out.push_back(std::move(v));
	}
	return true;
}

MobRef GetRef(const FieldView &v, uint32 tag_id, uint32 tag_uid, uint32 tag_char)
{
	MobRef r;
	r.entity_id    = static_cast<uint16>(v.U(tag_id));
	r.uid          = v.Fixed64(tag_uid);
	r.character_id = static_cast<uint32>(v.U(tag_char));
	return r;
}

std::optional<int32> GetOptMs(const FieldView &v, uint32 tag)
{
	if (!v.Has(tag)) {
		return std::nullopt;
	}
	return static_cast<int32>(v.S(tag));
}

bool WireOk(const FieldView &v, const std::string &where, std::string &error)
{
	if (v.wire_error()) {
		error = where + ": a field has the wrong wire type";
		return false;
	}
	return true;
}

bool DecodeBuffs(const FieldView &v, const std::map<uint64, RetiredSpellRecord> &retired, BuffsRecord &r,
	std::string &error)
{
	std::vector<FieldView> list;
	if (!NestedViews(v, kTagBuffsBuffs, kKindBuff, list, error)) {
		return false;
	}
	std::set<uint32> slots;
	for (const auto &e : list) {
		BuffRecord b;
		b.slot              = static_cast<uint32>(e.U(kTagBuffSlot));
		b.spell_id          = static_cast<int32>(e.S(kTagBuffSpellId));
		b.caster_level      = static_cast<uint32>(e.U(kTagBuffCasterLevel));
		b.caster            = GetRef(e, kTagBuffCasterEntityId, kTagBuffCasterUid, kTagBuffCasterCharacterId);
		b.caster_name       = std::string(e.Bytes(kTagBuffCasterName));
		b.tics_remaining    = static_cast<int32>(e.S(kTagBuffTicsRemaining));
		b.initial_duration  = static_cast<int32>(e.S(kTagBuffInitialDuration));
		b.counters          = static_cast<uint32>(e.U(kTagBuffCounters));
		b.hit_number        = static_cast<uint32>(e.U(kTagBuffHitNumber));
		b.melee_rune        = static_cast<uint32>(e.U(kTagBuffMeleeRune));
		b.magic_rune        = static_cast<uint32>(e.U(kTagBuffMagicRune));
		b.dot_rune          = static_cast<uint32>(e.U(kTagBuffDotRune));
		b.caston_x          = static_cast<int32>(e.S(kTagBuffCastonX));
		b.caston_y          = static_cast<int32>(e.S(kTagBuffCastonY));
		b.caston_z          = static_cast<int32>(e.S(kTagBuffCastonZ));
		b.extra_di_chance   = static_cast<int32>(e.S(kTagBuffExtraDiChance));
		b.root_break_chance = static_cast<int32>(e.S(kTagBuffRootBreakChance));
		b.instrument_mod    = static_cast<uint32>(e.U(kTagBuffInstrumentMod));
		b.virus_spread_time = static_cast<int32>(e.S(kTagBuffVirusSpreadTime));
		b.persistent        = e.B(kTagBuffPersistent);
		b.client            = e.B(kTagBuffClient);
		b.retired_hash      = e.Fixed64(kTagBuffRetiredHash);
		if (!WireOk(e, "a buff", error)) {
			return false;
		}
		if (!slots.insert(b.slot).second || (!r.buffs.empty() && b.slot < r.buffs.back().slot)) {
			error = "buff slots are not ascending";
			return false;
		}
		if (b.retired_hash != 0 && !retired.count(b.retired_hash)) {
			error = "a buff reads a retired spell record the state does not hold";
			return false;
		}
		r.buffs.push_back(std::move(b));
	}
	return DecodeTimer(v, kTagBuffsTicTimer, timer_default::MobTic(), r.tic_timer, error);
}

bool DecodeHate(const FieldView &v, HateRecord &r, std::string &error)
{
	std::vector<FieldView> list;
	if (!NestedViews(v, kTagHateEntries, kKindHateEntry, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		HateEntryRecord h;
		h.who       = GetRef(e, kTagHateEntryEntityId, kTagHateEntryUid, kTagHateEntryCharacterId);
		h.damage    = e.S(kTagHateEntryDamage);
		h.hate      = e.S(kTagHateEntryHate);
		h.frenzy    = e.B(kTagHateEntryFrenzy);
		h.oor_count = static_cast<int32>(e.S(kTagHateEntryOorCount));
		h.age_ms    = static_cast<uint32>(e.U(kTagHateEntryAgeMs));
		if (!WireOk(e, "a hate entry", error)) {
			return false;
		}
		r.entries.push_back(std::move(h));
	}
	if (v.Has(kTagHateFeignMemory) && !UnpackIds(v.Bytes(kTagHateFeignMemory), r.feign_memory, error)) {
		return false;
	}
	return true;
}

bool DecodeAi(const FieldView &v, AiRecord &r, std::string &error)
{
	const AiRecord d;
	r.target = GetRef(v, kTagAiTargetEntityId, kTagAiTargetUid, kTagAiTargetCharacterId);

	std::vector<FieldView> list;
	if (!NestedViews(v, kTagAiTimers, kKindAiTimer, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		const uint32 id = static_cast<uint32>(e.U(kTagAiTimerId));
		if (!AiTimerCarried(id)) {
			continue; // a timer of a newer build, or one no longer carried: its mob keeps its own
		}
		TimerState t;
		if (!DecodeTimer(e, kTagAiTimerTimer, AiTimerDefault(id), t, error) || !WireOk(e, "an ai timer", error)) {
			return false;
		}
		if (!r.timers.emplace(id, t).second) {
			error = "an ai timer is in the record twice";
			return false;
		}
	}
	if (!NestedViews(v, kTagAiAbilityTimers, kKindAiAbilityTimer, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		const int32 ability = static_cast<int32>(e.U(kTagAiAbilityTimerAbility));
		TimerState t;
		if (!DecodeTimer(e, kTagAiAbilityTimerTimer, TimerState{}, t, error) || !WireOk(e, "an ability timer", error)) {
			return false;
		}
		if (!r.ability_timers.emplace(ability, t).second) {
			error = "an ability timer is in the record twice";
			return false;
		}
	}
	if (!NestedViews(v, kTagAiProcLimits, kKindAiProcLimit, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		ProcLimitRecord p;
		p.kind     = static_cast<uint32>(e.U(kTagAiProcLimitKind));
		p.index    = static_cast<uint32>(e.U(kTagAiProcLimitIndex));
		p.spell_id = static_cast<int32>(e.S(kTagAiProcLimitSpellId));
		if (!DecodeTimer(e, kTagAiProcLimitTimer, DisabledTimer(0), p.timer, error) || !WireOk(e, "a proc limit", error)) {
			return false;
		}
		r.proc_limits.push_back(p);
	}
	if (!NestedViews(v, kTagAiAiSpells, kKindAiSpell, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		AiSpellRecord s;
		s.index        = static_cast<uint32>(e.U(kTagAiSpellIndex));
		s.spell_id     = static_cast<int32>(e.S(kTagAiSpellSpellId));
		s.remaining_ms = static_cast<int32>(e.S(kTagAiSpellRemainingMs));
		if (!WireOk(e, "an ai spell", error)) {
			return false;
		}
		r.ai_spells.push_back(s);
	}
	if (!NestedViews(v, kTagAiCast, kKindAiCast, list, error)) {
		return false;
	}
	if (list.size() > 1) {
		error = "two casts in progress";
		return false;
	}
	if (list.size() == 1) {
		const FieldView &e = list[0];
		CastRecord c;
		c.spell_id       = static_cast<int32>(e.S(kTagAiCastSpellId));
		c.target         = GetRef(e, kTagAiCastTargetEntityId, kTagAiCastTargetUid, kTagAiCastTargetCharacterId);
		c.slot           = static_cast<uint32>(e.U(kTagAiCastSlot));
		c.mana           = static_cast<int32>(e.S(kTagAiCastMana));
		c.inventory_slot = static_cast<uint32>(e.U(kTagAiCastInventorySlot));
		c.timer_id       = static_cast<uint32>(e.U(kTagAiCastTimerId));
		c.timer_duration = static_cast<uint32>(e.U(kTagAiCastTimerDuration));
		c.resist_adjust  = static_cast<int32>(e.S(kTagAiCastResistAdjust));
		c.aa_id          = static_cast<uint32>(e.U(kTagAiCastAaId));
		c.recast_adjust  = static_cast<uint32>(e.U(kTagAiCastRecastAdjust));
		c.checks         = e.B(kTagAiCastChecks);
		c.x              = e.F(kTagAiCastX);
		c.y              = e.F(kTagAiCastY);
		c.z              = e.F(kTagAiCastZ);
		c.ai_index       = static_cast<uint32>(e.U(kTagAiCastAiIndex));
		if (!WireOk(e, "a cast", error)) {
			return false;
		}
		r.cast = c;
	}
	r.can_move_ms   = GetOptMs(v, kTagAiCanMoveMs);
	r.dont_heal_ms  = GetOptMs(v, kTagAiDontHealMs);
	r.dont_buff_ms  = GetOptMs(v, kTagAiDontBuffMs);
	r.dont_dot_ms   = GetOptMs(v, kTagAiDontDotMs);
	r.dont_root_ms  = GetOptMs(v, kTagAiDontRootMs);
	r.dont_snare_ms = GetOptMs(v, kTagAiDontSnareMs);
	r.dont_cure_ms  = GetOptMs(v, kTagAiDontCureMs);
	r.follow        = GetRef(v, kTagAiFollowEntityId, kTagAiFollowUid, kTagAiFollowCharacterId);
	r.follow_dist   = static_cast<uint32>(v.U(kTagAiFollowDist, d.follow_dist));
	r.follow_run    = v.B(kTagAiFollowRun, d.follow_run);
	r.grid          = static_cast<int32>(v.S(kTagAiGrid, d.grid));
	r.cur_wp        = static_cast<int32>(v.S(kTagAiCurWp, d.cur_wp));
	r.cur_wp_pause  = static_cast<int32>(v.S(kTagAiCurWpPause, d.cur_wp_pause));
	r.max_wp        = static_cast<int32>(v.S(kTagAiMaxWp, d.max_wp));
	r.save_wp       = static_cast<int32>(v.S(kTagAiSaveWp, d.save_wp));
	r.wander_type   = static_cast<int32>(v.S(kTagAiWanderType, d.wander_type));
	r.pause_type    = static_cast<int32>(v.S(kTagAiPauseType, d.pause_type));
	r.patrol        = static_cast<int32>(v.S(kTagAiPatrol, d.patrol));
	r.roamer        = v.B(kTagAiRoamer, d.roamer);
	r.waypoint_x          = v.F(kTagAiWaypointX, d.waypoint_x);
	r.waypoint_y          = v.F(kTagAiWaypointY, d.waypoint_y);
	r.waypoint_z          = v.F(kTagAiWaypointZ, d.waypoint_z);
	r.waypoint_heading    = v.F(kTagAiWaypointHeading, d.waypoint_heading);
	r.guard_own           = v.B(kTagAiGuardOwn, d.guard_own);
	if (r.guard_own) {
		r.guard_x       = v.F(kTagAiGuardX, d.guard_x);
		r.guard_y       = v.F(kTagAiGuardY, d.guard_y);
		r.guard_z       = v.F(kTagAiGuardZ, d.guard_z);
		r.guard_heading = v.F(kTagAiGuardHeading, d.guard_heading);
	}
	r.guard_saved_x       = v.F(kTagAiGuardSavedX, d.guard_saved_x);
	r.guard_saved_y       = v.F(kTagAiGuardSavedY, d.guard_saved_y);
	r.guard_saved_z       = v.F(kTagAiGuardSavedZ, d.guard_saved_z);
	r.guard_saved_heading = v.F(kTagAiGuardSavedHeading, d.guard_saved_heading);
	r.guard_anim          = static_cast<uint32>(v.U(kTagAiGuardAnim, d.guard_anim));
	r.distracted          = v.B(kTagAiDistracted, d.distracted);
	r.pause_complete      = v.B(kTagAiPauseComplete, d.pause_complete);
	r.roambox_distance    = v.F(kTagAiRoamboxDistance, d.roambox_distance);
	r.roambox_min_x       = v.F(kTagAiRoamboxMinX, d.roambox_min_x);
	r.roambox_max_x       = v.F(kTagAiRoamboxMaxX, d.roambox_max_x);
	r.roambox_min_y       = v.F(kTagAiRoamboxMinY, d.roambox_min_y);
	r.roambox_max_y       = v.F(kTagAiRoamboxMaxY, d.roambox_max_y);
	r.roambox_dest_x      = v.F(kTagAiRoamboxDestX, d.roambox_dest_x);
	r.roambox_dest_y      = v.F(kTagAiRoamboxDestY, d.roambox_dest_y);
	r.roambox_dest_z      = v.F(kTagAiRoamboxDestZ, d.roambox_dest_z);
	r.roambox_delay       = static_cast<uint32>(v.U(kTagAiRoamboxDelay, d.roambox_delay));
	r.roambox_min_delay   = static_cast<uint32>(v.U(kTagAiRoamboxMinDelay, d.roambox_min_delay));
	r.flee_mode           = v.B(kTagAiFleeMode, d.flee_mode);
	r.fleeing             = v.B(kTagAiFleeing, d.fleeing);
	r.fear_x              = v.F(kTagAiFearX, d.fear_x);
	r.fear_y              = v.F(kTagAiFearY, d.fear_y);
	r.fear_z              = v.F(kTagAiFearZ, d.fear_z);
	if (v.B(kTagAiMoving)) {
		NavGoal g;
		g.x       = v.D(kTagAiNavX);
		g.y       = v.D(kTagAiNavY);
		g.z       = v.D(kTagAiNavZ);
		g.heading = v.D(kTagAiNavHeading);
		r.nav     = g;
	}
	r.combat_event  = v.B(kTagAiCombatEvent, d.combat_event);
	r.mezzed        = v.B(kTagAiMezzed, d.mezzed);
	r.stunned       = v.B(kTagAiStunned, d.stunned);
	r.silenced      = v.B(kTagAiSilenced, d.silenced);
	r.amnesiad      = v.B(kTagAiAmnesiad, d.amnesiad);
	r.delay_timer   = v.B(kTagAiDelayTimer, d.delay_timer);
	r.assist_cap    = static_cast<int32>(v.S(kTagAiAssistCap, d.assist_cap));
	r.primary_aggro = v.B(kTagAiPrimaryAggro, d.primary_aggro);
	r.assist_aggro  = v.B(kTagAiAssistAggro, d.assist_aggro);
	return WireOk(v, "an ai record", error);
}

} // namespace

bool ReadNpcCombat(const Blob &blob, NpcCombatState &out, std::vector<std::string> &skipped, std::string &error)
{
	out = NpcCombatState{};
	// The content section first: buffs name its records.
	for (const auto &section : blob.sections) {
		if (section.id != kSectionContent) {
			continue;
		}
		bool seen = false;
		for (const auto &rec : section.records) {
			if (rec.op == kOpUidSet) {
				continue;
			}
			if (rec.op != kOpUpsert) {
				error = "a full holds a remove in section content";
				return false;
			}
			if (rec.uid != 0 || rec.kind != kKindContent) {
				skipped.push_back("content uid " + std::to_string(rec.uid) + " kind " + std::to_string(rec.kind));
				continue;
			}
			if (seen) {
				error = "section content holds two records";
				return false;
			}
			seen = true;
			FieldView v;
			std::vector<FieldView> list;
			if (!v.Parse(rec.fields, error) || !NestedViews(v, kTagContentRetiredSpells, kKindRetiredSpell, list, error)) {
				error = "content: " + error;
				return false;
			}
			for (const auto &e : list) {
				RetiredSpellRecord r;
				r.spell_id = static_cast<int32>(e.U(kTagRetiredSpellSpellId));
				const uint64 hash = e.Fixed64(kTagRetiredSpellHash);
				r.layout   = e.Fixed64(kTagRetiredSpellLayout);
				r.record   = std::string(e.Bytes(kTagRetiredSpellRecord));
				if (!WireOk(e, "content: a retired spell", error)) {
					return false;
				}
				if (hash != RetiredHash(r.record)) {
					error = "content: a retired spell record's hash does not match its bytes";
					return false;
				}
				out.retired[hash] = std::move(r);
			}
		}
	}
	for (const auto &section : blob.sections) {
		if (section.id != kSectionBuffs && section.id != kSectionHate && section.id != kSectionAi) {
			continue;
		}
		(section.id == kSectionBuffs ? out.has_buffs : section.id == kSectionHate ? out.has_hate : out.has_ai) = true;
		for (const auto &rec : section.records) {
			if (rec.op == kOpUidSet) {
				continue;
			}
			const std::string where = SectionName(section.id) + " uid " + std::to_string(rec.uid);
			if (rec.op != kOpUpsert) {
				error = "a full holds a remove in section " + SectionName(section.id);
				return false;
			}
			if (rec.kind != 1) {
				skipped.push_back(where + " kind " + std::to_string(rec.kind));
				continue;
			}
			FieldView v;
			std::string e;
			if (!v.Parse(rec.fields, e)) {
				error = where + ": " + e;
				return false;
			}
			bool ok = false;
			if (section.id == kSectionBuffs) {
				BuffsRecord r;
				ok = DecodeBuffs(v, out.retired, r, e) && WireOk(v, "a buffs record", e);
				ok = ok && out.buffs.emplace(rec.uid, std::move(r)).second;
			} else if (section.id == kSectionHate) {
				HateRecord r;
				ok = DecodeHate(v, r, e) && WireOk(v, "a hate record", e);
				ok = ok && out.hate.emplace(rec.uid, std::move(r)).second;
			} else {
				AiRecord r;
				ok = DecodeAi(v, r, e);
				ok = ok && out.ai.emplace(rec.uid, std::move(r)).second;
			}
			if (!ok) {
				error = where + ": " + (e.empty() ? std::string("in the section twice") : e);
				return false;
			}
		}
	}
	return true;
}

} // namespace hs::zone_state
