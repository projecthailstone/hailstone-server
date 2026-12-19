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
	along with this program. If not, see <https://www.gnu.org/licenses/>.
*/

// Small RoF2 notices the Hailstone client handles (docs/hailstone-parity.md, "Small items"). Every layout here
// follows the client in /hailstone-client; the file and line are cited above each sender or handler.

#include "zone/client.h"

#include "common/eqemu_logsys.h"
#include "common/strings.h"
#include "common/timer.h"
#include "zone/doors.h"
#include "zone/dynamic_zone.h"
#include "zone/entity.h"
#include "zone/groups.h"
#include "zone/petitions.h"

#include <algorithm>
#include <cstring>

namespace {

constexpr uint32 kPvpPromptReplyWindowMs = 30000; // the client's confirmation times out after 20 s
constexpr size_t kServerWindowNameSize   = 128;   // 0x18d3's name field; 0x5bd2 takes at most 128 bytes after its header

// A fixed field, NUL-terminated inside it.
void CopyFixed(uchar* dst, const std::string& s, size_t field)
{
	const size_t n = std::min(s.size(), field - 1);
	memcpy(dst, s.data(), n);
}

} // namespace

// Chat block, 0x150e on / 0x1f65 off: char[64] player name. The client sets or clears its chat block (no chat
// commands or socials are sent) when the name is its own.
// Client: src/net/game_connection.cpp:2457 (and the block itself, game_connection_social.cpp:765).
void Client::SendChatBlock(bool on)
{
	EQApplicationPacket outapp(on ? OP_ChatBlockOn : OP_ChatBlockOff, 64);
	CopyFixed(outapp.pBuffer, GetName(), 64);
	QueuePacket(&outapp);
}

void Client::SetRevoked(bool rev)
{
	const bool changed = revoked != rev;
	revoked = rev;
	if (changed && Connected()) {
		SendChatBlock(rev);
	}
}

// Point purchase notice, 0x3899: {u32 cost, u32 quantity, NUL-terminated item name}, at most 264 bytes. Shown only
// while the alternate-currency merchant window is open. Client: src/net/game_connection_commerce_compat.cpp:77,
// src/net/commerce_compat_packets.cpp:42.
void Client::SendPointPurchaseNotice(uint32 cost, uint32 quantity, const std::string& item_name)
{
	if (quantity == 0 || item_name.empty()) {
		return;
	}

	const std::string name = item_name.substr(0, 255);
	EQApplicationPacket outapp(OP_PointPurchaseNotice, static_cast<uint32>(8 + name.size() + 1));
	memcpy(outapp.pBuffer, &cost, sizeof(uint32));
	memcpy(outapp.pBuffer + 4, &quantity, sizeof(uint32));
	memcpy(outapp.pBuffer + 8, name.data(), name.size());
	QueuePacket(&outapp);
}

// No-rent expiry notice, 0x7485: empty; the client prints eqstr 8881. Client:
// src/net/game_connection_commerce_compat.cpp:57.
void Client::SendNoRentExpiryNotice()
{
	EQApplicationPacket outapp(OP_NoRentExpiryNotice, 0);
	QueuePacket(&outapp);
}

// Petition reminder, 0x0dd4: the petition text, NUL-terminated, 1..1024 bytes; accepted once the player is in the
// zone, printed as eqstr 5058. Client: src/net/game_connection_petitions.cpp:108, src/net/petition_packets.cpp:17.
void Client::SendPetitionReminder()
{
	std::string text = PetitionList::Instance()->GetPetitionTextByCharName(GetName());
	if (text.empty()) {
		return;
	}

	text = text.substr(0, 1023);
	EQApplicationPacket outapp(OP_PetitionReminder, static_cast<uint32>(text.size() + 1));
	memcpy(outapp.pBuffer, text.data(), text.size());
	QueuePacket(&outapp);
}

// Guild creation result, 0x6f22, 200 bytes: char[64] leader at 68 and i32 created at 196 (the rest unknown, zero).
// The client prints 1397 on a failure, and 1396 on a success only when the leader is another character.
// Client: src/net/game_connection_social.cpp:2950, src/net/social_packets.cpp:626.
void Client::SendGuildCreationResult(const std::string& leader, bool created)
{
	EQApplicationPacket outapp(OP_GuildCreationResult, 200);
	CopyFixed(outapp.pBuffer + 68, leader, 64);
	const int32 result = created ? 1 : 0;
	memcpy(outapp.pBuffer + 196, &result, sizeof(int32));
	QueuePacket(&outapp);
}

// PvP prompt, 0x3588: any payload opens the confirmation (eqstr 533, 20 s); "yes" sends 0x3588 back, empty.
// Client: src/net/game_connection_player.cpp:207.
void Client::SendBecomePVPPrompt()
{
	m_pvp_prompt_pending = true;
	m_pvp_prompt_sent_ms = Timer::GetCurrentTime();

	EQApplicationPacket outapp(OP_BecomePVPPrompt, 0);
	QueuePacket(&outapp);
}

