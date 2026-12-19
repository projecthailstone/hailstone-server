// The parts of the `quest` table (zone/lua_quest_api.h) that Perl's wrappers wrote with Perl values or object
// pointers: tables in and out, variable arguments, and Mob arguments.

#ifdef LUA_EQEMU

#include "zone/lua_quest_api.h"

#include "common/strings.h"
#include "zone/client.h"
#include "zone/lua_mob.h"
#include "zone/npc.h"
#include "zone/questmgr.h"
#include "zone/quest_data.h"
#include "zone/zone.h"

#include "lua.hpp"

#include "hs_perl_lua.h" // zone/lua/hs_perl.lua
#include "hs_quest_data_lua.h" // zone/lua/hs_quest_data.lua

#include <map>
#include <string>
#include <vector>

#include "zone/zone_globals.h"

namespace {

// quest.faction_level(): what Perl quests had in $faction, the client's faction level with the NPC (1 ally ..
// 9 scowls), or nil when there is none (zone/embparser.cpp ExportMobVariables)
int QuestFactionLevel(lua_State* L)
{
	Client* c   = quest_manager.GetInitiator();
	Mob*    npc = quest_manager.GetOwner();
	if (!c || !npc || !npc->IsNPC()) {
		lua_pushnil(L);
		return 1;
	}
	const auto fac = c->GetFactionLevel(
		c->CharacterID(), npc->GetID(), c->GetFactionRace(), c->GetClass(), c->GetDeity(),
		npc->CastToNPC()->GetPrimaryFaction(), npc
	);
	if (fac == 0) {
		lua_pushnil(L);
	}
	else {
		lua_pushinteger(L, static_cast<lua_Integer>(fac));
	}
	return 1;
}

void QuestSetTimerMob(std::string name, uint32 seconds, Lua_Mob m) { quest_manager.settimer(name, seconds, m); }
void QuestSetTimerMSMob(std::string name, uint32 ms, Lua_Mob m) { quest_manager.settimerMS(name, ms, m); }

// quest.ChooseRandom(a, b, c, ...): one of its arguments (Perl passed a list)
int QuestChooseRandom(lua_State* L)
{
	const int n = lua_gettop(L);
	if (n == 0) {
		return 0;
	}
	const int pick = zone ? zone->random.Int(1, n) : 1;
	lua_pushvalue(L, pick);
	return 1;
}

// Integer list from a table's array part.
std::vector<int> IntList(lua_State* L, int index)
{
	std::vector<int> out;
	luaL_checktype(L, index, LUA_TTABLE);
	const auto n = lua_rawlen(L, index);
	for (lua_Unsigned i = 1; i <= n; ++i) {
		lua_rawgeti(L, index, static_cast<lua_Integer>(i));
		out.push_back(static_cast<int>(luaL_checkinteger(L, -1)));
		lua_pop(L, 1);
	}
	return out;
}

// quest.handin({[item_id] = count, ...})
int QuestHandin(lua_State* L)
{
	luaL_checktype(L, 1, LUA_TTABLE);
	std::map<std::string, uint32> handin;
	lua_pushnil(L);
	while (lua_next(L, 1)) {
		lua_pushvalue(L, -2); // tostring on a copy, not the key lua_next continues from
		const char* key = lua_tostring(L, -1);
		if (key && !Strings::EqualFold(key, "0")) {
			handin[key] = static_cast<uint32>(lua_tointeger(L, -2));
		}
		lua_pop(L, 2);
	}
	lua_pushboolean(L, quest_manager.handin(handin));
	return 1;
}

// quest.taskselector({task_id, ...})
int QuestTaskSelector(lua_State* L)
{
	auto tasks = IntList(L, 1);
	if (tasks.size() > MAXCHOOSERENTRIES) {
		return luaL_error(L, "Exceeded max number of task offers [%d]", MAXCHOOSERENTRIES);
	}
	quest_manager.taskselector(tasks);
	return 0;
}

int QuestTaskSelectorNoCooldown(lua_State* L)
{
	auto tasks = IntList(L, 1);
	if (tasks.size() > MAXCHOOSERENTRIES) {
		tasks.resize(MAXCHOOSERENTRIES);
	}
	quest_manager.taskselector(tasks, true);
	return 0;
}

// quest.commify(number or text)
int QuestCommify(lua_State* L)
{
	const char* s = luaL_tolstring(L, 1, nullptr);
	const auto out = Strings::Commify(s ? s : "");
	lua_pushstring(L, out.c_str());
	return 1;
}

// quest.convert_money_to_string({platinum=, gold=, silver=, copper=})
int QuestConvertMoneyToString(lua_State* L)
{
	luaL_checktype(L, 1, LUA_TTABLE);
	uint64 v[4] = {};
	const char* keys[4] = {"platinum", "gold", "silver", "copper"};
	for (int i = 0; i < 4; ++i) {
		lua_getfield(L, 1, keys[i]);
		v[i] = static_cast<uint64>(lua_isnumber(L, -1) ? lua_tointeger(L, -1) : 0);
		lua_pop(L, 1);
	}
	if (!v[0] && !v[1] && !v[2] && !v[3]) {
		lua_pushstring(L, "");
		return 1;
	}
	const auto out = Strings::Money(v[0], v[1], v[2], v[3]);
	lua_pushstring(L, out.c_str());
	return 1;
}

// The quest format (docs/server/quests.md): quest.npc(target, {say = function(e) ... end, trade = ...}) and the
// like. The handlers become the script's event_<name> functions, so they are dispatched as any Lua quest's are; the
// target is what the script store's index reads to attach the script (it is not checked here).
int QuestRegister(lua_State* L)
{
	luaL_checktype(L, 2, LUA_TTABLE);
	// the calling chunk's environment: its first upvalue (_ENV), as LuaParser::LoadScript set it
	lua_Debug ar;
	if (!lua_getstack(L, 1, &ar) || !lua_getinfo(L, "f", &ar)) {
		return luaL_error(L, "quest registration must be called from a quest script");
	}
	const char* up = lua_getupvalue(L, -1, 1);
	if (!up || !lua_istable(L, -1)) {
		return luaL_error(L, "quest registration must be called from a quest script's main chunk");
	}
	const int env = lua_gettop(L);
	lua_pushnil(L);
	while (lua_next(L, 2)) {
		if (lua_type(L, -2) == LUA_TSTRING && lua_isfunction(L, -1)) {
			// a handler quest.data installed is not replaced (quest-data.md 3.8: a say is data or Lua, not both)
			lua_pushfstring(L, "event_%s", lua_tostring(L, -2));
			lua_rawget(L, env);
			bool owned = false;
			{
				// the owner goes to the Lua stack and the std::string is gone before luaL_error longjmps
				const auto owner = hs::quests::data::ZoneQuests::OwnerOf(L, -1);
				lua_pop(L, 1);
				if (!owner.empty()) {
					lua_pushlstring(L, owner.data(), owner.size());
					owned = true;
				}
			}
			if (owned) {
				return luaL_error(L, "%s is quest data %s; remove one", lua_tostring(L, -3), lua_tostring(L, -1));
			}
			lua_pushfstring(L, "event_%s", lua_tostring(L, -2));
			lua_pushvalue(L, -2);
			lua_rawset(L, env);
		}
		lua_pop(L, 1);
	}
	lua_settop(L, 0);
	return 0;
}

int LoadHsPerl(lua_State* L)
{
	if (luaL_loadbuffer(L, kHsPerlLua, sizeof(kHsPerlLua) - 1, "=hs_perl") != LUA_OK) {
		return lua_error(L);
	}
	lua_call(L, 0, 1);
	return 1;
}

int LoadHsQuestData(lua_State* L)
{
	if (luaL_loadbuffer(L, kHsQuestDataLua, sizeof(kHsQuestDataLua) - 1, "=hs_quest_data") != LUA_OK) {
		return lua_error(L);
	}
	lua_call(L, 0, 1);
	return 1;
}

} // namespace

