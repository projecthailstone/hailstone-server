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

// Lua 5.5 behaving as the quests (written for LuaJIT, Lua 5.1) expect: libs/lua/hailstone-server.patch, luabind's converters
// and zone/lua_compat.cpp.

#include "cppunit/cpptest.h"
#include "zone/lua_compat.h"

#include "lua.hpp"
#include <luabind/luabind.hpp>

#include <cstdint>
#include <string>

namespace lua_runtime_test {

inline int32_t TakeInt(int32_t v) { return v; }
inline uint32_t TakeUnsigned(uint32_t v) { return v; }
inline uint32_t BigUnsigned() { return 4000000000u; }
inline float HalfOf(float v) { return v / 2.0f; }

} // namespace lua_runtime_test

class LuaRuntimeTest : public Test::Suite {
	typedef void (LuaRuntimeTest::*TestFunction)(void);
public:
	LuaRuntimeTest()
	{
		TEST_ADD(LuaRuntimeTest::VersionTest);
		TEST_ADD(LuaRuntimeTest::NumberTextTest);
		TEST_ADD(LuaRuntimeTest::IntegerTruncationTest);
		TEST_ADD(LuaRuntimeTest::BitLibraryTest);
		TEST_ADD(LuaRuntimeTest::Lua51FunctionsTest);
		TEST_ADD(LuaRuntimeTest::LuabindIntegersTest);
		TEST_ADD(LuaRuntimeTest::PackageEnvironmentTest);
		TEST_ADD(LuaRuntimeTest::ProcessFunctionsRemovedTest);
	}

	~LuaRuntimeTest() override
	{
		if (L) {
			lua_close(L);
		}
	}

private:
	lua_State *L = nullptr;

	void setup() override
	{
		L = luaL_newstate();
		luaL_openlibs(L);
		TEST_ASSERT(LuaOpenCompat51(L).empty());
		luabind::open(L);
		luabind::module(L)[
			luabind::def("TakeInt", &lua_runtime_test::TakeInt),
			luabind::def("TakeUnsigned", &lua_runtime_test::TakeUnsigned),
			luabind::def("BigUnsigned", &lua_runtime_test::BigUnsigned),
			luabind::def("HalfOf", &lua_runtime_test::HalfOf)
		];
	}

	void tear_down() override
	{
		lua_close(L);
		L = nullptr;
	}

	// Runs code that returns one value and gives it as text ("<error>: message" on failure).
	std::string Eval(const std::string &code)
	{
		if (luaL_dostring(L, ("return tostring(" + code + ")").c_str())) {
			std::string error = std::string("<error>: ") + lua_tostring(L, -1);
			lua_settop(L, 0);
			return error;
		}
		std::string v = lua_tostring(L, -1);
		lua_settop(L, 0);
		return v;
	}

	void VersionTest()
	{
		TEST_ASSERT_EQUALS(std::string("Lua 5.5"), Eval("_VERSION"));
	}

	void NumberTextTest()
	{
		TEST_ASSERT_EQUALS(std::string("5"), Eval("10 / 2"));
		TEST_ASSERT_EQUALS(std::string("x4"), Eval("'x' .. 4.0"));
		TEST_ASSERT_EQUALS(std::string("2.5"), Eval("5 / 2"));
		TEST_ASSERT_EQUALS(std::string("1e+16"), Eval("1e15 * 10"));
		TEST_ASSERT_EQUALS(std::string("float"), Eval("math.type(10 / 2)"));
		TEST_ASSERT_EQUALS(std::string("5"), Eval("10 // 2"));
	}

	void IntegerTruncationTest()
	{
		TEST_ASSERT_EQUALS(std::string("2"), Eval("string.format('%d', 2.9)"));
		TEST_ASSERT_EQUALS(std::string("-2"), Eval("string.format('%d', -2.9)"));
		TEST_ASSERT_EQUALS(std::string("aa"), Eval("string.rep('a', 5 / 2)"));
		TEST_ASSERT_EQUALS(std::string("abc"), Eval("string.sub('abcdef', 1.5, 3.7)"));
		TEST_ASSERT_EQUALS(std::string("ff"), Eval("string.format('%x', 255.0)"));
		// A string that is no number is still refused.
		TEST_ASSERT(Eval("string.rep('a', 'x')").rfind("<error>", 0) == 0);
	}

