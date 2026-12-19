#ifdef LUA_EQEMU

#include "zone/addon_host.h"

#include "common/zone_state/addon_records.h"

#include "common/database/engine_ddl.h"
#include "common/eqemu_logsys.h"
#include "common/hs_db_unit.h"
#include "common/path_manager.h"
#include "common/rulesys.h"
#include "common/servertalk.h"
#include "common/strings.h"
#include "zone/addon_sql.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/lua_bot.h"
#include "zone/lua_client.h"
#include "zone/lua_merc.h"
#include "zone/lua_mob.h"
#include "zone/lua_npc.h"
#include "zone/lua_parser.h"
#include "zone/masterentity.h"
#include "zone/questmgr.h"
#include "zone/worldserver.h"
#include "zone/zone.h"
#include "zone/zonedb.h"

#include "lua.hpp"
#include "luabind/luabind.hpp"
#include "luabind/object.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>

#include "zone/zone_globals.h"

namespace hs {

namespace {

constexpr const char* kAddonKey = "hailstorm.addon";
constexpr std::size_t kMaxRecentErrors = 20;
constexpr std::size_t kMaxPayload = 8192;
// tag bytes: only their addresses are used (light userdata keys), so they are constant and shared
const char kCancelTag   = 'c';
const char kOverrideTag = 'o';

// Graveyard: an add-on taken out while one of its calls may still be on the C stack (it disabled itself, a handler
// reloaded it) is kept until no add-on call is running.
thread_local std::vector<std::unique_ptr<Addon>> g_graveyard;
thread_local int g_calling = 0;

struct CallScope {
	CallScope() { ++g_calling; }
	~CallScope() { --g_calling; }
};

Addon* SelfOf(lua_State* L)
{
	lua_getfield(L, LUA_REGISTRYINDEX, kAddonKey);
	auto* a = static_cast<Addon*>(lua_touserdata(L, -1));
	lua_pop(L, 1);
	return a;
}

Addon& Self(lua_State* L)
{
	Addon* a = SelfOf(L);
	if (!a) {
		luaL_error(L, "not an add-on's state");
	}
	return *a;
}

void NeedCap(lua_State* L, Addon& a, const char* cap, const char* what)
{
	if (!a.Has(cap)) {
		luaL_error(L, "%s needs the %s capability, which add-on %s was not granted", what, cap, a.Name().c_str());
	}
}

std::string Trimmed(std::string s)
{
	return Strings::Trim(s);
}

bool PlainName(std::string_view s, std::size_t max = 48)
{
	return !s.empty() && s.size() <= max &&
	       std::all_of(s.begin(), s.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.'; });
}

void SetInt(lua_State* L, const char* k, lua_Integer v)
{
	lua_pushinteger(L, v);
	lua_setfield(L, -2, k);
}

void SetNum(lua_State* L, const char* k, double v)
{
	lua_pushnumber(L, v);
	lua_setfield(L, -2, k);
}

void SetStr(lua_State* L, const char* k, std::string_view v)
{
	lua_pushlstring(L, v.data(), v.size());
	lua_setfield(L, -2, k);
}

void SetBool(lua_State* L, const char* k, bool v)
{
	lua_pushboolean(L, v);
	lua_setfield(L, -2, k);
}

// What the read capability shows of a mob: a table of plain values.
void PushSnapshot(lua_State* L, Mob* m)
{
	if (!m) {
		lua_pushnil(L);
		return;
	}
	lua_createtable(L, 0, 20);
	SetInt(L, "id", m->GetID());
	SetStr(L, "name", m->GetName());
	SetStr(L, "clean_name", m->GetCleanName());
	SetInt(L, "level", m->GetLevel());
	SetInt(L, "class", m->GetClass());
	SetInt(L, "race", m->GetRace());
	SetInt(L, "hp", m->GetHP());
	SetInt(L, "max_hp", m->GetMaxHP());
	SetNum(L, "hp_ratio", m->GetHPRatio());
	SetNum(L, "x", m->GetX());
	SetNum(L, "y", m->GetY());
	SetNum(L, "z", m->GetZ());
	SetNum(L, "heading", m->GetHeading());
	SetBool(L, "is_client", m->IsClient());
	SetBool(L, "is_npc", m->IsNPC() && !m->IsBot() && !m->IsMerc());
	SetBool(L, "is_bot", m->IsBot());
	SetBool(L, "is_merc", m->IsMerc());
	if (m->IsNPC()) {
		SetInt(L, "npc_type_id", m->GetNPCTypeID());
	}
	if (m->IsClient()) {
		SetInt(L, "character_id", m->CastToClient()->CharacterID());
		SetInt(L, "account_id", m->CastToClient()->AccountID());
		SetInt(L, "admin", m->CastToClient()->Admin());
	}
}

// What the act capability gets: the quest bindings' object.
void PushObject(lua_State* L, Mob* m)
{
	if (!m) {
		lua_pushnil(L);
		return;
	}
	try {
		if (m->IsClient()) {
			luabind::adl::object(L, Lua_Client(m->CastToClient())).push(L);
		} else if (m->IsBot()) {
			luabind::adl::object(L, Lua_Bot(m->CastToBot())).push(L);
		} else if (m->IsMerc()) {
			luabind::adl::object(L, Lua_Merc(m->CastToMerc())).push(L);
		} else if (m->IsNPC()) {
			luabind::adl::object(L, Lua_NPC(m->CastToNPC())).push(L);
		} else {
			luabind::adl::object(L, Lua_Mob(m)).push(L);
		}
	} catch (const std::exception&) {
		lua_pushnil(L);
	}
}

void PushMob(lua_State* L, Addon& a, Mob* m)
{
	if (a.Has("act")) {
		PushObject(L, m);
	} else if (a.Has("read")) {
		PushSnapshot(L, m);
	} else if (m) {
		lua_createtable(L, 0, 1);
		SetInt(L, "id", m->GetID());
	} else {
		lua_pushnil(L);
	}
}

// An entity id from a number, a snapshot table's id, or an object's GetID().
int EntityIdArg(lua_State* L, int index)
{
	index = lua_absindex(L, index);
	if (lua_isinteger(L, index) || lua_isnumber(L, index)) {
		return static_cast<int>(lua_tointeger(L, index));
	}
	if (lua_istable(L, index)) {
		lua_getfield(L, index, "id");
		int id = static_cast<int>(lua_tointeger(L, -1));
		lua_pop(L, 1);
		return id;
	}
	if (lua_isuserdata(L, index)) {
		lua_getfield(L, index, "GetID");
		if (lua_isfunction(L, -1)) {
			lua_pushvalue(L, index);
			lua_call(L, 1, 1);
			int id = static_cast<int>(lua_tointeger(L, -1));
			lua_pop(L, 1);
			return id;
		}
		lua_pop(L, 1);
	}
	return luaL_argerror(L, index, "an entity id, or a mob");
}

// --- hs.* --------------------------------------------------------------------------------------------------------

int l_log(lua_State* L)
{
	Addon& a = Self(L);
	std::string line;
	for (int i = 1; i <= lua_gettop(L); ++i) {
		size_t n       = 0;
		const char* s = luaL_tolstring(L, i, &n);
		if (i > 1) line += ' ';
		line.append(s, n);
		lua_pop(L, 1);
	}
	LogInfo("[addon {}] {}", a.Name(), line);
	return 0;
}

int l_has(lua_State* L)
{
	lua_pushboolean(L, Self(L).Has(luaL_checkstring(L, 1)));
	return 1;
}

int l_time(lua_State* L)
{
	lua_pushinteger(L, AddonHost::NowMs());
	return 1;
}

int l_now(lua_State* L)
{
	lua_pushinteger(L, static_cast<lua_Integer>(std::time(nullptr)));
	return 1;
}

EventFilter FilterArg(lua_State* L, int index, int* priority)
{
	EventFilter f;
	if (lua_istable(L, index)) {
		auto field = [&](const char* k) -> lua_Integer {
			lua_getfield(L, index, k);
			lua_Integer v = lua_isnil(L, -1) ? 0 : luaL_checkinteger(L, -1);
			lua_pop(L, 1);
			return v;
		};
		*priority  = static_cast<int>(field("priority"));
		f.npc_id   = static_cast<std::uint32_t>(field("npc_id"));
		f.zone_id  = static_cast<std::uint32_t>(field("zone_id"));
		f.item_id  = static_cast<std::uint32_t>(field("item_id"));
		f.spell_id = static_cast<std::int32_t>(field("spell_id"));
	} else if (!lua_isnoneornil(L, index)) {
		luaL_argerror(L, index, "options are a table");
	}
	return f;
}

// hs.on(event, fn [, {priority=, npc_id=, zone_id=, item_id=, spell_id=}]) -> id
int l_on(lua_State* L)
{
	Addon& a = Self(L);
	NeedCap(L, a, "events", "hs.on");
	std::string name = luaL_checkstring(L, 1);
	luaL_checktype(L, 2, LUA_TFUNCTION);
	if (!ParseEventName(name)) {
		return luaL_error(L, "hs.on: no event is called '%s'", name.c_str());
	}
	Addon::Sub s;
	s.event  = name;
	s.filter = FilterArg(L, 3, &s.priority);
	lua_pushvalue(L, 2);
	s.ref = luaL_ref(L, LUA_REGISTRYINDEX);
	a.subs.push_back(s);
	a.host->Attach(a); // registered after loading: on the bus at once
	lua_pushinteger(L, static_cast<lua_Integer>(a.subs.size()));
	return 1;
}

int l_formula(lua_State* L)
{
	Addon& a = Self(L);
	NeedCap(L, a, "events", "hs.formula");
	NeedCap(L, a, "act", "hs.formula");
	std::string name = luaL_checkstring(L, 1);
	luaL_checktype(L, 2, LUA_TFUNCTION);
	if (!FormulaExists(name)) {
		return luaL_error(L, "hs.formula: no formula is called '%s'", name.c_str());
	}
	Addon::Sub s;
	s.event   = name;
	s.formula = true;
	FilterArg(L, 3, &s.priority);
	lua_pushvalue(L, 2);
	s.ref = luaL_ref(L, LUA_REGISTRYINDEX);
	a.subs.push_back(s);
	a.host->Attach(a);
	lua_pushinteger(L, static_cast<lua_Integer>(a.subs.size()));
	return 1;
}

int l_off(lua_State* L)
{
	Addon& a          = Self(L);
	lua_Integer index = luaL_checkinteger(L, 1);
	if (index < 1 || index > static_cast<lua_Integer>(a.subs.size()) || a.subs[index - 1].ref == LUA_NOREF) {
		lua_pushboolean(L, 0);
		return 1;
	}
	auto& s = a.subs[index - 1];
	if (s.id) {
		a.host->Bus().Unsubscribe(s.id);
	}
	luaL_unref(L, LUA_REGISTRYINDEX, s.ref);
	s.ref = LUA_NOREF;
	s.id  = 0;
	lua_pushboolean(L, 1);
	return 1;
}

// hs.timer.start(name, ms [, {repeat = bool, data = plain}]), hs.timer.stop(name), hs.timer.active(name)
int l_timer_start(lua_State* L)
{
	Addon& a         = Self(L);
	std::string name = luaL_checkstring(L, 1);
	lua_Integer ms   = luaL_checkinteger(L, 2);
	if (!PlainName(name)) {
		return luaL_error(L, "hs.timer.start: a timer's name is 1 to 48 of a-z 0-9 _ .");
	}
	if (ms < 1) ms = 1;
	Addon::Timer t;
	t.interval_ms = ms;
	t.due_ms      = AddonHost::NowMs() + ms;
	if (lua_istable(L, 3)) {
		lua_getfield(L, 3, "repeat");
		t.repeat = lua_toboolean(L, -1);
		lua_pop(L, 1);
		lua_getfield(L, 3, "data");
		std::string error;
		if (!SerializeValue(L, -1, t.data, &error, "data")) {
			return luaL_error(L, "hs.timer.start: %s", error.c_str());
		}
		lua_pop(L, 1);
	} else {
		t.data = "n";
	}
	if (a.timers.size() >= 256 && !a.timers.count(name)) {
		return luaL_error(L, "hs.timer.start: an add-on has at most 256 timers");
	}
	a.timers[name] = std::move(t);
	return 0;
}

int l_timer_stop(lua_State* L)
{
	lua_pushboolean(L, Self(L).timers.erase(luaL_checkstring(L, 1)) > 0);
	return 1;
}

int l_timer_active(lua_State* L)
{
	lua_pushboolean(L, Self(L).timers.count(luaL_checkstring(L, 1)) > 0);
	return 1;
}

// hs.on_timer(name, fn)
int l_on_timer(lua_State* L)
{
	Addon& a         = Self(L);
	std::string name = luaL_checkstring(L, 1);
	luaL_checktype(L, 2, LUA_TFUNCTION);
	auto it = a.timer_handlers.find(name);
	if (it != a.timer_handlers.end()) {
		luaL_unref(L, LUA_REGISTRYINDEX, it->second);
	}
	lua_pushvalue(L, 2);
	a.timer_handlers[name] = luaL_ref(L, LUA_REGISTRYINDEX);
	return 0;
}

// hs.command(name, fn [, {level = n, help = text}]): #name
int l_command(lua_State* L)
{
	Addon& a = Self(L);
	NeedCap(L, a, "commands", "hs.command");
	std::string name = luaL_checkstring(L, 1);
	luaL_checktype(L, 2, LUA_TFUNCTION);
	if (!PlainName(name, 32) || name.find('.') != std::string::npos) {
		return luaL_error(L, "hs.command: a command's name is 1 to 32 of a-z 0-9 _");
	}
	Addon::Command c;
	if (lua_istable(L, 3)) {
		lua_getfield(L, 3, "level");
		c.level = static_cast<int>(luaL_optinteger(L, -1, 0));
		lua_getfield(L, 3, "help");
		c.help = luaL_optstring(L, -1, "");
		lua_pop(L, 2);
	}
	lua_pushvalue(L, 2);
	c.ref = luaL_ref(L, LUA_REGISTRYINDEX);
	auto it = a.commands.find(name);
	if (it != a.commands.end()) {
		luaL_unref(L, LUA_REGISTRYINDEX, it->second.ref);
	}
	a.commands[name] = c;
	return 0;
}

int l_export(lua_State* L)
{
	Addon& a         = Self(L);
	std::string name = luaL_checkstring(L, 1);
	luaL_checktype(L, 2, LUA_TFUNCTION);
	if (!PlainName(name)) {
		return luaL_error(L, "hs.export: a function's name is 1 to 48 of a-z 0-9 _ .");
	}
	auto it = a.exports.find(name);
	if (it != a.exports.end()) {
		luaL_unref(L, LUA_REGISTRYINDEX, it->second);
	}
	lua_pushvalue(L, 2);
	a.exports[name] = luaL_ref(L, LUA_REGISTRYINDEX);
	return 0;
}

// hs.call(addon, name, ...) -> its results: plain data each way.
int l_call(lua_State* L)
{
	Addon& a           = Self(L);
	std::string target = luaL_checkstring(L, 1);
	std::string fname  = luaL_checkstring(L, 2);
	Addon* b           = a.host->Find(target);
	if (!b || !b->active) {
		return luaL_error(L, "hs.call: add-on %s is not running", target.c_str());
	}
	auto it = b->exports.find(fname);
	if (it == b->exports.end()) {
		return luaL_error(L, "hs.call: add-on %s has no function %s", target.c_str(), fname.c_str());
	}
	int nargs = lua_gettop(L) - 2;
	lua_createtable(L, nargs, 0);
	for (int i = 0; i < nargs; ++i) {
		lua_pushvalue(L, 3 + i);
		lua_rawseti(L, -2, i + 1);
	}
	std::string args, error;
	if (!SerializeValue(L, -1, args, &error, "arguments")) {
		return luaL_error(L, "hs.call: %s", error.c_str());
	}
	lua_pop(L, 1);

	lua_State* T = b->sandbox->L();
	int top      = lua_gettop(T);
	lua_rawgeti(T, LUA_REGISTRYINDEX, it->second);
	if (!DeserializeValue(T, args, &error)) {
		lua_settop(T, top);
		return luaL_error(L, "hs.call: %s", error.c_str());
	}
	int n = static_cast<int>(luaL_len(T, -1));
	for (int i = 1; i <= n; ++i) {
		lua_rawgeti(T, top + 2, i);
	}
	lua_remove(T, top + 2);
	bool ok;
	{
		CallScope scope;
		ok = b->sandbox->Call(n, LUA_MULTRET, &error);
	}
	if (!ok) {
		lua_settop(T, top);
		a.host->ReportError(*b, "hs.call " + fname + ": " + error);
		return luaL_error(L, "hs.call: %s.%s failed: %s", target.c_str(), fname.c_str(), error.c_str());
	}
	int nres = lua_gettop(T) - top;
	lua_createtable(T, nres, 0);
	for (int i = 0; i < nres; ++i) {
		lua_pushvalue(T, top + 1 + i);
		lua_rawseti(T, -2, i + 1);
	}
	std::string results;
	bool saved = SerializeValue(T, -1, results, &error, "results");
	lua_settop(T, top);
	if (!saved) {
		return luaL_error(L, "hs.call: %s.%s: %s", target.c_str(), fname.c_str(), error.c_str());
	}
	if (!DeserializeValue(L, results, &error)) {
		return luaL_error(L, "hs.call: %s", error.c_str());
	}
	int r = lua_gettop(L);
	int count = static_cast<int>(luaL_len(L, r));
	for (int i = 1; i <= count; ++i) {
		lua_rawgeti(L, r, i);
	}
	return count;
}

void PushSettingValue(lua_State* L, hailstone::AddonSettingType type, const std::string& v)
{
	switch (type) {
		case hailstone::AddonSettingType::Int: lua_pushinteger(L, std::stoll(v)); break;
		case hailstone::AddonSettingType::Number: lua_pushnumber(L, std::stod(v)); break;
		case hailstone::AddonSettingType::Bool: lua_pushboolean(L, v == "true"); break;
		default: lua_pushlstring(L, v.data(), v.size()); break;
	}
}

int l_setting_get(lua_State* L)
{
	Addon& a        = Self(L);
	std::string key = luaL_checkstring(L, 1);
	auto* s         = a.manifest.Setting(key);
	if (!s) {
		return luaL_error(L, "hs.settings.get: add-on %s has no setting %s", a.Name().c_str(), key.c_str());
	}
	auto v = a.host->GetSetting(a, key);
	PushSettingValue(L, s->type, v.value_or(s->default_value));
	return 1;
}

int l_setting_all(lua_State* L)
{
	Addon& a = Self(L);
	lua_createtable(L, 0, static_cast<int>(a.manifest.settings.size()));
	for (const auto& s : a.manifest.settings) {
		PushSettingValue(L, s.type, a.host->GetSetting(a, s.name).value_or(s.default_value));
		lua_setfield(L, -2, s.name.c_str());
	}
	return 1;
}

// SQL with each ? outside quotes replaced by the next argument, escaped.
bool BindSql(lua_State* L, const std::string& sql, int first, std::string& out, std::string* why)
{
	out.clear();
	int arg    = first;
	char quote = 0;
	for (std::size_t i = 0; i < sql.size(); ++i) {
		char c = sql[i];
		if (quote) {
			out.push_back(c);
			if (c == '\\' && i + 1 < sql.size()) out.push_back(sql[++i]);
			else if (c == quote) quote = 0;
			continue;
		}
		if (c == '\'' || c == '"') {
			quote = c;
			out.push_back(c);
			continue;
		}
		if (c != '?') {
			out.push_back(c);
			continue;
		}
		if (arg > lua_gettop(L)) {
			*why = "fewer arguments than ? in the statement";
			return false;
		}
		switch (lua_type(L, arg)) {
			case LUA_TNIL: out += "NULL"; break;
			case LUA_TBOOLEAN: out += lua_toboolean(L, arg) ? "1" : "0"; break;
			case LUA_TNUMBER:
				if (lua_isinteger(L, arg)) {
					out += std::to_string(lua_tointeger(L, arg));
				} else {
					double d = lua_tonumber(L, arg);
					if (!std::isfinite(d)) {
						*why = "a number argument is not finite";
						return false;
					}
					out += fmt::format("{:.17g}", d);
				}
				break;
			case LUA_TSTRING:
				out += "'" + Strings::Escape(lua_tostring(L, arg)) + "'";
				break;
			default:
				*why = std::string("a ") + luaL_typename(L, arg) + " argument cannot go in a statement";
				return false;
		}
		++arg;
	}
	if (arg <= lua_gettop(L)) {
		*why = "more arguments than ? in the statement";
		return false;
	}
	return true;
}

// hs.db.query(sql, ...): rows (an array of {column = text}) for a statement that returns them, else
// {affected = n, insert_id = n}.
int l_db_query(lua_State* L)
{
	Addon& a        = Self(L);
	NeedCap(L, a, "db", "hs.db.query");
	std::string raw = luaL_checkstring(L, 1);
	std::string prefix = AddonTablePrefix(a.Name());
	std::string expanded, bound, why;
	if (!ExpandAddonTables(raw, prefix, expanded, &why) || !AddonSqlAllowed(expanded, prefix, &why) ||
	    !BindSql(L, expanded, 2, bound, &why)) {
		return luaL_error(L, "hs.db.query: %s", why.c_str());
	}
	auto results = database.QueryDatabase(bound);
	if (!results.Success()) {
		return luaL_error(L, "hs.db.query: %s", results.ErrorMessage().c_str());
	}
	if (results.ColumnCount() == 0) {
		lua_createtable(L, 0, 2);
		SetInt(L, "affected", results.RowsAffected());
		SetInt(L, "insert_id", results.LastInsertedID());
		return 1;
	}
	std::vector<std::string> names;
	for (uint32 i = 0; i < results.ColumnCount(); ++i) {
		names.push_back(results.FieldName(static_cast<int>(i)));
	}
	lua_createtable(L, static_cast<int>(results.RowCount()), 0);
	int n = 0;
	for (auto row : results) {
		lua_createtable(L, 0, static_cast<int>(names.size()));
		for (std::size_t i = 0; i < names.size(); ++i) {
			if (row[i]) {
				lua_pushstring(L, row[i]);
			} else {
				lua_pushnil(L);
			}
			lua_setfield(L, -2, names[i].c_str());
		}
		lua_rawseti(L, -2, ++n);
	}
	return 1;
}

// hs.world.zone(), hs.world.players(), hs.world.entity(id)
int l_world_zone(lua_State* L)
{
	NeedCap(L, Self(L), "read", "hs.world.zone");
	if (!zone) {
		lua_pushnil(L);
		return 1;
	}
	lua_createtable(L, 0, 4);
	SetStr(L, "short_name", zone->GetShortName());
	SetStr(L, "long_name", zone->GetLongName());
	SetInt(L, "id", zone->GetZoneID());
	SetInt(L, "instance_id", zone->GetInstanceID());
	return 1;
}

int l_world_players(lua_State* L)
{
	Addon& a = Self(L);
	NeedCap(L, a, "read", "hs.world.players");
	lua_createtable(L, static_cast<int>(entity_list.GetClientList().size()), 0);
	int n = 0;
	for (const auto& [id, c] : entity_list.GetClientList()) {
		if (!c) continue;
		PushMob(L, a, c);
		lua_rawseti(L, -2, ++n);
	}
	return 1;
}

int l_world_entity(lua_State* L)
{
	Addon& a = Self(L);
	NeedCap(L, a, "read", "hs.world.entity");
	PushMob(L, a, entity_list.GetMob(static_cast<uint16>(luaL_checkinteger(L, 1))));
	return 1;
}

// hs.items.info(id), hs.items.give(player, item_id [, charges])
int l_items_info(lua_State* L)
{
	NeedCap(L, Self(L), "items", "hs.items.info");
	const auto* item = database.GetItem(static_cast<uint32>(luaL_checkinteger(L, 1)));
	if (!item) {
		lua_pushnil(L);
		return 1;
	}
	lua_createtable(L, 0, 10);
	SetInt(L, "id", item->ID);
	SetStr(L, "name", item->Name);
	SetInt(L, "icon", item->Icon);
	SetInt(L, "weight", item->Weight);
	SetInt(L, "price", item->Price);
	SetInt(L, "classes", item->Classes);
	SetInt(L, "races", item->Races);
	SetInt(L, "slots", item->Slots);
	SetInt(L, "stack_size", item->StackSize);
	SetBool(L, "no_drop", item->NoDrop == 0);
	return 1;
}

int l_items_give(lua_State* L)
{
	NeedCap(L, Self(L), "items", "hs.items.give");
	int id       = EntityIdArg(L, 1);
	auto item_id = static_cast<uint32>(luaL_checkinteger(L, 2));
	auto charges = static_cast<int16>(luaL_optinteger(L, 3, -1));
	Client* c    = entity_list.GetClientByID(static_cast<uint16>(id));
	if (!c || !database.GetItem(item_id)) {
		lua_pushboolean(L, 0);
		return 1;
	}
	lua_pushboolean(L, c->SummonItem(item_id, charges));
	return 1;
}

// hs.mob(id): the quest object (act)
int l_mob(lua_State* L)
{
	NeedCap(L, Self(L), "act", "hs.mob");
	PushObject(L, entity_list.GetMob(static_cast<uint16>(luaL_checkinteger(L, 1))));
	return 1;
}

// hs.net.send(player, payload), hs.net.on_message(fn(player, payload))
int l_net_send(lua_State* L)
{
	Addon& a = Self(L);
	NeedCap(L, a, "net", "hs.net.send");
	int id      = EntityIdArg(L, 1);
	size_t len  = 0;
	const char* payload = luaL_checklstring(L, 2, &len);
	if (len > kMaxPayload) {
		return luaL_error(L, "hs.net.send: a message is at most %d bytes", static_cast<int>(kMaxPayload));
	}
	Client* c = entity_list.GetClientByID(static_cast<uint16>(id));
	if (!c) {
		lua_pushboolean(L, 0);
		return 1;
	}
	const std::string& name = a.Name();
	EQApplicationPacket packet(OP_HailstoneAddonMessage, static_cast<uint32>(1 + name.size() + 2 + len));
	uint8* p = packet.pBuffer;
	*p++     = static_cast<uint8>(name.size());
	std::memcpy(p, name.data(), name.size());
	p += name.size();
	*p++ = static_cast<uint8>(len & 0xff);
	*p++ = static_cast<uint8>((len >> 8) & 0xff);
	std::memcpy(p, payload, len);
	c->QueuePacket(&packet);
	lua_pushboolean(L, 1);
	return 1;
}

int l_net_on_message(lua_State* L)
{
	Addon& a = Self(L);
	NeedCap(L, a, "net", "hs.net.on_message");
	luaL_checktype(L, 1, LUA_TFUNCTION);
	if (a.net_handler != LUA_NOREF) {
		luaL_unref(L, LUA_REGISTRYINDEX, a.net_handler);
	}
	lua_pushvalue(L, 1);
	a.net_handler = luaL_ref(L, LUA_REGISTRYINDEX);
	return 0;
}

// hs.cross_zone.send(zone_short_name or "*", payload), hs.cross_zone.on_message(fn(from_zone, payload))
int l_cross_zone_send(lua_State* L)
{
	Addon& a = Self(L);
	NeedCap(L, a, "cross_zone", "hs.cross_zone.send");
	std::string to   = luaL_checkstring(L, 1);
	size_t len       = 0;
	const char* data = luaL_checklstring(L, 2, &len);
	if (len > kMaxPayload) {
		return luaL_error(L, "hs.cross_zone.send: a message is at most %d bytes", static_cast<int>(kMaxPayload));
	}
	if (to.size() > 32 || to.empty()) {
		return luaL_error(L, "hs.cross_zone.send: a zone's short name, or *");
	}
	auto pack = std::make_unique<ServerPacket>(ServerOP_HailstoneAddon, static_cast<uint32>(sizeof(ServerHailstoneAddon_Struct) + len));
	auto* s   = reinterpret_cast<ServerHailstoneAddon_Struct*>(pack->pBuffer);
	strn0cpy(s->addon, a.Name().c_str(), sizeof(s->addon));
	strn0cpy(s->from_zone, zone ? zone->GetShortName() : "", sizeof(s->from_zone));
	strn0cpy(s->to_zone, to.c_str(), sizeof(s->to_zone));
	s->from_zone_id     = zone ? zone->GetZoneID() : 0;
	s->from_instance_id = zone ? zone->GetInstanceID() : 0;
	s->length           = static_cast<uint32>(len);
	std::memcpy(s->payload, data, len);
	lua_pushboolean(L, worldserver.SendPacket(pack.get()));
	return 1;
}

int l_cross_zone_on_message(lua_State* L)
{
	Addon& a = Self(L);
	NeedCap(L, a, "cross_zone", "hs.cross_zone.on_message");
	luaL_checktype(L, 1, LUA_TFUNCTION);
	if (a.cross_zone_handler != LUA_NOREF) {
		luaL_unref(L, LUA_REGISTRYINDEX, a.cross_zone_handler);
	}
	lua_pushvalue(L, 1);
	a.cross_zone_handler = luaL_ref(L, LUA_REGISTRYINDEX);
	return 0;
}

// hs.admin.reload(name), hs.admin.disable(name [, why]), hs.admin.enable(name), hs.admin.status()
int l_admin_reload(lua_State* L)
{
	Addon& a = Self(L);
	NeedCap(L, a, "admin", "hs.admin.reload");
	std::string error;
	bool ok = a.host->Reload(luaL_checkstring(L, 1), &error);
	lua_pushboolean(L, ok);
	lua_pushstring(L, error.c_str());
	return 2;
}

int l_admin_disable(lua_State* L)
{
	Addon& a = Self(L);
	NeedCap(L, a, "admin", "hs.admin.disable");
	std::string name = luaL_checkstring(L, 1);
	std::string why  = luaL_optstring(L, 2, "");
	lua_pushboolean(L, a.host->Disable(name, why.empty() ? "turned off by add-on " + a.Name() : why));
	return 1;
}

int l_admin_enable(lua_State* L)
{
	Addon& a = Self(L);
	NeedCap(L, a, "admin", "hs.admin.enable");
	std::string error;
	bool ok = a.host->Enable(luaL_checkstring(L, 1), &error);
	lua_pushboolean(L, ok);
	lua_pushstring(L, error.c_str());
	return 2;
}

// hs.save_state(): hs.state to the database now (it is also saved at the zone's shutdown) -> true, or false and why.
int l_save_state(lua_State* L)
{
	Addon& a = Self(L);
	std::string error;
	if (a.host->PersistState(a, &error)) {
		lua_pushboolean(L, 1);
		return 1;
	}
	lua_pushboolean(L, 0);
	lua_pushstring(L, error.c_str());
	return 2;
}

int l_admin_status(lua_State* L)
{
	Addon& a = Self(L);
	NeedCap(L, a, "admin", "hs.admin.status");
	auto status = a.host->Status();
	lua_createtable(L, static_cast<int>(status.size()), 0);
	int n = 0;
	for (const auto& s : status) {
		lua_createtable(L, 0, 6);
		SetStr(L, "name", s.name);
		SetStr(L, "version", s.version);
		SetStr(L, "state", s.state);
		SetInt(L, "memory", static_cast<lua_Integer>(s.memory));
		SetInt(L, "handlers", static_cast<lua_Integer>(s.handlers));
		SetInt(L, "errors", s.errors);
		lua_rawseti(L, -2, ++n);
	}
	return 1;
}

int l_reply(lua_State* L)
{
	auto id         = static_cast<uint16>(lua_tointeger(L, lua_upvalueindex(1)));
	const char* msg = luaL_checkstring(L, 1);
	if (Client* c = entity_list.GetClientByID(id)) {
		c->Message(Chat::White, msg);
	}
	return 0;
}

void SetFn(lua_State* L, const char* name, lua_CFunction f)
{
	lua_pushcfunction(L, f);
	lua_setfield(L, -2, name);
}

// The hs table, with what every add-on has and what its capabilities give (a function it may not call raises,
// naming the capability).
void InstallApi(lua_State* L, Addon& a)
{
	lua_pushlightuserdata(L, &a);
	lua_setfield(L, LUA_REGISTRYINDEX, kAddonKey);

	lua_createtable(L, 0, 32);
	SetStr(L, "name", a.Name());
	SetStr(L, "version", a.manifest.version_text);
	SetInt(L, "api", hailstone::kAddonApiVersion);
	SetStr(L, "host_version", hailstone::kAddonHostVersion);
	lua_pushlightuserdata(L, const_cast<char *>(&kCancelTag));
	lua_setfield(L, -2, "CANCEL");
	lua_pushlightuserdata(L, const_cast<char *>(&kOverrideTag));
	lua_setfield(L, -2, "OVERRIDE");
	SetFn(L, "log", l_log);
	SetFn(L, "has", l_has);
	SetFn(L, "time", l_time);
	SetFn(L, "now", l_now);
	SetFn(L, "on", l_on);
	SetFn(L, "off", l_off);
	SetFn(L, "formula", l_formula);
	SetFn(L, "on_timer", l_on_timer);
	SetFn(L, "command", l_command);
	SetFn(L, "export", l_export);
	SetFn(L, "call", l_call);
	SetFn(L, "mob", l_mob);
	SetFn(L, "save_state", l_save_state);

	lua_createtable(L, 0, 3);
	SetFn(L, "start", l_timer_start);
	SetFn(L, "stop", l_timer_stop);
	SetFn(L, "active", l_timer_active);
	lua_setfield(L, -2, "timer");

	lua_createtable(L, 0, 2);
	SetFn(L, "get", l_setting_get);
	SetFn(L, "all", l_setting_all);
	lua_setfield(L, -2, "settings");

	lua_createtable(L, 0, 1);
	SetFn(L, "query", l_db_query);
	lua_setfield(L, -2, "db");

	lua_createtable(L, 0, 3);
	SetFn(L, "zone", l_world_zone);
	SetFn(L, "players", l_world_players);
	SetFn(L, "entity", l_world_entity);
	lua_setfield(L, -2, "world");

	lua_createtable(L, 0, 2);
	SetFn(L, "info", l_items_info);
	SetFn(L, "give", l_items_give);
	lua_setfield(L, -2, "items");

	lua_createtable(L, 0, 2);
	SetFn(L, "send", l_net_send);
	SetFn(L, "on_message", l_net_on_message);
	lua_setfield(L, -2, "net");

	lua_createtable(L, 0, 2);
	SetFn(L, "send", l_cross_zone_send);
	SetFn(L, "on_message", l_cross_zone_on_message);
	lua_setfield(L, -2, "cross_zone");

	lua_createtable(L, 0, 4);
	SetFn(L, "reload", l_admin_reload);
	SetFn(L, "disable", l_admin_disable);
	SetFn(L, "enable", l_admin_enable);
	SetFn(L, "status", l_admin_status);
	lua_setfield(L, -2, "admin");

	lua_newtable(L);
	lua_setfield(L, -2, "state");

	lua_setglobal(L, "hs");
}

// The event's table: its name and data, the mob it is about and the other party as the add-on may see them, and,
// with act, every argument a quest gets.
void PushEvent(lua_State* L, Addon& a, const EventArgs& e)
{
	lua_createtable(L, 0, 12);
	SetStr(L, "event", EventName(e.source, e.event));
	SetStr(L, "data", e.data);
	SetInt(L, "extra_data", e.extra_data);
	if (e.npc_id) SetInt(L, "npc_id", e.npc_id);
	if (e.item_id) SetInt(L, "item_id", e.item_id);
	if (e.spell_id) SetInt(L, "spell_id", e.spell_id);
	if (!e.encounter.empty()) SetStr(L, "encounter", e.encounter);
	Mob* self = e.mob ? e.mob : (e.client ? static_cast<Mob*>(e.client) : nullptr);
	PushMob(L, a, self);
	lua_setfield(L, -2, "self");
	PushMob(L, a, e.init);
	lua_setfield(L, -2, "other");
	if (a.Has("act") && e.source != EventSource::Hook && e.event < _LargestEventID) {
		try {
			LuaParser::Instance()->PushEventArgs(L, e);
		} catch (const std::exception&) {
		}
	}
}

HandlerResult Interpret(lua_State* L, int first)
{
	// (r1, r2) at first, first + 1
	if (lua_touserdata(L, first) == &kCancelTag) {
		return HandlerResult::Cancel(static_cast<int>(lua_tointeger(L, first + 1)));
	}
	if (lua_touserdata(L, first) == &kOverrideTag) {
		return HandlerResult::Override(lua_isnoneornil(L, first + 1) ? 1 : static_cast<int>(lua_tointeger(L, first + 1)));
	}
	if (lua_type(L, first) == LUA_TNUMBER) {
		return HandlerResult::Override(static_cast<int>(lua_tointeger(L, first)));
	}
	return HandlerResult::Go();
}

} // namespace

// --- the host ----------------------------------------------------------------------------------------------------

AddonHost::AddonHost(EventBus& bus) : bus_(bus) {}

AddonHost::~AddonHost()
{
	for (auto& [name, a] : addons_) {
		Deactivate(*a);
	}
	addons_.clear();
	if (g_calling == 0) {
		g_graveyard.clear();
	}
}

std::int64_t AddonHost::NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string AddonHost::AddonsPath() const
{
	return PathManager::Instance()->GetServerPath() + "/addons";
}

Addon* AddonHost::Find(const std::string& name)
{
	auto it = addons_.find(name);
	return it == addons_.end() ? nullptr : it->second.get();
}

void AddonHost::EnsureTables()
{
	hs::db::OutsideUnit outside_unit; // world-ha.md 6.3 (W5-5b): add-on loading and its DDL run outside any unit
	if (tables_ready_) return;
	// the statements are in the engine DDL registry (common/database/engine_ddl.cpp, hot-patch-ops.md 5.4)
	bool ok = true;
	for (const char* name :
		{"hailstone_addon_migrations", "hailstone_addon_settings", "hailstone_addon_policy", "hailstone_addon_state"}) {
		ok = hs::db::EnsureEngineDdl(database, name) && ok;
	}
	tables_ready_ = ok;
}

std::vector<AddonHost::Found> AddonHost::Discover() const
{
	namespace fs = std::filesystem;
	std::vector<Found> out;
	std::error_code ec;
	fs::path root = AddonsPath();
	if (!fs::is_directory(root, ec)) {
		return out;
	}
	for (const auto& entry : fs::directory_iterator(root, ec)) {
		if (!entry.is_directory()) continue;
		Found f;
		f.folder        = entry.path().string();
		std::string dir = entry.path().filename().string();
		fs::path manifest_path = entry.path() / "hailstone-addon.txt";
		if (!fs::is_regular_file(manifest_path, ec)) {
			continue; // not an add-on folder
		}
		std::ifstream in(manifest_path, std::ios::binary);
		std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		std::string error;
		f.manifest = hailstone::parse_server_addon_manifest(text, &error);
		if (!f.manifest) {
			f.problem = dir + ": " + error;
		} else if (f.manifest->name != dir) {
			f.problem = dir + ": its manifest names it " + f.manifest->name + " (the folder is the add-on's name)";
			f.manifest.reset();
		}
		out.push_back(std::move(f));
	}
	std::sort(out.begin(), out.end(), [](const Found& a, const Found& b) { return a.folder < b.folder; });
	return out;
}

std::set<std::string> AddonHost::GrantedCaps(const hailstone::ServerAddonManifest& m, std::string* refused) const
{
	std::set<std::string> caps(m.caps.begin(), m.caps.end());
	for (const auto& d : Strings::Split(RuleS(Addons, AddonDeniedCaps), ',')) {
		caps.erase(Trimmed(d));
	}
	auto results = database.QueryDatabase(fmt::format(
		"SELECT enabled, caps FROM hailstone_addon_policy WHERE addon = '{}'", Strings::Escape(m.name)));
	if (results.Success() && results.RowCount() > 0) {
		auto row = results.begin();
		if (row[0] && std::string(row[0]) == "0") {
			*refused = "turned off by the server's add-on policy";
			return {};
		}
		std::string allowed = row[1] ? row[1] : "";
		if (!Trimmed(allowed).empty()) {
			std::set<std::string> grant;
			for (const auto& c : Strings::Split(allowed, ',')) grant.insert(Trimmed(c));
			for (auto it = caps.begin(); it != caps.end();) {
				it = grant.count(*it) ? std::next(it) : caps.erase(it);
			}
		}
	}
	return caps;
}

bool AddonHost::ApplyMigrations(Addon& a, std::string* error)
{
	hs::db::OutsideUnit outside_unit; // world-ha.md 6.3 (W5-5b): add-on loading and its DDL run outside any unit
	namespace fs = std::filesystem;
	std::error_code ec;
	fs::path dir = fs::path(a.folder) / "migrations";
	if (!fs::is_directory(dir, ec)) {
		return true;
	}
	std::vector<std::string> files;
	for (const auto& e : fs::directory_iterator(dir, ec)) {
		if (e.is_regular_file() && e.path().extension() == ".sql") files.push_back(e.path().filename().string());
	}
	if (files.empty()) {
		return true;
	}
	if (!a.Has("db")) {
		*error = "it has migrations but was not granted the db capability";
		return false;
	}
	std::sort(files.begin(), files.end());
	std::set<std::string> applied;
	auto done = database.QueryDatabase(fmt::format(
		"SELECT migration FROM hailstone_addon_migrations WHERE addon = '{}'", Strings::Escape(a.Name())));
	for (auto row : done) {
		if (row[0]) applied.insert(row[0]);
	}
	const std::string prefix = AddonTablePrefix(a.Name());
	for (const auto& file : files) {
		if (applied.count(file)) continue;
		std::string text;
		if (!a.sandbox->ReadFile("migrations/" + file, text, error)) return false;
		// Statements end with ';' at a line's end.
		std::vector<std::string> statements;
		std::string current;
		for (const auto& line : Strings::Split(text, '\n')) {
			current += line + "\n";
			std::string t = Trimmed(line);
			if (!t.empty() && t.back() == ';') {
				statements.push_back(current);
				current.clear();
			}
		}
		if (!Trimmed(current).empty()) statements.push_back(current);
		for (auto& st : statements) {
			std::string expanded, why;
			if (Trimmed(st).empty()) continue;
			if (!ExpandAddonTables(st, prefix, expanded, &why) || !AddonSqlAllowed(expanded, prefix, &why)) {
				*error = "migration " + file + ": " + why;
				return false;
			}
			auto r = database.QueryDatabase(expanded);
			if (!r.Success()) {
				*error = "migration " + file + ": " + r.ErrorMessage();
				return false;
			}
		}
		database.QueryDatabase(fmt::format(
			"INSERT INTO hailstone_addon_migrations (addon, migration) VALUES ('{}', '{}')",
			Strings::Escape(a.Name()), Strings::Escape(file)));
		LogInfo("[addons] [{}] applied migration [{}]", a.Name(), file);
	}
	return true;
}

std::optional<std::string> AddonHost::GetSetting(const Addon& a, const std::string& key) const
{
	auto r = database.QueryDatabase(fmt::format(
		"SELECT value FROM hailstone_addon_settings WHERE addon = '{}' AND name = '{}'",
		Strings::Escape(a.Name()), Strings::Escape(key)));
	if (r.Success() && r.RowCount() > 0) {
		auto row = r.begin();
		if (row[0]) return std::string(row[0]);
	}
	return std::nullopt;
}

bool AddonHost::SetSetting(const std::string& addon, const std::string& key, const std::string& value, std::string* error)
{
	// A setting of an add-on that is not running is set all the same (it may be what keeps it from loading).
	Addon* a = Find(addon);
	std::optional<hailstone::ServerAddonManifest> found;
	if (!a) {
		for (auto& f : Discover()) {
			if (f.manifest && f.manifest->name == addon) found = f.manifest;
		}
		if (!found) {
			*error = "no add-on " + addon;
			return false;
		}
	}
	const auto& manifest = a ? a->manifest : *found;
	auto* s = manifest.Setting(key);
	if (!s) {
		*error = addon + " has no setting " + key;
		return false;
	}
	std::string normal;
	if (!hailstone::addon_setting_value_ok(s->type, value, &normal)) {
		*error = key + " is a " + std::string(hailstone::addon_setting_type_name(s->type));
		return false;
	}
	database.QueryDatabase(fmt::format(
		"REPLACE INTO hailstone_addon_settings (addon, name, value) VALUES ('{}', '{}', '{}')",
		Strings::Escape(addon), Strings::Escape(key), Strings::Escape(normal)));
	if (!a) {
		return true;
	}
	// on_setting(name, value), when it has one.
	lua_State* L = a->sandbox->L();
	lua_getglobal(L, "on_setting");
	if (lua_isfunction(L, -1)) {
		lua_pushstring(L, key.c_str());
		PushSettingValue(L, s->type, normal);
		std::string e;
		CallScope scope;
		if (!a->sandbox->Call(2, 0, &e)) {
			ReportError(*a, "on_setting: " + e);
		}
	} else {
		lua_pop(L, 1);
	}
	return true;
}

std::unique_ptr<Addon> AddonHost::Build(const Found& found, std::string* error)
{
	const auto& m = *found.manifest;
	if (!RuleB(Addons, AddonsEnabled)) {
		*error = "add-ons are turned off (Addons:AddonsEnabled)";
		return nullptr;
	}
	if (m.api > hailstone::kAddonApiVersion) {
		*error = "it is written for hs API " + std::to_string(m.api) + "; this server offers " + std::to_string(hailstone::kAddonApiVersion);
		return nullptr;
	}
	if (m.min_server && *hailstone::parse_addon_version(hailstone::kAddonHostVersion) < *m.min_server) {
		*error = "it needs a newer add-on host";
		return nullptr;
	}
	if (!m.key && RuleB(Addons, RequireSignedAddons)) {
		*error = "it is not signed (Addons:RequireSignedAddons)";
		return nullptr;
	}
	auto trusted = Trimmed(RuleS(Addons, AddonTrustedKeys));
	if (m.key && !trusted.empty()) {
		bool ok = false;
		for (const auto& k : Strings::Split(trusted, ',')) {
			ok = ok || Strings::ToLower(Trimmed(k)) == hailstone::hex_encode(*m.key);
		}
		if (!ok) {
			*error = "it is signed with a key the server does not trust (Addons:AddonTrustedKeys)";
			return nullptr;
		}
	}
	std::string refused;
	auto caps = GrantedCaps(m, &refused);
	if (!refused.empty()) {
		*error = refused;
		return nullptr;
	}

	auto a      = std::make_unique<Addon>();
	a->host     = this;
	a->manifest = m;
	a->folder   = found.folder;
	a->caps     = caps;
	SandboxLimits limits;
	limits.memory_bytes = static_cast<std::size_t>(std::max(8, RuleI(Addons, AddonMemoryLimitMB))) << 20;
	limits.call_ms      = std::max(5, RuleI(Addons, AddonCallBudgetMS));
	a->sandbox          = std::make_unique<AddonSandbox>(m.name, found.folder, limits);
	if (!a->sandbox->Ok()) {
		*error = "its Lua state could not be made";
		return nullptr;
	}
	std::string name = m.name;
	a->sandbox->SetPrint([name](const std::string& line) { LogInfo("[addon {}] {}", name, line); });
	lua_State* L = a->sandbox->L();
	if (a->Has("act")) {
		// The quest bindings (eq.*, the mob classes) live in a state of the add-on's own.
		LuaParser::Instance()->RegisterBindings(L);
	}
	InstallApi(L, *a);
	if (!ApplyMigrations(*a, error)) {
		return nullptr;
	}
	return a;
}

bool AddonHost::SaveState(const Addon& a, std::string& out, std::string* error) const
{
	lua_State* L = a.sandbox->L();
	lua_getglobal(L, "hs");
	lua_getfield(L, -1, "state");
	bool ok = SerializeValue(L, -1, out, error, "hs.state");
	lua_pop(L, 2);
	return ok;
}

namespace {
constexpr std::size_t kMaxSavedState = 4 * 1024 * 1024; // serialized bytes

std::string HexBytes(const std::string& s)
{
	return hailstone::hex_encode(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()));
}

std::optional<std::string> UnhexBytes(std::string_view hex)
{
	if (hex.size() % 2) return std::nullopt;
	auto nibble = [](char c) -> int {
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return c - 'a' + 10;
		if (c >= 'A' && c <= 'F') return c - 'A' + 10;
		return -1;
	};
	std::string out(hex.size() / 2, '\0');
	for (std::size_t i = 0; i < out.size(); ++i) {
		int hi = nibble(hex[2 * i]), lo = nibble(hex[2 * i + 1]);
		if (hi < 0 || lo < 0) return std::nullopt;
		out[i] = static_cast<char>((hi << 4) | lo);
	}
	return out;
}

// The zone this state belongs to: nullopt in a dynamic instance, or with no zone.
std::optional<std::pair<std::string, int>> StateZone()
{
	if (!zone || zone->GetInstanceID() != 0) return std::nullopt;
	return std::make_pair(std::string(zone->GetShortName()), static_cast<int>(zone->GetInstanceVersion()));
}
} // namespace

bool AddonHost::WriteSavedState(const std::string& addon, const std::string& state, std::string* error)
{
	auto where = StateZone();
	if (!where) return true;
	if (state.size() > kMaxSavedState) {
		*error = "hs.state is larger than 4 MiB when saved";
		return false;
	}
	auto r = database.QueryDatabase(fmt::format(
		"REPLACE INTO hailstone_addon_state (addon, zone, version, state) VALUES ('{}', '{}', {}, '{}')",
		Strings::Escape(addon), Strings::Escape(where->first), where->second, HexBytes(state)));
	if (!r.Success()) {
		*error = "the database refused hs.state: " + r.ErrorMessage();
		return false;
	}
	return true;
}

std::optional<std::string> AddonHost::SavedState(const std::string& addon)
{
	auto where = StateZone();
	if (!where) return std::nullopt;
	auto r = database.QueryDatabase(fmt::format(
		"SELECT state FROM hailstone_addon_state WHERE addon = '{}' AND zone = '{}' AND version = {}",
		Strings::Escape(addon), Strings::Escape(where->first), where->second));
	if (!r.Success() || r.RowCount() == 0) return std::nullopt;
	auto row = r.begin();
	return row[0] ? UnhexBytes(row[0]) : std::nullopt;
}

bool AddonHost::PersistState(Addon& a, std::string* error)
{
	std::string state;
	if (!SaveState(a, state, error)) return false;
	return WriteSavedState(a.Name(), state, error);
}

static void RestoreState(Addon& a, const std::string& state)
{
	lua_State* L = a.sandbox->L();
	lua_getglobal(L, "hs");
	std::string error;
	if (DeserializeValue(L, state, &error)) {
		if (lua_istable(L, -1)) {
			lua_setfield(L, -2, "state");
		} else {
			lua_pop(L, 1);
		}
	}
	lua_pop(L, 1);
}

bool AddonHost::CallLifecycle(Addon& a, const char* fn, const std::string* state, std::string* error)
{
	hs::db::OutsideUnit outside_unit; // world-ha.md 6.3 (W5-5b): add-on loading and its DDL run outside any unit
	lua_State* L = a.sandbox->L();
	lua_getglobal(L, fn);
	if (!lua_isfunction(L, -1)) {
		lua_pop(L, 1);
		return true;
	}
	int nargs = 0;
	if (state) {
		lua_getglobal(L, "hs");
		lua_getfield(L, -1, "state");
		lua_remove(L, -2);
		nargs = 1;
	}
	CallScope scope;
	if (!a.sandbox->Call(nargs, 0, error)) {
		*error = std::string(fn) + ": " + *error;
		return false;
	}
	return true;
}

void AddonHost::Activate(Addon& a)
{
	Addon* ap = &a;
	for (auto& s : a.subs) {
		if (s.ref == LUA_NOREF || s.id) continue;
		int ref = s.ref;
		if (s.formula) {
			s.id = bus_.AddFormula(s.event, [ap, ref](FormulaArgs& fa) -> std::optional<std::int64_t> {
				if (!ap->active) return std::nullopt;
				lua_State* L = ap->sandbox->L();
				int top      = lua_gettop(L);
				lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
				lua_createtable(L, 0, static_cast<int>(fa.values.size()) + 2);
				for (const auto& [k, v] : fa.values) SetInt(L, k.c_str(), v);
				PushMob(L, *ap, fa.self);
				lua_setfield(L, -2, "self");
				PushMob(L, *ap, fa.other);
				lua_setfield(L, -2, "other");
				lua_pushvalue(L, -1);
				lua_insert(L, top + 1); // a copy of the table, below the function, to read back
				std::string error;
				bool ok;
				{
					CallScope scope;
					ok = ap->sandbox->Call(1, 1, &error);
				}
				if (!ok) {
					lua_settop(L, top);
					ap->host->ReportError(*ap, "formula: " + error);
					return std::nullopt;
				}
				std::optional<std::int64_t> result;
				if (lua_type(L, -1) == LUA_TNUMBER) {
					result = lua_isinteger(L, -1) ? lua_tointeger(L, -1) : static_cast<std::int64_t>(std::llround(lua_tonumber(L, -1)));
					for (auto& [k, v] : fa.values) {
						lua_getfield(L, top + 1, k.c_str());
						if (lua_type(L, -1) == LUA_TNUMBER) {
							v = lua_isinteger(L, -1) ? lua_tointeger(L, -1) : static_cast<std::int64_t>(std::llround(lua_tonumber(L, -1)));
						}
						lua_pop(L, 1);
					}
				}
				lua_settop(L, top);
				return result;
			}, s.priority, a.Name());
		} else {
			s.id = bus_.Subscribe(s.event, [ap, ref](const EventArgs& e) -> HandlerResult {
				if (!ap->active) return HandlerResult::Go();
				lua_State* L = ap->sandbox->L();
				int top      = lua_gettop(L);
				lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
				PushEvent(L, *ap, e);
				RunningQuest q;
				bool act = ap->Has("act");
				if (act) {
					q.owner     = e.mob;
					q.initiator = (e.init && e.init->IsClient()) ? e.init->CastToClient() : e.client;
					q.questitem = e.item;
					q.zone      = e.zone;
					quest_manager.StartQuest(q);
				}
				std::string error;
				bool ok;
				{
					CallScope scope;
					ok = ap->sandbox->Call(1, 2, &error);
				}
				if (act) quest_manager.EndQuest();
				if (!ok) {
					lua_settop(L, top);
					ap->host->ReportError(*ap, EventName(e.source, e.event) + ": " + error);
					return HandlerResult::Go();
				}
				HandlerResult r = Interpret(L, top + 1);
				lua_settop(L, top);
				return r;
			}, s.priority, s.filter, a.Name());
		}
	}
	a.active = true;
}

void AddonHost::Deactivate(Addon& a)
{
	a.active = false;
	for (auto& s : a.subs) {
		if (s.id) {
			bus_.Unsubscribe(s.id);
			s.id = 0;
		}
	}
}

void AddonHost::LoadAll()
{
	hs::db::OutsideUnit outside_unit; // world-ha.md 6.3 (W5-5b): add-on loading and its DDL run outside any unit
	EnsureTables();
	auto found = Discover();
	std::vector<hailstone::ServerAddonManifest> manifests;
	std::map<std::string, const Found*> by_name;
	for (const auto& f : found) {
		if (!f.manifest) {
			LogError("[addons] {}", f.problem);
			continue;
		}
		manifests.push_back(*f.manifest);
		by_name[f.manifest->name] = &f;
	}
	auto plan = hailstone::plan_addon_load(manifests);
	for (const auto& [name, why] : plan.refused) {
		refused_[name] = why;
		LogError("[addons] [{}] not loaded: {}", name, why);
	}
	for (const auto& name : plan.order) {
		const Found& f = *by_name[name];
		kept_folder_[name] = f.folder;
		// An add-on whose required add-on failed to load cannot load either.
		bool missing = false;
		for (const auto& d : f.manifest->dependencies) {
			if (d.required && !addons_.count(d.name)) {
				refused_[name] = "needs " + d.name + ", which did not load";
				missing        = true;
			}
		}
		if (missing) {
			LogError("[addons] [{}] not loaded: {}", name, refused_[name]);
			continue;
		}
		std::string error;
		auto a = Build(f, &error);
		if (a) {
			// The state this zone saved at its last shutdown: in hs.state before the main file runs.
			if (auto saved = SavedState(name)) RestoreState(*a, *saved);
			if (!a->sandbox->RunFile(a->manifest.main, 0, &error) || !CallLifecycle(*a, "on_load", nullptr, &error)) {
				a.reset();
			}
		}
		if (!a) {
			refused_[name] = error;
			LogError("[addons] [{}] not loaded: {}", name, error);
			continue;
		}
		Activate(*a);
		LogInfo("[addons] [{}] {} loaded: caps [{}], {} handler(s){}", name, a->manifest.version_text,
		        Strings::Join(std::vector<std::string>(a->caps.begin(), a->caps.end()), ","), a->subs.size(),
		        a->manifest.key ? ", signed" : "");
		refused_.erase(name);
		addons_[name] = std::move(a);
	}
}

void AddonHost::UnloadAll()
{
	for (auto& [name, a] : addons_) {
		std::string error;
		if (a->active && !CallLifecycle(*a, "on_unload", nullptr, &error)) {
			LogError("[addons] [{}] {}", name, error);
		}
		if (!a->sandbox->Fatal() && !PersistState(*a, &error)) {
			LogError("[addons] [{}] state not saved: {}", name, error);
		}
		Deactivate(*a);
		g_graveyard.push_back(std::move(a));
	}
	addons_.clear();
	if (g_calling == 0) g_graveyard.clear();
}

bool AddonHost::Reload(const std::string& name, std::string* error)
{
	return ReloadWith(name, nullptr, nullptr, error);
}

bool AddonHost::ReloadWith(const std::string& name, const std::string* given_state,
                           const std::map<std::string, Addon::Timer>* given_timers, std::string* error)
{
	hs::db::OutsideUnit outside_unit; // world-ha.md 6.3 (W5-5b): add-on loading and its DDL run outside any unit
	auto it = addons_.find(name);
	if (it == addons_.end()) {
		*error = name + " is not running (#addon enable loads a disabled one)";
		return false;
	}
	Addon& old = *it->second;
	// The folder's manifest again: a new version may ask for other capabilities or settings.
	Found f;
	f.folder = old.folder;
	{
		std::ifstream in(std::filesystem::path(old.folder) / "hailstone-addon.txt", std::ios::binary);
		std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		std::string perror;
		f.manifest = hailstone::parse_server_addon_manifest(text, &perror);
		if (!f.manifest || f.manifest->name != name) {
			*error = "its manifest does not read: " + (f.manifest ? "it names " + f.manifest->name : perror);
			return false;
		}
	}
	for (const auto& d : f.manifest->dependencies) {
		if (d.required && !addons_.count(d.name)) {
			*error = "needs " + d.name + ", which is not running";
			return false;
		}
	}
	std::string state;
	if (given_state) {
		state = *given_state;
	} else if (!SaveState(old, state, error)) {
		*error = "its state cannot be handed over: " + *error;
		return false;
	}
	auto fresh = Build(f, error);
	if (!fresh) return false;
	RestoreState(*fresh, state);
	fresh->timers = given_timers ? *given_timers : old.timers; // by name: the new code's hs.on_timer handlers take them
	if (!fresh->sandbox->RunFile(fresh->manifest.main, 0, error) ||
	    !CallLifecycle(*fresh, "on_reload", &state, error)) {
		LogError("[addons] [{}] reload failed, the old version keeps running: {}", name, *error);
		return false;
	}
	std::string unload_error;
	if (!CallLifecycle(old, "on_unload", nullptr, &unload_error)) {
		LogError("[addons] [{}] old version's {}", name, unload_error);
	}
	Deactivate(old);
	Activate(*fresh);
	LogInfo("[addons] [{}] reloaded: {} -> {}", name, old.manifest.version_text, fresh->manifest.version_text);
	g_graveyard.push_back(std::move(it->second));
	it->second = std::move(fresh);
	return true;
}

bool AddonHost::Disable(const std::string& name, const std::string& why)
{
	auto it = addons_.find(name);
	if (it == addons_.end()) return false;
	Addon& a = *it->second;
	std::string state, error;
	if (!a.sandbox->Fatal() && SaveState(a, state, &error)) {
		kept_state_[name] = state;
		if (!WriteSavedState(name, state, &error)) LogError("[addons] [{}] state not saved: {}", name, error);
	}
	Deactivate(a);
	refused_[name] = "disabled: " + why;
	LogError("[addons] [{}] disabled: {}", name, why);
	g_graveyard.push_back(std::move(it->second));
	addons_.erase(it);
	return true;
}

bool AddonHost::Enable(const std::string& name, std::string* error)
{
	hs::db::OutsideUnit outside_unit; // world-ha.md 6.3 (W5-5b): add-on loading and its DDL run outside any unit
	if (addons_.count(name)) {
		*error = name + " is running";
		return false;
	}
	for (const auto& f : Discover()) {
		if (!f.manifest || f.manifest->name != name) continue;
		for (const auto& d : f.manifest->dependencies) {
			if (d.required && !addons_.count(d.name)) {
				*error = "needs " + d.name + ", which is not running";
				return false;
			}
		}
		auto a = Build(f, error);
		if (!a) return false;
		auto kept = kept_state_.find(name);
		if (kept != kept_state_.end()) RestoreState(*a, kept->second);
		const char* fn = kept != kept_state_.end() ? "on_reload" : "on_load";
		const std::string* st = kept != kept_state_.end() ? &kept->second : nullptr;
		if (!a->sandbox->RunFile(a->manifest.main, 0, error) || !CallLifecycle(*a, fn, st, error)) {
			return false;
		}
		Activate(*a);
		refused_.erase(name);
		kept_state_.erase(name);
		addons_[name] = std::move(a);
		LogInfo("[addons] [{}] enabled", name);
		return true;
	}
	*error = "no add-on " + name + " in " + AddonsPath();
	return false;
}

void AddonHost::Attach(Addon& a)
{
	if (a.active) {
		Activate(a);
	}
}

void AddonHost::ReportError(Addon& a, const std::string& what)
{
	++a.errors;
	a.recent_errors.push_back(what);
	while (a.recent_errors.size() > kMaxRecentErrors) a.recent_errors.pop_front();
	LogError("[addon {}] {}", a.Name(), what);
	if (a.sandbox->Fatal()) {
		Disable(a.Name(), a.sandbox->FatalReason());
	} else if (a.errors >= std::max(1, RuleI(Addons, AddonMaxErrors))) {
		Disable(a.Name(), "it raised " + std::to_string(a.errors) + " errors (Addons:AddonMaxErrors)");
	}
}

void AddonHost::Process()
{
	if (g_calling == 0 && !g_graveyard.empty()) {
		g_graveyard.clear();
	}
	auto now = NowMs();
	std::vector<std::string> names;
	for (const auto& [name, a] : addons_) names.push_back(name);
	for (const auto& name : names) {
		Addon* a = Find(name);
		if (!a || !a->active) continue;
		std::vector<std::string> due;
		for (const auto& [tname, t] : a->timers) {
			if (t.due_ms <= now) due.push_back(tname);
		}
		for (const auto& tname : due) {
			a = Find(name);
			if (!a || !a->active) break;
			auto it = a->timers.find(tname);
			if (it == a->timers.end()) continue;
			std::string data = it->second.data;
			if (it->second.repeat) {
				it->second.due_ms = std::max(it->second.due_ms + it->second.interval_ms, now + 1);
			} else {
				a->timers.erase(it);
			}
			auto h = a->timer_handlers.find(tname);
			if (h == a->timer_handlers.end()) {
				continue; // a timer the code no longer handles
			}
			lua_State* L = a->sandbox->L();
			lua_rawgeti(L, LUA_REGISTRYINDEX, h->second);
			std::string error;
			if (!DeserializeValue(L, data, &error)) lua_pushnil(L);
			lua_pushstring(L, tname.c_str());
			CallScope scope;
			if (!a->sandbox->Call(2, 0, &error)) {
				ReportError(*a, "timer " + tname + ": " + error);
			}
		}
	}
}

bool AddonHost::Command(Client* c, const std::string& command, const std::string& args)
{
	for (auto& [name, a] : addons_) {
		auto it = a->commands.find(command);
		if (!a->active || it == a->commands.end()) continue;
		if (c->Admin() < it->second.level) {
			c->Message(Chat::Red, "Your access level is not high enough to use #%s.", command.c_str());
			return true;
		}
		Addon& ad    = *a;
		lua_State* L = ad.sandbox->L();
		lua_rawgeti(L, LUA_REGISTRYINDEX, it->second.ref);
		PushMob(L, ad, c);
		lua_pushstring(L, args.c_str());
		lua_pushinteger(L, c->GetID());
		lua_pushcclosure(L, l_reply, 1);
		RunningQuest q;
		bool act = ad.Has("act");
		if (act) {
			q.owner     = c;
			q.initiator = c;
			quest_manager.StartQuest(q);
		}
		std::string error;
		bool ok;
		{
			CallScope scope;
			ok = ad.sandbox->Call(3, 0, &error);
		}
		if (act) quest_manager.EndQuest();
		if (!ok) {
			c->Message(Chat::Red, "#%s failed (add-on %s): see the zone log.", command.c_str(), ad.Name().c_str());
			ReportError(ad, "#" + command + ": " + error);
		}
		return true;
	}
	return false;
}

void AddonHost::ClientMessage(Client* c, std::string_view addon, std::string_view payload)
{
	Addon* a = Find(std::string(addon));
	if (!a || !a->active || a->net_handler == LUA_NOREF) {
		return;
	}
	lua_State* L = a->sandbox->L();
	lua_rawgeti(L, LUA_REGISTRYINDEX, a->net_handler);
	PushMob(L, *a, c);
	lua_pushlstring(L, payload.data(), payload.size());
	std::string error;
	CallScope scope;
	if (!a->sandbox->Call(2, 0, &error)) {
		ReportError(*a, "net message: " + error);
	}
}

void AddonHost::CrossZoneMessage(std::string_view addon, std::string_view from_zone, std::string_view payload)
{
	Addon* a = Find(std::string(addon));
	if (!a || !a->active || a->cross_zone_handler == LUA_NOREF) {
		return;
	}
	lua_State* L = a->sandbox->L();
	lua_rawgeti(L, LUA_REGISTRYINDEX, a->cross_zone_handler);
	lua_pushlstring(L, from_zone.data(), from_zone.size());
	lua_pushlstring(L, payload.data(), payload.size());
	std::string error;
	CallScope scope;
	if (!a->sandbox->Call(2, 0, &error)) {
		ReportError(*a, "cross-zone message: " + error);
	}
}

std::vector<AddonStatus> AddonHost::Status() const
{
	std::vector<AddonStatus> out;
	for (const auto& [name, a] : addons_) {
		AddonStatus s;
		s.name     = name;
		s.version  = a->manifest.version_text;
		s.state    = "running";
		s.caps     = std::vector<std::string>(a->caps.begin(), a->caps.end());
		s.memory   = a->sandbox->MemoryUsed();
		s.errors   = a->errors;
		s.signed_  = a->manifest.key.has_value();
		for (const auto& sub : a->subs) s.handlers += sub.id ? 1 : 0;
		out.push_back(std::move(s));
	}
	for (const auto& [name, why] : refused_) {
		AddonStatus s;
		s.name  = name;
		s.state = why.rfind("disabled", 0) == 0 ? why : "not loaded: " + why;
		out.push_back(std::move(s));
	}
	std::sort(out.begin(), out.end(), [](const AddonStatus& a, const AddonStatus& b) { return a.name < b.name; });
	return out;
}

std::vector<std::string> AddonHost::Errors(const std::string& name) const
{
	auto it = addons_.find(name);
	if (it == addons_.end()) return {};
	return std::vector<std::string>(it->second->recent_errors.begin(), it->second->recent_errors.end());
}

std::vector<std::pair<std::string, std::string>> AddonHost::CommandList(int admin_level) const
{
	std::vector<std::pair<std::string, std::string>> out;
	for (const auto& [name, a] : addons_) {
		for (const auto& [cmd, c] : a->commands) {
			if (admin_level >= c.level) out.emplace_back(cmd, c.help.empty() ? "(add-on " + name + ")" : c.help + " (add-on " + name + ")");
		}
	}
	return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// The zone state (S5-9, zone-state.md 3.10).

namespace {

constexpr const char* kDisabledPrefix = "disabled: ";

std::string Canonical(const std::string& bytes)
{
	std::string out;
	return zone_state::CanonicalAddonValue(bytes, out) ? out : bytes;
}

} // namespace

void AddonHost::GatherZoneState(zone_state::AddonState& out, std::int64_t now) const
{
	out = zone_state::AddonState{};
	for (const auto& [name, a] : addons_) {
		zone_state::AddonRecord r;
		r.name    = name;
		r.version = a->manifest.version_text;
		std::string state, error;
		if (a->sandbox && !a->sandbox->Fatal() && SaveState(*a, state, &error)) {
			r.state = Canonical(state);
		} else {
			r.state_refused = error.empty() ? "its sandbox has failed" : error;
		}
		for (const auto& [tname, t] : a->timers) {
			zone_state::AddonTimerRecord x;
			x.name         = tname;
			x.interval_ms  = static_cast<uint64>(std::max<std::int64_t>(0, t.interval_ms));
			x.remaining_ms = t.due_ms - now;
			x.repeat       = t.repeat;
			x.data         = t.data.empty() ? std::string() : Canonical(t.data);
			r.timers.push_back(std::move(x));
		}
		r.errors = static_cast<uint32>(std::max(0, a->errors));
		out.addons[name] = std::move(r);
	}
	for (const auto& [name, why] : refused_) {
		if (why.rfind(kDisabledPrefix, 0) != 0 || addons_.count(name)) {
			continue; // never ran here: nothing of its own to carry
		}
		zone_state::AddonRecord r;
		r.name         = name;
		r.disabled     = true;
		r.disabled_why = why.substr(std::char_traits<char>::length(kDisabledPrefix));
		if (auto k = kept_state_.find(name); k != kept_state_.end()) {
			r.state = Canonical(k->second);
		}
		out.addons[name] = std::move(r);
	}
}

void AddonHost::ApplyZoneState(const zone_state::AddonState& in, std::vector<std::string>& notes, std::int64_t now)
{
	if (in.addons.empty()) {
		return;
	}
	zone_state::AddonState here;
	GatherZoneState(here, now);
	size_t kept = 0, reloaded = 0, failed = 0;
	std::optional<std::set<std::string>> folder; // the add-ons in this host's folder, read when first needed
	auto known_here = [&](const std::string& name) {
		if (addons_.count(name) || refused_.count(name)) return true;
		if (!folder) {
			folder.emplace();
			for (const auto& f : Discover()) {
				if (f.manifest) folder->insert(f.manifest->name);
			}
		}
		return folder->count(name) > 0;
	};
	for (const auto& [name, r] : in.addons) {
		auto h = here.addons.find(name);
		const bool running = addons_.count(name) != 0;
		const bool known = running || !r.disabled || known_here(name); // the folder is read only when it decides
		const zone_state::AddonLoadPlan plan =
			zone_state::DecideAddonLoad(r, h != here.addons.end() ? &h->second : nullptr, running, known);
		if (plan.action == zone_state::AddonLoadAction::kKeep) {
			++kept;
			continue;
		}
		if (plan.action == zone_state::AddonLoadAction::kIgnore) {
			notes.push_back("addon " + name + ": saved disabled, not on this host; ignored");
			continue;
		}
		std::map<std::string, Addon::Timer> timers;
		for (const auto& t : r.timers) {
			Addon::Timer x;
			x.interval_ms = static_cast<std::int64_t>(t.interval_ms);
			x.due_ms      = now + t.remaining_ms; // rebased on this host's steady clock
			x.repeat      = t.repeat;
			x.data        = t.data;
			timers[t.name] = std::move(x);
		}
		if (plan.action == zone_state::AddonLoadAction::kDisable) {
			if (running) {
				Disable(name, "the zone state was saved with it disabled: " + r.disabled_why);
				notes.push_back("addon " + name + ": disabled, as in the saved state");
			}
			if (plan.keep_saved_state) kept_state_[name] = r.state;
			if (plan.drop_kept_state) kept_state_.erase(name);
			refused_[name] = kDisabledPrefix + r.disabled_why;
			++reloaded;
			continue;
		}
		if (plan.keep_saved_state) kept_state_[name] = r.state;
		if (plan.drop_kept_state) kept_state_.erase(name); // a fresh on_load, not a stale state from an earlier Disable
		std::string error;
		if (running) {
			const std::string* state = r.state_refused.empty() ? &r.state : nullptr;
			if (!ReloadWith(name, state, &timers, &error)) {
				LogInfo("zonestate: addon [{}] not loaded with its saved state: [{}]", name, error);
				notes.push_back("addon " + name + ": its saved state does not load (" + error + "); kept as it is here");
				++failed;
				continue;
			}
		} else {
			if (!Enable(name, &error)) {
				notes.push_back("addon " + name + ": not running here and does not load (" + error +
					"); its saved state is dropped");
				++failed;
				continue;
			}
		}
		Addon* a = Find(name);
		if (a) {
			a->timers = std::move(timers);
			a->errors = static_cast<int>(r.errors);
		}
		if (!r.state_refused.empty()) {
			notes.push_back("addon " + name + ": its hs.state was not saved (" + r.state_refused +
				"); loaded again with its own");
		}
		if (a && !r.version.empty() && a->manifest.version_text != r.version) {
			notes.push_back("addon " + name + ": saved by version " + r.version + ", running " +
				a->manifest.version_text + " (on_reload had the old state)");
		}
		++reloaded;
	}
	LogInfo("zonestate: add-on state loaded: [{}] add-on(s) as they were, [{}] loaded with the saved state, [{}] failed",
		kept, reloaded, failed);
}

} // namespace hs

#endif // LUA_EQEMU
