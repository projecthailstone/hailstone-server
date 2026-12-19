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

// Trophy tribute, personal and guild (Hailstone parity). See trophy_tribute.h. The client side is the Hailstone
// client's src/net/game_connection_tribute.cpp (senders 267-330, handler 401-472) and the TributeTrophyWnd in
// src/app/lua_ui_fellowship.cpp (from 309).
//
// Personal: up to 10 slots a character is given (#trophytribute, quest GrantTrophyTribute). The player picks each
// slot's tier up to the tier it was given, and activates them for tribute points, paid again each
// TrophyTribute:PersonalTrophyDuration, like personal tribute (tribute.cpp ToggleTribute).
// Guild: 4 benefits from the guild trophy catalog, chosen by a member with the trophy benefit permission while
// holding the edit lock, paid from guild favor each TrophyTribute:GuildTrophyDuration (world/trophy_tribute.cpp).
// The benefits' items are sent to the client's trophy containers (7, 22) and their bonuses added in CalcItemBonuses,
// like tribute items.

#include "zone/trophy_tribute.h"

#include "common/eq_packet_structs.h"
#include "common/guild_base.h"
#include "common/guilds.h"
#include "common/rulesys.h"
#include "common/servertalk.h"
#include "common/strings.h"
#include "common/timer.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/guild_mgr.h"
#include "zone/worldserver.h"
#include "zone/zone_state_systems.h"
#include "zone/zonedb.h"

#include <algorithm>
#include <map>
#include <set>

#include "zone/zone_globals.h"
extern thread_local std::map<uint32, TributeData> tribute_list; // per zone thread (tribute.cpp, H5-3d)

namespace {

thread_local std::set<uint32>                                benefit_ids;
thread_local std::map<uint32, TrophyTribute::GuildState>     guild_states;

bool HasGuildPermission(Client *c, GuildAction action)
{
	return c->IsInAGuild() && guild_mgr.CheckPermission(c->GuildID(), c->GuildRank(), action);
}

void SendRelay(const GuildTrophyTributeRelay_Struct &r)
{
	ServerPacket pack(ServerOP_GuildTrophyTribute, sizeof(GuildTrophyTributeRelay_Struct));
	memcpy(pack.pBuffer, &r, sizeof(r));
	worldserver.SendPacket(&pack);
}

GuildTrophyTributeRelay_Struct NewRelay(GuildTrophyTributeAction action, Client *c)
{
	GuildTrophyTributeRelay_Struct r{};
	r.action   = action;
	r.guild_id = c->GuildID();
	r.char_id  = c->CharacterID();
	strn0cpy(r.player_name, c->GetName(), sizeof(r.player_name));
	return r;
}

const char *ResultMessage(uint32 result)
{
	switch (result) {
		case GuildTrophyResultNoFavor:
			return "Your guild does not have enough favor to activate its trophy tribute.";
		case GuildTrophyResultLocked:
			return "Another member of your guild is changing its trophy benefits.";
		case GuildTrophyResultNoBenefits:
			return "Your guild has no trophy benefits to activate.";
		case GuildTrophyResultActive:
			return "Your guild's trophy tribute must be off to change its benefits.";
		default:
			return nullptr;
	}
}

} // namespace

