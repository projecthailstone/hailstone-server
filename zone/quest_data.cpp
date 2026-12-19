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
#include "zone/quest_data.h"

#include "common/content_feed.h"
#include "common/database.h"
#include "common/eqemu_logsys.h"

#include "lua.hpp"
#include "zone/lua_phase.h"

#include <fmt/format.h>
#include <fmt/ranges.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <tuple>

namespace hs::quests::data {

namespace {

constexpr const char* kEngine = "hs_quest_data";

// D.log: the engine's notices go to the zone's log
int EngineLog(lua_State* L)
{
	LogInfo("Quest data: {}", luaL_optstring(L, 1, ""));
	return 0;
}

// D.trace(name, event, text)
int EngineTrace(lua_State* L);

std::string Text(lua_State* L, int index)
{
	size_t      n = 0;
	const char* s = luaL_tolstring(L, index, &n);
	std::string out(s ? s : "", n);
	lua_pop(L, 1);
	return out;
}

// --- SQL ---

class SqlPublishedSource : public PublishedSource {
public:
	explicit SqlPublishedSource(Database& db) : m_db(db) {}

	bool ReadZone(const std::string& zone, std::vector<PublishedRow>& out, std::string& error) override
	{
		// LIKE's own characters in a zone name are matched as themselves
		std::string like;
		for (const char c : zone) {
			if (c == '%' || c == '_' || c == '\\') {
				like += '\\';
			}
			like += c;
		}
		return Read(
			fmt::format(
				"SELECT p.name, p.version, p.hash, p.deleted, LENGTH(p.body), p.body, p.has_say, p.has_trade "
				"FROM hs_quest_published p "
				"JOIN (SELECT DISTINCT data_name FROM quest_scripts WHERE data_name IS NOT NULL "
				"AND (path LIKE '{}/%' OR path LIKE 'global/%')) s ON s.data_name = p.name WHERE p.deleted = 0",
				m_db.Escape(like)
			),
			out,
			error
		);
	}

	bool ReadNames(const std::vector<std::string>& names, uint32 since, std::vector<PublishedRow>& out, std::string& error)
		override
	{
		for (size_t i = 0; i < names.size(); i += 500) {
			std::string in;
			for (size_t j = i; j < std::min(names.size(), i + 500); ++j) {
				in += fmt::format("{}'{}'", in.empty() ? "" : ",", m_db.Escape(names[j]));
			}
			const auto sql = fmt::format(
				"SELECT name, version, hash, deleted, LENGTH(body), body, has_say, has_trade FROM hs_quest_published "
				"WHERE name IN ({}){}",
				in,
				since ? fmt::format(" AND version > {}", since) : std::string()
			);
			if (!Read(sql, out, error)) {
				return false;
			}
		}
		return true;
	}

private:
	bool Read(const std::string& sql, std::vector<PublishedRow>& out, std::string& error)
	{
		auto r = m_db.QueryDatabase(sql);
		if (!r.Success()) {
			error = r.ErrorMessage();
			return false;
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			PublishedRow p;
			p.name    = row[0] ? row[0] : "";
			p.version = row[1] ? static_cast<uint32>(std::strtoul(row[1], nullptr, 10)) : 0;
			p.hash    = row[2] ? std::strtoull(row[2], nullptr, 10) : 0;
			p.deleted = row[3] && std::atoi(row[3]) != 0;
			if (row[5]) {
				p.body.assign(row[5], row[4] ? std::strtoul(row[4], nullptr, 10) : std::strlen(row[5]));
			}
			p.has_say   = row[6] && std::atoi(row[6]) != 0;
			p.has_trade = row[7] && std::atoi(row[7]) != 0;
			out.push_back(std::move(p));
		}
		return true;
	}