void Client::Handle_OP_BecomePVPPrompt(const EQApplicationPacket *app)
{
	// Only an answer to a prompt this server sent, and only once.
	if (!m_pvp_prompt_pending) {
		LogDebug("[{}] sent OP_BecomePVPPrompt without a prompt", GetCleanName());
		return;
	}

	m_pvp_prompt_pending = false;
	if (Timer::GetCurrentTime() - m_pvp_prompt_sent_ms > kPvpPromptReplyWindowMs) {
		LogDebug("[{}] answered the PvP prompt too late", GetCleanName());
		return;
	}

	if (!GetPVP(false)) {
		SetPVP(true);
	}
}

// Group rename, 0x5c24, 148 bytes (the group generic layout): char[64] old name, char[64] new name, 20 bytes zero.
// The client renames the member named first. Client: src/game/group_rules.cpp:96, src/game/group_rules.h:63.
void Client::SendGroupRename(const std::string& old_name, const std::string& new_name)
{
	EQApplicationPacket outapp(OP_GroupRename, 148);
	CopyFixed(outapp.pBuffer, old_name, 64);
	CopyFixed(outapp.pBuffer + 64, new_name, 64);
	QueuePacket(&outapp);
}

// Server window, 0x18d3, 136 bytes: u32 type (the stock numeric window, 2..19), or 0xffffffff and a name in the
// 128-byte field at 4; the last 4 bytes are unknown (zero). The client only opens windows on its allowlist.
// Client: src/net/notice_packets.cpp:325, src/net/game_connection_player.cpp:159.
void Client::OpenServerWindow(uint32 type)
{
	if (type == 0xFFFFFFFF) {
		return;
	}

	EQApplicationPacket outapp(OP_ServerWindow, 136);
	memcpy(outapp.pBuffer, &type, sizeof(uint32));
	QueuePacket(&outapp);
}

void Client::OpenServerWindow(const std::string& window_name)
{
	if (window_name.empty() || window_name.size() >= kServerWindowNameSize) {
		return;
	}

	EQApplicationPacket outapp(OP_ServerWindow, 136);
	const uint32 type = 0xFFFFFFFF;
	memcpy(outapp.pBuffer, &type, sizeof(uint32));
	CopyFixed(outapp.pBuffer + 4, window_name, kServerWindowNameSize);
	QueuePacket(&outapp);
}

// Window visibility, 0x5bd2, 12..140 bytes: u32 unknown (zero), u32 type (0: by name), u32 action (0 show, 1 hide,
// 2 toggle), then the NUL-terminated name. Client: src/net/notice_packets.cpp:350.
void Client::SetServerWindowVisibility(const std::string& window_name, uint32 action)
{
	if (action > 2 || window_name.empty() || window_name.size() >= kServerWindowNameSize) {
		return;
	}

	EQApplicationPacket outapp(OP_WindowVisibility, static_cast<uint32>(12 + window_name.size() + 1));
	memcpy(outapp.pBuffer + 8, &action, sizeof(uint32));
	memcpy(outapp.pBuffer + 12, window_name.data(), window_name.size());
	QueuePacket(&outapp);
}

// Expedition find entrance, 0x4fd0: {u32 dz switch id}, sent instead of OP_FindPersonRequest while the find window
// targets the expedition's entrance. Answered with the find-person path (OP_FindPersonReply) to the zone's first
// door with that switch id, as the compass does (SendDzCompassUpdate); an empty reply when there is none.
// Client: src/net/dz_packets.cpp:46, src/net/game_connection_path.cpp:342.
void Client::Handle_OP_ExpeditionFindEntrance(const EQApplicationPacket *app)
{
	if (app->size != sizeof(uint32)) {
		LogError("Wrong size: OP_ExpeditionFindEntrance, size=[{}], expected [{}]", app->size, sizeof(uint32));
		return;
	}

	int switch_id = 0;
	memcpy(&switch_id, app->pBuffer, sizeof(uint32));

	Doors* entrance = nullptr;
	if (switch_id != 0) {
		const auto dzs = GetDynamicZones();
		const bool owns = std::any_of(dzs.begin(), dzs.end(), [&](const DynamicZone* dz) {
			return dz && dz->GetSwitchID() == switch_id;
		});

		if (owns) {
			for (const auto& door_pair : entity_list.GetDoorsList()) {
				Doors* door = door_pair.second;
				if (door && door->GetDzSwitchID() == switch_id &&
					(!entrance || door->GetDoorID() < entrance->GetDoorID())) {
					entrance = door;
				}
			}
		}
	}

	if (!entrance) {
		EQApplicationPacket outapp(OP_FindPersonReply, 0);
		QueuePacket(&outapp);
		return;
	}

	SendPathToPosition(glm::vec3(entrance->GetX(), entrance->GetY(), entrance->GetZ()), 0.0f);
}