namespace TrophyTribute {

uint32 GuildState::TimeLeft() const
{
	if (!enabled) {
		return time_remaining;
	}
	const uint32 elapsed = Timer::GetCurrentTime() - received_ms;
	return elapsed >= time_remaining ? 0 : time_remaining - elapsed;
}

bool Enabled()
{
	return RuleB(TrophyTribute, TrophyTributeEnabled);
}

void LoadBenefits()
{
	benefit_ids.clear();
	auto results = database.QueryDatabase("SELECT `tribute_id` FROM `trophy_tribute_benefits`");
	if (!results.Success()) {
		return;
	}
	for (auto row : results) {
		benefit_ids.insert(Strings::ToUnsignedInt(row[0]));
	}
	LogInfo("Loaded [{}] trophy tribute benefits", benefit_ids.size());
}

bool IsTrophyBenefit(uint32 tribute_id)
{
	return benefit_ids.contains(tribute_id);
}

const TributeLevel_Struct *GetTier(uint32 tribute_id, uint32 tier, bool guild)
{
	if (tribute_id == kNone || !IsTrophyBenefit(tribute_id)) {
		return nullptr;
	}
	auto it = tribute_list.find(tribute_id);
	if (it == tribute_list.end() || it->second.is_guild != guild) {
		return nullptr;
	}
	if (tier >= it->second.tier_count || tier >= MAX_TRIBUTE_TIERS) {
		return nullptr;
	}
	return &it->second.tiers[tier];
}

const GuildState *GetGuildState(uint32 guild_id)
{
	auto it = guild_states.find(guild_id);
	return it == guild_states.end() ? nullptr : &it->second;
}

uint32 GetGuildTimeLeft(uint32 guild_id)
{
	auto state = GetGuildState(guild_id);
	return state ? state->TimeLeft() : 0;
}

void RequestGuildState(uint32 guild_id, uint32 char_id)
{
	GuildTrophyTributeRelay_Struct r{};
	r.action   = GuildTrophyRequestState;
	r.guild_id = guild_id;
	r.char_id  = char_id;
	SendRelay(r);
}

uint32 GetMemberGuildOptIn(uint32 char_id)
{
	if (!Enabled()) {
		return 0;
	}
	if (auto c = entity_list.GetClientByCharID(char_id)) {
		return c->GetGuildTrophyTributeOptIn() ? 1 : 0;
	}
	auto results = database.QueryDatabase(
		fmt::format("SELECT `guild_opt_in` FROM `character_trophy_tribute` WHERE `character_id` = {}", char_id)
	);
	if (!results.Success() || results.RowCount() == 0) {
		return 1;
	}
	return Strings::ToUnsignedInt(results.begin()[0]) ? 1 : 0;
}

uint32 GetMemberGuildOptIn(const char *name)
{
	if (!Enabled() || !name) {
		return 0;
	}
	if (auto c = entity_list.GetClientByName(name)) {
		return c->GetGuildTrophyTributeOptIn() ? 1 : 0;
	}
	auto results = database.QueryDatabase(
		fmt::format(
			"SELECT t.`guild_opt_in` FROM `character_trophy_tribute` t JOIN `character_data` c ON c.`id` = t.`character_id` "
			"WHERE c.`name` = '{}'",
			Strings::Escape(name)
		)
	);
	if (!results.Success() || results.RowCount() == 0) {
		return 1;
	}
	return Strings::ToUnsignedInt(results.begin()[0]) ? 1 : 0;
}

void HandleWorldMessage(ServerPacket *pack)
{
	if (pack->size < sizeof(GuildTrophyTributeRelay_Struct)) {
		return;
	}
	auto in = reinterpret_cast<GuildTrophyTributeRelay_Struct *>(pack->pBuffer);

	switch (in->action) {
		case GuildTrophyState: {
			auto &state          = guild_states[in->guild_id];
			state.enabled        = in->enabled != 0;
			state.favor          = in->favor;
			state.time_remaining = in->time_remaining;
			state.received_ms    = Timer::GetCurrentTime();
			for (int i = 0; i < kGuildSlots; ++i) {
				state.ids[i]   = in->tribute_ids[i];
				state.tiers[i] = in->tiers[i];
			}
			if (auto guild = guild_mgr.GetGuildByGuildID(in->guild_id)) {
				guild->tribute.favor = in->favor;
			}

			if (in->char_id) {
				auto c = entity_list.GetClientByCharID(in->char_id);
				if (c && c->IsInGuild(in->guild_id)) {
					c->SendGuildTrophyTributeState();
					if (auto msg = ResultMessage(in->value)) {
						c->Message(Chat::Red, msg);
					}
				}
				break;
			}
			for (auto &e : entity_list.GetClientList()) {
				if (e.second->IsInGuild(in->guild_id)) {
					e.second->SendGuildTrophyTributeState();
				}
			}
			break;
		}
		case GuildTrophyEditReply: {
			auto c = entity_list.GetClientByCharID(in->char_id);
			if (c && c->IsInGuild(in->guild_id)) {
				c->SendGuildTrophyEdit(in->value != 0);
				if (auto msg = ResultMessage(in->command)) {
					c->Message(Chat::Red, msg);
				}
			}
			break;
		}
		case GuildTrophyOptInOut: {
			// The guild window's member row (client game_connection_tribute.cpp:513, HandleWorldMessage_GuildTribute).
			auto outapp = new EQApplicationPacket(OP_GuildOptInOut, sizeof(GuildTributeOptInOutReply_Struct));
			auto data   = (GuildTributeOptInOutReply_Struct *) outapp->pBuffer;

			data->guild_id              = in->guild_id;
			strn0cpy(data->player_name, in->player_name, sizeof(data->player_name));
			data->tribute_toggle        = in->tribute_toggle ? 1 : 0;
			data->tribute_trophy_toggle = in->value ? 1 : 0;
			data->no_donations          = in->no_donations;
			data->time                  = in->last_donated;
			data->command               = in->command;

			entity_list.QueueClientsGuild(outapp, in->guild_id);
			safe_delete(outapp);

			auto c = entity_list.GetClientByCharID(in->char_id);
			if (c && c->IsInGuild(in->guild_id)) {
				c->SetGuildTrophyTributeOptInLocal(in->value != 0);
				c->SendGuildTrophyTributeState();
			}
			break;
		}
		default:
			break;
	}
}

} // namespace TrophyTribute

