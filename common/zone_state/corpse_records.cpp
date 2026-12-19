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
#include "common/zone_state/corpse_records.h"

#include <algorithm>
#include <set>

namespace hs::zone_state {

namespace {

// Every timer of these records is encoded against a disabled timer of period 0: their periods come from rules or
// content, so a reader with other rules must still read the same state (rule 4 only saves bytes).
const TimerState kNoTimer{};

void PutTimer(Fields &f, uint32 tag, const TimerState &t)
{
	const TimerState s = Settled(t);
	if (s == kNoTimer) {
		return;
	}
	NestedList list;
	list.Add(kKindTimer, EncodeTimer(s, kNoTimer));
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

MobRef GetRef(const FieldView &v, uint32 tag_id, uint32 tag_uid, uint32 tag_char)
{
	MobRef r;
	r.entity_id    = static_cast<uint16>(v.U(tag_id));
	r.uid          = v.Fixed64(tag_uid);
	r.character_id = static_cast<uint32>(v.U(tag_char));
	return r;
}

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

bool GetTimer(const FieldView &v, uint32 tag, TimerState &out, std::string &error)
{
	return DecodeTimer(v, tag, kNoTimer, out, error);
}

bool WireOk(const FieldView &v, const char *what, std::string &error)
{
	if (v.wire_error()) {
		error = std::string(what) + ": a field has the wrong wire type";
		return false;
	}
	return true;
}

} // namespace

// Public for hs_zone_effects (S5-12): kind 4 rows carry a corpse's loot with these tags.
Fields LootItemFields(const NpcLootItemRecord &i)
{
	Fields e;
	e.Varint(kTagNpcLootItemItemId, i.item_id)
		.VarintIf(kTagNpcLootItemCharges, i.charges, 0)
		.SintIf(kTagNpcLootItemEquipSlot, i.equip_slot, -1)
		.VarintIf(kTagNpcLootItemLootslot, i.lootslot, 0)
		.VarintIf(kTagNpcLootItemAug1, i.aug[0], 0)
		.VarintIf(kTagNpcLootItemAug2, i.aug[1], 0)
		.VarintIf(kTagNpcLootItemAug3, i.aug[2], 0)
		.VarintIf(kTagNpcLootItemAug4, i.aug[3], 0)
		.VarintIf(kTagNpcLootItemAug5, i.aug[4], 0)
		.VarintIf(kTagNpcLootItemAug6, i.aug[5], 0)
		.BoolIf(kTagNpcLootItemAttuned, i.attuned, false)
		.BytesIf(kTagNpcLootItemCustomData, i.custom_data, "")
		.VarintIf(kTagNpcLootItemOrnamentIcon, i.ornament_icon, 0)
		.VarintIf(kTagNpcLootItemOrnamentIdfile, i.ornament_idfile, 0)
		.VarintIf(kTagNpcLootItemOrnamentHeroModel, i.ornament_hero_model, 0)
		.VarintIf(kTagNpcLootItemTrivialMinLevel, i.trivial_min_level, 0)
		.VarintIf(kTagNpcLootItemTrivialMaxLevel, i.trivial_max_level, 0)
		.VarintIf(kTagNpcLootItemNpcMinLevel, i.npc_min_level, 0)
		.VarintIf(kTagNpcLootItemNpcMaxLevel, i.npc_max_level, 0)
		.VarintIf(kTagNpcLootItemLootdropId, i.lootdrop_id, 0);
	return e;
}

NpcLootItemRecord LootItemOf(const FieldView &e)
{
	NpcLootItemRecord i;
	i.item_id             = static_cast<uint32>(e.U(kTagNpcLootItemItemId));
	i.charges             = static_cast<uint16>(e.U(kTagNpcLootItemCharges));
	i.equip_slot          = static_cast<int16>(e.S(kTagNpcLootItemEquipSlot, -1));
	i.lootslot            = static_cast<uint16>(e.U(kTagNpcLootItemLootslot));
	i.aug[0]              = static_cast<uint32>(e.U(kTagNpcLootItemAug1));
	i.aug[1]              = static_cast<uint32>(e.U(kTagNpcLootItemAug2));
	i.aug[2]              = static_cast<uint32>(e.U(kTagNpcLootItemAug3));
	i.aug[3]              = static_cast<uint32>(e.U(kTagNpcLootItemAug4));
	i.aug[4]              = static_cast<uint32>(e.U(kTagNpcLootItemAug5));
	i.aug[5]              = static_cast<uint32>(e.U(kTagNpcLootItemAug6));
	i.attuned             = e.B(kTagNpcLootItemAttuned);
	i.custom_data         = std::string(e.Bytes(kTagNpcLootItemCustomData));
	i.ornament_icon       = static_cast<uint32>(e.U(kTagNpcLootItemOrnamentIcon));
	i.ornament_idfile     = static_cast<uint32>(e.U(kTagNpcLootItemOrnamentIdfile));
	i.ornament_hero_model = static_cast<uint32>(e.U(kTagNpcLootItemOrnamentHeroModel));
	i.trivial_min_level   = static_cast<uint16>(e.U(kTagNpcLootItemTrivialMinLevel));
	i.trivial_max_level   = static_cast<uint16>(e.U(kTagNpcLootItemTrivialMaxLevel));
	i.npc_min_level       = static_cast<uint16>(e.U(kTagNpcLootItemNpcMinLevel));
	i.npc_max_level       = static_cast<uint16>(e.U(kTagNpcLootItemNpcMaxLevel));
	i.lootdrop_id         = static_cast<uint32>(e.U(kTagNpcLootItemLootdropId));
	return i;
}

namespace {

} // namespace

std::string PackLooters(const LooterSlots &slots)
{
	size_t n = slots.size();
	while (n > 0 && slots[n - 1] == 0) {
		--n;
	}
	std::string out;
	for (size_t i = 0; i < n; ++i) {
		PutVarint(out, slots[i]);
	}
	return out;
}

bool UnpackLooters(std::string_view in, LooterSlots &out, std::string &error)
{
	out.clear();
	while (!in.empty()) {
		uint64 v = 0;
		if (!GetVarint(in, v) || v > 0xFFFFFFFFull) {
			error = "a looter list is cut short or out of range";
			return false;
		}
		if (out.size() >= kCorpseLooterSlots) {
			error = "a looter list holds more than " + std::to_string(kCorpseLooterSlots) + " slots";
			return false;
		}
		out.push_back(static_cast<uint32>(v));
	}
	if (!out.empty() && out.back() == 0) {
		error = "a looter list ends in an empty slot";
		return false;
	}
	return true;
}

bool IsShortLivedKind(uint32 kind)
{
	return kind == kKindBeacon || kind == kKindAura || kind == kKindEncounter;
}

// ---------------------------------------------------------------------------------------------------------------------
// Encoders

Fields EncodeNpcCorpse(const NpcCorpseRecord &r)
{
	Fields f;
	f.VarintIf(kTagNpcCorpseEntityId, r.entity_id, 0);
	f.VarintIf(kTagNpcCorpseNpcTypeId, r.npc_type_id, 0);
	if (r.npc_uid != 0) {
		f.Fixed64(kTagNpcCorpseNpcUid, r.npc_uid);
	}
	f.BytesIf(kTagNpcCorpseName, r.name, "");
	f.FloatIf(kTagNpcCorpseX, r.x, 0.0f);
	f.FloatIf(kTagNpcCorpseY, r.y, 0.0f);
	f.FloatIf(kTagNpcCorpseZ, r.z, 0.0f);
	f.FloatIf(kTagNpcCorpseHeading, r.heading, 0.0f);
	f.VarintIf(kTagNpcCorpseRace, r.race, 0);
	f.VarintIf(kTagNpcCorpseGender, r.gender, 0);
	f.VarintIf(kTagNpcCorpseClass, r.class_id, 0);
	f.VarintIf(kTagNpcCorpseDeity, r.deity, 0);
	f.VarintIf(kTagNpcCorpseLevel, r.level, 0);
	f.VarintIf(kTagNpcCorpseTexture, r.texture, 0);
	f.VarintIf(kTagNpcCorpseHelmTexture, r.helm_texture, 0);
	f.FloatIf(kTagNpcCorpseSize, r.size, 0.0f);
	f.VarintIf(kTagNpcCorpseUseModel, r.use_model, 0);
	if (!r.loot_items.empty()) {
		NestedList l;
		for (const auto &i : r.loot_items) {
			l.Add(kKindCorpseLootItem, LootItemFields(i));
		}
		f.Nested(kTagNpcCorpseLootItems, l);
	}
	f.VarintIf(kTagNpcCorpseCopper, r.copper, 0);
	f.VarintIf(kTagNpcCorpseSilver, r.silver, 0);
	f.VarintIf(kTagNpcCorpseGold, r.gold, 0);
	f.VarintIf(kTagNpcCorpsePlatinum, r.platinum, 0);
	PutTimer(f, kTagNpcCorpseDecayTimer, r.decay_timer);
	PutTimer(f, kTagNpcCorpseUnlockTimer, r.unlock_timer);
	f.BytesIf(kTagNpcCorpseLooters, PackLooters(r.looters), "");
	f.BoolIf(kTagNpcCorpseLocked, r.locked, false);
	f.SintIf(kTagNpcCorpsePlayerKillItem, r.player_kill_item, 0);
	PutRef(f, kTagNpcCorpseLooterEntityId, kTagNpcCorpseLooterUid, kTagNpcCorpseLooterCharacterId, r.looter);
	f.VarintIf(kTagNpcCorpseLootRequestType, r.loot_request_type, 0);
	if (!r.entity_variables.empty()) {
		NestedList l;
		for (const auto &[name, value] : r.entity_variables) {
			Fields e;
			e.Bytes(kTagNpcEntityVariableName, name).Bytes(kTagNpcEntityVariableValue, value);
			l.Add(kKindCorpseEntityVariable, e);
		}
		f.Nested(kTagNpcCorpseEntityVariables, l);
	}
	return f;
}

Fields EncodePlayerCorpse(const PlayerCorpseRecord &r)
{
	Fields f;
	f.VarintIf(kTagPlayerCorpseEntityId, r.entity_id, 0);
	f.VarintIf(kTagPlayerCorpseCorpseDbId, r.corpse_db_id, 0);
	f.VarintIf(kTagPlayerCorpseCharacterId, r.character_id, 0);
	PutTimer(f, kTagPlayerCorpseDecayTimer, r.decay_timer);
	PutTimer(f, kTagPlayerCorpseRezTimer, r.rez_timer);
	PutTimer(f, kTagPlayerCorpseGraveyardTimer, r.graveyard_timer);
	PutTimer(f, kTagPlayerCorpseUnlockTimer, r.unlock_timer);
	f.BytesIf(kTagPlayerCorpseLooters, PackLooters(r.looters), "");
	f.BoolIf(kTagPlayerCorpseLocked, r.locked, false);
	PutRef(f, kTagPlayerCorpseLooterEntityId, kTagPlayerCorpseLooterUid, kTagPlayerCorpseLooterCharacterId, r.looter);
	f.VarintIf(kTagPlayerCorpseLootRequestType, r.loot_request_type, 0);
	f.BoolIf(kTagPlayerCorpseRezzed, r.rezzed, false);
	f.VarintIf(kTagPlayerCorpseRemainingRezMs, r.remaining_rez_ms, 0);
	f.BoolIf(kTagPlayerCorpseOwnerOnline, r.owner_online, false);
	f.VarintIf(kTagPlayerCorpseConsentGroupId, r.consent_group_id, 0);
	f.VarintIf(kTagPlayerCorpseConsentRaidId, r.consent_raid_id, 0);
	f.VarintIf(kTagPlayerCorpseConsentGuildId, r.consent_guild_id, 0);
	if (!r.consent_names.empty()) {
		NestedList l;
		for (const auto &n : r.consent_names) {
			Fields e;
			e.Bytes(kTagCorpseConsentName, n);
			l.Add(kKindCorpseConsent, e);
		}
		f.Nested(kTagPlayerCorpseConsentNames, l);
	}
	return f;
}

Fields EncodeBeacon(const BeaconRecord &r)
{
	Fields f;
	f.VarintIf(kTagBeaconEntityId, r.entity_id, 0);
	f.FloatIf(kTagBeaconX, r.x, 0.0f);
	f.FloatIf(kTagBeaconY, r.y, 0.0f);
	f.FloatIf(kTagBeaconZ, r.z, 0.0f);
	f.FloatIf(kTagBeaconHeading, r.heading, 0.0f);
	PutTimer(f, kTagBeaconRemoveTimer, r.remove_timer);
	f.SintIf(kTagBeaconSpellId, r.spell_id, kBeaconNoSpell);
	f.SintIf(kTagBeaconResistAdjust, r.resist_adjust, 0);
	f.SintIf(kTagBeaconIterations, r.iterations, 0);
	PutTimer(f, kTagBeaconSpellTimer, r.spell_timer);
	f.SintIf(kTagBeaconMaxTargets, r.max_targets, kBeaconMaxTargets);
	PutRef(f, kTagBeaconCasterEntityId, kTagBeaconCasterUid, kTagBeaconCasterCharacterId, r.caster);
	return f;
}

Fields EncodeAura(const AuraStateRecord &r)
{
	Fields f;
	f.VarintIf(kTagAuraEntityId, r.entity_id, 0);
	f.SintIf(kTagAuraAuraSpellId, r.aura_spell_id, 0);
	f.SintIf(kTagAuraSpellId, r.spell_id, 0);
	PutRef(f, kTagAuraOwnerEntityId, kTagAuraOwnerUid, kTagAuraOwnerCharacterId, r.owner);
	f.BoolIf(kTagAuraTrap, r.trap, false);
	f.FloatIf(kTagAuraX, r.x, 0.0f);
	f.FloatIf(kTagAuraY, r.y, 0.0f);
	f.FloatIf(kTagAuraZ, r.z, 0.0f);
	f.FloatIf(kTagAuraHeading, r.heading, 0.0f);
	PutTimer(f, kTagAuraRemoveTimer, r.remove_timer);
	PutTimer(f, kTagAuraCastTimer, r.cast_timer);
	if (!r.casted_on.empty()) {
		NestedList l;
		for (const auto &m : r.casted_on) {
			Fields e;
			PutRef(e, kTagAuraCastedOnEntityId, kTagAuraCastedOnUid, kTagAuraCastedOnCharacterId, m);
			l.Add(kKindAuraCastedOn, e);
		}
		f.Nested(kTagAuraCastedOn, l);
	}
	f.BytesIf(kTagAuraName, r.name, "");
	f.SintIf(kTagAuraIcon, r.icon, 0);
	return f;
}

Fields EncodeEncounter(const EncounterRecord &r)
{
	Fields f;
	f.VarintIf(kTagEncounterEntityId, r.entity_id, 0);
	f.BytesIf(kTagEncounterName, r.name, "");
	return f;
}

void AddShortLived(StateBuilder &builder, const ShortLivedState &state)
{
	builder.Touch(kSectionCorpses);
	builder.Touch(kSectionTraps); // written at minor 2 (schema.h): it speaks for beacons, auras and encounters
	for (const auto &[uid, r] : state.npc_corpses) {
		builder.Add(kSectionCorpses, uid, kKindNpcCorpse, EncodeNpcCorpse(r));
	}
	for (const auto &[uid, r] : state.player_corpses) {
		builder.Add(kSectionCorpses, uid, kKindPlayerCorpse, EncodePlayerCorpse(r));
	}
	for (const auto &[uid, r] : state.beacons) {
		builder.Add(kSectionTraps, uid, kKindBeacon, EncodeBeacon(r));
	}
	for (const auto &[uid, r] : state.auras) {
		builder.Add(kSectionTraps, uid, kKindAura, EncodeAura(r));
	}
	for (const auto &[uid, r] : state.encounters) {
		builder.Add(kSectionTraps, uid, kKindEncounter, EncodeEncounter(r));
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Decoders

namespace {

bool DecodeNpcCorpse(const FieldView &v, NpcCorpseRecord &r, std::string &error)
{
	r.entity_id    = static_cast<uint16>(v.U(kTagNpcCorpseEntityId));
	r.npc_type_id  = static_cast<uint32>(v.U(kTagNpcCorpseNpcTypeId));
	r.npc_uid      = v.Fixed64(kTagNpcCorpseNpcUid);
	r.name         = std::string(v.Bytes(kTagNpcCorpseName));
	r.x            = v.F(kTagNpcCorpseX);
	r.y            = v.F(kTagNpcCorpseY);
	r.z            = v.F(kTagNpcCorpseZ);
	r.heading      = v.F(kTagNpcCorpseHeading);
	r.race         = static_cast<uint32>(v.U(kTagNpcCorpseRace));
	r.gender       = static_cast<uint32>(v.U(kTagNpcCorpseGender));
	r.class_id     = static_cast<uint32>(v.U(kTagNpcCorpseClass));
	r.deity        = static_cast<uint32>(v.U(kTagNpcCorpseDeity));
	r.level        = static_cast<uint32>(v.U(kTagNpcCorpseLevel));
	r.texture      = static_cast<uint32>(v.U(kTagNpcCorpseTexture));
	r.helm_texture = static_cast<uint32>(v.U(kTagNpcCorpseHelmTexture));
	r.size         = v.F(kTagNpcCorpseSize);
	r.use_model    = static_cast<uint32>(v.U(kTagNpcCorpseUseModel));
	std::vector<FieldView> list;
	if (!NestedViews(v, kTagNpcCorpseLootItems, kKindCorpseLootItem, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		r.loot_items.push_back(LootItemOf(e));
		if (!WireOk(e, "a corpse's loot item", error)) {
			return false;
		}
	}
	r.copper   = static_cast<uint32>(v.U(kTagNpcCorpseCopper));
	r.silver   = static_cast<uint32>(v.U(kTagNpcCorpseSilver));
	r.gold     = static_cast<uint32>(v.U(kTagNpcCorpseGold));
	r.platinum = static_cast<uint32>(v.U(kTagNpcCorpsePlatinum));
	if (!GetTimer(v, kTagNpcCorpseDecayTimer, r.decay_timer, error) ||
		!GetTimer(v, kTagNpcCorpseUnlockTimer, r.unlock_timer, error) ||
		!UnpackLooters(v.Bytes(kTagNpcCorpseLooters), r.looters, error)) {
		return false;
	}
	r.locked            = v.B(kTagNpcCorpseLocked);
	r.player_kill_item  = static_cast<int32>(v.S(kTagNpcCorpsePlayerKillItem));
	r.looter            = GetRef(v, kTagNpcCorpseLooterEntityId, kTagNpcCorpseLooterUid, kTagNpcCorpseLooterCharacterId);
	r.loot_request_type = static_cast<uint32>(v.U(kTagNpcCorpseLootRequestType));
	if (!NestedViews(v, kTagNpcCorpseEntityVariables, kKindCorpseEntityVariable, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		const std::string name(e.Bytes(kTagNpcEntityVariableName));
		if (!r.entity_variables.emplace(name, std::string(e.Bytes(kTagNpcEntityVariableValue))).second) {
			error = "a corpse's entity variable " + name + " twice";
			return false;
		}
		if (!WireOk(e, "a corpse's entity variable", error)) {
			return false;
		}
	}
	return WireOk(v, "an NPC corpse", error);
}

bool DecodePlayerCorpse(const FieldView &v, PlayerCorpseRecord &r, std::string &error)
{
	r.entity_id    = static_cast<uint16>(v.U(kTagPlayerCorpseEntityId));
	r.corpse_db_id = static_cast<uint32>(v.U(kTagPlayerCorpseCorpseDbId));
	r.character_id = static_cast<uint32>(v.U(kTagPlayerCorpseCharacterId));
	if (!GetTimer(v, kTagPlayerCorpseDecayTimer, r.decay_timer, error) ||
		!GetTimer(v, kTagPlayerCorpseRezTimer, r.rez_timer, error) ||
		!GetTimer(v, kTagPlayerCorpseGraveyardTimer, r.graveyard_timer, error) ||
		!GetTimer(v, kTagPlayerCorpseUnlockTimer, r.unlock_timer, error) ||
		!UnpackLooters(v.Bytes(kTagPlayerCorpseLooters), r.looters, error)) {
		return false;
	}
	r.locked            = v.B(kTagPlayerCorpseLocked);
	r.looter            = GetRef(v, kTagPlayerCorpseLooterEntityId, kTagPlayerCorpseLooterUid,
		kTagPlayerCorpseLooterCharacterId);
	r.loot_request_type = static_cast<uint32>(v.U(kTagPlayerCorpseLootRequestType));
	r.rezzed            = v.B(kTagPlayerCorpseRezzed);
	r.remaining_rez_ms  = static_cast<uint32>(v.U(kTagPlayerCorpseRemainingRezMs));
	r.owner_online      = v.B(kTagPlayerCorpseOwnerOnline);
	r.consent_group_id  = static_cast<uint32>(v.U(kTagPlayerCorpseConsentGroupId));
	r.consent_raid_id   = static_cast<uint32>(v.U(kTagPlayerCorpseConsentRaidId));
	r.consent_guild_id  = static_cast<uint32>(v.U(kTagPlayerCorpseConsentGuildId));
	std::vector<FieldView> list;
	if (!NestedViews(v, kTagPlayerCorpseConsentNames, kKindCorpseConsent, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		r.consent_names.emplace_back(e.Bytes(kTagCorpseConsentName));
		if (!WireOk(e, "a corpse's consent", error)) {
			return false;
		}
	}
	if (r.corpse_db_id == 0) {
		error = "a player corpse without its corpse DB id";
		return false;
	}
	return WireOk(v, "a player corpse", error);
}

bool DecodeBeacon(const FieldView &v, BeaconRecord &r, std::string &error)
{
	r.entity_id     = static_cast<uint16>(v.U(kTagBeaconEntityId));
	r.x             = v.F(kTagBeaconX);
	r.y             = v.F(kTagBeaconY);
	r.z             = v.F(kTagBeaconZ);
	r.heading       = v.F(kTagBeaconHeading);
	r.spell_id      = static_cast<int32>(v.S(kTagBeaconSpellId, kBeaconNoSpell));
	r.resist_adjust = static_cast<int32>(v.S(kTagBeaconResistAdjust));
	r.iterations    = static_cast<int32>(v.S(kTagBeaconIterations));
	r.max_targets   = static_cast<int32>(v.S(kTagBeaconMaxTargets, kBeaconMaxTargets));
	r.caster        = GetRef(v, kTagBeaconCasterEntityId, kTagBeaconCasterUid, kTagBeaconCasterCharacterId);
	if (!GetTimer(v, kTagBeaconRemoveTimer, r.remove_timer, error) ||
		!GetTimer(v, kTagBeaconSpellTimer, r.spell_timer, error)) {
		return false;
	}
	return WireOk(v, "a beacon", error);
}

bool DecodeAura(const FieldView &v, AuraStateRecord &r, std::string &error)
{
	r.entity_id     = static_cast<uint16>(v.U(kTagAuraEntityId));
	r.aura_spell_id = static_cast<int32>(v.S(kTagAuraAuraSpellId));
	r.spell_id      = static_cast<int32>(v.S(kTagAuraSpellId));
	r.owner         = GetRef(v, kTagAuraOwnerEntityId, kTagAuraOwnerUid, kTagAuraOwnerCharacterId);
	r.trap          = v.B(kTagAuraTrap);
	r.x             = v.F(kTagAuraX);
	r.y             = v.F(kTagAuraY);
	r.z             = v.F(kTagAuraZ);
	r.heading       = v.F(kTagAuraHeading);
	if (!GetTimer(v, kTagAuraRemoveTimer, r.remove_timer, error) ||
		!GetTimer(v, kTagAuraCastTimer, r.cast_timer, error)) {
		return false;
	}
	std::vector<FieldView> list;
	if (!NestedViews(v, kTagAuraCastedOn, kKindAuraCastedOn, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		r.casted_on.push_back(GetRef(e, kTagAuraCastedOnEntityId, kTagAuraCastedOnUid, kTagAuraCastedOnCharacterId));
		if (!WireOk(e, "an aura's target", error)) {
			return false;
		}
	}
	r.name = std::string(v.Bytes(kTagAuraName));
	r.icon = static_cast<int32>(v.S(kTagAuraIcon));
	if (r.owner.empty()) {
		error = "an aura without its owner";
		return false;
	}
	return WireOk(v, "an aura", error);
}

bool DecodeEncounter(const FieldView &v, EncounterRecord &r, std::string &error)
{
	r.entity_id = static_cast<uint16>(v.U(kTagEncounterEntityId));
	r.name      = std::string(v.Bytes(kTagEncounterName));
	if (r.name.empty()) {
		error = "an encounter without a name";
		return false;
	}
	return WireOk(v, "an encounter", error);
}

} // namespace

bool ReadShortLived(const Blob &blob, ShortLivedState &out, std::vector<std::string> &skipped, std::string &error)
{
	out = ShortLivedState{};
	for (const auto &section : blob.sections) {
		if (section.id == kSectionCorpses) {
			out.has_corpses = true;
		} else if (section.id == kSectionTraps) {
			out.has_short_lived = section.minor >= kTrapsMinorShortLived;
		} else {
			continue;
		}
		for (const auto &rec : section.records) {
			if (rec.op == kOpUidSet) {
				continue;
			}
			const std::string where = SectionName(section.id) + " uid " + std::to_string(rec.uid);
			if (section.id == kSectionTraps && !IsShortLivedKind(rec.kind)) {
				continue; // ReadZoneLevel's
			}
			if (rec.op != kOpUpsert) {
				error = "a full holds a remove in section " + SectionName(section.id);
				return false;
			}
			if (section.id == kSectionCorpses && rec.kind != kKindNpcCorpse && rec.kind != kKindPlayerCorpse) {
				skipped.push_back(where + " kind " + std::to_string(rec.kind));
				continue;
			}
			FieldView v;
			std::string e;
			if (!v.Parse(rec.fields, e)) {
				error = where + ": " + e;
				return false;
			}
			bool ok    = false;
			bool fresh = true;
			if (section.id == kSectionCorpses && rec.kind == kKindNpcCorpse) {
				NpcCorpseRecord r;
				ok    = DecodeNpcCorpse(v, r, e);
				fresh = !out.player_corpses.count(rec.uid) && out.npc_corpses.emplace(rec.uid, std::move(r)).second;
			} else if (section.id == kSectionCorpses) {
				PlayerCorpseRecord r;
				ok    = DecodePlayerCorpse(v, r, e);
				fresh = !out.npc_corpses.count(rec.uid) && out.player_corpses.emplace(rec.uid, std::move(r)).second;
			} else if (rec.kind == kKindBeacon) {
				BeaconRecord r;
				ok    = DecodeBeacon(v, r, e);
				fresh = out.beacons.emplace(rec.uid, std::move(r)).second;
			} else if (rec.kind == kKindAura) {
				AuraStateRecord r;
				ok    = DecodeAura(v, r, e);
				fresh = out.auras.emplace(rec.uid, std::move(r)).second;
			} else {
				EncounterRecord r;
				ok    = DecodeEncounter(v, r, e);
				fresh = out.encounters.emplace(rec.uid, std::move(r)).second;
			}
			if (!ok || !fresh) {
				error = where + ": " + (ok ? std::string("in the section twice") : e);
				return false;
			}
		}
	}
	// One record per player corpse: two would put the one live corpse under two ids.
	std::set<uint32> db_ids;
	for (const auto &[uid, r] : out.player_corpses) {
		if (!db_ids.insert(r.corpse_db_id).second) {
			error = SectionName(kSectionCorpses) + " uid " + std::to_string(uid) + ": player corpse " +
				std::to_string(r.corpse_db_id) + " twice";
			return false;
		}
	}
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Pairing

ShortLivedPairing PairShortLived(const std::vector<ShortLivedLive> &live, const std::vector<ShortLivedSaved> &saved)
{
	ShortLivedPairing out;
	std::vector<bool> live_taken(live.size(), false);
	std::vector<bool> saved_taken(saved.size(), false);

	// The same uid.
	std::map<uint64, size_t> saved_by_uid;
	for (size_t j = 0; j < saved.size(); ++j) {
		saved_by_uid.emplace(saved[j].uid, j);
	}
	for (size_t i = 0; i < live.size(); ++i) {
		if (live[i].uid == 0) {
			continue;
		}
		auto it = saved_by_uid.find(live[i].uid);
		if (it != saved_by_uid.end() && !saved_taken[it->second]) {
			live_taken[i]          = true;
			saved_taken[it->second] = true;
			out.pairs.emplace_back(i, saved[it->second].uid);
		}
	}

	// The same key, in entity id order on both sides.
	std::map<std::string, std::vector<size_t>> live_by_key, saved_by_key;
	for (size_t i = 0; i < live.size(); ++i) {
		if (!live_taken[i] && !live[i].key.empty()) {
			live_by_key[live[i].key].push_back(i);
		}
	}
	for (size_t j = 0; j < saved.size(); ++j) {
		if (!saved_taken[j] && !saved[j].key.empty()) {
			saved_by_key[saved[j].key].push_back(j);
		}
	}
	for (auto &[key, li] : live_by_key) {
		auto sit = saved_by_key.find(key);
		if (sit == saved_by_key.end()) {
			continue;
		}
		auto &sj = sit->second;
		std::sort(li.begin(), li.end(), [&](size_t a, size_t b) {
			return live[a].entity_id != live[b].entity_id ? live[a].entity_id < live[b].entity_id : a < b;
		});
		std::sort(sj.begin(), sj.end(), [&](size_t a, size_t b) {
			return saved[a].entity_id != saved[b].entity_id ? saved[a].entity_id < saved[b].entity_id :
				saved[a].uid < saved[b].uid;
		});
		for (size_t k = 0; k < li.size() && k < sj.size(); ++k) {
			live_taken[li[k]]  = true;
			saved_taken[sj[k]] = true;
			out.pairs.emplace_back(li[k], saved[sj[k]].uid);
		}
	}

	std::sort(out.pairs.begin(), out.pairs.end());
	for (size_t i = 0; i < live.size(); ++i) {
		if (!live_taken[i]) {
			out.remove.push_back(i);
		}
	}
	for (size_t j = 0; j < saved.size(); ++j) {
		if (!saved_taken[j]) {
			out.create.push_back(saved[j].uid);
		}
	}
	std::sort(out.create.begin(), out.create.end());
	return out;
}

std::string NpcCorpseKey(uint32 npc_type_id, const std::string &name)
{
	return std::to_string(npc_type_id) + "|" + name;
}

std::string BeaconKey(int32 spell_id)
{
	return std::to_string(spell_id);
}

std::string AuraKey(uint16 owner_entity_id, int32 aura_spell_id)
{
	if (owner_entity_id == 0) {
		return {}; // no owner here: pairs by uid only
	}
	return std::to_string(owner_entity_id) + "|" + std::to_string(aura_spell_id);
}

std::string EncounterKey(const std::string &name)
{
	return name;
}

} // namespace hs::zone_state
