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
#ifdef LUA_EQEMU

#include "zone/lua_compat.h"

#include "zone/lua_bit.h"
#include "zone/lua_regex.h"

#include "lua.hpp"

std::string LuaOpenCompat51(lua_State *L)
{
	luaL_requiref(L, "bit", luaopen_bit_embed, 1);
	lua_pop(L, 1);
	luaL_requiref(L, "perlre", luaopen_perlre, 1);
	lua_pop(L, 1);

	if (luaL_dostring(L, R"lua(
unpack = unpack or table.unpack
loadstring = loadstring or load
table.getn = table.getn or function(t) return #t end
table.maxn = table.maxn or function(t)
	local n = 0
	for k in pairs(t) do
		if type(k) == "number" and k > n then n = k end
	end
	return n
end
math.mod = math.mod or math.fmod
math.pow = math.pow or function(x, y) return x ^ y end
math.ldexp = math.ldexp or function(m, e) return m * 2.0 ^ e end
string.gfind = string.gfind or string.gmatch

-- 5.3 made table.remove and table.insert raise "position out of bounds" where 5.1 did something quietly: remove
-- left the table alone (quests remove by entity id from tables keyed by id), and insert stored the value anyway.
do
	local native_remove, native_insert = table.remove, table.insert
	local rawget, rawset, select, tonumber = rawget, rawset, select, tonumber
	local function int(n) -- 5.1 converted positions with a C cast: toward zero
		n = tonumber(n)
		if n == nil then return nil end
		return n >= 0 and math.floor(n) or math.ceil(n)
	end
	table.remove = function(t, pos)
		local n = #t
		if pos == nil then
			if n == 0 then return end
			return native_remove(t)
		end
		local p = int(pos)
		if p == nil then return native_remove(t, pos) end -- the usual argument error
		if p < 1 or p > n then return end
		return native_remove(t, p)
	end
	table.insert = function(t, ...)
		local count = select("#", ...)
		if count ~= 2 then return native_insert(t, ...) end -- one value appends; others raise as before
		local pos, value = ...
		local p = int(pos)
		if p == nil then return native_insert(t, pos, value) end
		local e = #t + 1
		if p >= 1 and p <= e then return native_insert(t, p, value) end
		if p < 1 then
			for i = e, p + 1, -1 do rawset(t, i, rawget(t, i - 1)) end
		end
		rawset(t, p, value)
	end
end
)lua")) {
		std::string error = lua_tostring(L, -1);
		lua_pop(L, 1);
		return error;
	}

	return {};
}

void LuaRemoveProcessFunctions(lua_State *L)
{
	static constexpr struct {
		const char *library;
		const char *name;
	} removed[] = {
		{LUA_OSLIBNAME, "exit"},
		{LUA_OSLIBNAME, "execute"},
		{LUA_IOLIBNAME, "popen"},
		{LUA_OSLIBNAME, "setlocale"},
	};
	for (const auto &r : removed) {
		// the global and package.loaded hold the same table: one assignment covers require("os") too
		if (lua_getglobal(L, r.library) == LUA_TTABLE) {
			lua_pushnil(L);
			lua_setfield(L, -2, r.name);
		}
		lua_pop(L, 1);
	}
	// package.loadlib dlopens any shared library and calls any exported function in it (libc's exit, another Lua's
	// luaopen_os): it would undo the four above in one line. Nothing uses it; require() still loads C modules from
	// package.cpath (lua_modules), which calls only their luaopen_ function.
	if (lua_getglobal(L, LUA_LOADLIBNAME) == LUA_TTABLE) {
		lua_pushnil(L);
		lua_setfield(L, -2, "loadlib");
	}
	lua_pop(L, 1);
}

#endif