using TrophyTribute::GetGuildState;
using TrophyTribute::GetTier;
using TrophyTribute::GuildTrophyActive_Struct;
using TrophyTribute::GuildTrophyEdit_Struct;
using TrophyTribute::GuildTrophySave_Struct;
using TrophyTribute::GuildTrophyToggle_Struct;
using TrophyTribute::kGuildSlots;
using TrophyTribute::kNone;
using TrophyTribute::kPersonalSlots;
using TrophyTribute::RequestGuildState;
using TrophyTribute::TrophyTributeSlot_Struct;
using TrophyTribute::TrophyTributeUpdate_Struct;

// ---- personal ----

void Client::LoadTrophyTribute()
{
	m_trophy_slots          = {};
	m_trophy_active         = false;
	m_trophy_time_remaining = 0;
	m_trophy_guild_opt_in   = true;
	m_trophy_timer.Disable();
	m_trophy_loaded = false;

	if (!TrophyTribute::Enabled()) {
		return;
	}

	auto results = database.QueryDatabase(
		fmt::format(
			"SELECT `active`, `time_remaining`, `guild_opt_in` FROM `character_trophy_tribute` WHERE `character_id` = {}",
			CharacterID()
		)
	);
	if (!results.Success()) {
		return; // the migration has not run
	}
	if (results.RowCount()) {
		auto row                = results.begin();
		m_trophy_active         = Strings::ToUnsignedInt(row[0]) != 0;
		m_trophy_time_remaining = Strings::ToUnsignedInt(row[1]);
		m_trophy_guild_opt_in   = Strings::ToUnsignedInt(row[2]) != 0;
	}

	results = database.QueryDatabase(
		fmt::format(
			"SELECT `slot`, `tribute_id`, `tier`, `max_tier` FROM `character_trophy_tribute_slots` WHERE `character_id` = {}",
			CharacterID()
		)
	);
	if (results.Success()) {
		for (auto row : results) {
			const uint32 slot = Strings::ToUnsignedInt(row[0]);
			if (slot >= kPersonalSlots) {
				continue;
			}
			m_trophy_slots[slot].tribute_id = Strings::ToUnsignedInt(row[1]);
			m_trophy_slots[slot].tier       = Strings::ToUnsignedInt(row[2]);
			m_trophy_slots[slot].max_tier   = Strings::ToUnsignedInt(row[3]);
		}
	}

	m_trophy_loaded = true;

	if (m_trophy_active) {
		const uint32 duration = RuleI(TrophyTribute, PersonalTrophyDuration);
		if (m_trophy_time_remaining == 0 || m_trophy_time_remaining > duration) {
			m_trophy_time_remaining = duration;
		}
		m_trophy_timer.Start(m_trophy_time_remaining); // restart where it left off, as tribute_timer does
	}
}

void Client::SaveTrophyTribute()
{
	if (!m_trophy_loaded) {
		return;
	}
	if (m_trophy_timer.Enabled()) {
		m_trophy_time_remaining = m_trophy_timer.GetRemainingTime();
	}
	// guild_opt_in is written only by the opt-in path, which other zones may change too.
	database.QueryDatabase(
		fmt::format(
			"INSERT INTO `character_trophy_tribute` (`character_id`, `active`, `time_remaining`) VALUES ({}, {}, {}) "
			"ON DUPLICATE KEY UPDATE `active` = VALUES(`active`), `time_remaining` = VALUES(`time_remaining`)",
			CharacterID(),
			m_trophy_active ? 1 : 0,
			m_trophy_active ? m_trophy_time_remaining : 0
		)
	);
}

