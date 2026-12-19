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

// The `bit` library quests were written against (LuaJIT's Lua BitOp, http://bitop.luajit.org/api.html), for Lua 5.5.
// Same functions and results: every argument is taken modulo 2^32, and results are signed 32-bit integers.

#ifdef LUA_EQEMU

#include "zone/lua_bit.h"

#include "lua.hpp"

#include <cmath>
#include <cstdint>

namespace {

uint32_t bit_arg(lua_State *L, int index)
{
	int is_integer = 0;
	lua_Integer i = lua_tointegerx(L, index, &is_integer);
	if (is_integer) {
		return static_cast<uint32_t>(i);
	}

	// BitOp rounds a number with a fraction to the nearest integer and takes it modulo 2^32.
	lua_Number n = luaL_checknumber(L, index);
	if (!std::isfinite(n)) {
		return 0;
	}
	n = std::nearbyint(std::fmod(n, 4294967296.0));
	if (n < 0) {
		n += 4294967296.0;
	}
	return static_cast<uint32_t>(static_cast<uint64_t>(n));
}

int bit_result(lua_State *L, uint32_t b)
{
	lua_pushinteger(L, static_cast<int32_t>(b));
	return 1;
}

int bit_tobit(lua_State *L) { return bit_result(L, bit_arg(L, 1)); }
int bit_bnot(lua_State *L) { return bit_result(L, ~bit_arg(L, 1)); }

int bit_band(lua_State *L)
{
	uint32_t b = bit_arg(L, 1);
	for (int i = lua_gettop(L); i > 1; i--) {
		b &= bit_arg(L, i);
	}
	return bit_result(L, b);
}

int bit_bor(lua_State *L)
{
	uint32_t b = bit_arg(L, 1);
	for (int i = lua_gettop(L); i > 1; i--) {
		b |= bit_arg(L, i);
	}
	return bit_result(L, b);
}

int bit_bxor(lua_State *L)
{
	uint32_t b = bit_arg(L, 1);
	for (int i = lua_gettop(L); i > 1; i--) {
		b ^= bit_arg(L, i);
	}
	return bit_result(L, b);
}

int bit_lshift(lua_State *L) { return bit_result(L, bit_arg(L, 1) << (bit_arg(L, 2) & 31)); }
int bit_rshift(lua_State *L) { return bit_result(L, bit_arg(L, 1) >> (bit_arg(L, 2) & 31)); }

int bit_arshift(lua_State *L)
{
	int32_t b = static_cast<int32_t>(bit_arg(L, 1));
	return bit_result(L, static_cast<uint32_t>(b >> (bit_arg(L, 2) & 31)));
}

int bit_rol(lua_State *L)
{
	uint32_t b = bit_arg(L, 1), n = bit_arg(L, 2) & 31;
	return bit_result(L, n ? (b << n) | (b >> (32 - n)) : b);
}

int bit_ror(lua_State *L)
{
	uint32_t b = bit_arg(L, 1), n = bit_arg(L, 2) & 31;
	return bit_result(L, n ? (b >> n) | (b << (32 - n)) : b);
}

int bit_bswap(lua_State *L)
{
	uint32_t b = bit_arg(L, 1);
	b = (b >> 24) | ((b >> 8) & 0xff00) | ((b & 0xff00) << 8) | (b << 24);
	return bit_result(L, b);
}

int bit_tohex(lua_State *L)
{
	uint32_t b = bit_arg(L, 1);
	int32_t n = lua_isnone(L, 2) ? 8 : static_cast<int32_t>(bit_arg(L, 2));
	const char *digits = "0123456789abcdef";
	char buf[8];
	if (n < 0) {
		n = -n;
		digits = "0123456789ABCDEF";
	}
	if (n > 8) {
		n = 8;
	}
	for (int i = n - 1; i >= 0; i--) {
		buf[i] = digits[b & 15];
		b >>= 4;
	}
	lua_pushlstring(L, buf, static_cast<size_t>(n));
	return 1;
}

const luaL_Reg bit_funcs[] = {
	{"tobit", bit_tobit},
	{"bnot", bit_bnot},
	{"band", bit_band},
	{"bor", bit_bor},
	{"bxor", bit_bxor},
	{"lshift", bit_lshift},
	{"rshift", bit_rshift},
	{"arshift", bit_arshift},
	{"rol", bit_rol},
	{"ror", bit_ror},
	{"bswap", bit_bswap},
	{"tohex", bit_tohex},
	{nullptr, nullptr}
};

} // namespace

int luaopen_bit_embed(lua_State *L)
{
	luaL_newlib(L, bit_funcs);
	return 1;
}

#endif
