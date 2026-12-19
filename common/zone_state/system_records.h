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
#pragma once

// The phase-one systems' state as records (docs/server/zone-state.md 2.5, 5.2 section 21; slice S5-10): housing,
// fellowships, guild wars, guild banners, the marketplace, mercenary transfers and trophy tribute each keep per-zone
// state in file-scope maps. The structs here are plain data: each system's .cpp fills them from its maps and applies
// them back (zone/zone_state_systems.h); this file turns them into records and back and knows no zone code.
//
// Every record of section 21 has the uid ContentUid(kind, key) and repeats its key as tag 1. Clock values follow
// zone-state.md 4 rule 2: process-clock deadlines as "remaining ms" (signed: a deadline already passed stays passed),
// process-clock stamps as "age ms", Unix seconds as they are. Another entity is an entity id plus its uid.

#include "common/types.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"

#include <array>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hs::zone_state {

class StateBuilder;

// Kind 1, key house_object id: the NPC a housing NPC item spawned (housing.cpp g_npc_spawns).
struct HousingNpcRecord {
	uint16 entity_id = 0;
	uint64 entity_uid = 0; // 0: no NPC holds the id now (the system drops the entry at its next look)
	bool operator==(const HousingNpcRecord &) const = default;
};

// Kind 2, key fellowship id: the campfire of a fellowship camped in this zone (fellowship.cpp s_campfires).
struct CampfireRecord {
	uint16              entity_id = 0;
	uint64              entity_uid = 0;
	uint32              spell_id = 0;
	uint32              roster_at = 0; // Unix seconds of the last roster read
	bool                fire_lost = false;
	std::vector<uint32> members;       // character ids, in the system's order
	bool operator==(const CampfireRecord &) const = default;
};

// Kind 64, key the invitee's character id (fellowship.cpp s_pending_invites).
struct FellowshipInviteRecord {
	uint32 fellowship_id = 0;
	uint32 inviter_character_id = 0;
	uint32 expires = 0; // Unix seconds
	bool operator==(const FellowshipInviteRecord &) const = default;
};

// Kind 65, key plot id (housing.cpp g_pending_transfers).
struct HousingTransferRecord {
	uint32 recipient = 0;
	uint32 offerer = 0;
	int32  remaining_ms = 0;
	bool operator==(const HousingTransferRecord &) const = default;
};

// Kind 66, key character id (housing.cpp g_occupancy).
struct HousingOccupancyRecord {
	uint32 plot_id = 0;
	bool   inside = false;
	bool   may_enter = true;
	bool operator==(const HousingOccupancyRecord &) const = default;
};

// Kind 68, key character id (housing.cpp g_feeds_sent): the plots whose contents this zone session sent.
struct HousingFeedsRecord {
	std::set<uint32> plots;
	bool operator==(const HousingFeedsRecord &) const = default;
};

// Kind 69, key character id (housing.cpp g_pending): a placement waiting for the client's confirm.
struct HousingPlacementRecord {
	std::string key;
	uint32      object_id = 0;
	uint32      plot_id = 0;
	bool        is_move = false;
	int32       item_serial = 0;
	uint32      item_id = 0;
	std::string actor_tag;
	bool operator==(const HousingPlacementRecord &) const = default;
};

// Kind 70, key the target's character id (housing.cpp g_anchor_offers).
struct HousingAnchorRecord {
	std::string caster;
	uint32      guild_id = 0xFFFFFFFFu;
	uint32      zone_id = 0;
	uint32      instance_id = 0;
	float       x = 0.0f;
	float       y = 0.0f;
	float       z = 0.0f;
	float       heading = 0.0f;
	int64       expires = 0; // Unix seconds
	bool operator==(const HousingAnchorRecord &) const = default;
};

// Kind 71, key the leader's character id (guild_war.cpp g_offers).
struct GuildWarOfferRecord {
	uint32 requester_char_id = 0;
	uint32 requester_guild_id = 0;
	uint32 target_guild_id = 0;
	int32  days = 0;
	bool   war = false;
	int64  expires = 0; // Unix seconds
	bool operator==(const GuildWarOfferRecord &) const = default;
};

// Kind 74, key the recipient's character id (merc_transfer.cpp s_pending_transfers).
struct MercTransferRecord {
	uint32 owner_character_id = 0;
	uint32 owner_entity_id = 0;
	uint32 recipient_entity_id = 0;
	uint32 merc_id = 0;
	int32  remaining_ms = 0;
	bool operator==(const MercTransferRecord &) const = default;
};