void Client::SaveTrophyTributeSlot(uint32 slot)
{
	if (slot >= kPersonalSlots) {
		return;
	}
	const auto &s = m_trophy_slots[slot];
	if (s.tribute_id == kNone) {
		database.QueryDatabase(
			fmt::format(
				"DELETE FROM `character_trophy_tribute_slots` WHERE `character_id` = {} AND `slot` = {}",
				CharacterID(),
				slot
			)
		);
		return;
	}
	database.QueryDatabase(
		fmt::format(
			"REPLACE INTO `character_trophy_tribute_slots` (`character_id`, `slot`, `tribute_id`, `tier`, `max_tier`) "
			"VALUES ({}, {}, {}, {}, {})",
			CharacterID(),
			slot,
			s.tribute_id,
			s.tier,
			s.max_tier
		)
	);
}

// OP_TrophyTributeUpdate, then the timer and, while active, the benefit items. The client clears its trophy items
// on the update (game_connection_tribute.cpp:416); the item packets that follow put back the active ones.
void Client::SendTrophyTributeState()
{
	if (!TrophyTribute::Enabled() || !m_trophy_loaded) {
		return;
	}

	EQApplicationPacket outapp(OP_TrophyTributeUpdate, sizeof(TrophyTributeUpdate_Struct));
	auto out    = (TrophyTributeUpdate_Struct *) outapp.pBuffer;
	out->active = m_trophy_active ? 1 : 0;
	for (int i = 0; i < kPersonalSlots; ++i) {
		const auto &s       = m_trophy_slots[i];
		out->tribute_ids[i] = s.tribute_id;
		out->tiers[i]       = s.tribute_id == kNone ? 0 : s.tier;
	}
	QueuePacket(&outapp);

	SendTrophyTributeTimer();

	if (m_trophy_active) {
		for (int i = 0; i < kPersonalSlots; ++i) {
			const auto tier = GetTier(m_trophy_slots[i].tribute_id, m_trophy_slots[i].tier, false);
			if (!tier || !tier->tribute_item_id) {
				continue;
			}
			const EQ::ItemInstance *inst = database.CreateItem(tier->tribute_item_id, 1);
			if (!inst) {
				continue;
			}
			SendItemPacket(EQ::invslot::TROPHY_TRIBUTE_BEGIN + i, inst, ItemPacketTributeItem);
			safe_delete(inst);
		}
	}
	CalcBonuses();
}

// OP_TrophyTributeTimer (client decode_trophy_timer, tribute_packets.cpp:427): the time left while active, else a
// full payment's duration, as SendTributeTimer does.
void Client::SendTrophyTributeTimer()
{
	EQApplicationPacket outapp(OP_TrophyTributeTimer, sizeof(uint32));
	uint32 left = RuleI(TrophyTribute, PersonalTrophyDuration);
	if (m_trophy_active && m_trophy_timer.Enabled()) {
		left = m_trophy_timer.GetRemainingTime();
	}
	memcpy(outapp.pBuffer, &left, sizeof(left));
	QueuePacket(&outapp);
}

void Client::SendTrophyTributeSlot(uint32 slot)
{
	if (slot >= kPersonalSlots) {
		return;
	}
	EQApplicationPacket outapp(OP_TrophyTributeSlot, sizeof(TrophyTributeSlot_Struct));
	auto out        = (TrophyTributeSlot_Struct *) outapp.pBuffer;
	out->slot       = slot;
	out->tribute_id = m_trophy_slots[slot].tribute_id;
	out->tier       = m_trophy_slots[slot].tribute_id == kNone ? 0 : m_trophy_slots[slot].tier;
	QueuePacket(&outapp);
}

void Client::ToggleTrophyTribute(bool enabled)
{
	if (!TrophyTribute::Enabled() || !m_trophy_loaded) {
		return;
	}

	if (enabled) {
		uint32 cost = 0;
		bool   any  = false;
		for (const auto &s : m_trophy_slots) {
			const auto tier = GetTier(s.tribute_id, s.tier, false);
			if (!tier) {
				continue;
			}
			if (GetLevel() < tier->level) {
				Message(Chat::Red, "You are not high enough level to activate your trophy tribute!");
				enabled = false;
				break;
			}
			cost += tier->cost;
			any = true;
		}
		if (enabled && !any) {
			Message(Chat::Red, "You have no trophy benefits to activate.");
			enabled = false;
		}
		if (enabled && cost > m_pp.tribute_points) {
			Message(Chat::Red, "You do not have enough tribute points to activate your trophy tribute!");
			enabled = false;
		}
		if (enabled) {
			AddTributePoints(0 - static_cast<int32>(cost));
			m_trophy_time_remaining = RuleI(TrophyTribute, PersonalTrophyDuration);
			m_trophy_timer.Start(m_trophy_time_remaining);
			m_trophy_active = true;
		}
	}

	if (!enabled) {
		m_trophy_active         = false;
		m_trophy_time_remaining = 0;
		m_trophy_timer.Disable();
	}

	SaveTrophyTribute();
	SendTrophyTributeState();
}

