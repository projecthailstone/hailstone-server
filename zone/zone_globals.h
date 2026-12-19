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

// The per-zone core globals (class Z of docs/server/zone-hosts.md 3.3), one copy per zone thread (slice H5-3a).
// Every file that used one declared its own `extern`; they all include this header now, so a declaration cannot
// disagree with its `thread_local` definition. Pointer globals are ZonePtr (zone_thread.h). The objects with a
// constructor (entity_list, worldserver, quest_manager, guild_mgr) are built lazily by the zone thread that first
// uses them; the plain ones are constant initialized (`constinit`), so reading them needs no TLS init call.
//
// Defined in: main.cpp (entity_list, worldserver, numclients, QServ, parse, frame_time,
// npc_scale_manager), zone.cpp (zone, is_zone_loaded), questmgr.cpp (quest_manager), guild_mgr.cpp (guild_mgr,
// GuildBanks).

#include "common/types.h"
#include "zone/zone_thread.h"

class EntityList;
class GuildBankManager;
class NpcScaleManager;
class QueryServ;
class QuestManager;
class QuestParserCollection;
class WorldServer;
class Zone;
class ZoneGuildManager;

extern thread_local EntityList       entity_list;
extern thread_local WorldServer      worldserver;
extern thread_local QuestManager     quest_manager;
extern thread_local ZoneGuildManager guild_mgr;

extern thread_local constinit ZonePtr<Zone>                  zone;
extern thread_local constinit ZonePtr<QueryServ>             QServ;
extern thread_local constinit ZonePtr<QuestParserCollection> parse;
extern thread_local constinit ZonePtr<GuildBankManager>      GuildBanks;
extern thread_local constinit ZonePtr<NpcScaleManager>       npc_scale_manager;

extern thread_local constinit volatile bool is_zone_loaded;
extern thread_local constinit uint32        numclients;
extern thread_local constinit double        frame_time;
