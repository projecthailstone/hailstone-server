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

#include <string>

struct lua_State;

// Quests were written for LuaJIT (Lua 5.1); the server runs Lua 5.5 (libs/lua). This adds what they use that 5.5
// lacks: the `bit` library (zone/lua_bit.cpp) and unpack, loadstring, table.getn, table.maxn, math.mod, math.pow,
// math.ldexp and string.gfind, and 5.1's handling of out-of-range positions in table.remove and table.insert.
// Number text and integer truncation are handled in Lua itself (libs/lua/hailstone-server.patch)
// and in luabind's converters (libs/luabind/luabind/lua_integral.hpp). Returns an error message, or "".
std::string LuaOpenCompat51(lua_State *L);

// Quest states share a process with other zones in a zone host (docs/server/zone-hosts.md 3.7, slice H5-4d): this
// sets os.exit, os.execute, io.popen, os.setlocale and package.loadlib to nil, so a quest cannot by mistake end the
// process, run a shell in it or change number formatting for every zone. Call it after luaL_openlibs. Calling one is
// then a Lua error. Not a sandbox: quest Lua is trusted content (io, debug and C modules on package.cpath remain).
void LuaRemoveProcessFunctions(lua_State *L);