	void BitLibraryTest()
	{
		// Lua BitOp's documented results (http://bitop.luajit.org/api.html).
		TEST_ASSERT_EQUALS(std::string("-1"), Eval("bit.tobit(0xffffffff)"));
		TEST_ASSERT_EQUALS(std::string("0"), Eval("bit.tobit(0xffffffff + 1)"));
		TEST_ASSERT_EQUALS(std::string("1234"), Eval("bit.tobit(2^40 + 1234)"));
		TEST_ASSERT_EQUALS(std::string("-1"), Eval("bit.bnot(0)"));
		TEST_ASSERT_EQUALS(std::string("120"), Eval("bit.band(0x12345678, 0xff)"));
		TEST_ASSERT_EQUALS(std::string("15"), Eval("bit.bor(1, 2, 4, 8)"));
		TEST_ASSERT_EQUALS(std::string("267390960"), Eval("bit.bxor(0xa5a5f0f0, 0xaa55ff00)"));
		TEST_ASSERT_EQUALS(std::string("-2147483648"), Eval("bit.lshift(1, 31)"));
		TEST_ASSERT_EQUALS(std::string("1"), Eval("bit.lshift(1, 0)"));
		TEST_ASSERT_EQUALS(std::string("1"), Eval("bit.rshift(256, 8)"));
		TEST_ASSERT_EQUALS(std::string("16777215"), Eval("bit.rshift(-256, 8)"));
		TEST_ASSERT_EQUALS(std::string("-1"), Eval("bit.arshift(-256, 8)"));
		TEST_ASSERT_EQUALS(std::string("1164411171"), Eval("bit.rol(0x12345678, 12)"));
		TEST_ASSERT_EQUALS(std::string("1736516421"), Eval("bit.ror(0x12345678, 12)"));
		TEST_ASSERT_EQUALS(std::string("2018915346"), Eval("bit.bswap(0x12345678)"));
		TEST_ASSERT_EQUALS(std::string("00000001"), Eval("bit.tohex(1)"));
		TEST_ASSERT_EQUALS(std::string("FFFFFFFF"), Eval("bit.tohex(-1, -8)"));
		TEST_ASSERT_EQUALS(std::string("4321"), Eval("bit.tohex(0x87654321, 4)"));
		TEST_ASSERT_EQUALS(std::string("integer"), Eval("math.type(bit.band(7, 3))"));
		// A fraction rounds to the nearest integer (BitOp adds 2^52+2^51).
		TEST_ASSERT_EQUALS(std::string("3"), Eval("bit.tobit(2.6)"));
	}

