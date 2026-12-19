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
#include "world/trophy_tribute.h"

#include "common/eqemu_logsys.h"
#include "common/guild_base.h"
#include "common/rulesys.h"
#include "common/servertalk.h"
#include "common/strings.h"
#include "common/timer.h"
#include "world/wguild_mgr.h"
#include "world/worlddb.h"
#include "world/zonelist.h"

#include <array>
#include <cstring>
#include <map>
#include <set>

extern std::map<uint32, TributeData> tribute_list; // wguild_mgr.cpp

namespace {

constexpr uint32 kNone  = 0xFFFFFFFF;
constexpr int    kSlots = 4;

struct GuildState {
	std::array<uint32, kSlots> ids{kNone, kNone, kNone, kNone};
	std::array<uint32, kSlots> tiers{};
	bool   enabled        = false;
	uint32 time_remaining = 0; // ms left of the paid period while off; 0: none paid
	Timer  timer;              // the paid period while on
	uint32 editor         = 0; // the character holding the edit lock
	Timer  edit_timer;
};

bool                         loaded = false;
std::set<uint32>             benefit_ids;
std::map<uint32, GuildState> states;

uint32 Duration()
{
	return static_cast<uint32>(RuleI(TrophyTribute, GuildTrophyDuration));
}

void Load()
{
	if (loaded) {
		return;
	}
	loaded = true;

	auto results = database.QueryDatabase("SELECT `tribute_id` FROM `trophy_tribute_benefits`");
	if (results.Success()) {
		for (auto row : results) {
			benefit_ids.insert(Strings::ToUnsignedInt(row[0]));
		}
	}

	results = database.QueryDatabase(
		"SELECT `guild_id`, `tribute_id_1`, `tribute_id_2`, `tribute_id_3`, `tribute_id_4`, "
		"`tier_1`, `tier_2`, `tier_3`, `tier_4`, `enabled`, `time_remaining` FROM `guild_trophy_tribute`"
	);
	if (!results.Success()) {
		return;
	}
	for (auto row : results) {
		auto &s = states[Strings::ToUnsignedInt(row[0])];
		for (int i = 0; i < kSlots; ++i) {
			s.ids[i]   = Strings::ToUnsignedInt(row[1 + i]);
			s.tiers[i] = Strings::ToUnsignedInt(row[5 + i]);
		}
		s.enabled        = Strings::ToUnsignedInt(row[9]) != 0;
		s.time_remaining = Strings::ToUnsignedInt(row[10]);
		if (s.enabled) {
			if (s.time_remaining == 0 || s.time_remaining > Duration()) {
				s.time_remaining = Duration();
			}
			s.timer.Start(s.time_remaining);
		}
	}
	LogInfo("Loaded [{}] trophy tribute benefits, [{}] guild trophy tributes", benefit_ids.size(), states.size());
}

const TributeLevel_Struct *GetTier(uint32 id, uint32 tier)
{
	if (id == kNone || !benefit_ids.contains(id)) {
		return nullptr;
	}
	auto it = tribute_list.find(id);
	if (it == tribute_list.end() || !it->second.is_guild || tier >= it->second.tier_count || tier >= MAX_TRIBUTE_TIERS) {
		return nullptr;
	}
	return &it->second.tiers[tier];
}

// One period's price: the benefits' tier costs, the total the client's window shows (TTW_GuildCostLabel).
uint32 Cost(const GuildState &s, bool &any)
{
	uint32 cost = 0;
	any         = false;
	for (int i = 0; i < kSlots; ++i) {
		if (auto tier = GetTier(s.ids[i], s.tiers[i])) {
			cost += tier->cost;
			any = true;
		}
	}
	return cost;
}

uint32 TimeRemaining(GuildState &s)
{
	if (s.enabled && s.timer.Enabled()) {
		return s.timer.GetRemainingTime();
	}
	return s.time_remaining ? s.time_remaining : Duration();
}

bool EditLockHeld(GuildState &s)
{
	if (s.editor && s.edit_timer.Enabled() && s.edit_timer.Check(false)) {
		s.editor = 0;
		s.edit_timer.Disable();
	}
	return s.editor != 0;
}

void Save(uint32 guild_id, GuildState &s)
{
	database.QueryDatabase(
		fmt::format(
			"REPLACE INTO `guild_trophy_tribute` (`guild_id`, `tribute_id_1`, `tribute_id_2`, `tribute_id_3`, `tribute_id_4`, "
			"`tier_1`, `tier_2`, `tier_3`, `tier_4`, `enabled`, `time_remaining`) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {})",
			guild_id,
			s.ids[0], s.ids[1], s.ids[2], s.ids[3],
			s.tiers[0], s.tiers[1], s.tiers[2], s.tiers[3],
			s.enabled ? 1 : 0,
			s.enabled ? TimeRemaining(s) : s.time_remaining
		)
	);
}

void Send(GuildTrophyTributeRelay_Struct &r)
{
	ServerPacket pack(ServerOP_GuildTrophyTribute, sizeof(GuildTrophyTributeRelay_Struct));
	memcpy(pack.pBuffer, &r, sizeof(r));
	ZSList::Instance()->SendPacketToZonesWithGuild(r.guild_id, &pack);
}

// The state to the guild's zones: for char_id only when set, with a result for that member.
void SendState(uint32 guild_id, GuildState &s, uint32 char_id = 0, uint32 result = GuildTrophyResultOk)
{
	GuildTrophyTributeRelay_Struct r{};
	r.action         = GuildTrophyState;
	r.guild_id       = guild_id;
	r.char_id        = char_id;
	r.value          = result;
	r.enabled        = s.enabled ? 1 : 0;
	r.time_remaining = TimeRemaining(s);
	if (auto guild = guild_mgr.GetGuildByGuildID(guild_id)) {
		r.favor = guild->tribute.favor;
	}
	for (int i = 0; i < kSlots; ++i) {
		r.tribute_ids[i] = s.ids[i];
		r.tiers[i]       = s.tiers[i];
	}
	Send(r);
}

void SendEditReply(uint32 guild_id, uint32 char_id, bool editing, uint32 result = GuildTrophyResultOk)
{
	GuildTrophyTributeRelay_Struct r{};
	r.action   = GuildTrophyEditReply;
	r.guild_id = guild_id;
	r.char_id  = char_id;
	r.value    = editing ? 1 : 0;
	r.command  = result;
	Send(r);
}

void SendFavor(uint32 guild_id)
{
	if (auto guild = guild_mgr.GetGuildByGuildID(guild_id)) {
		guild_mgr.SendGuildTributeFavorAndTimer(guild_id, guild->tribute.favor, guild_mgr.GetGuildTributeTimeRemaining(guild_id));
	}
}

// Pays the next period from guild favor; false when the favor does not cover it or nothing is chosen.
bool Pay(uint32 guild_id, GuildState &s, uint32 &result)
{
	auto guild = guild_mgr.GetGuildByGuildID(guild_id);
	bool any   = false;
	auto cost  = Cost(s, any);
	if (!guild || !any) {
		result = GuildTrophyResultNoBenefits;
		return false;
	}
	if (guild->tribute.favor < cost) {
		result = GuildTrophyResultNoFavor;
		return false;
	}
	guild->tribute.favor -= cost;
	guild_mgr.UpdateDbGuildFavor(guild_id, guild->tribute.favor);
	s.time_remaining = Duration();
	return true;
}

void Toggle(uint32 guild_id, uint32 char_id, GuildState &s, bool on)
{
	uint32 result = GuildTrophyResultOk;
	if (on && !s.enabled) {
		if (EditLockHeld(s)) {
			SendState(guild_id, s, char_id, GuildTrophyResultLocked);
			return;
		}
		// A period paid for and turned off resumes unpaid, as guild tribute does (zoneserver.cpp GuildTributeActivate).
		const bool paid = s.time_remaining > 0 && s.time_remaining < Duration();
		if (!paid && !Pay(guild_id, s, result)) {
			SendState(guild_id, s, char_id, result);
			return;
		}
		s.enabled = true;
		s.timer.Start(s.time_remaining);
	} else if (!on && s.enabled) {
		s.time_remaining = s.timer.Enabled() ? s.timer.GetRemainingTime() : 0;
		s.enabled        = false;
		s.timer.Disable();
	}
	Save(guild_id, s);
	SendState(guild_id, s);
	SendFavor(guild_id);
}

void EditLock(uint32 guild_id, uint32 char_id, GuildState &s, bool take)
{
	if (!take) {
		if (s.editor == char_id) {
			s.editor = 0;
			s.edit_timer.Disable();
		}
		SendEditReply(guild_id, char_id, false);
		return;
	}
	if (s.enabled) {
		SendEditReply(guild_id, char_id, false, GuildTrophyResultActive);
		return;
	}
	if (EditLockHeld(s) && s.editor != char_id) {
		SendEditReply(guild_id, char_id, false, GuildTrophyResultLocked);
		return;
	}
	s.editor = char_id;
	s.edit_timer.Start(RuleI(TrophyTribute, GuildTrophyEditLockTime));
	SendEditReply(guild_id, char_id, true);
}

void SaveBenefits(uint32 guild_id, const GuildTrophyTributeRelay_Struct *in, GuildState &s)
{
	if (s.enabled) {
		SendState(guild_id, s, in->char_id, GuildTrophyResultActive);
		return;
	}
	if (!EditLockHeld(s) || s.editor != in->char_id) {
		SendState(guild_id, s, in->char_id, GuildTrophyResultLocked);
		return;
	}
	for (int i = 0; i < kSlots; ++i) {
		const bool valid = GetTier(in->tribute_ids[i], in->tiers[i]) != nullptr;
		s.ids[i]   = valid ? in->tribute_ids[i] : kNone;
		s.tiers[i] = valid ? in->tiers[i] : 0;
	}
	s.time_remaining = 0; // new benefits: the next activation pays
	s.edit_timer.Start(RuleI(TrophyTribute, GuildTrophyEditLockTime));
	Save(guild_id, s);
	SendState(guild_id, s);
}

void OptInOut(GuildTrophyTributeRelay_Struct *in, ServerPacket *pack)
{
	CharGuildInfo gci;
	if (!guild_mgr.GetCharInfo(in->char_id, gci) || gci.guild_id != in->guild_id) {
		return;
	}
	in->tribute_toggle = gci.tribute_enable ? 1 : 0;
	in->no_donations   = gci.total_tribute;
	in->last_donated   = gci.last_tribute;
	ZSList::Instance()->SendPacketToZonesWithGuild(in->guild_id, pack);
}

} // namespace