void Client::ProcessTrophyTribute()
{
	if (m_trophy_active && m_trophy_timer.Check()) {
		ToggleTrophyTribute(true); // pay for the next period, or turn off
	}
}

void Client::AddTrophyTributeBonuses(StatBonuses *b)
{
	if (!TrophyTribute::Enabled()) {
		return;
	}

	auto add = [&](uint32 item_id) {
		if (!item_id) {
			return;
		}
		const EQ::ItemInstance *inst = database.CreateItem(item_id);
		if (inst) {
			AddItemBonuses(inst, b, false, true);
			safe_delete(inst);
		}
	};

	if (m_trophy_loaded && m_trophy_active) {
		for (const auto &s : m_trophy_slots) {
			if (auto tier = GetTier(s.tribute_id, s.tier, false)) {
				add(tier->tribute_item_id);
			}
		}
	}

	auto state = IsInAGuild() ? GetGuildState(GuildID()) : nullptr;
	if (state && state->enabled && m_trophy_guild_opt_in) {
		for (int i = 0; i < kGuildSlots; ++i) {
			auto tier = GetTier(state->ids[i], state->tiers[i], true);
			if (tier && GetLevel() >= tier->level) {
				add(tier->tribute_item_id);
			}
		}
	}
}

bool Client::GrantTrophyTribute(uint32 tribute_id, uint32 max_tier)
{
	if (!m_trophy_loaded || !GetTier(tribute_id, max_tier, false)) {
		return false;
	}

	int slot = -1;
	for (int i = 0; i < kPersonalSlots; ++i) {
		if (m_trophy_slots[i].tribute_id == tribute_id) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		for (int i = 0; i < kPersonalSlots; ++i) {
			if (m_trophy_slots[i].tribute_id == kNone) {
				slot = i;
				m_trophy_slots[i] = {tribute_id, 0, 0};
				break;
			}
		}
	}
	if (slot < 0) {
		return false;
	}

	auto &s    = m_trophy_slots[slot];
	s.max_tier = max_tier;
	if (s.tier > max_tier) {
		s.tier = max_tier;
	}
	SaveTrophyTributeSlot(slot);
	if (m_trophy_active) {
		SendTrophyTributeState();
	} else {
		SendTrophyTributeSlot(slot);
	}
	return true;
}

bool Client::RemoveTrophyTribute(uint32 tribute_id)
{
	if (!m_trophy_loaded) {
		return false;
	}
	for (int i = 0; i < kPersonalSlots; ++i) {
		if (m_trophy_slots[i].tribute_id == tribute_id) {
			m_trophy_slots[i] = {};
			SaveTrophyTributeSlot(i);
			if (m_trophy_active) {
				SendTrophyTributeState();
			} else {
				SendTrophyTributeSlot(i);
			}
			return true;
		}
	}
	return false;
}

// OP_TrophyTributeReset (client game_connection_tribute.cpp:403): every personal trophy benefit gone.
void Client::ResetTrophyTribute()
{
	if (!m_trophy_loaded) {
		return;
	}
	m_trophy_slots          = {};
	m_trophy_active         = false;
	m_trophy_time_remaining = 0;
	m_trophy_timer.Disable();
	database.QueryDatabase(
		fmt::format("DELETE FROM `character_trophy_tribute_slots` WHERE `character_id` = {}", CharacterID())
	);
	SaveTrophyTribute();

	EQApplicationPacket outapp(OP_TrophyTributeReset, 0);
	QueuePacket(&outapp);
	CalcBonuses();
}

// ---- guild ----

// OP_GuildTrophyCatalog (client decode_guild_trophy_catalog, tribute_packets.cpp:432): the guild trophy benefits
// on offer. The client skips the first DWORD; what it holds is not known, so it is 0.
void Client::SendGuildTrophyCatalog()
{
	std::vector<uint32> ids;
	for (auto id : benefit_ids) {
		auto it = tribute_list.find(id);
		if (it != tribute_list.end() && it->second.is_guild && it->second.tier_count > 0) {
			ids.push_back(id);
		}
	}

	EQApplicationPacket outapp(OP_GuildTrophyCatalog, sizeof(uint32) * (2 + ids.size()));
	auto out = reinterpret_cast<uint32 *>(outapp.pBuffer);
	out[0]   = 0;
	out[1]   = static_cast<uint32>(ids.size());
	std::copy(ids.begin(), ids.end(), out + 2);
	QueuePacket(&outapp);
}

