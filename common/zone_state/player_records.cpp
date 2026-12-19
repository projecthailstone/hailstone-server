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
#include "common/zone_state/player_records.h"

#include <algorithm>

namespace hs::zone_state {

namespace {

void PutRef(Fields &f, uint32 tag_id, uint32 tag_uid, uint32 tag_char, const MobRef &r)
{
	f.VarintIf(tag_id, r.entity_id, 0);
	if (r.uid != 0) {
		f.Fixed64(tag_uid, r.uid);
	}
	if (tag_char != 0) {
		f.VarintIf(tag_char, r.character_id, 0);
	}
}

MobRef GetRef(const FieldView &v, uint32 tag_id, uint32 tag_uid, uint32 tag_char)
{
	MobRef r;
	r.entity_id = static_cast<uint16>(v.U(tag_id));
	r.uid       = v.Fixed64(tag_uid);
	if (tag_char != 0) {
		r.character_id = static_cast<uint32>(v.U(tag_char));
	}
	return r;
}

// A timer always written (its record says it is carried); its fields against a disabled 0 ms timer.
void PutTimerAlways(Fields &f, uint32 tag, const TimerState &t)
{
	NestedList list;
	list.Add(kKindTimer, EncodeTimer(t, DisabledTimer(0)));
	f.Nested(tag, list);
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

bool WireOk(const FieldView &v, const char *what, std::string &error)
{
	if (v.wire_error()) {
		error = std::string("a ") + what + " field has the wrong wire type";
		return false;
	}
	return true;
}

std::string Str(std::string_view s) { return std::string(s); }

bool DecodePlayer(const FieldView &v, PlayerRecord &r, std::string &error)
{
	r = PlayerRecord{};
	r.character_id = static_cast<uint32>(v.U(kTagPlayerCharacterId));
	r.account_id   = static_cast<uint32>(v.U(kTagPlayerAccountId));
	r.entity_id    = static_cast<uint16>(v.U(kTagPlayerEntityId));
	r.name         = Str(v.Bytes(kTagPlayerName));
	r.x            = v.F(kTagPlayerX);
	r.y            = v.F(kTagPlayerY);
	r.z            = v.F(kTagPlayerZ);
	r.heading      = v.F(kTagPlayerHeading);
	r.hp           = v.S(kTagPlayerHp);
	r.mana         = v.S(kTagPlayerMana);
	r.endurance    = v.S(kTagPlayerEndurance);
	r.appearance   = static_cast<uint32>(v.U(kTagPlayerAppearance));
	r.afk          = v.B(kTagPlayerAfk);
	r.manual_afk   = v.B(kTagPlayerManualAfk);
	r.lfg          = v.B(kTagPlayerLfg);
	r.target       = GetRef(v, kTagPlayerTargetEntityId, kTagPlayerTargetUid, kTagPlayerTargetCharacterId);
	r.auto_attack  = v.B(kTagPlayerAutoAttack);
	r.auto_fire    = v.B(kTagPlayerAutoFire);
	r.feigned      = v.B(kTagPlayerFeigned);
	r.merchant     = GetRef(v, kTagPlayerMerchantEntityId, kTagPlayerMerchantUid, 0);
	r.looting      = GetRef(v, kTagPlayerLootingEntityId, kTagPlayerLootingUid, 0);
	r.rez_xp            = static_cast<int32>(v.S(kTagPlayerRezXp));
	r.rez_corpse_db_id  = static_cast<uint32>(v.U(kTagPlayerRezCorpseDbId));
	r.rez_spell_id      = static_cast<int32>(v.S(kTagPlayerRezSpellId));
	r.rez_corpse_name   = Str(v.Bytes(kTagPlayerRezCorpseName));
	r.translocate_pending     = v.B(kTagPlayerTranslocatePending);
	r.translocate_time        = v.S(kTagPlayerTranslocateTime);
	r.translocate_zone_id     = static_cast<uint32>(v.U(kTagPlayerTranslocateZoneId));
	r.translocate_instance_id = static_cast<uint32>(v.U(kTagPlayerTranslocateInstanceId));
	r.translocate_x           = v.F(kTagPlayerTranslocateX);
	r.translocate_y           = v.F(kTagPlayerTranslocateY);
	r.translocate_z           = v.F(kTagPlayerTranslocateZ);
	r.translocate_heading     = v.F(kTagPlayerTranslocateHeading);
	r.translocate_spell_id    = static_cast<int32>(v.S(kTagPlayerTranslocateSpellId));
	r.sacrifice_pending       = v.B(kTagPlayerSacrificePending);
	r.sacrifice_caster        = GetRef(v, kTagPlayerSacrificeCasterEntityId, kTagPlayerSacrificeCasterUid,
		kTagPlayerSacrificeCasterCharacterId);
	r.duel_target     = GetRef(v, kTagPlayerDuelTargetEntityId, kTagPlayerDuelTargetUid, kTagPlayerDuelTargetCharacterId);
	r.duel_challenger = GetRef(v, kTagPlayerDuelChallengerEntityId, kTagPlayerDuelChallengerUid,
		kTagPlayerDuelChallengerCharacterId);
	r.duel_accepted   = v.B(kTagPlayerDuelAccepted);
	r.guild_invitation = v.B(kTagPlayerGuildInvitation);
	r.summon_zone_id   = static_cast<uint32>(v.U(kTagPlayerSummonZoneId));
	r.summon_x         = v.F(kTagPlayerSummonX);
	r.summon_y         = v.F(kTagPlayerSummonY);
	r.summon_z         = v.F(kTagPlayerSummonZ);
	r.summon_heading   = v.F(kTagPlayerSummonHeading);
	r.summon_ignore_restrictions = static_cast<uint32>(v.U(kTagPlayerSummonIgnoreRestrictions));
	r.zone_mode        = static_cast<uint32>(v.U(kTagPlayerZoneMode, kZoneModeIdle));
	r.hs_protocol      = static_cast<uint32>(v.U(kTagPlayerHsProtocol));
	r.hs_caps          = static_cast<uint32>(v.U(kTagPlayerHsCaps));
	r.hs_content       = static_cast<uint32>(v.U(kTagPlayerHsContent));
	r.hs_zoning        = v.B(kTagPlayerHsZoning);
	r.tellsoff         = v.B(kTagPlayerTellsoff);
	r.pvp_prompt_pending = v.B(kTagPlayerPvpPromptPending);
	r.pvp_prompt_age_ms  = static_cast<uint32>(v.U(kTagPlayerPvpPromptAgeMs));
	r.pet              = GetRef(v, kTagPlayerPetEntityId, kTagPlayerPetUid, 0);
	r.gm               = v.B(kTagPlayerGm);
	r.tradeskill_object_entity_id = static_cast<uint16>(v.U(kTagPlayerTradeskillObjectEntityId));
	r.save_seq         = v.U(kTagPlayerSaveSeq);
	r.seqs_known       = v.B(kTagPlayerSeqsKnown);

	std::vector<FieldView> list;
	if (!NestedViews(v, kTagPlayerTimers, kKindPlayerTimer, list, error)) {
		return false;
	}
	uint32 last = 0;
	for (const auto &e : list) {
		PlayerTimerRecord t;
		t.id = static_cast<uint32>(e.U(kTagPlayerTimerId));
		if (t.id == 0 || t.id <= last) {
			error = "player timers out of order or with id 0";
			return false;
		}
		last = t.id;
		if (!DecodeTimer(e, kTagPlayerTimerTimer, DisabledTimer(0), t.timer, error) || !WireOk(e, "player timer", error)) {
			return false;
		}
		r.timers.push_back(t);
	}
	if (!NestedViews(v, kTagPlayerItemTimers, kKindPlayerItemTimer, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		PlayerItemTimerRecord t;
		t.slot   = static_cast<int32>(e.S(kTagPlayerItemTimerSlot));
		t.serial = static_cast<int32>(e.S(kTagPlayerItemTimerSerial));
		t.item_id = static_cast<uint32>(e.U(kTagPlayerItemTimerItemId));
		t.name   = Str(e.Bytes(kTagPlayerItemTimerName));
		if (!DecodeTimer(e, kTagPlayerItemTimerTimer, DisabledTimer(0), t.timer, error) ||
			!WireOk(e, "player item timer", error)) {
			return false;
		}
		r.item_timers.push_back(std::move(t));
	}
	if (r.character_id == 0) {
		error = "a player record without a character id";
		return false;
	}
	return WireOk(v, "player", error);
}

bool DecodePlayerFull(const FieldView &v, PlayerFullRecord &r, std::string &error)
{
	r = PlayerFullRecord{};
	r.character_id = static_cast<uint32>(v.U(kTagPlayerFullCharacterId));
	r.unit_seq     = v.U(kTagPlayerFullUnitSeq);
	r.save_seq     = v.U(kTagPlayerFullSaveSeq);
	r.seqs_known   = v.B(kTagPlayerFullSeqsKnown);
	r.layout       = v.Fixed64(kTagPlayerFullLayout);
	r.profile      = Str(v.Bytes(kTagPlayerFullProfile));
	r.extended     = Str(v.Bytes(kTagPlayerFullExtended));
	std::vector<FieldView> list;
	if (!NestedViews(v, kTagPlayerFullInventory, kKindPlayerFullItem, list, error)) {
		return false;
	}
	bool first = true;
	int32 last = 0;
	for (const auto &e : list) {
		PlayerFullItemRecord i;
		i.slot = static_cast<int32>(e.S(kTagPlayerFullItemSlot));
		i.item = Str(e.Bytes(kTagPlayerFullItemItem));
		if (!first && i.slot <= last) {
			error = "player_full inventory out of slot order";
			return false;
		}
		first = false;
		last  = i.slot;
		if (!WireOk(e, "player_full item", error)) {
			return false;
		}
		r.inventory.push_back(std::move(i));
	}
	if (r.character_id == 0) {
		error = "a player_full record without a character id";
		return false;
	}
	return WireOk(v, "player_full", error);
}

bool DecodeGroup(const FieldView &v, GroupRecord &r, std::string &error)
{
	r = GroupRecord{};
	r.group_id  = static_cast<uint32>(v.U(kTagGroupGroupId));
	r.leader    = Str(v.Bytes(kTagGroupLeader));
	r.main_tank = Str(v.Bytes(kTagGroupMainTank));
	r.assist    = Str(v.Bytes(kTagGroupAssist));
	r.puller    = Str(v.Bytes(kTagGroupPuller));
	std::vector<FieldView> list;
	if (!NestedViews(v, kTagGroupMembers, kKindGroupMember, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		GroupMemberRecord m;
		m.name         = Str(e.Bytes(kTagGroupMemberName));
		m.character_id = static_cast<uint32>(e.U(kTagGroupMemberCharacterId));
		m.kind         = static_cast<MemberKind>(e.U(kTagGroupMemberKind));
		m.here         = e.B(kTagGroupMemberHere);
		if (!WireOk(e, "group member", error)) {
			return false;
		}
		r.members.push_back(std::move(m));
	}
	if (r.group_id == 0) {
		error = "a group record without a group id";
		return false;
	}
	return WireOk(v, "group", error);
}

bool DecodeRaid(const FieldView &v, RaidRecord &r, std::string &error)
{
	r = RaidRecord{};
	r.raid_id = static_cast<uint32>(v.U(kTagRaidRaidId));
	r.leader  = Str(v.Bytes(kTagRaidLeader));
	std::vector<FieldView> list;
	if (!NestedViews(v, kTagRaidMembers, kKindRaidMember, list, error)) {
		return false;
	}
	const RaidMemberRecord d;
	for (const auto &e : list) {
		RaidMemberRecord m;
		m.name         = Str(e.Bytes(kTagRaidMemberName));
		m.character_id = static_cast<uint32>(e.U(kTagRaidMemberCharacterId));
		m.group_number = static_cast<uint32>(e.U(kTagRaidMemberGroupNumber, d.group_number));
		m.group_leader = e.B(kTagRaidMemberGroupLeader);
		m.raid_leader  = e.B(kTagRaidMemberRaidLeader);
		m.kind         = static_cast<MemberKind>(e.U(kTagRaidMemberKind));
		m.here         = e.B(kTagRaidMemberHere);
		if (!WireOk(e, "raid member", error)) {
			return false;
		}
		r.members.push_back(std::move(m));
	}
	if (r.raid_id == 0) {
		error = "a raid record without a raid id";
		return false;
	}
	return WireOk(v, "raid", error);
}

void PutCoin(Fields &f, uint32 tag_pp, const TradeCoin &c)
{
	f.VarintIf(tag_pp, c.pp, 0);
	f.VarintIf(tag_pp + 1, c.gp, 0);
	f.VarintIf(tag_pp + 2, c.sp, 0);
	f.VarintIf(tag_pp + 3, c.cp, 0);
}

TradeCoin GetCoin(const FieldView &v, uint32 tag_pp)
{
	TradeCoin c;
	c.pp = static_cast<uint32>(v.U(tag_pp));
	c.gp = static_cast<uint32>(v.U(tag_pp + 1));
	c.sp = static_cast<uint32>(v.U(tag_pp + 2));
	c.cp = static_cast<uint32>(v.U(tag_pp + 3));
	return c;
}

static_assert(kTagTradeAGp == kTagTradeAPp + 1 && kTagTradeACp == kTagTradeAPp + 3, "trade coin tags in a row");
static_assert(kTagTradeBGp == kTagTradeBPp + 1 && kTagTradeBCp == kTagTradeBPp + 3, "trade coin tags in a row");

bool DecodeTrade(const FieldView &v, TradeRecord &r, std::string &error)
{
	r = TradeRecord{};
	r.a_character_id = static_cast<uint32>(v.U(kTagTradeACharacterId));
	r.b_character_id = static_cast<uint32>(v.U(kTagTradeBCharacterId));
	r.a_state        = static_cast<TradeSide>(v.U(kTagTradeAState, static_cast<uint32>(TradeSide::kTrading)));
	r.b_state        = static_cast<TradeSide>(v.U(kTagTradeBState, static_cast<uint32>(TradeSide::kTrading)));
	r.a_coin         = GetCoin(v, kTagTradeAPp);
	r.b_coin         = GetCoin(v, kTagTradeBPp);
	if (r.a_character_id == 0 || r.b_character_id == 0 || r.a_character_id >= r.b_character_id) {
		error = "a trade's characters are not two, the lower first";
		return false;
	}
	if (static_cast<uint32>(r.a_state) > 3 || static_cast<uint32>(r.b_state) > 3) {
		error = "a trade state out of range";
		return false;
	}
	return WireOk(v, "trade", error);
}

} // namespace

const char *LoadKindName(LoadKind k)
{
	switch (k) {
		case LoadKind::kInPlace:  return "in place";
		case LoadKind::kMove:     return "move";
		case LoadKind::kTakeover: return "takeover";
	}
	return "?";
}

const char *PlayerTimerName(uint32 id)
{
	switch (id) {
		case kPlayerTimerCamp:              return "camp_timer";
		case kPlayerTimerConsumeFood:       return "consume_food_timer";
		case kPlayerTimerTribute:           return "tribute_timer";
		case kPlayerTimerRest:              return "rest_timer";
		case kPlayerTimerAnonToggle:        return "anon_toggle_timer";
		case kPlayerTimerAfkToggle:         return "afk_toggle_timer";
		case kPlayerTimerHelmToggle:        return "helm_toggle_timer";
		case kPlayerTimerFishing:           return "fishing_timer";
		case kPlayerTimerDead:              return "dead_timer";
		case kPlayerTimerRespawnFromHover:  return "RespawnFromHoverTimer";
		case kPlayerTimerPickLock:          return "pick_lock_timer";
		case kPlayerTimerCharmUpdate:       return "charm_update_timer";
		case kPlayerTimerCharmClassAttacks: return "charm_class_attacks_timer";
		case kPlayerTimerCharmCast:         return "charm_cast_timer";
		case kPlayerTimerDynamicZoneRemoval: return "dynamiczone_removal_timer";
		case kPlayerTimerConsentThrottle:   return "consent_throttle_timer";
		case kPlayerTimerBandolierThrottle: return "bandolier_throttle_timer";
		case kPlayerTimerTaskRequest:       return "task_request_timer";
		case kPlayerTimerTrophy:            return "m_trophy_timer";
		case kPlayerTimerPowerSource:       return "m_power_source_timer";
		case kPlayerTimerItemQuest:         return "ItemQuestTimer";
		case kPlayerTimerGlobalChatLimiter: return "GlobalChatLimiterTimer";
		case kPlayerTimerKarmaUpdate:       return "KarmaUpdateTimer";
		case kPlayerTimerBotCamp:           return "bot_camp_timer";
		default:                            return nullptr;
	}
}

uint64 PlayerFullLayout(size_t profile_size, size_t extended_size)
{
	return (uint64(1) << 48) | (uint64(profile_size & 0xFFFFFF) << 24) | uint64(extended_size & 0xFFFFFF);
}

const char *FullCopyUseName(FullCopyUse u)
{
	switch (u) {
		case FullCopyUse::kUse:        return "use the carried copy";
		case FullCopyUse::kNoSeqs:     return "load from the DB (sequences not known)";
		case FullCopyUse::kSeqsDiffer: return "load from the DB (the lease's sequences moved on)";
		case FullCopyUse::kLayout:     return "load from the DB (another profile layout)";
		case FullCopyUse::kEmpty:      return "load from the DB (no profile in the copy)";
	}
	return "?";
}

FullCopyUse UseCarriedCopy(const PlayerFullRecord &c, const LeaseSeqs &lease, uint64 layout_here)
{
	if (c.profile.empty()) {
		return FullCopyUse::kEmpty;
	}
	if (c.layout != layout_here) {
		return FullCopyUse::kLayout;
	}
	if (!c.seqs_known || !lease.known) {
		return FullCopyUse::kNoSeqs;
	}
	if (c.unit_seq != lease.unit_seq || c.save_seq != lease.save_seq) {
		return FullCopyUse::kSeqsDiffer;
	}
	return FullCopyUse::kUse;
}

// ---------------------------------------------------------------------------------------------------------------------
// Encoders

Fields EncodePlayer(const PlayerRecord &r)
{
	Fields f;
	f.VarintIf(kTagPlayerCharacterId, r.character_id, 0);
	f.VarintIf(kTagPlayerAccountId, r.account_id, 0);
	f.VarintIf(kTagPlayerEntityId, r.entity_id, 0);
	f.BytesIf(kTagPlayerName, r.name, "");
	f.FloatIf(kTagPlayerX, r.x, 0.0f);
	f.FloatIf(kTagPlayerY, r.y, 0.0f);
	f.FloatIf(kTagPlayerZ, r.z, 0.0f);
	f.FloatIf(kTagPlayerHeading, r.heading, 0.0f);
	f.SintIf(kTagPlayerHp, r.hp, 0);
	f.SintIf(kTagPlayerMana, r.mana, 0);
	f.SintIf(kTagPlayerEndurance, r.endurance, 0);
	f.VarintIf(kTagPlayerAppearance, r.appearance, 0);
	f.BoolIf(kTagPlayerAfk, r.afk, false);
	f.BoolIf(kTagPlayerManualAfk, r.manual_afk, false);
	f.BoolIf(kTagPlayerLfg, r.lfg, false);
	PutRef(f, kTagPlayerTargetEntityId, kTagPlayerTargetUid, kTagPlayerTargetCharacterId, r.target);
	f.BoolIf(kTagPlayerAutoAttack, r.auto_attack, false);
	f.BoolIf(kTagPlayerAutoFire, r.auto_fire, false);
	f.BoolIf(kTagPlayerFeigned, r.feigned, false);
	PutRef(f, kTagPlayerMerchantEntityId, kTagPlayerMerchantUid, 0, r.merchant);
	PutRef(f, kTagPlayerLootingEntityId, kTagPlayerLootingUid, 0, r.looting);
	f.SintIf(kTagPlayerRezXp, r.rez_xp, 0);
	f.VarintIf(kTagPlayerRezCorpseDbId, r.rez_corpse_db_id, 0);
	f.SintIf(kTagPlayerRezSpellId, r.rez_spell_id, 0);
	f.BytesIf(kTagPlayerRezCorpseName, r.rez_corpse_name, "");
	f.BoolIf(kTagPlayerTranslocatePending, r.translocate_pending, false);
	f.SintIf(kTagPlayerTranslocateTime, r.translocate_time, 0);
	f.VarintIf(kTagPlayerTranslocateZoneId, r.translocate_zone_id, 0);
	f.VarintIf(kTagPlayerTranslocateInstanceId, r.translocate_instance_id, 0);
	f.FloatIf(kTagPlayerTranslocateX, r.translocate_x, 0.0f);
	f.FloatIf(kTagPlayerTranslocateY, r.translocate_y, 0.0f);
	f.FloatIf(kTagPlayerTranslocateZ, r.translocate_z, 0.0f);
	f.FloatIf(kTagPlayerTranslocateHeading, r.translocate_heading, 0.0f);
	f.SintIf(kTagPlayerTranslocateSpellId, r.translocate_spell_id, 0);
	f.BoolIf(kTagPlayerSacrificePending, r.sacrifice_pending, false);
	PutRef(f, kTagPlayerSacrificeCasterEntityId, kTagPlayerSacrificeCasterUid, kTagPlayerSacrificeCasterCharacterId,
		r.sacrifice_caster);
	PutRef(f, kTagPlayerDuelTargetEntityId, kTagPlayerDuelTargetUid, kTagPlayerDuelTargetCharacterId, r.duel_target);
	PutRef(f, kTagPlayerDuelChallengerEntityId, kTagPlayerDuelChallengerUid, kTagPlayerDuelChallengerCharacterId,
		r.duel_challenger);
	f.BoolIf(kTagPlayerDuelAccepted, r.duel_accepted, false);
	f.BoolIf(kTagPlayerGuildInvitation, r.guild_invitation, false);
	f.VarintIf(kTagPlayerSummonZoneId, r.summon_zone_id, 0);
	f.FloatIf(kTagPlayerSummonX, r.summon_x, 0.0f);
	f.FloatIf(kTagPlayerSummonY, r.summon_y, 0.0f);
	f.FloatIf(kTagPlayerSummonZ, r.summon_z, 0.0f);
	f.FloatIf(kTagPlayerSummonHeading, r.summon_heading, 0.0f);
	f.VarintIf(kTagPlayerSummonIgnoreRestrictions, r.summon_ignore_restrictions, 0);
	f.VarintIf(kTagPlayerZoneMode, r.zone_mode, kZoneModeIdle);
	f.VarintIf(kTagPlayerHsProtocol, r.hs_protocol, 0);
	f.VarintIf(kTagPlayerHsCaps, r.hs_caps, 0);
	f.VarintIf(kTagPlayerHsContent, r.hs_content, 0);
	f.BoolIf(kTagPlayerHsZoning, r.hs_zoning, false);
	f.BoolIf(kTagPlayerTellsoff, r.tellsoff, false);
	f.BoolIf(kTagPlayerPvpPromptPending, r.pvp_prompt_pending, false);
	f.VarintIf(kTagPlayerPvpPromptAgeMs, r.pvp_prompt_age_ms, 0);
	if (!r.timers.empty()) {
		NestedList list;
		for (const auto &t : r.timers) {
			Fields e;
			e.VarintIf(kTagPlayerTimerId, t.id, 0);
			PutTimerAlways(e, kTagPlayerTimerTimer, t.timer);
			list.Add(kKindPlayerTimer, e);
		}
		f.Nested(kTagPlayerTimers, list);
	}
	if (!r.item_timers.empty()) {
		NestedList list;
		for (const auto &t : r.item_timers) {
			Fields e;
			e.SintIf(kTagPlayerItemTimerSlot, t.slot, 0);
			e.SintIf(kTagPlayerItemTimerSerial, t.serial, 0);
			e.BytesIf(kTagPlayerItemTimerName, t.name, "");
			PutTimerAlways(e, kTagPlayerItemTimerTimer, t.timer);
			e.VarintIf(kTagPlayerItemTimerItemId, t.item_id, 0);
			list.Add(kKindPlayerItemTimer, e);
		}
		f.Nested(kTagPlayerItemTimers, list);
	}
	PutRef(f, kTagPlayerPetEntityId, kTagPlayerPetUid, 0, r.pet);
	f.BoolIf(kTagPlayerGm, r.gm, false);
	f.VarintIf(kTagPlayerTradeskillObjectEntityId, r.tradeskill_object_entity_id, 0);
	f.VarintIf(kTagPlayerSaveSeq, r.save_seq, 0);
	f.BoolIf(kTagPlayerSeqsKnown, r.seqs_known, false);
	return f;
}

Fields EncodePlayerFull(const PlayerFullRecord &r)
{
	Fields f;
	f.VarintIf(kTagPlayerFullCharacterId, r.character_id, 0);
	f.VarintIf(kTagPlayerFullUnitSeq, r.unit_seq, 0);
	f.VarintIf(kTagPlayerFullSaveSeq, r.save_seq, 0);
	f.BoolIf(kTagPlayerFullSeqsKnown, r.seqs_known, false);
	if (r.layout != 0) {
		f.Fixed64(kTagPlayerFullLayout, r.layout);
	}
	f.BytesIf(kTagPlayerFullProfile, r.profile, "");
	f.BytesIf(kTagPlayerFullExtended, r.extended, "");
	if (!r.inventory.empty()) {
		NestedList list;
		for (const auto &i : r.inventory) {
			Fields e;
			e.SintIf(kTagPlayerFullItemSlot, i.slot, 0);
			e.BytesIf(kTagPlayerFullItemItem, i.item, "");
			list.Add(kKindPlayerFullItem, e);
		}
		f.Nested(kTagPlayerFullInventory, list);
	}
	return f;
}

Fields EncodeSession(const SessionRecord &r)
{
	Fields f;
	f.VarintIf(kTagSessionCharacterId, r.character_id, 0);
	f.BytesIf(kTagSessionBlob, r.blob, "");
	return f;
}

Fields EncodeGroup(const GroupRecord &r)
{
	Fields f;
	f.VarintIf(kTagGroupGroupId, r.group_id, 0);
	f.BytesIf(kTagGroupLeader, r.leader, "");
	if (!r.members.empty()) {
		NestedList list;
		for (const auto &m : r.members) {
			Fields e;
			e.BytesIf(kTagGroupMemberName, m.name, "");
			e.VarintIf(kTagGroupMemberCharacterId, m.character_id, 0);
			e.VarintIf(kTagGroupMemberKind, static_cast<uint32>(m.kind), 0);
			e.BoolIf(kTagGroupMemberHere, m.here, false);
			list.Add(kKindGroupMember, e);
		}
		f.Nested(kTagGroupMembers, list);
	}
	f.BytesIf(kTagGroupMainTank, r.main_tank, "");
	f.BytesIf(kTagGroupAssist, r.assist, "");
	f.BytesIf(kTagGroupPuller, r.puller, "");
	return f;
}

Fields EncodeRaid(const RaidRecord &r)
{
	const RaidMemberRecord d;
	Fields f;
	f.VarintIf(kTagRaidRaidId, r.raid_id, 0);
	f.BytesIf(kTagRaidLeader, r.leader, "");
	if (!r.members.empty()) {
		NestedList list;
		for (const auto &m : r.members) {
			Fields e;
			e.BytesIf(kTagRaidMemberName, m.name, "");
			e.VarintIf(kTagRaidMemberCharacterId, m.character_id, 0);
			e.VarintIf(kTagRaidMemberGroupNumber, m.group_number, d.group_number);
			e.BoolIf(kTagRaidMemberGroupLeader, m.group_leader, false);
			e.BoolIf(kTagRaidMemberRaidLeader, m.raid_leader, false);
			e.VarintIf(kTagRaidMemberKind, static_cast<uint32>(m.kind), 0);
			e.BoolIf(kTagRaidMemberHere, m.here, false);
			list.Add(kKindRaidMember, e);
		}
		f.Nested(kTagRaidMembers, list);
	}
	return f;
}

Fields EncodeTrade(const TradeRecord &r)
{
	Fields f;
	f.VarintIf(kTagTradeACharacterId, r.a_character_id, 0);
	f.VarintIf(kTagTradeBCharacterId, r.b_character_id, 0);
	f.VarintIf(kTagTradeAState, static_cast<uint32>(r.a_state), static_cast<uint32>(TradeSide::kTrading));
	f.VarintIf(kTagTradeBState, static_cast<uint32>(r.b_state), static_cast<uint32>(TradeSide::kTrading));
	PutCoin(f, kTagTradeAPp, r.a_coin);
	PutCoin(f, kTagTradeBPp, r.b_coin);
	return f;
}

void AddPlayers(StateBuilder &b, const PlayerState &s)
{
	b.Touch(kSectionPlayers);
	b.Touch(kSectionSessions);
	b.Touch(kSectionGroups);
	b.Touch(kSectionTrades);
	for (const auto &[uid, r] : s.players) {
		b.Add(kSectionPlayers, uid, kKindPlayer, EncodePlayer(r));
	}
	for (const auto &[uid, r] : s.full) {
		b.Add(kSectionPlayerFull, uid, kKindPlayerFull, EncodePlayerFull(r));
	}
	for (const auto &[uid, r] : s.sessions) {
		b.Add(kSectionSessions, uid, kKindSession, EncodeSession(r));
	}
	for (const auto &[uid, r] : s.groups) {
		b.Add(kSectionGroups, uid, kKindGroup, EncodeGroup(r));
	}
	for (const auto &[uid, r] : s.raids) {
		b.Add(kSectionGroups, uid, kKindRaid, EncodeRaid(r));
	}
	for (const auto &[uid, r] : s.trades) {
		b.Add(kSectionTrades, uid, kKindTrade, EncodeTrade(r));
	}
}

bool ReadPlayers(const Blob &blob, PlayerState &out, std::vector<std::string> &skipped, std::string &error)
{
	out = PlayerState{};
	std::set<uint32> characters;
	for (const auto &section : blob.sections) {
		if (section.id < kSectionPlayers || section.id > kSectionTrades) {
			continue;
		}
		if (section.id == kSectionPlayers) {
			out.has_players = true;
		}
		for (const auto &rec : section.records) {
			if (rec.op == kOpUidSet) {
				continue;
			}
			const std::string where = SectionName(section.id) + " uid " + std::to_string(rec.uid) + " kind " +
				std::to_string(rec.kind);
			if (rec.op != kOpUpsert) {
				error = "a full holds a remove in section " + SectionName(section.id);
				return false;
			}
			FieldView v;
			std::string e;
			if (!v.Parse(rec.fields, e)) {
				error = where + ": " + e;
				return false;
			}
			bool ok = true;
			bool known = true;
			switch (section.id) {
				case kSectionPlayers:
					if (rec.kind != kKindPlayer) {
						known = false;
						break;
					}
					ok = DecodePlayer(v, out.players[rec.uid], e);
					if (ok && !characters.insert(out.players[rec.uid].character_id).second) {
						ok = false;
						e  = "character " + std::to_string(out.players[rec.uid].character_id) + " twice";
					}
					break;
				case kSectionPlayerFull:
					if (rec.kind != kKindPlayerFull) {
						known = false;
						break;
					}
					ok = DecodePlayerFull(v, out.full[rec.uid], e);
					break;
				case kSectionSessions:
					if (rec.kind != kKindSession) {
						known = false;
						break;
					}
					out.sessions[rec.uid].character_id = static_cast<uint32>(v.U(kTagSessionCharacterId));
					out.sessions[rec.uid].blob         = Str(v.Bytes(kTagSessionBlob));
					ok = WireOk(v, "session", e);
					break;
				case kSectionGroups:
					if (rec.kind == kKindGroup) {
						ok = DecodeGroup(v, out.groups[rec.uid], e);
						if (ok && rec.uid != GroupUid(out.groups[rec.uid].group_id)) {
							ok = false;
							e  = "a group's uid is not its group id's";
						}
					} else if (rec.kind == kKindRaid) {
						ok = DecodeRaid(v, out.raids[rec.uid], e);
						if (ok && rec.uid != RaidUid(out.raids[rec.uid].raid_id)) {
							ok = false;
							e  = "a raid's uid is not its raid id's";
						}
					} else {
						known = false;
					}
					break;
				case kSectionTrades:
					if (rec.kind != kKindTrade) {
						known = false;
						break;
					}
					ok = DecodeTrade(v, out.trades[rec.uid], e);
					if (ok && rec.uid != TradeUid(out.trades[rec.uid].a_character_id, out.trades[rec.uid].b_character_id)) {
						ok = false;
						e  = "a trade's uid is not its lower character id's";
					}
					break;
				default:
					break;
			}
			if (!known) {
				skipped.push_back(where);
				continue;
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
// Rules

PlayerRecord OffersAfterLoad(LoadKind kind, const PlayerRecord &in, std::vector<std::string> &cancelled)
{
	PlayerRecord r = in;
	if (kind != LoadKind::kTakeover) {
		return r;
	}
	if (r.translocate_pending) {
		cancelled.push_back("translocate offer");
	}
	r.translocate_pending     = false;
	r.translocate_time        = 0;
	r.translocate_zone_id     = 0;
	r.translocate_instance_id = 0;
	r.translocate_x = r.translocate_y = r.translocate_z = r.translocate_heading = 0.0f;
	r.translocate_spell_id    = 0;
	if (r.sacrifice_pending) {
		cancelled.push_back("sacrifice offer");
	}
	r.sacrifice_pending = false;
	r.sacrifice_caster  = MobRef{};
	if (!r.duel_accepted && (!r.duel_target.empty() || !r.duel_challenger.empty())) {
		cancelled.push_back("duel challenge");
		r.duel_target     = MobRef{};
		r.duel_challenger = MobRef{};
	}
	if (r.guild_invitation) {
		cancelled.push_back("guild invitation");
	}
	r.guild_invitation = false;
	if (r.summon_zone_id != 0) {
		cancelled.push_back("zone summon");
		r.zone_mode = kZoneModeIdle;
	}
	r.summon_zone_id = 0;
	r.summon_x = r.summon_y = r.summon_z = r.summon_heading = 0.0f;
	r.summon_ignore_restrictions = 0;
	return r;
}

const char *TakeoverRecordUseName(TakeoverRecordUse u)
{
	switch (u) {
		case TakeoverRecordUse::kUse:        return "copy (save_seq equal)";
		case TakeoverRecordUse::kNoSeqs:     return "DB (the copy's save_seq is not known)";
		case TakeoverRecordUse::kNoLease:    return "DB (no held lease)";
		case TakeoverRecordUse::kSeqsDiffer: return "DB (save_seq differs)";
	}
	return "?";
}

TakeoverRecordUse TakeoverUsesRecord(const PlayerRecord &r, std::optional<uint64> lease_save_seq)
{
	if (!r.seqs_known) {
		return TakeoverRecordUse::kNoSeqs;
	}
	if (!lease_save_seq) {
		return TakeoverRecordUse::kNoLease;
	}
	return r.save_seq == *lease_save_seq ? TakeoverRecordUse::kUse : TakeoverRecordUse::kSeqsDiffer;
}

bool TradeAfterLoad(LoadKind kind, const TradeRecord &in, TradeRecord &out)
{
	if (kind == LoadKind::kTakeover) {
		out = TradeRecord{};
		return false;
	}
	out = in;
	out.a_state = TradeSide::kTrading;
	out.b_state = TradeSide::kTrading;
	return true;
}

std::map<uint32, HeldPlayer> PlanHeld(const PlayerState &players, const CompanionState &companions,
	const NpcCombatState &combat, const std::set<uint32> &here)
{
	std::map<uint32, HeldPlayer> out;
	auto held = [&](uint32 cid) -> HeldPlayer & {
		HeldPlayer &h = out[cid];
		h.character_id = cid;
		return h;
	};
	for (const auto &[uid, r] : players.players) {
		if (here.count(r.character_id)) {
			continue;
		}
		HeldPlayer &h = held(r.character_id);
		h.uid    = uid;
		h.player = r;
		if (auto it = players.sessions.find(uid); it != players.sessions.end()) {
			h.session = it->second;
		}
		if (auto it = players.full.find(uid); it != players.full.end()) {
			h.full = it->second;
		}
	}
	std::map<uint64, uint32> bot_owner; // bot uid -> its owner's character id (held owners only)
	for (const auto &[uid, b] : companions.bots) {
		if (b.owner_character_id == 0 || here.count(b.owner_character_id)) {
			continue;
		}
		held(b.owner_character_id).companions.bots[uid] = b;
		bot_owner[uid] = b.owner_character_id;
	}
	for (const auto &[uid, m] : companions.mercs) {
		if (m.owner_character_id == 0 || here.count(m.owner_character_id)) {
			continue;
		}
		held(m.owner_character_id).companions.mercs[uid] = m;
	}
	for (const auto &[uid, p] : companions.pets) {
		if (!p.player_side()) {
			continue;
		}
		uint32 cid = 0;
		if (p.owner_kind == OwnerKind::kClient) {
			cid = p.owner.character_id;
		} else if (p.owner_kind == OwnerKind::kBot) {
			auto it = bot_owner.find(p.owner.uid);
			cid = it == bot_owner.end() ? 0 : it->second;
		}
		if (cid == 0 || here.count(cid)) {
			continue;
		}
		held(cid).companions.pets[uid] = p;
	}
	// Each held player's combat records: its own buffs (section 6 under its uid) and its companions'.
	for (auto &[cid, h] : out) {
		std::set<uint64> uids;
		if (h.uid != 0) {
			uids.insert(h.uid);
		}
		for (const auto &[uid, b] : h.companions.bots) {
			uids.insert(uid);
		}
		for (const auto &[uid, m] : h.companions.mercs) {
			uids.insert(uid);
		}
		for (const auto &[uid, p] : h.companions.pets) {
			uids.insert(uid);
		}
		h.combat.has_buffs = combat.has_buffs;
		h.combat.has_hate  = combat.has_hate;
		h.combat.has_ai    = combat.has_ai;
		for (uint64 uid : uids) {
			if (auto it = combat.buffs.find(uid); it != combat.buffs.end()) {
				h.combat.buffs[uid] = it->second;
				for (const auto &b : it->second.buffs) {
					if (b.retired_hash != 0) {
						if (auto r = combat.retired.find(b.retired_hash); r != combat.retired.end()) {
							h.combat.retired[b.retired_hash] = r->second;
						}
					}
				}
			}
			if (auto it = combat.hate.find(uid); it != combat.hate.end()) {
				h.combat.hate[uid] = it->second;
			}
			if (auto it = combat.ai.find(uid); it != combat.ai.end()) {
				h.combat.ai[uid] = it->second;
			}
		}
		for (const auto &[tuid, t] : players.trades) {
			if (t.a_character_id == cid || t.b_character_id == cid) {
				h.trades.insert(tuid);
			}
		}
	}
	return out;
}

const char *ZoneInDropsHold(bool login_from_world, uint32 last_save_unix, uint32 hold_started_unix)
{
	if (!login_from_world) {
		return "it came from another zone";
	}
	if (last_save_unix >= hold_started_unix) {
		return "its character was saved after the hold began";
	}
	return nullptr;
}

const char *MoveZoneInDropsHold(uint32 last_save_unix, uint32 hold_started_unix)
{
	if (last_save_unix > hold_started_unix) {
		return "its character was saved after the hold began";
	}
	return nullptr;
}

ArrivalPlan PlanArrival(const HeldPlayer &held, Arrival how, const std::set<uint32> &live_bots,
	const std::set<uint32> &live_mercs, bool has_pet)
{
	ArrivalPlan p;
	p.apply_player  = how == Arrival::kResume && held.player.has_value();
	p.apply_session = how == Arrival::kResume && held.session.has_value();
	for (const auto &[uid, b] : held.companions.bots) {
		(live_bots.count(b.bot_id) ? p.update_bots : p.make_bots).push_back(uid);
	}
	for (const auto &[uid, m] : held.companions.mercs) {
		(live_mercs.count(m.merc_id) ? p.update_mercs : p.make_mercs).push_back(uid);
	}
	for (const auto &[uid, pet] : held.companions.pets) {
		if (pet.owner_kind == OwnerKind::kClient && pet.owner.character_id == held.character_id) {
			if (p.pet == 0) { // a player has one pet; a second record (cannot happen from one zone) is left out
				p.pet      = uid;
				p.make_pet = !has_pet;
			}
		} else if (pet.owner_kind == OwnerKind::kBot) {
			p.bot_pets.push_back(uid);
		}
	}
	return p;
}

} // namespace hs::zone_state
