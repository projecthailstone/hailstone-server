// quest_runner_lua: runs utils/quests/runner/runner.lua on the zone's Lua (Lua 5.5 with the 5.1 compatibility the
// quests get in the zone, zone/lua_compat.cpp). docs/server/quest-tests.md
//
//   quest_runner_lua runner.lua CASE.json
//
// It also gives runner.lua the quest data compiler (docs/server/quest-data.md section 8), the code world publishes
// with, without the reference checks (they need the content database):
//   hs_quest_compile(json_text) -> body | nil, "error\nerror..."

#include "common/quest_data_compile.h"
#include "zone/lua_compat.h"

#include "lua.hpp"

#include <cstdio>
#include <string>

namespace {

int QuestCompile(lua_State* L)
{
	size_t len = 0;
	const char* text = luaL_checklstring(L, 1, &len);
	std::string body;
	std::string errors;
	{
		const auto r = hs::quests::data::Compile(std::string_view(text, len));
		if (r.ok()) {
			body = r.body;
		}
		for (const auto& e : r.errors) {
			errors += (errors.empty() ? "" : "\n") + e;
		}
	}
	if (!body.empty()) {
		lua_pushlstring(L, body.data(), body.size());
		return 1;
	}
	lua_pushnil(L);
	lua_pushlstring(L, errors.data(), errors.size());
	return 2;
}

} // namespace

int main(int argc, char** argv)
{
	if (argc < 3) {
		std::fprintf(stderr, "usage: %s runner.lua CASE.json\n", argv[0]);
		return 2;
	}
	lua_State* L = luaL_newstate();
	luaL_openlibs(L);
	LuaRemoveProcessFunctions(L); // as the zone's quest state (zone-hosts.md 3.7)
	const auto compat = LuaOpenCompat51(L);
	if (!compat.empty()) {
		std::fprintf(stderr, "compat: %s\n", compat.c_str());
		return 1;
	}
	lua_createtable(L, argc, 0);
	for (int i = 0; i < argc; ++i) {
		lua_pushstring(L, argv[i]);
		lua_rawseti(L, -2, i - 1); // as the lua program: arg[0] is the script
	}
	lua_setglobal(L, "arg");
	lua_register(L, "hs_quest_compile", QuestCompile);
	if (luaL_dofile(L, argv[1]) != LUA_OK) {
		std::fprintf(stderr, "%s\n", lua_tostring(L, -1));
		lua_close(L);
		return 1;
	}
	lua_close(L);
	return 0;
}