// OP_GuildTrophyActive (client decode_guild_trophies, tribute_packets.cpp:435), then the benefit items while the
// guild's trophy tribute is on and this member is opted in; the client clears its guild trophy items on the packet.
void Client::SendGuildTrophyTributeState()
{
	if (!TrophyTribute::Enabled() || !IsInAGuild()) {
		return;
	}
	auto state = GetGuildState(GuildID());
	if (!state) {
		RequestGuildState(GuildID(), CharacterID());
		return;
	}

	EQApplicationPacket outapp(OP_GuildTrophyActive, sizeof(GuildTrophyActive_Struct));
	auto out      = (GuildTrophyActive_Struct *) outapp.pBuffer;
	out->guild_id = GuildID();
	out->favor    = state->favor;
	out->timer    = state->TimeLeft();
	out->active   = state->enabled ? 1 : 0;
	for (int i = 0; i < kGuildSlots; ++i) {
		out->tribute_ids[i] = state->ids[i];
		out->tiers[i]       = state->ids[i] == kNone ? 0 : state->tiers[i];
	}
	QueuePacket(&outapp);

	if (state->enabled && m_trophy_guild_opt_in) {
		for (int i = 0; i < kGuildSlots; ++i) {
			auto tier = GetTier(state->ids[i], state->tiers[i], true);
			if (!tier || !tier->tribute_item_id || GetLevel() < tier->level) {
				continue;
			}
			const EQ::ItemInstance *inst = database.CreateItem(tier->tribute_item_id, 1);
			if (!inst) {
				continue;
			}
			SendItemPacket(EQ::invslot::GUILD_TROPHY_TRIBUTE_BEGIN + i, inst, ItemPacketGuildTribute);
			safe_delete(inst);
		}
	}
	CalcBonuses();
}

void Client::SendGuildTrophyEdit(bool editing)
{
	EQApplicationPacket outapp(OP_GuildTrophyEdit, sizeof(GuildTrophyEdit_Struct));
	auto out     = (GuildTrophyEdit_Struct *) outapp.pBuffer;
	out->editing = editing ? 1 : 0;
	QueuePacket(&outapp);
}

// ---- client packets ----

// 0x51a9, empty: the trophy window opened (client lua_ui_fellowship.cpp:332).
void Client::Handle_OP_TrophyTributeRequest(const EQApplicationPacket *app)
{
	if (!TrophyTribute::Enabled()) {
		return;
	}
	if (!m_trophy_loaded) {
		LoadTrophyTribute();
	}
	SendTrophyTributeState();
	if (IsInAGuild()) {
		SendGuildTrophyCatalog();
		// The zone's copy may be stale (world sends changes only to zones with members); world answers this member.
		RequestGuildState(GuildID(), CharacterID());
	}
}

// 0x4b65, 12 bytes (client set_trophy_benefit, game_connection_tribute.cpp:274): change one slot while inactive. The
// slot keeps its benefit, at any tier up to the one given; id 0xffffffff removes it. The answer is the slot as it is.
void Client::Handle_OP_TrophyTributeSlot(const EQApplicationPacket *app)
{
	if (!TrophyTribute::Enabled() || !m_trophy_loaded) {
		return;
	}
	if (app->size != sizeof(TrophyTributeSlot_Struct)) {
		LogError("Invalid size on OP_TrophyTributeSlot: [{}]", app->size);
		return;
	}
	auto in = (const TrophyTributeSlot_Struct *) app->pBuffer;
	if (in->slot >= kPersonalSlots) {
		return;
	}

	auto &s = m_trophy_slots[in->slot];
	if (!m_trophy_active) {
		if (in->tribute_id == kNone) {
			if (s.tribute_id != kNone) {
				s = {};
				SaveTrophyTributeSlot(in->slot);
			}
		} else if (in->tribute_id == s.tribute_id && in->tier <= s.max_tier && GetTier(in->tribute_id, in->tier, false)) {
			s.tier = in->tier;
			SaveTrophyTributeSlot(in->slot);
		}
	}
	SendTrophyTributeSlot(in->slot);
}

