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
#include "common/zone_state/companion_records.h"

#include <algorithm>

namespace hs::zone_state {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Encoding helpers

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

void PutCore(Fields &f, uint32 tag, const NpcRecord &core)
{
	NestedList list;
	list.Add(kKindNpc, EncodeNpc(core));
	f.Nested(tag, list);
}

// An ordered list of ids (not sorted: an order the game keeps), as plain varints.
std::string PackOrdered(const std::vector<uint32> &ids)
{
	std::string out;
	for (uint32 id : ids) {
		PutVarint(out, id);
	}
	return out;
}

bool UnpackOrdered(std::string_view in, std::vector<uint32> &out, std::string &error)
{
	out.clear();
	while (!in.empty()) {
		uint64 v = 0;
		if (!GetVarint(in, v) || v > 0xFFFFFFFFull) {
			error = "a packed id list is cut short or out of range";
			return false;
		}
		out.push_back(static_cast<uint32>(v));
	}
	return true;
}

void PutVariables(Fields &f, uint32 tag, const std::map<std::string, std::string> &vars)
{
	if (vars.empty()) {
		return;
	}
	NestedList list;
	for (const auto &[name, value] : vars) {
		Fields e;
		e.Bytes(kTagNpcEntityVariableName, name);
		e.BytesIf(kTagNpcEntityVariableValue, value, "");
		list.Add(kKindNpcEntityVariable, e);
	}
	f.Nested(tag, list);
}

void PutSpells(Fields &f, uint32 tag, const std::vector<CompanionSpellRecord> &spells)
{
	if (spells.empty()) {
		return;
	}
	NestedList list;
	for (const auto &s : spells) {
		Fields e;
		e.VarintIf(kTagCompanionSpellIndex, s.index, 0);
		e.SintIf(kTagCompanionSpellSpellId, s.spell_id, 0);
		e.SintIf(kTagCompanionSpellRemainingMs, s.remaining_ms, 0);
		list.Add(kKindCompanionSpell, e);
	}
	f.Nested(tag, list);
}

// The core of a bot or a merc: the two kinds share the tag numbers 3-13 (schema.h).
void PutCompanionCore(Fields &f, const CompanionCore &c)
{
	static_assert(kTagBotEntityId == kTagMercEntityId && kTagBotEntityVariables == kTagMercEntityVariables,
		"bots and mercs share their core's tags");
	f.VarintIf(kTagBotEntityId, c.entity_id, 0);
	f.BytesIf(kTagBotName, c.name, "");
	f.FloatIf(kTagBotX, c.x, 0.0f);
	f.FloatIf(kTagBotY, c.y, 0.0f);
	f.FloatIf(kTagBotZ, c.z, 0.0f);
	f.FloatIf(kTagBotHeading, c.heading, 0.0f);
	f.SintIf(kTagBotHp, c.hp, 0);
	f.SintIf(kTagBotMana, c.mana, 0);
	f.SintIf(kTagBotEndurance, c.endurance, 0);
	f.VarintIf(kTagBotAppearance, c.appearance, 0);
	PutVariables(f, kTagBotEntityVariables, c.entity_variables);
}

// ---------------------------------------------------------------------------------------------------------------------
// Decoding helpers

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

bool GetCore(const FieldView &v, uint32 tag, NpcRecord &core, std::string &error)
{
	std::vector<FieldView::NestedRecord> list;
	if (!v.Nested(tag, list) || list.size() != 1 || list[0].kind != kKindNpc) {
		error = "the core is not one nested NPC record";
		return false;
	}
	return DecodeNpcFields(list[0].fields, core, error, 1);
}

bool GetTimer(const FieldView &v, uint32 tag, const TimerState &def, TimerState &out, std::string &error)
{
	return DecodeTimer(v, tag, def, out, error);
}

MobRef GetRef(const FieldView &v, uint32 tag_id, uint32 tag_uid, uint32 tag_char)
{
	MobRef r;
	r.entity_id    = static_cast<uint16>(v.U(tag_id));
	r.uid          = v.Fixed64(tag_uid);
	r.character_id = static_cast<uint32>(v.U(tag_char));
	return r;
}

bool WireOk(const FieldView &v, const char *what, std::string &error)
{
	if (v.wire_error()) {
		error = std::string("a ") + what + " field has the wrong wire type";
		return false;
	}
	return true;
}

bool GetVariables(const FieldView &v, uint32 tag, std::map<std::string, std::string> &out, std::string &error)
{
	out.clear();
	std::vector<FieldView> list;
	if (!NestedViews(v, tag, kKindNpcEntityVariable, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		const std::string name(e.Bytes(kTagNpcEntityVariableName));
		if (!out.emplace(name, std::string(e.Bytes(kTagNpcEntityVariableValue))).second) {
			error = "an entity variable is named twice";
			return false;
		}
		if (!WireOk(e, "entity variable", error)) {
			return false;
		}
	}
	return true;
}

bool GetSpells(const FieldView &v, uint32 tag, std::vector<CompanionSpellRecord> &out, std::string &error)
{
	out.clear();
	std::vector<FieldView> list;
	if (!NestedViews(v, tag, kKindCompanionSpell, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		CompanionSpellRecord s;
		s.index        = static_cast<uint32>(e.U(kTagCompanionSpellIndex));
		s.spell_id     = static_cast<int32>(e.S(kTagCompanionSpellSpellId));
		s.remaining_ms = static_cast<int32>(e.S(kTagCompanionSpellRemainingMs));
		if (!WireOk(e, "spell", error)) {
			return false;
		}
		if (!out.empty() && s.index <= out.back().index) {
			error = "spells out of order";
			return false;
		}
		out.push_back(s);
	}
	return true;
}

bool GetCompanionCore(const FieldView &v, CompanionCore &c, std::string &error)
{
	c.entity_id  = static_cast<uint16>(v.U(kTagBotEntityId));
	c.name       = std::string(v.Bytes(kTagBotName));
	c.x          = v.F(kTagBotX);
	c.y          = v.F(kTagBotY);
	c.z          = v.F(kTagBotZ);
	c.heading    = v.F(kTagBotHeading);
	c.hp         = v.S(kTagBotHp);
	c.mana       = v.S(kTagBotMana);
	c.endurance  = v.S(kTagBotEndurance);
	c.appearance = static_cast<uint32>(v.U(kTagBotAppearance));
	return GetVariables(v, kTagBotEntityVariables, c.entity_variables, error);
}

bool DecodePet(const FieldView &v, PetRecord &r, std::string &error)
{
	r = PetRecord{};
	if (!GetCore(v, kTagPetCore, r.core, error)) {
		return false;
	}
	r.owner       = GetRef(v, kTagPetOwnerEntityId, kTagPetOwnerUid, kTagPetOwnerCharacterId);
	const uint64 kind = v.U(kTagPetOwnerKind);
	if (kind > static_cast<uint64>(OwnerKind::kMerc)) {
		error = "an unknown owner kind";
		return false;
	}
	r.owner_kind         = static_cast<OwnerKind>(kind);
	r.pet_type           = static_cast<uint32>(v.U(kTagPetPetType, kPetTypeNone));
	r.pet_power          = static_cast<int32>(v.S(kTagPetPetPower));
	r.spell_id           = static_cast<int32>(v.S(kTagPetSpellId));
	r.pet_order          = static_cast<uint32>(v.U(kTagPetPetOrder));
	r.previous_pet_order = static_cast<uint32>(v.U(kTagPetPreviousPetOrder));
	r.taunting           = v.B(kTagPetTaunting);
	r.held               = v.B(kTagPetHeld);
	r.gheld              = v.B(kTagPetGHeld);
	r.nocast             = v.B(kTagPetNoCast);
	r.focused            = v.B(kTagPetFocused);
	r.pet_stop           = v.B(kTagPetPetStop);
	r.pet_regroup        = v.B(kTagPetPetRegroup);
	r.target_lock        = GetRef(v, kTagPetTargetLockEntityId, kTagPetTargetLockUid, kTagPetTargetLockCharacterId);
	return WireOk(v, "pet", error);
}

bool DecodeSwarmPet(const FieldView &v, SwarmPetRecord &r, std::string &error)
{
	r = SwarmPetRecord{};
	const SwarmPetRecord d;
	if (!GetCore(v, kTagSwarmPetCore, r.core, error) ||
		!GetTimer(v, kTagSwarmPetDuration, d.duration, r.duration, error) ||
		!GetTimer(v, kTagSwarmPetSwarmTimer, d.swarm_timer, r.swarm_timer, error)) {
		return false;
	}
	r.owner       = GetRef(v, kTagSwarmPetOwnerEntityId, kTagSwarmPetOwnerUid, kTagSwarmPetOwnerCharacterId);
	r.target      = GetRef(v, kTagSwarmPetTargetEntityId, kTagSwarmPetTargetUid, kTagSwarmPetTargetCharacterId);
	r.target_lock = GetRef(v, kTagSwarmPetTargetLockEntityId, kTagSwarmPetTargetLockUid,
		kTagSwarmPetTargetLockCharacterId);
	return WireOk(v, "swarm pet", error);
}

bool DecodeBot(const FieldView &v, BotRecord &r, std::string &error)
{
	r = BotRecord{};
	r.bot_id             = static_cast<uint32>(v.U(kTagBotBotId));
	r.owner_character_id = static_cast<uint32>(v.U(kTagBotOwnerCharacterId));
	if (!GetCompanionCore(v, r.core, error)) {
		return false;
	}
	r.guard     = v.B(kTagBotGuard);
	r.hold      = v.B(kTagBotHold);
	r.attack    = v.B(kTagBotAttack);
	r.pull      = v.B(kTagBotPull);
	r.pulling   = v.B(kTagBotPulling);
	r.returning = v.B(kTagBotReturning);
	r.pause_ai  = v.B(kTagBotPauseAi);
	std::vector<FieldView> list;
	if (!NestedViews(v, kTagBotTimers, kKindBotTimer, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		BotTimerRecord t;
		t.timer_id     = static_cast<uint32>(e.U(kTagBotTimerTimerId));
		t.remaining_ms = static_cast<int32>(e.S(kTagBotTimerRemainingMs));
		t.recast_ms    = static_cast<uint32>(e.U(kTagBotTimerRecastMs));
		t.is_spell     = e.B(kTagBotTimerIsSpell);
		t.is_disc      = e.B(kTagBotTimerIsDisc);
		t.spell_id     = static_cast<int32>(e.S(kTagBotTimerSpellId));
		t.is_item      = e.B(kTagBotTimerIsItem);
		t.item_id      = static_cast<uint32>(e.U(kTagBotTimerItemId));
		if (!WireOk(e, "bot timer", error)) {
			return false;
		}
		r.timers.push_back(t);
	}
	if (!GetSpells(v, kTagBotSpells, r.spells, error)) {
		return false;
	}
	if (r.bot_id == 0) {
		error = "a bot record without a bot id";
		return false;
	}
	return WireOk(v, "bot", error);
}

bool DecodeMerc(const FieldView &v, MercRecord &r, std::string &error)
{
	r = MercRecord{};
	r.merc_id            = static_cast<uint32>(v.U(kTagMercMercId));
	r.owner_character_id = static_cast<uint32>(v.U(kTagMercOwnerCharacterId));
	if (!GetCompanionCore(v, r.core, error) || !GetSpells(v, kTagMercSpells, r.spells, error)) {
		return false;
	}
	std::vector<FieldView> list;
	if (!NestedViews(v, kTagMercTimers, kKindMercTimer, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		MercTimerRecord t;
		t.timer_id     = static_cast<uint32>(e.U(kTagMercTimerTimerId));
		t.type         = static_cast<uint32>(e.U(kTagMercTimerType));
		t.spell_id     = static_cast<int32>(e.S(kTagMercTimerSpellId));
		t.remaining_ms = static_cast<int32>(e.S(kTagMercTimerRemainingMs));
		if (!WireOk(e, "merc timer", error)) {
			return false;
		}
		if (!r.timers.empty() && t.timer_id <= r.timers.back().timer_id) {
			error = "merc timers out of order";
			return false;
		}
		r.timers.push_back(t);
	}
	if (r.merc_id == 0) {
		error = "a merc record without a merc id";
		return false;
	}
	return WireOk(v, "merc", error);
}

bool DecodeHealRotation(const FieldView &v, HealRotationRecord &r, std::string &error)
{
	r = HealRotationRecord{};
	const HealRotationRecord d;
	if (!UnpackOrdered(v.Bytes(kTagHealRotationMembers), r.members, error) ||
		!UnpackOrdered(v.Bytes(kTagHealRotationCycle), r.cycle, error)) {
		return false;
	}
	std::vector<FieldView> list;
	if (!NestedViews(v, kTagHealRotationTargets, kKindHealRotationTarget, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		r.targets.push_back(GetRef(e, kTagHealRotationTargetEntityId, kTagHealRotationTargetUid,
			kTagHealRotationTargetCharacterId));
		if (!WireOk(e, "heal rotation target", error)) {
			return false;
		}
	}
	r.hot_target = GetRef(v, kTagHealRotationHotTargetEntityId, kTagHealRotationHotTargetUid,
		kTagHealRotationHotTargetCharacterId);
	r.interval_ms         = static_cast<uint32>(v.U(kTagHealRotationIntervalMs, d.interval_ms));
	r.fast_heals          = v.B(kTagHealRotationFastHeals, d.fast_heals);
	r.adaptive_targeting  = v.B(kTagHealRotationAdaptiveTargeting, d.adaptive_targeting);
	r.casting_override    = v.B(kTagHealRotationCastingOverride, d.casting_override);
	r.casting_target_poke = v.B(kTagHealRotationCastingTargetPoke, d.casting_target_poke);
	r.active_heal_target  = v.B(kTagHealRotationActiveHealTarget, d.active_heal_target);
	r.active              = v.B(kTagHealRotationActive, d.active);
	r.hot_active          = v.B(kTagHealRotationHotActive, d.hot_active);
	r.consumed            = v.B(kTagHealRotationConsumed, d.consumed);
	r.creation_age_ms     = static_cast<uint32>(v.U(kTagHealRotationCreationAgeMs));
	r.last_heal_age_ms    = static_cast<uint32>(v.U(kTagHealRotationLastHealAgeMs));
	r.next_cast_ms        = static_cast<int32>(v.S(kTagHealRotationNextCastMs));
	r.next_poke_ms        = static_cast<int32>(v.S(kTagHealRotationNextPokeMs));
	r.stats_begin_age_ms  = static_cast<uint32>(v.U(kTagHealRotationStatsBeginAgeMs));
	if (!NestedViews(v, kTagHealRotationRatios, kKindHealRotationRatio, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		HealRotationRatio a;
		a.armor_type = static_cast<uint32>(e.U(kTagHealRotationRatioArmorType));
		a.safe       = e.F(kTagHealRotationRatioSafe);
		a.critical   = e.F(kTagHealRotationRatioCritical);
		if (!WireOk(e, "heal rotation ratio", error)) {
			return false;
		}
		if (!r.ratios.empty() && a.armor_type <= r.ratios.back().armor_type) {
			error = "heal rotation ratios out of order";
			return false;
		}
		r.ratios.push_back(a);
	}
	if (r.members.empty()) {
		error = "a heal rotation without members";
		return false;
	}
	return WireOk(v, "heal rotation", error);
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Encoders

Fields EncodePet(const PetRecord &r)
{
	Fields f;
	PutCore(f, kTagPetCore, r.core);
	PutRef(f, kTagPetOwnerEntityId, kTagPetOwnerUid, kTagPetOwnerCharacterId, r.owner);
	f.VarintIf(kTagPetOwnerKind, static_cast<uint32>(r.owner_kind), 0);
	f.VarintIf(kTagPetPetType, r.pet_type, kPetTypeNone);
	f.SintIf(kTagPetPetPower, r.pet_power, 0);
	f.SintIf(kTagPetSpellId, r.spell_id, 0);
	f.VarintIf(kTagPetPetOrder, r.pet_order, 0);
	f.VarintIf(kTagPetPreviousPetOrder, r.previous_pet_order, 0);
	f.BoolIf(kTagPetTaunting, r.taunting, false);
	f.BoolIf(kTagPetHeld, r.held, false);
	f.BoolIf(kTagPetGHeld, r.gheld, false);
	f.BoolIf(kTagPetNoCast, r.nocast, false);
	f.BoolIf(kTagPetFocused, r.focused, false);
	f.BoolIf(kTagPetPetStop, r.pet_stop, false);
	f.BoolIf(kTagPetPetRegroup, r.pet_regroup, false);
	PutRef(f, kTagPetTargetLockEntityId, kTagPetTargetLockUid, kTagPetTargetLockCharacterId, r.target_lock);
	return f;
}

Fields EncodeSwarmPet(const SwarmPetRecord &r)
{
	const SwarmPetRecord d;
	Fields f;
	PutCore(f, kTagSwarmPetCore, r.core);
	PutRef(f, kTagSwarmPetOwnerEntityId, kTagSwarmPetOwnerUid, kTagSwarmPetOwnerCharacterId, r.owner);
	PutRef(f, kTagSwarmPetTargetEntityId, kTagSwarmPetTargetUid, kTagSwarmPetTargetCharacterId, r.target);
	PutTimer(f, kTagSwarmPetDuration, r.duration, d.duration);
	PutTimer(f, kTagSwarmPetSwarmTimer, r.swarm_timer, d.swarm_timer);
	PutRef(f, kTagSwarmPetTargetLockEntityId, kTagSwarmPetTargetLockUid, kTagSwarmPetTargetLockCharacterId,
		r.target_lock);
	return f;
}

Fields EncodeBot(const BotRecord &r)
{
	Fields f;
	f.VarintIf(kTagBotBotId, r.bot_id, 0);
	f.VarintIf(kTagBotOwnerCharacterId, r.owner_character_id, 0);
	PutCompanionCore(f, r.core);
	f.BoolIf(kTagBotGuard, r.guard, false);
	f.BoolIf(kTagBotHold, r.hold, false);
	f.BoolIf(kTagBotAttack, r.attack, false);
	f.BoolIf(kTagBotPull, r.pull, false);
	f.BoolIf(kTagBotPulling, r.pulling, false);
	f.BoolIf(kTagBotReturning, r.returning, false);
	f.BoolIf(kTagBotPauseAi, r.pause_ai, false);
	if (!r.timers.empty()) {
		NestedList list;
		for (const auto &t : r.timers) {
			Fields e;
			e.VarintIf(kTagBotTimerTimerId, t.timer_id, 0);
			e.SintIf(kTagBotTimerRemainingMs, t.remaining_ms, 0);
			e.VarintIf(kTagBotTimerRecastMs, t.recast_ms, 0);
			e.BoolIf(kTagBotTimerIsSpell, t.is_spell, false);
			e.BoolIf(kTagBotTimerIsDisc, t.is_disc, false);
			e.SintIf(kTagBotTimerSpellId, t.spell_id, 0);
			e.BoolIf(kTagBotTimerIsItem, t.is_item, false);
			e.VarintIf(kTagBotTimerItemId, t.item_id, 0);
			list.Add(kKindBotTimer, e);
		}
		f.Nested(kTagBotTimers, list);
	}
	PutSpells(f, kTagBotSpells, r.spells);
	return f;
}

Fields EncodeMerc(const MercRecord &r)
{
	Fields f;
	f.VarintIf(kTagMercMercId, r.merc_id, 0);
	f.VarintIf(kTagMercOwnerCharacterId, r.owner_character_id, 0);
	PutCompanionCore(f, r.core);
	PutSpells(f, kTagMercSpells, r.spells);
	if (!r.timers.empty()) {
		NestedList list;
		for (const auto &t : r.timers) {
			Fields e;
			e.VarintIf(kTagMercTimerTimerId, t.timer_id, 0);
			e.VarintIf(kTagMercTimerType, t.type, 0);
			e.SintIf(kTagMercTimerSpellId, t.spell_id, 0);
			e.SintIf(kTagMercTimerRemainingMs, t.remaining_ms, 0);
			list.Add(kKindMercTimer, e);
		}
		f.Nested(kTagMercTimers, list);
	}
	return f;
}

Fields EncodeHealRotation(const HealRotationRecord &r)
{
	const HealRotationRecord d;
	Fields f;
	f.BytesIf(kTagHealRotationMembers, PackOrdered(r.members), "");
	f.BytesIf(kTagHealRotationCycle, PackOrdered(r.cycle), "");
	if (!r.targets.empty()) {
		NestedList list;
		for (const auto &t : r.targets) {
			Fields e;
			PutRef(e, kTagHealRotationTargetEntityId, kTagHealRotationTargetUid, kTagHealRotationTargetCharacterId, t);
			list.Add(kKindHealRotationTarget, e);
		}
		f.Nested(kTagHealRotationTargets, list);
	}
	PutRef(f, kTagHealRotationHotTargetEntityId, kTagHealRotationHotTargetUid, kTagHealRotationHotTargetCharacterId,
		r.hot_target);
	f.VarintIf(kTagHealRotationIntervalMs, r.interval_ms, d.interval_ms);
	f.BoolIf(kTagHealRotationFastHeals, r.fast_heals, d.fast_heals);
	f.BoolIf(kTagHealRotationAdaptiveTargeting, r.adaptive_targeting, d.adaptive_targeting);
	f.BoolIf(kTagHealRotationCastingOverride, r.casting_override, d.casting_override);
	f.BoolIf(kTagHealRotationCastingTargetPoke, r.casting_target_poke, d.casting_target_poke);
	f.BoolIf(kTagHealRotationActiveHealTarget, r.active_heal_target, d.active_heal_target);
	f.BoolIf(kTagHealRotationActive, r.active, d.active);
	f.BoolIf(kTagHealRotationHotActive, r.hot_active, d.hot_active);
	f.BoolIf(kTagHealRotationConsumed, r.consumed, d.consumed);
	f.VarintIf(kTagHealRotationCreationAgeMs, r.creation_age_ms, 0);
	f.VarintIf(kTagHealRotationLastHealAgeMs, r.last_heal_age_ms, 0);
	f.SintIf(kTagHealRotationNextCastMs, r.next_cast_ms, 0);
	f.SintIf(kTagHealRotationNextPokeMs, r.next_poke_ms, 0);
	f.VarintIf(kTagHealRotationStatsBeginAgeMs, r.stats_begin_age_ms, 0);
	if (!r.ratios.empty()) {
		NestedList list;
		for (const auto &a : r.ratios) {
			Fields e;
			e.VarintIf(kTagHealRotationRatioArmorType, a.armor_type, 0);
			e.FloatIf(kTagHealRotationRatioSafe, a.safe, 0.0f);
			e.FloatIf(kTagHealRotationRatioCritical, a.critical, 0.0f);
			list.Add(kKindHealRotationRatio, e);
		}
		f.Nested(kTagHealRotationRatios, list);
	}
	return f;
}

void AddCompanions(StateBuilder &b, const CompanionState &s)
{
	for (const auto &[uid, r] : s.pets) {
		b.Add(kSectionNpcs, uid, kKindPet, EncodePet(r));
	}
	for (const auto &[uid, r] : s.swarm_pets) {
		b.Add(kSectionNpcs, uid, kKindSwarmPet, EncodeSwarmPet(r));
	}
	for (const auto &[uid, r] : s.bots) {
		b.Add(kSectionNpcs, uid, kKindBot, EncodeBot(r));
	}
	for (const auto &[uid, r] : s.mercs) {
		b.Add(kSectionNpcs, uid, kKindMerc, EncodeMerc(r));
	}
	for (const auto &[uid, r] : s.heal_rotations) {
		b.Add(kSectionNpcs, uid, kKindHealRotation, EncodeHealRotation(r));
	}
}

bool ReadCompanions(const Blob &blob, CompanionState &out, std::string &error)
{
	out = CompanionState{};
	std::set<uint32> bot_ids, merc_ids;
	for (const auto &section : blob.sections) {
		if (section.id != kSectionNpcs) {
			continue;
		}
		for (const auto &rec : section.records) {
			if (rec.op == kOpUidSet || rec.kind < kKindPet || rec.kind > kKindHealRotation) {
				continue;
			}
			const std::string where = "npcs uid " + std::to_string(rec.uid) + " kind " + std::to_string(rec.kind);
			if (rec.op != kOpUpsert) {
				error = "a full holds a remove in section npcs";
				return false;
			}
			FieldView v;
			std::string e;
			if (!v.Parse(rec.fields, e)) {
				error = where + ": " + e;
				return false;
			}
			bool ok = true;
			switch (rec.kind) {
				case kKindPet:
					ok = DecodePet(v, out.pets[rec.uid], e);
					break;
				case kKindSwarmPet:
					ok = DecodeSwarmPet(v, out.swarm_pets[rec.uid], e);
					break;
				case kKindBot:
					ok = DecodeBot(v, out.bots[rec.uid], e);
					if (ok && !bot_ids.insert(out.bots[rec.uid].bot_id).second) {
						ok = false;
						e  = "bot id " + std::to_string(out.bots[rec.uid].bot_id) + " twice";
					}
					break;
				case kKindMerc:
					ok = DecodeMerc(v, out.mercs[rec.uid], e);
					if (ok && !merc_ids.insert(out.mercs[rec.uid].merc_id).second) {
						ok = false;
						e  = "merc id " + std::to_string(out.mercs[rec.uid].merc_id) + " twice";
					}
					break;
				case kKindHealRotation:
					ok = DecodeHealRotation(v, out.heal_rotations[rec.uid], e);
					if (ok && rec.uid != HealRotationUid(out.heal_rotations[rec.uid].members.front())) {
						ok = false;
						e  = "the heal rotation's uid is not its first member's";
					}
					break;
				default:
					break;
			}
			if (!ok) {
				error = where + ": " + e;
				return false;
			}
		}
	}
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Pairing

CompanionMatch MatchCompanions(const std::vector<CompanionLive> &live, const CompanionState &state,
	const std::map<uint64, uint64> &owner_here)
{
	CompanionMatch m;
	std::vector<bool> taken(live.size(), false);
	std::set<uint64> paired;

	// The same uid and kind: a load of this boot's own state.
	std::map<uint64, size_t> by_uid;
	for (size_t i = 0; i < live.size(); ++i) {
		by_uid.emplace(live[i].uid, i);
	}
	auto by_uid_pass = [&](uint64 uid, uint32 kind) {
		auto it = by_uid.find(uid);
		if (it != by_uid.end() && !taken[it->second] && live[it->second].kind == kind) {
			taken[it->second] = true;
			paired.insert(uid);
			m.pairs.emplace_back(it->second, uid);
		}
	};
	for (const auto &[uid, r] : state.pets) {
		by_uid_pass(uid, kKindPet);
	}
	for (const auto &[uid, r] : state.swarm_pets) {
		by_uid_pass(uid, kKindSwarmPet);
	}

	// Pets by owner: the pet the record's owner has here, of the same side (a summoned pet of a player is not a charmed
	// NPC), each owner's once.
	for (const auto &[uid, r] : state.pets) {
		if (paired.count(uid)) {
			continue;
		}
		auto o = owner_here.find(uid);
		if (o == owner_here.end() || o->second == 0) {
			continue;
		}
		for (size_t i = 0; i < live.size(); ++i) {
			if (!taken[i] && live[i].kind == kKindPet && live[i].owner_uid == o->second &&
				live[i].player_side == r.player_side()) {
				taken[i] = true;
				paired.insert(uid);
				m.pairs.emplace_back(i, uid);
				break;
			}
		}
	}

	for (size_t i = 0; i < live.size(); ++i) {
		if (!taken[i]) {
			(live[i].player_side ? m.keep : m.remove).push_back(i);
		}
	}
	for (const auto &[uid, r] : state.pets) {
		if (!paired.count(uid)) {
			m.create.push_back(uid);
		}
	}
	for (const auto &[uid, r] : state.swarm_pets) {
		if (!paired.count(uid)) {
			m.create.push_back(uid);
		}
	}
	std::sort(m.create.begin(), m.create.end());
	std::sort(m.pairs.begin(), m.pairs.end(), [](const auto &a, const auto &b) { return a.second < b.second; });
	return m;
}

CarryClass ClassifyCarried(const CarryFacts &f)
{
	if (!f.usable || f.excluded || !f.type_data) {
		return CarryClass::kNone;
	}
	if (f.swarm_info || f.swarm_owner || f.owner) {
		return CarryClass::kCompanion;
	}
	if (f.pet || !f.npc_type_id) {
		return CarryClass::kNone;
	}
	return CarryClass::kNpc;
}

IdMatch MatchById(const std::vector<uint32> &live_ids, const std::map<uint64, uint32> &record_ids)
{
	IdMatch m;
	std::map<uint32, size_t> live;
	for (size_t i = 0; i < live_ids.size(); ++i) {
		live.emplace(live_ids[i], i);
	}
	std::set<size_t> used;
	for (const auto &[uid, id] : record_ids) {
		auto it = live.find(id);
		if (it == live.end() || used.count(it->second)) {
			m.missing.push_back(uid);
			continue;
		}
		used.insert(it->second);
		m.pairs.emplace_back(it->second, uid);
	}
	for (size_t i = 0; i < live_ids.size(); ++i) {
		if (!used.count(i)) {
			m.extra.push_back(i);
		}
	}
	return m;
}

} // namespace hs::zone_state