	void Lua51FunctionsTest()
	{
		TEST_ASSERT_EQUALS(std::string("3"), Eval("select('#', unpack({1, 2, 3}))"));
		TEST_ASSERT_EQUALS(std::string("4"), Eval("table.getn({1, 2, 3, 4})"));
		TEST_ASSERT_EQUALS(std::string("7"), Eval("table.maxn({[1] = 1, [7] = 2})"));
		TEST_ASSERT_EQUALS(std::string("42"), Eval("loadstring('return 6 * 7')()"));
		TEST_ASSERT_EQUALS(std::string("1"), Eval("math.mod(7, 3)"));
		TEST_ASSERT_EQUALS(std::string("1024"), Eval("math.pow(2, 10)"));
		TEST_ASSERT_EQUALS(std::string("16"), Eval("math.ldexp(1, 4)"));
		TEST_ASSERT_EQUALS(std::string("ab"), Eval("(function() local s = '' for w in string.gfind('a b', '%a') do s = s .. w end return s end)()"));
		// 5.1's quiet out-of-range positions (5.3+ raise "position out of bounds")
		TEST_ASSERT_EQUALS(std::string("0 3"), Eval("(function() local t = {1, 2, 3} return select('#', table.remove(t, 99)) .. ' ' .. #t end)()"));
		TEST_ASSERT_EQUALS(std::string("0"), Eval("select('#', table.remove({}))"));
		TEST_ASSERT_EQUALS(std::string("2 13"), Eval("(function() local t = {1, 2, 3} return table.remove(t, 2.7) .. ' ' .. t[1] .. t[2] end)()"));
		TEST_ASSERT_EQUALS(std::string("3 12"), Eval("(function() local t = {1, 2, 3} return table.remove(t) .. ' ' .. table.concat(t) end)()"));
		TEST_ASSERT_EQUALS(std::string("x"), Eval("(function() local t = {} table.insert(t, 5, 'x') return t[5] end)()"));
		TEST_ASSERT_EQUALS(std::string("0ab"), Eval("(function() local t = {'a', 'b'} table.insert(t, 0, '0') return t[0] .. t[2] .. t[3] end)()"));
		TEST_ASSERT_EQUALS(std::string("axb"), Eval("(function() local t = {'a', 'b'} table.insert(t, 2, 'x') return table.concat(t) end)()"));
		TEST_ASSERT_EQUALS(std::string("abc"), Eval("(function() local t = {'a', 'b'} table.insert(t, 'c') return table.concat(t) end)()"));
		// perlre: Perl-style regexes for converted Perl quests
		TEST_ASSERT_EQUALS(std::string("12"), Eval("perlre.match('give me 12 coins', [[(\\d+)]])[1]"));
		TEST_ASSERT_EQUALS(std::string("nil"), Eval("tostring(perlre.match('hello', [[^ell]]))"));
		TEST_ASSERT_EQUALS(std::string("true"), Eval("perlre.match('HAIL there', [[\\bhail\\b]], 'i') ~= nil"));
		TEST_ASSERT_EQUALS(std::string("a-b-c 2"), Eval("(function() local s, n = perlre.subst('a b c', [[ ]], '-', 'g') return s .. ' ' .. n end)()"));
		TEST_ASSERT_EQUALS(std::string("x b c"), Eval("(perlre.subst('a b c', [[^(\\w)]], 'x'))"));
		TEST_ASSERT_EQUALS(std::string("3 b"), Eval("(function() local t = perlre.split(',', 'a,b,c,,') return #t .. ' ' .. t[2] end)()"));
		TEST_ASSERT_EQUALS(std::string("2 y"), Eval("(function() local t = perlre.split(' ', '  x   y ') return #t .. ' ' .. t[2] end)()"));
		TEST_ASSERT_EQUALS(std::string("true"), Eval("perlre.match('abc', [[\\Aab]]) ~= nil"));
		TEST_ASSERT_EQUALS(std::string("3 12 7"), Eval("(function() local t = perlre.matchall('id:12 id:7 id:', [[id:(\\d+)]], 'g') return #t + 1 .. ' ' .. t[1] .. ' ' .. t[2] end)()"));
		TEST_ASSERT_EQUALS(std::string("2 ab"), Eval("(function() local t = perlre.matchall('ab ab', [[ab]], 'g') return #t .. ' ' .. t[2] end)()"));
	}

	void LuabindIntegersTest()
	{
		// 5.1 cut a fraction toward zero; 5.3+ lua_tointeger would give 0.
		TEST_ASSERT_EQUALS(std::string("2"), Eval("TakeInt(2.9)"));
		TEST_ASSERT_EQUALS(std::string("-2"), Eval("TakeInt(-2.9)"));
		TEST_ASSERT_EQUALS(std::string("25"), Eval("TakeInt(100 / 4)"));
		TEST_ASSERT_EQUALS(std::string("7"), Eval("TakeUnsigned(7.5)"));
		// Integral results are integers, unsigned ones too (a float would print "1234.0" without the Lua patch).
		TEST_ASSERT_EQUALS(std::string("integer"), Eval("math.type(TakeUnsigned(1234))"));
		TEST_ASSERT_EQUALS(std::string("4000000000"), Eval("BigUnsigned()"));
		TEST_ASSERT_EQUALS(std::string("integer"), Eval("math.type(TakeInt(3))"));
		TEST_ASSERT_EQUALS(std::string("2.5"), Eval("HalfOf(5)"));
		TEST_ASSERT_EQUALS(std::string("float"), Eval("math.type(HalfOf(4))"));
	}

