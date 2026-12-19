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

// Trophy tribute (Hailstone parity), personal and guild. The benefits are tributes (`tributes`, `tribute_levels`)
// listed in `trophy_tribute_benefits`; the client names and prices them from the OP_TributeInfo / OP_SendGuildTributes
// lists it already has. Personal state lives in the zone (character_trophy_tribute*); each guild's state lives in
// world (world/trophy_tribute.cpp) and reaches the zones as ServerOP_GuildTrophyTribute. Off unless
// TrophyTribute:TrophyTributeEnabled.
//
// Layouts: the Hailstone client's src/net/tribute_packets.{h,cpp} (decoders 392-492, encoders 448-512).

#include "common/types.h"

#include <array>
#include <cstdint>

class ServerPacket;
struct TributeLevel_Struct;

namespace TrophyTribute {

constexpr uint32 kNone          = 0xFFFFFFFF;
constexpr int    kPersonalSlots = 10; // client kPersonalTrophySlots
constexpr int    kGuildSlots    = 4;  // client kGuildTrophySlots

// The zone's copy of a guild's trophy tribute, as world last sent it.
struct GuildState {
	bool                         enabled = false;
	uint32                       favor = 0;
	uint32                       time_remaining = 0; // ms, when received
	uint32                       received_ms = 0;    // Timer::GetCurrentTime() when received
	std::array<uint32, kGuildSlots> ids{kNone, kNone, kNone, kNone};
	std::array<uint32, kGuildSlots> tiers{};
	uint32 TimeLeft() const;
};

bool Enabled();
void LoadBenefits(); // trophy_tribute_benefits; called with the tribute lists
bool IsTrophyBenefit(uint32 tribute_id);
// A trophy benefit's tier, or nullptr when the id is no trophy benefit of that kind or the tier is past its last.
const TributeLevel_Struct *GetTier(uint32 tribute_id, uint32 tier, bool guild);
const GuildState *GetGuildState(uint32 guild_id);
uint32 GetGuildTimeLeft(uint32 guild_id);
void RequestGuildState(uint32 guild_id, uint32 char_id);
void HandleWorldMessage(ServerPacket *pack);
// A member's guild trophy opt-in for OP_GuildOptInOut replies (0 while the feature is off).
uint32 GetMemberGuildOptIn(uint32 char_id);
uint32 GetMemberGuildOptIn(const char *name);

#pragma pack(push, 1)
// OP_TrophyTributeUpdate (S->C, 84 bytes; client decode_personal_trophies, tribute_packets.cpp:392)
struct TrophyTributeUpdate_Struct {
	uint32 active;
	uint32 tribute_ids[kPersonalSlots];
	uint32 tiers[kPersonalSlots];
};
// OP_TrophyTributeSlot (both, 12 bytes; decode_trophy_slot :403, encode_trophy_slot :455)
struct TrophyTributeSlot_Struct {
	uint32 slot;
	uint32 tribute_id;
	uint32 tier;
};
// OP_GuildTrophyToggle (C->S, 12 bytes; encode_trophy_toggle :463)
struct GuildTrophyToggle_Struct {
	uint32 active;
	uint8  unknown04[8];
};
// OP_GuildTrophyActive (S->C, 52 bytes; decode_guild_trophies :435)
struct GuildTrophyActive_Struct {
	uint32 guild_id;
	uint32 favor;
	uint32 timer;
	uint8  active;
	uint8  unknown13[7];
	uint32 tribute_ids[kGuildSlots];
	uint32 tiers[kGuildSlots];
};
// OP_GuildTrophyEdit (both, 80 bytes; decode_guild_trophy_edit :450, encode_guild_trophy_edit :470)
struct GuildTrophyEdit_Struct {
	uint8 editing;
	uint8 unknown01[79];
};
// OP_GuildTrophySave (C->S, 68 bytes; encode_guild_trophy_save :477)
struct GuildTrophySave_Struct {
	uint8  unknown00[20];
	uint32 tribute_ids[kGuildSlots];
	uint32 tiers[kGuildSlots];
	uint8  unknown52[16];
};
#pragma pack(pop)

static_assert(sizeof(TrophyTributeUpdate_Struct) == 84);
static_assert(sizeof(TrophyTributeSlot_Struct) == 12);
static_assert(sizeof(GuildTrophyToggle_Struct) == 12);
static_assert(sizeof(GuildTrophyActive_Struct) == 52);
static_assert(sizeof(GuildTrophyEdit_Struct) == 80);
static_assert(sizeof(GuildTrophySave_Struct) == 68);

} // namespace TrophyTribute