// 0x756a, u32 (client encode_trophy_toggle, tribute_packets.cpp:463).
void Client::Handle_OP_TrophyTributeToggle(const EQApplicationPacket *app)
{
	if (!TrophyTribute::Enabled() || !m_trophy_loaded) {
		return;
	}
	if (app->size != sizeof(uint32)) {
		LogError("Invalid size on OP_TrophyTributeToggle: [{}]", app->size);
		return;
	}
	uint32 on = 0;
	memcpy(&on, app->pBuffer, sizeof(on));
	ToggleTrophyTribute(on != 0);
}

// 0x039d, 12 bytes (client toggle_trophy_tribute, game_connection_tribute.cpp:267): needs the trophy benefit
// permission (GUILD_ACTION_TROPHY_TRIBUTE_CHANGE_ACTIVE_BENEFIT, the client's kGuildPermTrophyBenefits).
void Client::Handle_OP_GuildTrophyToggle(const EQApplicationPacket *app)
{
	if (!TrophyTribute::Enabled()) {
		return;
	}
	if (app->size != sizeof(GuildTrophyToggle_Struct)) {
		LogError("Invalid size on OP_GuildTrophyToggle: [{}]", app->size);
		return;
	}
	if (!HasGuildPermission(this, GUILD_ACTION_TROPHY_TRIBUTE_CHANGE_ACTIVE_BENEFIT)) {
		SendGuildTrophyTributeState();
		return;
	}
	auto in = (const GuildTrophyToggle_Struct *) app->pBuffer;
	auto r  = NewRelay(GuildTrophyToggle, this);
	r.value = in->active ? 1 : 0;
	SendRelay(r);
}

// 0x7a41, 80 bytes (client edit_guild_trophy_tribute, game_connection_tribute.cpp:292): take or release the guild's
// edit lock; world answers with the lock's state for this member.
void Client::Handle_OP_GuildTrophyEdit(const EQApplicationPacket *app)
{
	if (!TrophyTribute::Enabled()) {
		return;
	}
	if (app->size != sizeof(GuildTrophyEdit_Struct)) {
		LogError("Invalid size on OP_GuildTrophyEdit: [{}]", app->size);
		return;
	}
	auto in = (const GuildTrophyEdit_Struct *) app->pBuffer;
	if (!HasGuildPermission(this, GUILD_ACTION_TROPHY_TRIBUTE_CHANGE_ACTIVE_BENEFIT)) {
		SendGuildTrophyEdit(false);
		return;
	}
	auto r  = NewRelay(GuildTrophyEditLock, this);
	r.value = in->editing ? 1 : 0;
	SendRelay(r);
}

// 0x7c1d, 68 bytes (client save_guild_trophy_tribute, game_connection_tribute.cpp:305): the guild's new benefits.
// Each is empty or a guild trophy benefit with a tier it has, no benefit twice; world checks the lock.
void Client::Handle_OP_GuildTrophySave(const EQApplicationPacket *app)
{
	if (!TrophyTribute::Enabled()) {
		return;
	}
	if (app->size != sizeof(GuildTrophySave_Struct)) {
		LogError("Invalid size on OP_GuildTrophySave: [{}]", app->size);
		return;
	}
	if (!HasGuildPermission(this, GUILD_ACTION_TROPHY_TRIBUTE_CHANGE_ACTIVE_BENEFIT)) {
		SendGuildTrophyTributeState();
		return;
	}

	auto in = (const GuildTrophySave_Struct *) app->pBuffer;
	auto r  = NewRelay(GuildTrophySave, this);
	for (int i = 0; i < kGuildSlots; ++i) {
		const uint32 id = in->tribute_ids[i];
		if (id != kNone) {
			const bool repeated = std::find(in->tribute_ids, in->tribute_ids + i, id) != in->tribute_ids + i;
			if (repeated || !GetTier(id, in->tiers[i], true)) {
				Message(Chat::Red, "That is not a trophy benefit your guild can choose.");
				SendGuildTrophyTributeState();
				return;
			}
		}
		r.tribute_ids[i] = id;
		r.tiers[i]       = id == kNone ? 0 : in->tiers[i];
	}
	SendRelay(r);
}