	void PackageEnvironmentTest()
	{
		// LuaParser::LoadScript runs a quest in its own environment whose __index is _G (the chunk's _ENV upvalue).
		TEST_ASSERT(luaL_loadstring(L, "quest_value = 5 + (base_value or 0)") == LUA_OK);
		lua_createtable(L, 0, 0);
		lua_getglobal(L, "_G");
		lua_setfield(L, -2, "__index");
		lua_pushvalue(L, -1);
		lua_setmetatable(L, -2);
		lua_pushvalue(L, -1);
		lua_setfield(L, LUA_REGISTRYINDEX, "lua_runtime_test_package");
		TEST_ASSERT(lua_setupvalue(L, -2, 1) != nullptr);
		lua_pushinteger(L, 10);
		lua_setglobal(L, "base_value");
		TEST_ASSERT(lua_pcall(L, 0, 0, 0) == LUA_OK);
		lua_settop(L, 0);
		TEST_ASSERT_EQUALS(std::string("nil"), Eval("quest_value"));
		lua_getfield(L, LUA_REGISTRYINDEX, "lua_runtime_test_package");
		lua_getfield(L, -1, "quest_value");
		TEST_ASSERT_EQUALS(15, static_cast<int>(lua_tointeger(L, -1)));
		lua_settop(L, 0);
	}

	void ProcessFunctionsRemovedTest()
	{
		// H5-4d (zone-hosts.md 3.7): a zone host's quest states have no os.exit, os.execute, io.popen, os.setlocale.
		// Before the call they are there (the suite's state is luaL_openlibs as the zone's was).
		TEST_ASSERT_EQUALS(std::string("function"), Eval("type(os.exit)"));
		LuaRemoveProcessFunctions(L);
		for (const char *name : {"os.exit", "os.execute", "io.popen", "os.setlocale", "require('os').exit",
			"package.loaded.io.popen", "package.loadlib", "require('package').loadlib"}) {
			TEST_ASSERT_EQUALS(std::string("nil"), Eval(std::string("type(") + name + ")"));
		}
		// a quest calling one gets an error, and this process (the zone) is still running to see it
		TEST_ASSERT_EQUALS(
			std::string("false attempt to call a nil value (field 'exit')"),
			Eval("(function() local ok, err = pcall(function() os.exit(1) end) "
				 "return tostring(ok) .. ' ' .. tostring(err):gsub('^[^:]*:%d+: ', '') end)()"));
		TEST_ASSERT_EQUALS(std::string("false"), Eval("pcall(os.execute, 'true')"));
		TEST_ASSERT_EQUALS(std::string("false"), Eval("pcall(package.loadlib, 'libc.so.6', 'exit')"));
		// require() and its searchers stay (lua_modules, C modules on package.cpath)
		TEST_ASSERT_EQUALS(std::string("function"), Eval("type(require)"));
		TEST_ASSERT_EQUALS(std::string("4"), Eval("#package.searchers"));
		// the rest of os and io stays: quests read the clock and the environment, and open files
		for (const char *name : {"os.time", "os.date", "os.clock", "os.getenv", "os.remove", "io.open", "io.write"}) {
			TEST_ASSERT_EQUALS(std::string("function"), Eval(std::string("type(") + name + ")"));
		}
		// a state without the libraries is left alone
		lua_State *bare = luaL_newstate();
		LuaRemoveProcessFunctions(bare);
		TEST_ASSERT_EQUALS(0, lua_gettop(bare));
		lua_close(bare);
	}
};