luabind::scope lua_register_quest_api_extra()
{
	return luabind::namespace_("quest")
	[(
		luabind::def("settimer", &QuestSetTimerMob),
		luabind::def("settimerMS", &QuestSetTimerMSMob)
	)];
}

void lua_register_quest_api_raw(lua_State* L)
{
	lua_getglobal(L, "quest");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		return;
	}
	const luaL_Reg functions[] = {
		{"ChooseRandom", QuestChooseRandom},
		{"handin", QuestHandin},
		{"taskselector", QuestTaskSelector},
		{"taskselector_nocooldown", QuestTaskSelectorNoCooldown},
		{"commify", QuestCommify},
		{"convert_money_to_string", QuestConvertMoneyToString},
		{"faction_level", QuestFactionLevel},
		{nullptr, nullptr},
	};
	luaL_setfuncs(L, functions, 0);
	for (const char* kind : {"npc", "global_npc", "player", "global_player", "item", "spell", "encounter", "zone",
	                         "global_zone", "bot", "global_bot", "merc", "global_merc"}) {
		lua_pushcfunction(L, QuestRegister);
		lua_setfield(L, -2, kind);
	}
	lua_pop(L, 1);

	// require("hs_perl"), the runtime of quests converted from Perl, and require("hs_quest_data"); add-on sandboxes
	// have no package library
	const int top = lua_gettop(L);
	if (lua_getglobal(L, "package") == LUA_TTABLE && lua_getfield(L, -1, "preload") == LUA_TTABLE) {
		lua_pushcfunction(L, LoadHsPerl);
		lua_setfield(L, -2, "hs_perl");
		// the quest data engine (docs/server/quest-data.md section 4), which quest.data requires
		lua_pushcfunction(L, LoadHsQuestData);
		lua_setfield(L, -2, "hs_quest_data");
		// quest.data(name [, hooks]) (quest-data.md 3.8): only quest states have it, not add-on sandboxes
		if (lua_getglobal(L, "quest") == LUA_TTABLE) {
			lua_pushcfunction(L, hs::quests::data::ZoneQuests::LuaQuestData);
			lua_setfield(L, -2, "data");
		}
	}
	lua_settop(L, top);
}

#endif