// 0x02bc, OP_GuildOptInOut's 80-byte request (client guild_trophy_opt_out, game_connection_tribute.cpp:332): a
// member's guild trophy participation. Another member's needs GUILD_ACTION_TROPHY_TRIBUTE_CHANGE_FOR_OTHERS.
void Client::Handle_OP_GuildTrophyOptInOut(const EQApplicationPacket *app)
{
	if (!TrophyTribute::Enabled() || !IsInAGuild()) {
		return;
	}
	if (app->size != sizeof(GuildTributeOptInOutReq_Struct)) {
		LogError("Invalid size on OP_GuildTrophyOptInOut: [{}]", app->size);
		return;
	}
	auto in = (const GuildTributeOptInOutReq_Struct *) app->pBuffer;
	if (in->guild_id != GuildID()) {
		return;
	}
	// misc-4: each request writes the row and is relayed to every zone with guild members; one a second at most.
	if (AuditRateLimited(m_trophy_opt_in_out_rate_limit)) {
		return;
	}

	char name[64];
	strn0cpy(name, in->player, sizeof(name));
	if (strcasecmp(name, GetName()) != 0 &&
		!HasGuildPermission(this, GUILD_ACTION_TROPHY_TRIBUTE_CHANGE_FOR_OTHERS)) {
		Message(Chat::Red, "You do not have permission to change another member's trophy tribute.");
		return;
	}

	CharGuildInfo gci;
	if (!guild_mgr.GetCharInfo(name, gci) || gci.guild_id != GuildID()) {
		return;
	}

	const uint32 opt_in = in->tribute_toggle ? 1 : 0;
	database.QueryDatabase(
		fmt::format(
			"INSERT INTO `character_trophy_tribute` (`character_id`, `guild_opt_in`) VALUES ({}, {}) "
			"ON DUPLICATE KEY UPDATE `guild_opt_in` = VALUES(`guild_opt_in`)",
			gci.char_id,
			opt_in
		)
	);

	auto r    = NewRelay(GuildTrophyOptInOut, this);
	r.char_id = gci.char_id;
	r.value   = opt_in;
	r.command = in->command;
	strn0cpy(r.player_name, gci.char_name.c_str(), sizeof(r.player_name));
	SendRelay(r);
}

// 0x378d, 12 bytes {spawn id, master id, 0} (client close_guild_tribute_master, game_connection_tribute.cpp:279):
// the guild tribute master window closed.
void Client::Handle_OP_EndGuildTributeMaster(const EQApplicationPacket *app)
{
	if (app->size != sizeof(StartTribute_Struct)) {
		LogError("Invalid size on OP_EndGuildTributeMaster: [{}]", app->size);
		return;
	}
	auto in = (const StartTribute_Struct *) app->pBuffer;
	if (tribute_master_id && tribute_master_id == in->tribute_master_id) {
		auto master = entity_list.GetMob(in->tribute_master_id);
		if (!master || master->GetClass() == Class::GuildTributeMaster) {
			tribute_master_id = 0;
		}
	}
}

// Zone state (docs/server/zone-state.md 2.5, slice S5-10): the guild states world sent, with their age. The
// benefit list is not carried: it is content, read again at boot (LoadBenefits).
namespace hs::zone_state {

void GatherTrophyTribute(SystemsState &out)
{
	const uint32 now = Timer::GetCurrentTime();
	for (const auto &[guild_id, g] : guild_states) {
		TrophyGuildRecord r;
		r.enabled        = g.enabled;
		r.favor          = g.favor;
		r.time_remaining = g.time_remaining;
		r.age_ms         = now - g.received_ms;
		for (size_t i = 0; i < kTrophyGuildSlots; ++i) {
			r.ids[i]   = g.ids[i];
			r.tiers[i] = g.tiers[i];
		}
		out.trophy_guilds[guild_id] = r;
	}
}

void ApplyTrophyTribute(const SystemsState &in, Notes &)
{
	static_assert(static_cast<size_t>(TrophyTribute::kGuildSlots) == kTrophyGuildSlots);
	const uint32 now = Timer::GetCurrentTime();
	guild_states.clear();
	for (const auto &[guild_id, r] : in.trophy_guilds) {
		TrophyTribute::GuildState g;
		g.enabled        = r.enabled;
		g.favor          = r.favor;
		g.time_remaining = r.time_remaining;
		g.received_ms    = now - r.age_ms; // modulo 2^32: TimeLeft subtracts it back
		for (size_t i = 0; i < kTrophyGuildSlots; ++i) {
			g.ids[i]   = r.ids[i];
			g.tiers[i] = r.tiers[i];
		}
		guild_states[guild_id] = g;
	}
}

} // namespace hs::zone_state
