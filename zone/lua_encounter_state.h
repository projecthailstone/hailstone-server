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

// The quest Lua encounters of one zone (zone-hosts.md H5-3b). They were three file-scope maps (thread_local in
// H5-3a); the zone thread's LuaParser owns them now, so that the Lua references they hold are released before that
// parser closes its state, whatever order the thread's thread_locals are destroyed in.

#include "common/types.h"
#include "zone/event_codes.h"

#include "luabind/object.hpp"

#include <list>
#include <map>
#include <set>
#include <string>

class Encounter;

struct lua_registered_event {
	std::string encounter_name;
	luabind::adl::object lua_reference;
	QuestEventID event_id;
};

struct LuaEncounterState {
	std::map<std::string, std::list<lua_registered_event>> events_registered; // by package name
	std::map<std::string, bool>                            loaded;
	std::map<std::string, Encounter *>                     encounters;        // owned by the entity list
	// Encounters a zone state load made (S5-6's entity step) whose Lua side the load's Lua step has not set up yet
	// (zone-state.md 3.9, S5-9): it sets each up or removes it.
	std::set<std::string>                                  made_by_load;
};

// the calling zone thread's encounters (its LuaParser's)
LuaEncounterState &LuaEncounters();
