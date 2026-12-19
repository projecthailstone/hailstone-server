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
#include "common/zone_state/system_records.h"

#include "common/zone_state/zone_records.h"

#include <algorithm>
#include <cstring>

namespace hs::zone_state {

const std::vector<SystemKindDef> kSystemKinds = {
	{kKindSysHousingNpc, "housing_npc", false},
	{kKindSysCampfire, "campfire", false},
	{kKindSysFellowshipInvite, "fellowship_invite", true},
	{kKindSysHousingTransfer, "housing_transfer", true},
	{kKindSysHousingOccupancy, "housing_occupancy", true},
	{kKindSysHousingTravel, "housing_travel", true},
	{kKindSysHousingFeeds, "housing_feeds", true},
	{kKindSysHousingPlacement, "housing_placement", true},
	{kKindSysHousingAnchor, "housing_anchor", true},
	{kKindSysGuildWarOffer, "guild_war_offer", true},
	{kKindSysBannerPlant, "banner_plant", true},
	{kKindSysMarketParked, "market_parked", true},
	{kKindSysMercTransfer, "merc_transfer", true},
	{kKindSysMercUpgrade, "merc_upgrade", true},
	{kKindSysTrophyGuild, "trophy_guild", true},
};

const SystemKindDef *FindSystemKind(uint32 kind)
{
	for (const auto &k : kSystemKinds) {
		if (k.kind == kind) {
			return &k;
		}
	}
	return nullptr;
}

int32 RemainingMs(uint32 deadline, uint32 now)
{
	return static_cast<int32>(deadline - now);
}

uint32 DeadlineFromRemaining(int32 remaining_ms, uint32 now)
{
	if (remaining_ms < 0 && static_cast<uint32>(-static_cast<int64>(remaining_ms)) > now) {
		return 0; // passed before this process's clock began: passed now too
	}
	return now + static_cast<uint32>(remaining_ms);
}

SavedRef DecideSavedRef(bool resolved, bool zone_has_entry)
{
	if (resolved) {
		return SavedRef::Resolved;
	}
	return zone_has_entry ? SavedRef::KeepOwn : SavedRef::Detach;
}

namespace {

// A list of u32 as varints, in the given order (bytes, so an empty list is no field at all).
template <typename It>
std::string PackU32(It begin, It end)
{
	std::string out;
	for (auto it = begin; it != end; ++it) {
		PutVarint(out, *it);
	}
	return out;
}

bool UnpackU32(std::string_view in, std::vector<uint32> &out)
{
	out.clear();
	while (!in.empty()) {
		uint64 v = 0;
		if (!GetVarint(in, v) || v > 0xFFFFFFFFull) {
			return false;
		}
		out.push_back(static_cast<uint32>(v));
	}
	return true;
}

Fields Encode(uint32 kind, uint32 key, const SystemsState &s)
{
	Fields f;
	switch (kind) {
		case kKindSysHousingNpc: {
			const auto &r = s.housing_npcs.at(key);
			f.Varint(kTagSysHousingNpcObjectId, key).Varint(kTagSysHousingNpcEntityId, r.entity_id);
			if (r.entity_uid) {
				f.Fixed64(kTagSysHousingNpcEntityUid, r.entity_uid);
			}
			break;
		}
		case kKindSysCampfire: {
			const auto &r = s.campfires.at(key);
			f.Varint(kTagSysCampfireFellowshipId, key).Varint(kTagSysCampfireEntityId, r.entity_id);
			if (r.entity_uid) {
				f.Fixed64(kTagSysCampfireEntityUid, r.entity_uid);
			}
			f.VarintIf(kTagSysCampfireSpellId, r.spell_id, 0)
				.VarintIf(kTagSysCampfireRosterAt, r.roster_at, 0)
				.BoolIf(kTagSysCampfireFireLost, r.fire_lost, false)
				.BytesIf(kTagSysCampfireMembers, PackU32(r.members.begin(), r.members.end()), "");
			break;
		}
		case kKindSysFellowshipInvite: {
			const auto &r = s.fellowship_invites.at(key);
			f.Varint(kTagSysFellowshipInviteCharacterId, key)
				.Varint(kTagSysFellowshipInviteFellowshipId, r.fellowship_id)
				.Varint(kTagSysFellowshipInviteInviter, r.inviter_character_id)
				.Varint(kTagSysFellowshipInviteExpires, r.expires);
			break;
		}
		case kKindSysHousingTransfer: {
			const auto &r = s.housing_transfers.at(key);
			f.Varint(kTagSysHousingTransferPlotId, key)
				.Varint(kTagSysHousingTransferRecipient, r.recipient)
				.Varint(kTagSysHousingTransferOfferer, r.offerer)
				.Sint(kTagSysHousingTransferRemainingMs, r.remaining_ms);
			break;
		}
		case kKindSysHousingOccupancy: {
			const auto &r = s.housing_occupancy.at(key);
			f.Varint(kTagSysHousingOccupancyCharacterId, key)
				.VarintIf(kTagSysHousingOccupancyPlotId, r.plot_id, 0)
				.BoolIf(kTagSysHousingOccupancyInside, r.inside, false)
				.BoolIf(kTagSysHousingOccupancyMayEnter, r.may_enter, true);
			break;
		}
		case kKindSysHousingTravel:
			f.Varint(kTagSysHousingTravelCharacterId, key).Varint(kTagSysHousingTravelAgeMs, s.housing_travel.at(key));
			break;
		case kKindSysHousingFeeds: {
			const auto &r = s.housing_feeds.at(key);
			f.Varint(kTagSysHousingFeedsCharacterId, key)
				.BytesIf(kTagSysHousingFeedsPlots, PackU32(r.plots.begin(), r.plots.end()), "");
			break;
		}
		case kKindSysHousingPlacement: {
			const auto &r = s.housing_placements.at(key);
			f.Varint(kTagSysHousingPlacementCharacterId, key)
				.BytesIf(kTagSysHousingPlacementKey, r.key, "")
				.VarintIf(kTagSysHousingPlacementObjectId, r.object_id, 0)
				.VarintIf(kTagSysHousingPlacementPlotId, r.plot_id, 0)
				.BoolIf(kTagSysHousingPlacementIsMove, r.is_move, false)
				.SintIf(kTagSysHousingPlacementItemSerial, r.item_serial, 0)
				.VarintIf(kTagSysHousingPlacementItemId, r.item_id, 0)
				.BytesIf(kTagSysHousingPlacementActorTag, r.actor_tag, "");
			break;
		}
		case kKindSysHousingAnchor: {
			const auto &r = s.housing_anchors.at(key);
			f.Varint(kTagSysHousingAnchorCharacterId, key)
				.BytesIf(kTagSysHousingAnchorCaster, r.caster, "")
				.VarintIf(kTagSysHousingAnchorGuildId, r.guild_id, 0xFFFFFFFFu)
				.VarintIf(kTagSysHousingAnchorZoneId, r.zone_id, 0)
				.VarintIf(kTagSysHousingAnchorInstanceId, r.instance_id, 0)
				.Float(kTagSysHousingAnchorX, r.x)
				.Float(kTagSysHousingAnchorY, r.y)
				.Float(kTagSysHousingAnchorZ, r.z)
				.Float(kTagSysHousingAnchorHeading, r.heading)
				.Sint(kTagSysHousingAnchorExpires, r.expires);
			break;
		}
		case kKindSysGuildWarOffer: {
			const auto &r = s.guild_war_offers.at(key);
			f.Varint(kTagSysGuildWarOfferCharacterId, key)
				.VarintIf(kTagSysGuildWarOfferRequester, r.requester_char_id, 0)
				.VarintIf(kTagSysGuildWarOfferRequesterGuild, r.requester_guild_id, 0)
				.VarintIf(kTagSysGuildWarOfferTargetGuild, r.target_guild_id, 0)
				.SintIf(kTagSysGuildWarOfferDays, r.days, 0)
				.BoolIf(kTagSysGuildWarOfferWar, r.war, false)
				.Sint(kTagSysGuildWarOfferExpires, r.expires);
			break;
		}
		case kKindSysBannerPlant:
			f.Varint(kTagSysBannerPlantCharacterId, key).Varint(kTagSysBannerPlantAgeMs, s.banner_plants.at(key));
			break;
		case kKindSysMarketParked:
			f.Varint(kTagSysMarketParkedCharacterId, key);
			break;
		case kKindSysMercTransfer: {
			const auto &r = s.merc_transfers.at(key);
			f.Varint(kTagSysMercTransferCharacterId, key)
				.Varint(kTagSysMercTransferOwner, r.owner_character_id)
				.Varint(kTagSysMercTransferOwnerEntityId, r.owner_entity_id)
				.Varint(kTagSysMercTransferRecipientEntityId, r.recipient_entity_id)
				.VarintIf(kTagSysMercTransferMercId, r.merc_id, 0)
				.Sint(kTagSysMercTransferRemainingMs, r.remaining_ms);
			break;
		}
		case kKindSysMercUpgrade: {
			const auto &r = s.merc_upgrades.at(key);
			f.Varint(kTagSysMercUpgradeCharacterId, key)
				.Bytes(kTagSysMercUpgradeHead,
					std::string_view(reinterpret_cast<const char *>(r.head.data()), r.head.size()))
				.VarintIf(kTagSysMercUpgradeAltCurrencyId, r.alt_currency_id, 0)
				.VarintIf(kTagSysMercUpgradeMercId, r.merc_id, 0)
				.Sint(kTagSysMercUpgradeRemainingMs, r.remaining_ms);
			break;
		}
		case kKindSysTrophyGuild: {
			const auto &r = s.trophy_guilds.at(key);
			f.Varint(kTagSysTrophyGuildGuildId, key)
				.BoolIf(kTagSysTrophyGuildEnabled, r.enabled, false)
				.VarintIf(kTagSysTrophyGuildFavor, r.favor, 0)
				.VarintIf(kTagSysTrophyGuildTimeRemaining, r.time_remaining, 0)
				.VarintIf(kTagSysTrophyGuildAgeMs, r.age_ms, 0)
				.Bytes(kTagSysTrophyGuildIds, PackU32(r.ids.begin(), r.ids.end()))
				.Bytes(kTagSysTrophyGuildTiers, PackU32(r.tiers.begin(), r.tiers.end()));
			break;
		}
		default:
			break;
	}
	return f;
}

template <typename Map>
void AddKind(StateBuilder &b, uint32 kind, const Map &m, const SystemsState &s)
{
	for (const auto &e : m) {
		const uint32 key = e.first;
		b.Add(kSectionSystems, ContentUid(kind, key), kind, Encode(kind, key, s));
	}
}

bool Decode(uint32 kind, uint32 key, const FieldView &v, SystemsState &s, std::string &error)
{
	if (static_cast<uint32>(v.U(1)) != key || !v.Has(1)) {
		error = "the key field does not match the uid";
		return false;
	}
	switch (kind) {
		case kKindSysHousingNpc: {
			auto &r = s.housing_npcs[key];
			r.entity_id  = static_cast<uint16>(v.U(kTagSysHousingNpcEntityId));
			r.entity_uid = v.Fixed64(kTagSysHousingNpcEntityUid);
			break;
		}
		case kKindSysCampfire: {
			auto &r = s.campfires[key];
			r.entity_id  = static_cast<uint16>(v.U(kTagSysCampfireEntityId));
			r.entity_uid = v.Fixed64(kTagSysCampfireEntityUid);
			r.spell_id   = static_cast<uint32>(v.U(kTagSysCampfireSpellId));
			r.roster_at  = static_cast<uint32>(v.U(kTagSysCampfireRosterAt));
			r.fire_lost  = v.B(kTagSysCampfireFireLost);
			if (!UnpackU32(v.Bytes(kTagSysCampfireMembers), r.members)) {
				error = "a bad member list";
				return false;
			}
			break;
		}
		case kKindSysFellowshipInvite: {
			auto &r = s.fellowship_invites[key];
			r.fellowship_id        = static_cast<uint32>(v.U(kTagSysFellowshipInviteFellowshipId));
			r.inviter_character_id = static_cast<uint32>(v.U(kTagSysFellowshipInviteInviter));
			r.expires              = static_cast<uint32>(v.U(kTagSysFellowshipInviteExpires));
			break;
		}
		case kKindSysHousingTransfer: {
			auto &r = s.housing_transfers[key];
			r.recipient    = static_cast<uint32>(v.U(kTagSysHousingTransferRecipient));
			r.offerer      = static_cast<uint32>(v.U(kTagSysHousingTransferOfferer));
			r.remaining_ms = static_cast<int32>(v.S(kTagSysHousingTransferRemainingMs));
			break;
		}
		case kKindSysHousingOccupancy: {
			auto &r = s.housing_occupancy[key];
			r.plot_id   = static_cast<uint32>(v.U(kTagSysHousingOccupancyPlotId));
			r.inside    = v.B(kTagSysHousingOccupancyInside);
			r.may_enter = v.B(kTagSysHousingOccupancyMayEnter, true);
			break;
		}
		case kKindSysHousingTravel:
			s.housing_travel[key] = static_cast<uint32>(v.U(kTagSysHousingTravelAgeMs));
			break;
		case kKindSysHousingFeeds: {
			std::vector<uint32> plots;
			if (!UnpackU32(v.Bytes(kTagSysHousingFeedsPlots), plots)) {
				error = "a bad plot list";
				return false;
			}
			auto &r = s.housing_feeds[key];
			r.plots = std::set<uint32>(plots.begin(), plots.end());
			if (r.plots.size() != plots.size() || !std::is_sorted(plots.begin(), plots.end())) {
				error = "the plot list is not ascending without repeats";
				return false;
			}
			break;
		}
		case kKindSysHousingPlacement: {
			auto &r = s.housing_placements[key];
			r.key         = std::string(v.Bytes(kTagSysHousingPlacementKey));
			r.object_id   = static_cast<uint32>(v.U(kTagSysHousingPlacementObjectId));
			r.plot_id     = static_cast<uint32>(v.U(kTagSysHousingPlacementPlotId));
			r.is_move     = v.B(kTagSysHousingPlacementIsMove);
			r.item_serial = static_cast<int32>(v.S(kTagSysHousingPlacementItemSerial));
			r.item_id     = static_cast<uint32>(v.U(kTagSysHousingPlacementItemId));
			r.actor_tag   = std::string(v.Bytes(kTagSysHousingPlacementActorTag));
			break;
		}
		case kKindSysHousingAnchor: {
			auto &r = s.housing_anchors[key];
			r.caster      = std::string(v.Bytes(kTagSysHousingAnchorCaster));
			r.guild_id    = static_cast<uint32>(v.U(kTagSysHousingAnchorGuildId, 0xFFFFFFFFu));
			r.zone_id     = static_cast<uint32>(v.U(kTagSysHousingAnchorZoneId));
			r.instance_id = static_cast<uint32>(v.U(kTagSysHousingAnchorInstanceId));
			r.x           = v.F(kTagSysHousingAnchorX);
			r.y           = v.F(kTagSysHousingAnchorY);
			r.z           = v.F(kTagSysHousingAnchorZ);
			r.heading     = v.F(kTagSysHousingAnchorHeading);
			r.expires     = v.S(kTagSysHousingAnchorExpires);
			break;
		}
		case kKindSysGuildWarOffer: {
			auto &r = s.guild_war_offers[key];
			r.requester_char_id  = static_cast<uint32>(v.U(kTagSysGuildWarOfferRequester));
			r.requester_guild_id = static_cast<uint32>(v.U(kTagSysGuildWarOfferRequesterGuild));
			r.target_guild_id    = static_cast<uint32>(v.U(kTagSysGuildWarOfferTargetGuild));
			r.days               = static_cast<int32>(v.S(kTagSysGuildWarOfferDays));
			r.war                = v.B(kTagSysGuildWarOfferWar);
			r.expires            = v.S(kTagSysGuildWarOfferExpires);
			break;
		}
		case kKindSysBannerPlant:
			s.banner_plants[key] = static_cast<uint32>(v.U(kTagSysBannerPlantAgeMs));
			break;
		case kKindSysMarketParked:
			s.market_parked.insert(key);
			break;
		case kKindSysMercTransfer: {
			auto &r = s.merc_transfers[key];
			r.owner_character_id  = static_cast<uint32>(v.U(kTagSysMercTransferOwner));
			r.owner_entity_id     = static_cast<uint32>(v.U(kTagSysMercTransferOwnerEntityId));
			r.recipient_entity_id = static_cast<uint32>(v.U(kTagSysMercTransferRecipientEntityId));
			r.merc_id             = static_cast<uint32>(v.U(kTagSysMercTransferMercId));
			r.remaining_ms        = static_cast<int32>(v.S(kTagSysMercTransferRemainingMs));
			break;
		}
		case kKindSysMercUpgrade: {
			auto &r = s.merc_upgrades[key];
			const std::string_view head = v.Bytes(kTagSysMercUpgradeHead);
			if (head.size() != r.head.size()) {
				error = "the upgrade prompt's head is not " + std::to_string(r.head.size()) + " bytes";
				return false;
			}
			std::memcpy(r.head.data(), head.data(), head.size());
			r.alt_currency_id = static_cast<uint32>(v.U(kTagSysMercUpgradeAltCurrencyId));
			r.merc_id         = static_cast<uint32>(v.U(kTagSysMercUpgradeMercId));
			r.remaining_ms    = static_cast<int32>(v.S(kTagSysMercUpgradeRemainingMs));
			break;
		}
		case kKindSysTrophyGuild: {
			auto &r = s.trophy_guilds[key];
			r.enabled        = v.B(kTagSysTrophyGuildEnabled);
			r.favor          = static_cast<uint32>(v.U(kTagSysTrophyGuildFavor));
			r.time_remaining = static_cast<uint32>(v.U(kTagSysTrophyGuildTimeRemaining));
			r.age_ms         = static_cast<uint32>(v.U(kTagSysTrophyGuildAgeMs));
			std::vector<uint32> ids;
			std::vector<uint32> tiers;
			if (!UnpackU32(v.Bytes(kTagSysTrophyGuildIds), ids) || !UnpackU32(v.Bytes(kTagSysTrophyGuildTiers), tiers) ||
				ids.size() != kTrophyGuildSlots || tiers.size() != kTrophyGuildSlots) {
				error = "the guild's tribute slots are not " + std::to_string(kTrophyGuildSlots) + " each";
				return false;
			}
			std::copy(ids.begin(), ids.end(), r.ids.begin());
			std::copy(tiers.begin(), tiers.end(), r.tiers.begin());
			break;
		}
		default:
			error = "kind " + std::to_string(kind) + " has no decoder";
			return false;
	}
	if (v.wire_error()) {
		error = "a field has the wrong wire type";
		return false;
	}
	return true;
}

} // namespace

Fields EncodeSystemRecord(uint32 kind, uint32 key, const SystemsState &s)
{
	return Encode(kind, key, s);
}

void AddSystems(StateBuilder &b, const SystemsState &s)
{
	AddKind(b, kKindSysHousingNpc, s.housing_npcs, s);
	AddKind(b, kKindSysCampfire, s.campfires, s);
	AddKind(b, kKindSysFellowshipInvite, s.fellowship_invites, s);
	AddKind(b, kKindSysHousingTransfer, s.housing_transfers, s);
	AddKind(b, kKindSysHousingOccupancy, s.housing_occupancy, s);
	AddKind(b, kKindSysHousingTravel, s.housing_travel, s);
	AddKind(b, kKindSysHousingFeeds, s.housing_feeds, s);
	AddKind(b, kKindSysHousingPlacement, s.housing_placements, s);
	AddKind(b, kKindSysHousingAnchor, s.housing_anchors, s);
	AddKind(b, kKindSysGuildWarOffer, s.guild_war_offers, s);
	AddKind(b, kKindSysBannerPlant, s.banner_plants, s);
	for (uint32 key : s.market_parked) {
		b.Add(kSectionSystems, ContentUid(kKindSysMarketParked, key), kKindSysMarketParked,
			Encode(kKindSysMarketParked, key, s));
	}
	AddKind(b, kKindSysMercTransfer, s.merc_transfers, s);
	AddKind(b, kKindSysMercUpgrade, s.merc_upgrades, s);
	AddKind(b, kKindSysTrophyGuild, s.trophy_guilds, s);
}

bool ReadSystems(const Blob &blob, SystemsState &out, std::vector<std::string> &dropped, std::string &error)
{
	out = SystemsState{};
	for (const auto &section : blob.sections) {
		if (section.id != kSectionSystems) {
			continue;
		}
		for (const auto &rec : section.records) {
			if (rec.op == kOpUidSet) {
				continue;
			}
			if (rec.op != kOpUpsert) {
				error = "a full holds a remove in section systems";
				return false;
			}
			const std::string where = "systems uid " + std::to_string(rec.uid) + " kind " + std::to_string(rec.kind);
			const SystemKindDef *def = FindSystemKind(rec.kind);
			if (!def) {
				if (rec.kind >= kSystemsDroppableKind) {
					dropped.push_back(where + " (a droppable kind this build does not know)");
					continue;
				}
				error = where + ": a required kind this build does not know";
				return false;
			}
			const uint32 key = static_cast<uint32>(rec.uid & 0xFFFFFFFFull);
			if (rec.uid != ContentUid(rec.kind, key)) {
				error = where + ": the uid is not the kind's and a key";
				return false;
			}
			FieldView v;
			std::string e;
			if (!v.Parse(rec.fields, e) || !Decode(rec.kind, key, v, out, e)) {
				error = where + ": " + e;
				return false;
			}
		}
	}
	return true;
}

} // namespace hs::zone_state
