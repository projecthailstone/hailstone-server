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

// Quest Lua under the watchdog's `lua` phase (zone-hosts.md 4.7, slice H5-4c): every protected call into a script
// (LuaParser's events, the lua_mod hooks, quest data, add-ons) goes through hs_lua_pcall, which marks the zone thread's
// phase `lua` for the call and restores the one before. A zone stuck in a script is then reported as watchdog:lua.

#include "common/hs_zone_watch.h"

#include "lua.hpp"

inline int hs_lua_pcall(lua_State *L, int nargs, int nresults, int msgh)
{
	hs::watchdog::PhaseScope phase(hs::watchdog::TickPhase::Lua);
	return lua_pcall(L, nargs, nresults, msgh);
}
