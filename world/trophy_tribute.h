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

// Guild trophy tribute (Hailstone parity), world side: each guild's 4 trophy benefits, their payment timer (from
// guild favor, as guild tribute) and the edit lock, kept in guild_trophy_tribute. Zones talk to it with
// ServerOP_GuildTrophyTribute; see zone/trophy_tribute.cpp.

#include "common/types.h"

class ServerPacket;

namespace WorldTrophyTribute {

void HandleZoneMessage(ServerPacket *pack);
void Process();
// The guild trophy tribute's time left in ms, for OP_GuildTributeFavorAndTimer (0 while the feature is off).
uint32 GetGuildTimeRemaining(uint32 guild_id);

} // namespace WorldTrophyTribute