// Kind 75, key character id (merc_transfer.cpp s_pending_upgrades).
constexpr size_t kMercUpgradeHeadSize = 16; // merc_transfer.cpp kUpgradeAnswerAt
struct MercUpgradeRecord {
	std::array<uint8, kMercUpgradeHeadSize> head{};
	uint32 alt_currency_id = 0;
	uint32 merc_id = 0;
	int32  remaining_ms = 0;
	bool operator==(const MercUpgradeRecord &) const = default;
};

// Kind 76, key guild id (trophy_tribute.cpp guild_states).
constexpr size_t kTrophyGuildSlots = 4; // TrophyTribute::kGuildSlots
struct TrophyGuildRecord {
	bool   enabled = false;
	uint32 favor = 0;
	uint32 time_remaining = 0; // ms, as world sent it
	uint32 age_ms = 0;         // since it was received
	std::array<uint32, kTrophyGuildSlots> ids{0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
	std::array<uint32, kTrophyGuildSlots> tiers{};
	bool operator==(const TrophyGuildRecord &) const = default;
};

// The whole section, by key.
struct SystemsState {
	std::map<uint32, HousingNpcRecord>       housing_npcs;
	std::map<uint32, CampfireRecord>         campfires;
	std::map<uint32, FellowshipInviteRecord> fellowship_invites;
	std::map<uint32, HousingTransferRecord>  housing_transfers;
	std::map<uint32, HousingOccupancyRecord> housing_occupancy;
	std::map<uint32, uint32>                 housing_travel;    // character id -> age ms of the last travel (kind 67)
	std::map<uint32, HousingFeedsRecord>     housing_feeds;
	std::map<uint32, HousingPlacementRecord> housing_placements;
	std::map<uint32, HousingAnchorRecord>    housing_anchors;
	std::map<uint32, GuildWarOfferRecord>    guild_war_offers;
	std::map<uint32, uint32>                 banner_plants;     // character id -> age ms of the last plant (kind 72)
	std::set<uint32>                         market_parked;     // character ids (kind 73)
	std::map<uint32, MercTransferRecord>     merc_transfers;
	std::map<uint32, MercUpgradeRecord>      merc_upgrades;
	std::map<uint32, TrophyGuildRecord>      trophy_guilds;

	bool operator==(const SystemsState &) const = default;
};

// One kind of section 21: its number, its name (the tag lock's prefix) and whether a reader may drop it.
struct SystemKindDef {
	uint32      kind;
	const char *name;
	bool        droppable;
};
// Every kind this build writes, in kind order. droppable is kind >= kSystemsDroppableKind (a test holds them equal).
extern const std::vector<SystemKindDef> kSystemKinds;
const SystemKindDef *FindSystemKind(uint32 kind);

// The record of one entry, by key. Exposed for tests.
Fields EncodeSystemRecord(uint32 kind, uint32 key, const SystemsState &s);

// Adds every record of section 21 to `builder`.
void AddSystems(StateBuilder &builder, const SystemsState &state);

// Reads section 21 of a parsed blob. A kind this build does not know is dropped with a line in `dropped` when it is
// droppable (kind >= kSystemsDroppableKind), and refuses the state otherwise. False on a malformed record or a uid
// that is not ContentUid(kind, key).
bool ReadSystems(const Blob &blob, SystemsState &out, std::vector<std::string> &dropped, std::string &error);

// Remaining ms of a process-clock deadline, and the deadline back from it (rule 2). A deadline already passed gives a
// negative remaining, and a negative remaining gives a deadline already passed (never one that wrapped forward).
int32 RemainingMs(uint32 deadline, uint32 now);
uint32 DeadlineFromRemaining(int32 remaining_ms, uint32 now);

// What a load does with a saved reference to an NPC a system tracks (a housing NPC, a campfire). Resolved: the saved
// NPC is here (by its uid), and the entry names it. Otherwise the saved entity id means nothing in this process (a uid
// of 0 means it named no NPC even when saved), and it is never written: the zone's own entry for that key stays when it
// has one (KeepOwn), and otherwise the entry names no NPC (Detach), so the system spawns its NPC again when it next
// looks.
enum class SavedRef { Resolved, KeepOwn, Detach };
SavedRef DecideSavedRef(bool resolved, bool zone_has_entry);

} // namespace hs::zone_state