namespace WorldTrophyTribute {

void HandleZoneMessage(ServerPacket *pack)
{
	if (!RuleB(TrophyTribute, TrophyTributeEnabled) || pack->size < sizeof(GuildTrophyTributeRelay_Struct)) {
		return;
	}
	auto in = reinterpret_cast<GuildTrophyTributeRelay_Struct *>(pack->pBuffer);
	if (!guild_mgr.GetGuildByGuildID(in->guild_id)) {
		return;
	}
	Load();
	auto &s = states[in->guild_id];

	switch (in->action) {
		case GuildTrophyRequestState:
			SendState(in->guild_id, s, in->char_id);
			break;
		case GuildTrophyToggle:
			Toggle(in->guild_id, in->char_id, s, in->value != 0);
			break;
		case GuildTrophyEditLock:
			EditLock(in->guild_id, in->char_id, s, in->value != 0);
			break;
		case GuildTrophySave:
			SaveBenefits(in->guild_id, in, s);
			break;
		case GuildTrophyOptInOut:
			OptInOut(in, pack);
			break;
		default:
			break;
	}
}

void Process()
{
	if (!RuleB(TrophyTribute, TrophyTributeEnabled)) {
		return;
	}
	Load();

	for (auto &[guild_id, s] : states) {
		if (s.editor && s.edit_timer.Enabled() && s.edit_timer.Check(false)) {
			const uint32 editor = s.editor;
			s.editor = 0;
			s.edit_timer.Disable();
			SendEditReply(guild_id, editor, false);
		}

		if (!s.enabled || !s.timer.Check(false)) {
			continue;
		}
		uint32 result = GuildTrophyResultOk;
		if (Pay(guild_id, s, result)) {
			s.timer.Start(s.time_remaining);
		} else {
			s.enabled        = false;
			s.time_remaining = 0;
			s.timer.Disable();
			LogGuilds("Guild [{}] trophy tribute turned off: result [{}]", guild_id, result);
		}
		Save(guild_id, s);
		SendState(guild_id, s);
		SendFavor(guild_id);
	}
}

uint32 GetGuildTimeRemaining(uint32 guild_id)
{
	if (!RuleB(TrophyTribute, TrophyTributeEnabled)) {
		return 0;
	}
	Load();
	auto it = states.find(guild_id);
	return it == states.end() ? Duration() : TimeRemaining(it->second);
}

} // namespace WorldTrophyTribute