	Database& m_db;
};

} // namespace

std::unique_ptr<PublishedSource> MakeSqlPublishedSource(Database& db)
{
	return std::make_unique<SqlPublishedSource>(db);
}

ZoneQuests& ZoneQuests::Instance()
{
	thread_local static ZoneQuests z; // per zone thread, as its quest Lua state (H5-3b)
	return z;
}

namespace {

int EngineTrace(lua_State* L)
{
	ZoneQuests::Instance().EmitTrace(luaL_optstring(L, 1, ""), luaL_optstring(L, 2, ""), luaL_optstring(L, 3, ""));
	return 0;
}

} // namespace

// ------------------------------------------------------------------------------------------------------------------
// the Lua state

void ZoneQuests::OnNewState(lua_State* L)
{
	m_L            = L;
	m_engine_ready = false;
	m_loading.clear();
	m_attached_packages.clear();
	m_batch_done = false;
	m_known.clear();
	m_tried.clear();
	m_unpublished_logged.clear();
	m_loaded.clear();
	m_has_staged = false;
	m_staged.clear();
	const auto served = m_served ? m_served() : std::pair<uint64, uint32>{0, 0};
	m_set             = served.first;
	m_seen            = served.second;
}

bool ZoneQuests::PushEngine(lua_State* L)
{
	if (!L) {
		return false;
	}
	lua_getglobal(L, "require");
	lua_pushstring(L, kEngine);
	if (hs_lua_pcall(L, 1, 1, 0) != LUA_OK) {
		LogError("Quest data: the engine [{}] did not load: {}", kEngine, Text(L, -1));
		lua_pop(L, 1);
		return false;
	}
	if (!lua_istable(L, -1)) {
		LogError("Quest data: the engine [{}] is not a table", kEngine);
		lua_pop(L, 1);
		return false;
	}
	if (!m_engine_ready) {
		m_engine_ready = true;
		lua_pushcfunction(L, EngineLog);
		lua_setfield(L, -2, "log");
		InstallTrace(L);
	}
	return true;
}

// with the engine on top of L's stack
void ZoneQuests::InstallTrace(lua_State* L)
{
	if (m_trace) {
		lua_pushcfunction(L, EngineTrace);
	}
	else {
		lua_pushnil(L);
	}
	lua_setfield(L, -2, "trace");
}

void ZoneQuests::EmitTrace(const std::string& name, const std::string& event, const std::string& text)
{
	if (m_trace) {
		m_trace(name, event, text);
	}
}

void ZoneQuests::SetTrace(TraceSink sink)
{
	m_trace = std::move(sink);
	if (m_engine_ready && m_L && PushEngine(m_L)) {
		InstallTrace(m_L);
		lua_pop(m_L, 1);
	}
}

std::string ZoneQuests::BeginLoad(const std::string& package)
{
	auto previous = std::move(m_loading);
	m_loading     = package;
	return previous;
}

void ZoneQuests::EndLoad(const std::string& previous)
{
	m_loading = previous;
}

bool ZoneQuests::AfterLoad(const std::string& package, std::string& error)
{
	if (!m_attached_packages.count(package) || !m_L) {
		return true;
	}
	lua_State* L   = m_L;
	const int  top = lua_gettop(L);
	if (!PushEngine(L)) {
		error = "quest data: the engine did not load";
		return false;
	}
	lua_getfield(L, -1, "check");
	lua_getfield(L, LUA_REGISTRYINDEX, package.c_str());
	bool ok = false;
	if (hs_lua_pcall(L, 1, 2, 0) != LUA_OK) {
		error = Text(L, -1);
	}
	else if (lua_toboolean(L, -2)) {
		ok = true;
	}
	else {
		error = Text(L, -1);
	}
	lua_settop(L, top);
	return ok;
}

int ZoneQuests::LuaQuestData(lua_State* L)
{
	auto&       self = Instance();
	const char* name = luaL_checkstring(L, 1);
	if (!lua_isnoneornil(L, 2)) {
		luaL_checktype(L, 2, LUA_TTABLE);
	}
	lua_settop(L, 2); // index 2 is the hooks or nil from here on

	lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
	lua_State* main = lua_tothread(L, -1);
	lua_pop(L, 1);
	if (main != self.m_L || self.m_loading.empty()) {
		return luaL_error(L, "quest.data is for NPC scripts, at the top of the script while it loads");
	}
	if (self.m_loading.rfind("npc_", 0) != 0) {
		return luaL_error(L, "quest.data is for NPC scripts; %s cannot use it", self.m_loading.c_str());
	}

	// the calling chunk's environment: its first upvalue (_ENV), as LuaParser::LoadScript set it
	lua_Debug ar;
	if (!lua_getstack(L, 1, &ar) || !lua_getinfo(L, "Sf", &ar) || !ar.what || std::strcmp(ar.what, "main") != 0) {
		return luaL_error(L, "quest.data must be called from a quest script's main chunk");
	}
	const char* up = lua_getupvalue(L, -1, 1);
	if (!up || !lua_istable(L, -1)) {
		return luaL_error(L, "quest.data must be called from a quest script's main chunk");
	}
	const int env = lua_gettop(L);
	// and that chunk is the loading package's own: a module it requires, or a chunk it runs with load or dofile, has
	// _G as its env, and handlers installed there would answer for every NPC and player in the zone
	lua_getfield(L, LUA_REGISTRYINDEX, self.m_loading.c_str());
	const bool own = lua_rawequal(L, env, -1) != 0;
	lua_pop(L, 1);
	if (!own) {
		return luaL_error(L, "quest.data must be called from a quest script's main chunk");
	}

	self.EnsureLoaded(L, name);
	if (!self.PushEngine(L)) {
		return luaL_error(L, "quest.data: the quest data engine did not load (see the zone log)");
	}
	lua_getfield(L, -1, "attach");
	lua_pushstring(L, name);
	lua_pushvalue(L, env);
	lua_pushvalue(L, 2);
	lua_call(L, 3, 1); // an attach error is the script's load error
	self.m_attached_packages.insert(self.m_loading);
	return 1;
}

std::string ZoneQuests::OwnerOf(lua_State* L, int index)
{
	index = lua_absindex(L, index);
	if (!lua_isfunction(L, index)) {
		return {};
	}
	const int top = lua_gettop(L);
	std::string owner;
	// only when a script has loaded the engine: nothing can own a handler before that
	if (lua_getfield(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE) == LUA_TTABLE &&
		lua_getfield(L, -1, kEngine) == LUA_TTABLE && lua_getfield(L, -1, "owner") == LUA_TFUNCTION) {
		lua_pushvalue(L, index);
		if (hs_lua_pcall(L, 1, 1, 0) == LUA_OK && lua_type(L, -1) == LUA_TSTRING) {
			owner = lua_tostring(L, -1);
		}
	}
	lua_settop(L, top);
	return owner;
}

// ------------------------------------------------------------------------------------------------------------------
// reads at script load

void ZoneQuests::EnsureLoaded(lua_State* L, const std::string& name)
{
	m_known.insert(name);
	if (!m_source) {
		return;
	}
	if (!m_batch_done) {
		m_batch_done    = true;
		const auto zone = m_zone ? m_zone() : std::string();
		if (!zone.empty()) {
			std::vector<PublishedRow> rows;
			std::string               error;
			if (m_source->ReadZone(zone, rows, error)) {
				const auto n = LoadRows(L, rows);
				LogInfo("Quest data: [{}] published quests of [{}] read at script load, [{}] loaded", rows.size(), zone, n);
			}
			else {
				LogError("Quest data: the published quests of [{}] could not be read: {}", zone, error);
			}
		}
	}
	if (!m_loaded.count(name) && m_tried.insert(name).second) {
		std::vector<PublishedRow> rows;
		std::string               error;
		if (m_source->ReadNames({name}, 0, rows, error)) {
			LoadRows(L, rows);
		}
		else {
			LogError("Quest data [{}] could not be read: {}", name, error);
		}
	}
	if (!m_loaded.count(name) && m_unpublished_logged.insert(name).second) {
		LogInfo("Quest data [{}] is not published; its scripts attach nothing until an apply publishes it", name);
	}
}

size_t ZoneQuests::LoadRows(lua_State* L, const std::vector<PublishedRow>& rows)
{
	size_t loaded = 0;
	for (const auto& row : rows) {
		if (row.deleted) {
			continue;
		}
		auto held = m_loaded.find(row.name);
		if (held != m_loaded.end() && held->second.hash == row.hash) {
			continue;
		}
		if (hs::content::Hash(row.body) != row.hash) {
			LogError("Quest data [{}] version [{}]: the published body does not match its hash; not loaded", row.name, row.version);
			continue;
		}
		if (!PushEngine(L)) {
			return loaded;
		}
		const int top = lua_gettop(L) - 1;
		lua_getfield(L, -1, "load");
		lua_createtable(L, 0, 1);
		lua_pushlstring(L, row.body.data(), row.body.size());
		lua_setfield(L, -2, row.name.c_str());
		if (hs_lua_pcall(L, 1, 2, 0) != LUA_OK) {
			LogError("Quest data [{}] did not load: {}", row.name, Text(L, -1));
		}
		else if (!lua_toboolean(L, -2)) {
			LogError("Quest data did not load: {}", Text(L, -1));
		}
		else {
			m_loaded[row.name] = {row.version, row.hash, row.has_say, row.has_trade};
			m_staged.erase(row.name); // D.load took it out of a pending prepare too
			++loaded;
			++m_changes;
		}
		lua_settop(L, top);
	}
	return loaded;
}

// ------------------------------------------------------------------------------------------------------------------
// the prepare/swap pair

bool ZoneQuests::Prepare(uint64 set_id, uint32 version, bool reread_all, std::string& error)
{
	m_has_staged      = false;
	m_staged.clear();
	m_pending_set     = set_id;
	m_pending_version = version;
	if ((m_known.empty() && m_loaded.empty()) || !m_L || !m_source) {
		m_has_staged = true; // nothing loaded: the swap only moves the version the tables are current at
		return true;
	}

	const bool full = reread_all || set_id != m_set || version < m_seen;
	// every name a script attached, and every name the engine holds: the batch loads quests whose scripts have not
	// loaded yet, and they must follow the versions as well, or a script loading later attaches a stale body
	std::set<std::string> wanted(m_known);
	for (const auto& [name, held] : m_loaded) {
		wanted.insert(name);
	}
	std::vector<std::string> names(wanted.begin(), wanted.end());
	std::vector<PublishedRow> rows;
	std::string               why;
	if (!m_source->ReadNames(names, full ? 0 : m_seen, rows, why)) {
		error = "quest data could not be read: " + why;
		return false;
	}

	std::map<std::string, const PublishedRow*> got;
	for (const auto& r : rows) {
		got[r.name] = &r;
	}
	std::map<std::string, const std::string*> bodies; // name -> body; null: removed
	std::vector<std::string>                  bad;
	for (const auto& [name, r] : got) {
		const bool held = m_loaded.count(name) > 0;
		if (r->deleted) {
			if (held) {
				bodies[name]  = nullptr;
				m_staged[name] = std::nullopt;
			}
			continue;
		}
		if (held && m_loaded[name].hash == r->hash) {
			continue;
		}
		if (hs::content::Hash(r->body) != r->hash) {
			bad.push_back(fmt::format("quest data {} version {}: the published body does not match its hash", name, r->version));
			continue;
		}
		bodies[name]   = &r->body;
		m_staged[name] = Held{r->version, r->hash, r->has_say, r->has_trade};
	}
	if (full) {
		// a loaded name the read did not return is gone (a set restored without it)
		for (const auto& [name, held] : m_loaded) {
			if (!got.count(name)) {
				bodies[name]   = nullptr;
				m_staged[name] = std::nullopt;
			}
		}
	}
	if (!bad.empty()) {
		m_staged.clear();
		error = fmt::format("{}", fmt::join(bad, "; "));
		return false;
	}
	if (bodies.empty()) {
		m_has_staged = true;
		return true;
	}

	lua_State* L   = m_L;
	const int  top = lua_gettop(L);
	if (!PushEngine(L)) {
		m_staged.clear();
		error = "quest data: the engine did not load";
		return false;
	}
	lua_getfield(L, -1, "prepare");
	lua_createtable(L, 0, static_cast<int>(bodies.size()));
	for (const auto& [name, body] : bodies) {
		if (body) {
			lua_pushlstring(L, body->data(), body->size());
		}
		else {
			lua_pushboolean(L, 0);
		}
		lua_setfield(L, -2, name.c_str());
	}
	bool ok = false;
	if (hs_lua_pcall(L, 1, 2, 0) != LUA_OK) {
		error = "quest data did not load: " + Text(L, -1);
	}
	else if (!lua_toboolean(L, -2)) {
		error = "quest data did not load: " + Text(L, -1);
	}
	else {
		ok = true;
	}
	lua_settop(L, top);
	if (!ok) {
		m_staged.clear();
		return false;
	}
	m_has_staged = true;
	return true;
}

void ZoneQuests::Swap()
{
	if (!m_has_staged) {
		return;
	}
	m_has_staged    = false;
	const bool work = !m_staged.empty();
	if (work && m_L) {
		const int top = lua_gettop(m_L);
		if (PushEngine(m_L)) {
			lua_getfield(m_L, -1, "commit");
			if (hs_lua_pcall(m_L, 0, 1, 0) != LUA_OK) {
				LogError("Quest data: the swap failed: {}", Text(m_L, -1));
			}
			++m_changes; // a failed commit may have changed some tables too
		}
		lua_settop(m_L, top);
	}
	for (const auto& [name, held] : m_staged) {
		if (held) {
			m_loaded[name] = *held;
		}
		else {
			m_loaded.erase(name);
		}
	}
	if (work) {
		LogInfo(
			"Quest data: [{}] quests changed at content version [{}], [{}] loaded",
			m_staged.size(),
			m_pending_version,
			m_loaded.size()
		);
	}
	m_staged.clear();
	m_set  = m_pending_set;
	m_seen = m_pending_version;
	if (work && m_on_swap) {
		m_on_swap();
	}
}

void ZoneQuests::Drop()
{
	if (!m_staged.empty() && m_L) {
		const int top = lua_gettop(m_L);
		if (PushEngine(m_L)) {
			lua_getfield(m_L, -1, "discard");
			hs_lua_pcall(m_L, 0, 0, 0);
		}
		lua_settop(m_L, top);
	}
	m_has_staged = false;
	m_staged.clear();
}

// ------------------------------------------------------------------------------------------------------------------
// #questdata

bool ZoneQuests::IsLoaded(const std::string& name, uint32* version) const
{
	auto it = m_loaded.find(name);
	if (it == m_loaded.end()) {
		return false;
	}
	if (version) {
		*version = it->second.version;
	}
	return true;
}

bool ZoneQuests::Running(const std::string& name, bool& has_say, bool& has_trade) const
{
	has_say   = false;
	has_trade = false;
	auto it   = m_loaded.find(name);
	if (it != m_loaded.end()) {
		has_say   = it->second.has_say;
		has_trade = it->second.has_trade;
		return true;
	}
	return m_known.count(name) > 0;
}

std::vector<std::string> ZoneQuests::NamesOf(const std::string& package)
{
	std::vector<std::string> out;
	if (!m_L || !m_engine_ready || !m_attached_packages.count(package)) {
		return out;
	}
	lua_State* L   = m_L;
	const int  top = lua_gettop(L);
	if (PushEngine(L)) {
		const int d = lua_gettop(L);
		lua_getfield(L, LUA_REGISTRYINDEX, package.c_str());
		const int env = lua_gettop(L);
		if (lua_istable(L, env) && lua_getfield(L, d, "attached") == LUA_TTABLE) {
			const int attached = lua_gettop(L);
			lua_pushnil(L);
			while (lua_next(L, attached)) {
				if (lua_type(L, -2) == LUA_TSTRING && lua_istable(L, -1)) {
					lua_pushvalue(L, env);
					if (lua_rawget(L, -2) != LUA_TNIL) {
						out.emplace_back(lua_tostring(L, -3));
					}
					lua_pop(L, 1);
				}
				lua_pop(L, 1);
			}
		}
	}
	lua_settop(L, top);
	std::sort(out.begin(), out.end());
	return out;
}

std::vector<std::string> ZoneQuests::Describe(const std::string& name, const std::string& package)
{
	std::vector<std::string> out;
	uint32                   version = 0;
	if (!IsLoaded(name, &version)) {
		out.push_back(fmt::format("Quest data {}: not published here; its scripts attach nothing until an apply publishes it.", name));
	}
	else {
		out.push_back(fmt::format("Quest data {}: published at content version {}.", name, version));
	}
	if (!m_L || !m_engine_ready) {
		return out;
	}
	lua_State* L   = m_L;
	const int  top = lua_gettop(L);
	if (!PushEngine(L)) {
		return out;
	}
	const int d    = lua_gettop(L);
	int       says = 0, trades = 0;
	if (lua_getfield(L, d, "quests") == LUA_TTABLE && lua_getfield(L, -1, name.c_str()) == LUA_TTABLE) {
		const int q = lua_gettop(L);
		lua_getfield(L, q, "say");
		says = lua_istable(L, -1) ? static_cast<int>(lua_rawlen(L, -1)) : 0;
		lua_getfield(L, q, "trade");
		trades = lua_istable(L, -1) ? static_cast<int>(lua_rawlen(L, -1)) : 0;
		lua_getfield(L, q, "return_items");
		const std::string ret = lua_isstring(L, -1) ? lua_tostring(L, -1) : "rule";
		std::vector<std::string> hooks;
		if (lua_getfield(L, q, "hooks") == LUA_TTABLE) {
			const auto n = lua_rawlen(L, -1);
			for (lua_Unsigned i = 1; i <= n; ++i) {
				lua_rawgeti(L, -1, static_cast<lua_Integer>(i));
				if (lua_isstring(L, -1)) {
					hooks.emplace_back(lua_tostring(L, -1));
				}
				lua_pop(L, 1);
			}
		}
		out.push_back(fmt::format(
			"{} say rules, {} trade rules, return_items {}, hooks: {}.",
			says,
			trades,
			ret,
			hooks.empty() ? std::string("none") : fmt::format("{}", fmt::join(hooks, ", "))
		));
	}
	lua_settop(L, d);
	lua_getfield(L, LUA_REGISTRYINDEX, package.c_str());
	if (lua_istable(L, -1)) {
		const int env = lua_gettop(L);
		for (const auto& [event, key, rules] : {std::tuple{"say", "event_say", says}, std::tuple{"trade", "event_trade", trades}}) {
			lua_pushstring(L, key);
			lua_rawget(L, env);
			std::string what;
			if (lua_isnil(L, -1)) {
				what = rules ? "none (it is installed when the swap or load runs)" : "none";
			}
			else {
				const auto owner = OwnerOf(L, -1);
				if (owner == name) {
					what = "this quest data";
				}
				else if (!owner.empty()) {
					what = "quest data " + owner + (rules ? " (this quest's rules are not used here)" : "");
				}
				else {
					what = std::string("Lua") + (rules ? " (this quest's rules are not used here)" : "");
				}
			}
			out.push_back(fmt::format("{} in {}: {}.", event, package, what));
			lua_pop(L, 1);
		}
	}
	lua_settop(L, top);
	return out;
}

} // namespace hs::quests::data
