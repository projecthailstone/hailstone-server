#pragma once

// The `quest` table: Perl's quest:: API for Lua (zone/lua_quest_api.cpp, generated from the Perl wrappers, and
// zone/lua_quest_api_extra.cpp), and the quest format's registration calls. docs/server/quests.md

#ifdef LUA_EQEMU

#include "luabind/luabind.hpp"

struct lua_State;

luabind::scope lua_register_quest_api();
luabind::scope lua_register_quest_api_extra();

// Adds the functions luabind cannot express (variable arguments, tables in and out) to the quest table. Called after
// the luabind registration.
void lua_register_quest_api_raw(lua_State* L);

#endif
