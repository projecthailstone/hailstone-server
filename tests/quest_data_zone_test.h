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

// Quest data in the zone (zone/quest_data.h; docs/server/quest-data.md 3.8 and 4.3, slice Q6): the real quest.data
// binding and engine on a Lua state loaded the way LuaParser::LoadScript loads scripts, published rows from an
// in-memory source, bodies made by the real compiler, and the registry's ZoneSwap driving the prepare/swap pair.

#include "common/content_feed.h"
#include "common/content_registry.h"
#include "common/content_swap.h"
#include "common/quest_data_compile.h"
#include "cppunit/cpptest.h"
#include "zone/lua_compat.h"
#include "zone/quest_data.h"

#include "lua.hpp"

#include "hs_quest_data_lua.h" // zone/lua/hs_quest_data.lua

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace quest_data_zone_test {

// hs_quest_published in memory, with the reads the zone made
class Source : public hs::quests::data::PublishedSource {
public:
	std::map<std::string, hs::quests::data::PublishedRow> rows;
	std::map<std::string, std::vector<std::string>>       zone_names; // zone -> the names its scripts name
	int                                                   zone_reads = 0;
	std::vector<std::pair<std::vector<std::string>, uint32>> name_reads;
	bool                                                  fail = false;

	bool ReadZone(const std::string& zone, std::vector<hs::quests::data::PublishedRow>& out, std::string& error) override
	{
		++zone_reads;
		if (fail) {
			error = "read failed";
			return false;
		}
		for (const auto& n : zone_names[zone]) {
			auto it = rows.find(n);
			if (it != rows.end() && !it->second.deleted) {
				out.push_back(it->second);
			}
		}
		return true;
	}

	bool ReadNames(const std::vector<std::string>& names, uint32 since, std::vector<hs::quests::data::PublishedRow>& out,
		std::string& error) override
	{
		name_reads.emplace_back(names, since);
		if (fail) {
			error = "read failed";
			return false;
		}
		for (const auto& n : names) {
			auto it = rows.find(n);
			if (it != rows.end() && it->second.version > since) {
				out.push_back(it->second);
			}
		}
		return true;
	}

	// publish a say quest that answers "hail" with `reply`
	void Say(const std::string& name, const std::string& reply, uint32 version)
	{
		const auto r = hs::quests::data::Compile(
			R"({"format": 1, "name": ")" + name + R"(", "say": [{"keywords": [{"text": "hail"}], "actions": [{"kind": "say", "form": "say", "text": ")" +
			reply + R"("}]}]})"
		);
		hs::quests::data::PublishedRow p;
		p.name    = name;
		p.version = version;
		p.body    = r.body;
		p.hash    = r.hash;
		p.has_say   = r.has_say;
		p.has_trade = r.has_trade;
		rows[name] = p;
	}

	// a trade-only quest: one fang gives item `item`
	void Trade(const std::string& name, int item, uint32 version)
	{
		const auto r = hs::quests::data::Compile(
			R"({"format": 1, "name": ")" + name +
			R"(", "trade": [{"items": [{"item": 13915, "count": 1}], "actions": [{"kind": "item", "form": "client", "item": )" +
			std::to_string(item) + "}]}]}"
		);
		hs::quests::data::PublishedRow p;
		p.name    = name;
		p.version = version;
		p.body    = r.body;
		p.hash    = r.hash;
		p.has_say   = r.has_say;
		p.has_trade = r.has_trade;
		rows[name] = p;
	}

	void Remove(const std::string& name, uint32 version)
	{
		auto& p   = rows[name];
		p.name    = name;
		p.version = version;
		p.deleted = true;
		p.has_say   = false;
		p.has_trade = false;
		p.body.clear();
		p.hash = hs::content::Hash("");
	}
};

// mocks: npc:Say and client:SummonItem are written to LOG; quest.handin takes one fang
inline const char* kPrelude = R"lua(
LOG = {}
function take()
	local s = table.concat(LOG, " | ")
	LOG = {}
	return s
end
npc = { Say = function(_, text) LOG[#LOG + 1] = "say " .. text end }
client = { SummonItem = function(_, item) LOG[#LOG + 1] = "item " .. item end, GetName = function() return "Tester00" end }
quest = quest or {}
quest.handin = function(required) return required["13915"] == 1 end
-- the env of a loaded package (LuaParser keeps it in the registry under the package name)
function env_of(package) return debug.getregistry()[package] end
function say(package, text)
	local f = env_of(package).event_say
	if f == nil then return "no say" end
	f({ self = npc, other = client, message = text })
	return take()
end
function trade(package)
	local f = env_of(package).event_trade
	if f == nil then return "no trade" end
	f({ self = npc, other = client })
	return take()
end
)lua";

inline int PreloadEngine(lua_State* L)
{
	if (luaL_loadbuffer(L, kHsQuestDataLua, sizeof(kHsQuestDataLua) - 1, "=hs_quest_data") != LUA_OK) {
		return lua_error(L);
	}
	lua_call(L, 0, 1);
	return 1;
}

} // namespace quest_data_zone_test

class QuestDataZoneTest : public Test::Suite {
	typedef void (QuestDataZoneTest::*TestFunction)(void);
public:
	QuestDataZoneTest()
	{
		TEST_ADD(QuestDataZoneTest::NpcPackagesOnlyTest);
		TEST_ADD(QuestDataZoneTest::BatchLoadTest);
		TEST_ADD(QuestDataZoneTest::BatchFollowsSwapTest);
		TEST_ADD(QuestDataZoneTest::ForeignChunkTest);
		TEST_ADD(QuestDataZoneTest::UnpublishedTest);
		TEST_ADD(QuestDataZoneTest::DataAndLuaTest);
		TEST_ADD(QuestDataZoneTest::OwnerTest);
		TEST_ADD(QuestDataZoneTest::IncrementalTest);
		TEST_ADD(QuestDataZoneTest::NewSetTest);
		TEST_ADD(QuestDataZoneTest::LowerVersionTest);
		TEST_ADD(QuestDataZoneTest::UnnamedVersionTest);
		TEST_ADD(QuestDataZoneTest::CorruptBodyTest);
		TEST_ADD(QuestDataZoneTest::OneTickTest);
		TEST_ADD(QuestDataZoneTest::LoadDuringPrepareTest);
		TEST_ADD(QuestDataZoneTest::DescribeTest);
		TEST_ADD(QuestDataZoneTest::NewStateTest);
		TEST_ADD(QuestDataZoneTest::RunningTest);
	}

	~QuestDataZoneTest() override
	{
		if (L) {
			lua_close(L);
		}
	}

private:
	using Zq = hs::quests::data::ZoneQuests;

	lua_State*                     L      = nullptr;
	quest_data_zone_test::Source*  source = nullptr; // owned by the ZoneQuests instance
	std::pair<uint64, uint32>      served{7, 1};

	void setup() override
	{
		using namespace quest_data_zone_test;
		served = {7, 1};
		auto& z = Zq::Instance();
		auto  s = std::make_unique<Source>();
		source  = s.get();
		z.SetSource(std::move(s));
		z.SetZoneName([] { return std::string("qeynos"); });
		z.SetServed([this] { return served; });
		z.SetOnSwap(nullptr);
		z.SetTrace(nullptr);
		NewState();
	}

	void tear_down() override
	{
		auto& z = Zq::Instance();
		z.OnNewState(nullptr);
		z.SetSource(nullptr);
		z.SetZoneName(nullptr);
		z.SetServed(nullptr);
		if (L) {
			lua_close(L);
			L = nullptr;
		}
	}

	// a quest state as LuaParser::ReloadQuests makes it: the engine preloadable, quest.data registered
	void NewState()
	{
		using namespace quest_data_zone_test;
		if (L) {
			lua_close(L);
		}
		L = luaL_newstate();
		luaL_openlibs(L);
		TEST_ASSERT(LuaOpenCompat51(L).empty());
		lua_getglobal(L, "package");
		lua_getfield(L, -1, "preload");
		lua_pushcfunction(L, PreloadEngine);
		lua_setfield(L, -2, "hs_quest_data");
		lua_pop(L, 2);
		lua_newtable(L);
		lua_pushcfunction(L, Zq::LuaQuestData);
		lua_setfield(L, -2, "data");
		lua_setglobal(L, "quest");
		TEST_ASSERT_EQUALS(std::string("ok"), Run(kPrelude));
		Zq::Instance().OnNewState(L);
	}

	// Runs a chunk; "ok" when it returns nothing, its result as text, or "error: message".
	std::string Run(const std::string& code)
	{
		if (luaL_loadbuffer(L, code.data(), code.size(), "=test") != LUA_OK || lua_pcall(L, 0, 1, 0) != LUA_OK) {
			std::string error = std::string("error: ") + lua_tostring(L, -1);
			lua_settop(L, 0);
			return error;
		}
		std::string out = lua_isnil(L, -1) ? "ok" : luaL_tolstring(L, -1, nullptr);
		lua_settop(L, 0);
		return out;
	}

	// LuaParser::LoadScript: the chunk runs with its own env (registry[package]); "ok" or the load's error
	std::string Load(const std::string& package, const std::string& code)
	{
		auto& z = Zq::Instance();
		if (luaL_loadbuffer(L, code.data(), code.size(), ("@" + package + ".lua").c_str()) != LUA_OK) {
			std::string error = lua_tostring(L, -1);
			lua_settop(L, 0);
			return error;
		}
		lua_createtable(L, 0, 0);
		lua_getglobal(L, "_G");
		lua_setfield(L, -2, "__index");
		lua_pushvalue(L, -1);
		lua_setmetatable(L, -2);
		lua_pushvalue(L, -1);
		lua_setfield(L, LUA_REGISTRYINDEX, package.c_str());
		lua_setupvalue(L, -2, 1);
		const auto  outer = z.BeginLoad(package);
		std::string result = "ok";
		if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
			result = lua_tostring(L, -1);
		}
		else if (std::string error; !z.AfterLoad(package, error)) {
			result = error;
		}
		z.EndLoad(outer);
		lua_settop(L, 0);
		return result;
	}

	static std::string Strings_Join(const std::vector<std::string>& v)
	{
		std::string out;
		for (const auto& x : v) {
			out += (out.empty() ? "" : "; ") + x;
		}
		return out;
	}

	static bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

	// quest.data works only while an npc_<id> package loads, from its main chunk
	void NpcPackagesOnlyTest()
	{
		source->Say("q/A", "Hello A", 1);
		source->zone_names["qeynos"] = {"q/A"};
		const auto global = Load("global_player", "quest.data('q/A')");
		TEST_ASSERT(Has(global, "quest.data is for NPC scripts; global_player cannot use it"));
		TEST_ASSERT(Has(Load("player", "quest.data('q/A')"), "player cannot use it"));
		TEST_ASSERT(Has(Load("item_1001", "quest.data('q/A')"), "item_1001 cannot use it"));
		// not at load time: a handler calling it later
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_9", "function event_signal(e) quest.data('q/A') end"));
		TEST_ASSERT(Has(Run("env_of('npc_9').event_signal({})"), "at the top of the script while it loads"));
		// inside a function of the script while it loads
		TEST_ASSERT(Has(Load("npc_8", "local function f() quest.data('q/A') end f()"), "main chunk"));
		// an NPC script gets its say
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/A')"));
		TEST_ASSERT_EQUALS(std::string("say Hello A"), Run("return say('npc_1', 'Hail')"));
	}

	// the first quest.data reads the zone's batch; a name outside it is read alone, once
	void BatchLoadTest()
	{
		source->Say("qeynos/A", "Hello A", 1);
		source->Say("qeynos/B", "Hello B", 1);
		source->Trade("other/C", 10070, 1);
		source->zone_names["qeynos"] = {"qeynos/A", "qeynos/B"};
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('qeynos/A')"));
		TEST_ASSERT_EQUALS(source->zone_reads, 1);
		TEST_ASSERT(source->name_reads.empty());
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_2", "quest.data('qeynos/B')"));
		TEST_ASSERT_EQUALS(source->zone_reads, 1);
		TEST_ASSERT(source->name_reads.empty()); // B came with the batch
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_3", "quest.data('other/C')"));
		TEST_ASSERT_EQUALS(source->name_reads.size(), static_cast<size_t>(1));
		TEST_ASSERT(source->name_reads[0].first == std::vector<std::string>{"other/C"});
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_4", "quest.data('other/C')"));
		TEST_ASSERT_EQUALS(source->name_reads.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(std::string("say Hello B"), Run("return say('npc_2', 'hail')"));
		TEST_ASSERT_EQUALS(std::string("no say"), Run("return say('npc_3', 'hail')"));
		TEST_ASSERT_EQUALS(std::string("item 10070"), Run("return trade('npc_4')"));
		TEST_ASSERT_EQUALS(Zq::Instance().LoadedCount(), static_cast<size_t>(3));
	}

	// a quest the batch loaded before any script attached it follows later versions: a script that loads after the
	// swap attaches the new body, not the batch's
	void BatchFollowsSwapTest()
	{
		auto& z = Zq::Instance();
		source->Say("qeynos/A", "Hello A", 1);
		source->Say("qeynos/B", "Hello B", 1);
		source->zone_names["qeynos"] = {"qeynos/A", "qeynos/B"};
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('qeynos/A')"));
		TEST_ASSERT(z.IsLoaded("qeynos/B"));
		source->Say("qeynos/B", "Hello B v2", 2);
		std::string error;
		TEST_ASSERT(z.Prepare(7, 2, false, error));
		TEST_ASSERT_EQUALS(source->name_reads.size(), static_cast<size_t>(1));
		TEST_ASSERT(source->name_reads[0].first == (std::vector<std::string>{"qeynos/A", "qeynos/B"}));
		z.Swap();
		uint32 v = 0;
		TEST_ASSERT(z.IsLoaded("qeynos/B", &v) && v == 2);
		// the rare spawn's script loads now
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_2", "quest.data('qeynos/B')"));
		TEST_ASSERT_EQUALS(std::string("say Hello B v2"), Run("return say('npc_2', 'hail')"));
		// a full reread keeps an unattached batch name the read returns, and drops one it does not
		source->Say("qeynos/A", "Hello A restored", 1);
		TEST_ASSERT(z.Prepare(8, 1, false, error));
		z.Swap();
		TEST_ASSERT(z.IsLoaded("qeynos/A") && z.IsLoaded("qeynos/B"));
		TEST_ASSERT_EQUALS(std::string("say Hello A restored"), Run("return say('npc_1', 'hail')"));
	}

	// quest.data from a chunk that is not the loading package's own (load, dofile or a required module: their env is
	// _G) is refused, and nothing is installed in _G
	void ForeignChunkTest()
	{
		source->Say("q/A", "Hello A", 1);
		TEST_ASSERT(Has(Load("npc_1", "load(\"quest.data('q/A')\")()"), "main chunk"));
		TEST_ASSERT_EQUALS(std::string("true"), Run("return rawget(_G, 'event_say') == nil"));
		TEST_ASSERT_EQUALS(std::string("no say"), Run("return say('npc_1', 'hail')"));
		// the package's own env passed to load is the script's own: allowed
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_2", "load(\"quest.data('q/A')\", 'x', 't', _ENV)()"));
		TEST_ASSERT_EQUALS(std::string("say Hello A"), Run("return say('npc_2', 'hail')"));
	}

	// a name not published attaches nothing; a later version that publishes it switches it on
	void UnpublishedTest()
	{
		auto& z = Zq::Instance();
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/Later')"));
		TEST_ASSERT_EQUALS(std::string("no say"), Run("return say('npc_1', 'hail')"));
		source->Say("q/Later", "Now published", 2);
		std::string error;
		TEST_ASSERT(z.Prepare(7, 2, false, error));
		TEST_ASSERT_EQUALS(std::string("no say"), Run("return say('npc_1', 'hail')")); // nothing swaps yet
		z.Swap();
		TEST_ASSERT_EQUALS(std::string("say Now published"), Run("return say('npc_1', 'hail')"));
		TEST_ASSERT_EQUALS(z.Seen(), static_cast<uint32>(2));
	}

	// a say that is both quest data and Lua fails the load, whichever comes first
	void DataAndLuaTest()
	{
		source->Say("q/A", "Hello A", 1);
		const auto after = Load("npc_1", "quest.data('q/A')\nfunction event_say(e) end");
		TEST_ASSERT(Has(after, "say is quest data q/A; remove one"));
		const auto before = Load("npc_2", "function event_say(e) end\nquest.data('q/A')");
		TEST_ASSERT(Has(before, "say is quest data q/A; remove one"));
		// a Lua trade beside a say-only quest is fine
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_3", "quest.data('q/A')\nfunction event_trade(e) end"));
		// a hook the data names but the script lacks
		const auto r = hs::quests::data::Compile(
			R"({"format": 1, "name": "q/Hooked", "say": [{"keywords": [{"text": "hail"}], "conditions": [{"kind": "hook", "name": "ready"}], "actions": [{"kind": "ding"}]}]})"
		);
		TEST_ASSERT(r.ok());
		source->rows["q/Hooked"] = {"q/Hooked", 1, r.hash, false, r.body};
		TEST_ASSERT(Has(Load("npc_4", "quest.data('q/Hooked')"), "names hook ready"));
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_5", "quest.data('q/Hooked', {ready = function(e) return true end})"));
	}

	// QuestRegister asks OwnerOf before it replaces a handler
	void OwnerTest()
	{
		source->Say("q/A", "Hello A", 1);
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/A')\nfunction event_trade(e) end"));
		lua_getfield(L, LUA_REGISTRYINDEX, "npc_1");
		lua_getfield(L, -1, "event_say");
		TEST_ASSERT_EQUALS(Zq::OwnerOf(L, -1), std::string("q/A"));
		lua_pop(L, 1);
		lua_getfield(L, -1, "event_trade");
		TEST_ASSERT_EQUALS(Zq::OwnerOf(L, -1), std::string());
		lua_pop(L, 1);
		lua_pushinteger(L, 3);
		TEST_ASSERT_EQUALS(Zq::OwnerOf(L, -1), std::string());
		lua_settop(L, 0);
	}

	// same set, higher version: only rows above the version the tables are at are read; the old rules run until
	// the swap
	void IncrementalTest()
	{
		auto& z = Zq::Instance();
		source->Say("q/A", "Hello A", 1);
		source->Say("q/B", "Hello B", 1);
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/A')"));
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_2", "quest.data('q/B')"));
		source->name_reads.clear();
		source->Say("q/A", "Hello A v2", 2);
		std::string error;
		TEST_ASSERT(z.Prepare(7, 2, false, error));
		TEST_ASSERT_EQUALS(source->name_reads.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(source->name_reads[0].second, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(std::string("say Hello A"), Run("return say('npc_1', 'hail')"));
		int swaps = 0;
		z.SetOnSwap([&] { ++swaps; });
		z.Swap();
		TEST_ASSERT_EQUALS(swaps, 1);
		TEST_ASSERT_EQUALS(std::string("say Hello A v2"), Run("return say('npc_1', 'hail')"));
		TEST_ASSERT_EQUALS(std::string("say Hello B"), Run("return say('npc_2', 'hail')"));
		uint32 v = 0;
		TEST_ASSERT(z.IsLoaded("q/A", &v) && v == 2);
		// a quest that loses its say rules and gains trade rules: the env's handlers follow
		source->Trade("q/A", 13305, 3);
		TEST_ASSERT(z.Prepare(7, 3, false, error));
		TEST_ASSERT_EQUALS(source->name_reads.back().second, static_cast<uint32>(2));
		z.Swap();
		TEST_ASSERT_EQUALS(std::string("no say"), Run("return say('npc_1', 'hail')"));
		TEST_ASSERT_EQUALS(std::string("item 13305"), Run("return trade('npc_1')"));
		// a version with nothing of ours: nothing is loaded again, the version moves
		TEST_ASSERT(z.Prepare(7, 4, false, error));
		z.Swap();
		TEST_ASSERT_EQUALS(swaps, 2);
		TEST_ASSERT_EQUALS(z.Seen(), static_cast<uint32>(4));
		// a tombstone takes the handlers away
		source->Remove("q/A", 5);
		TEST_ASSERT(z.Prepare(7, 5, false, error));
		z.Swap();
		TEST_ASSERT_EQUALS(std::string("no trade"), Run("return trade('npc_1')"));
		TEST_ASSERT(!z.IsLoaded("q/A"));
	}

	// a new set id rereads every loaded name from scratch; one it does not return is deleted
	void NewSetTest()
	{
		auto& z = Zq::Instance();
		source->Say("q/A", "Hello A", 5);
		source->Say("q/B", "Hello B", 5);
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/A')"));
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_2", "quest.data('q/B')"));
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_3", "quest.data('q/C')")); // not published
		source->name_reads.clear();
		// the restored set starts again at version 1, holds a new A, no B, and C
		source->rows.erase("q/B");
		source->Say("q/A", "Hello A restored", 1);
		source->Say("q/C", "Hello C", 1);
		std::string error;
		TEST_ASSERT(z.Prepare(8, 1, false, error));
		TEST_ASSERT_EQUALS(source->name_reads.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(source->name_reads[0].second, static_cast<uint32>(0));
		TEST_ASSERT_EQUALS(source->name_reads[0].first.size(), static_cast<size_t>(3));
		z.Swap();
		TEST_ASSERT_EQUALS(std::string("say Hello A restored"), Run("return say('npc_1', 'hail')"));
		TEST_ASSERT_EQUALS(std::string("no say"), Run("return say('npc_2', 'hail')"));
		TEST_ASSERT_EQUALS(std::string("say Hello C"), Run("return say('npc_3', 'hail')"));
		TEST_ASSERT_EQUALS(z.SetId(), static_cast<uint64>(8));
	}

	// a lower version in the same set also rereads every loaded name
	void LowerVersionTest()
	{
		auto& z = Zq::Instance();
		source->Say("q/A", "Hello A", 1);
		source->Say("q/B", "Hello B", 1);
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/A')"));
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_2", "quest.data('q/B')"));
		std::string error;
		TEST_ASSERT(z.Prepare(7, 6, false, error));
		z.Swap();
		source->rows.erase("q/B");
		source->name_reads.clear();
		TEST_ASSERT(z.Prepare(7, 4, false, error));
		TEST_ASSERT_EQUALS(source->name_reads.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(source->name_reads[0].second, static_cast<uint32>(0));
		z.Swap();
		TEST_ASSERT_EQUALS(std::string("no say"), Run("return say('npc_2', 'hail')"));
		TEST_ASSERT_EQUALS(std::string("say Hello A"), Run("return say('npc_1', 'hail')"));
		TEST_ASSERT_EQUALS(z.Seen(), static_cast<uint32>(4));
	}

	// a version that moved without naming its domains rereads everything (ZoneSwap::PairDomains gives every domain)
	void UnnamedVersionTest()
	{
		auto& z = Zq::Instance();
		source->Say("q/A", "Hello A", 1);
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/A')"));
		source->name_reads.clear();
		std::string error;
		TEST_ASSERT(z.Prepare(7, 9, true, error));
		TEST_ASSERT_EQUALS(source->name_reads[0].second, static_cast<uint32>(0));
		z.Swap();
		TEST_ASSERT_EQUALS(std::string("say Hello A"), Run("return say('npc_1', 'hail')"));
	}

	// a body that is not its hash fails the prepare: nothing swaps, the error names it, and with the registry's
	// ZoneSwap every other prepared pair is dropped (world hears ok 0 with this reason)
	void CorruptBodyTest()
	{
		namespace c = hs::content;
		auto& z     = Zq::Instance();
		source->Say("q/A", "Hello A", 1);
		source->Say("q/B", "Hello B", 1);
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/A')"));
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_2", "quest.data('q/B')"));
		source->Say("q/A", "Hello A v2", 2);
		source->Say("q/B", "Hello B v2", 2);
		source->rows["q/B"].body += " "; // hand-edited, hash kept
		std::string error;
		TEST_ASSERT(!z.Prepare(7, 2, false, error));
		TEST_ASSERT(Has(error, "quest data q/B version 2: the published body does not match its hash"));

		c::Registry registry((std::filesystem::temp_directory_path() / "hs_quest_data_zone_test").string());
		c::ZoneSwap swap(registry);
		bool other_dropped = false, other_swapped = false;
		swap.AddPair({c::DomainBit(c::kDomainItems), [](std::string&) { return true; }, [&] { other_swapped = true; },
			[&] { other_dropped = true; }});
		AddQuestPair(swap);
		TEST_ASSERT(!swap.Offer(Notice(7, 2, c::DomainBit(c::kDomainItems) | c::DomainBit(c::kDomainQuests)), 1, 1000, 5000));
		TEST_ASSERT(Has(swap.Error(), "q/B"));
		TEST_ASSERT(other_dropped);
		TEST_ASSERT(!swap.Swap(1, 1000, 5000).has_value());
		TEST_ASSERT(!other_swapped);
		TEST_ASSERT_EQUALS(std::string("say Hello A"), Run("return say('npc_1', 'hail')"));
		TEST_ASSERT_EQUALS(z.Seen(), static_cast<uint32>(1));
		// repaired: the retry prepares and swaps both
		source->Say("q/B", "Hello B v2", 2);
		bool failed = true;
		TEST_ASSERT(swap.Swap(1, 6000, 5000, &failed).has_value());
		TEST_ASSERT(!failed && other_swapped);
		TEST_ASSERT_EQUALS(std::string("say Hello A v2"), Run("return say('npc_1', 'hail')"));
		TEST_ASSERT_EQUALS(std::string("say Hello B v2"), Run("return say('npc_2', 'hail')"));
	}

	// an apply that adds an item and a rule rewarding it: the item side (here a pair standing in for the registry's
	// items, domain 16) and the quest tables change in the same Swap, never one without the other
	void OneTickTest()
	{
		namespace c = hs::content;
		source->Say("q/A", "Hello A", 1);
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/A')"));

		c::Registry registry((std::filesystem::temp_directory_path() / "hs_quest_data_zone_test").string());
		c::ZoneSwap swap(registry);
		bool item_prepared = false, item_live = false;
		swap.AddPair({c::DomainBit(c::kDomainItems), [&](std::string&) { item_prepared = true; return true; },
			[&] { item_live = true; }, [&] { item_prepared = false; }});
		AddQuestPair(swap);

		source->Trade("q/A", 999001, 2); // the new item's reward
		TEST_ASSERT(swap.Offer(Notice(7, 2, c::DomainBit(c::kDomainItems) | c::DomainBit(c::kDomainQuests)), 1, 1000, 5000));
		TEST_ASSERT(item_prepared && !item_live);
		TEST_ASSERT_EQUALS(std::string("no trade"), Run("return trade('npc_1')"));
		TEST_ASSERT_EQUALS(std::string("say Hello A"), Run("return say('npc_1', 'hail')"));
		auto swapped = swap.Swap(1, 1000, 5000);
		TEST_ASSERT(swapped.has_value());
		TEST_ASSERT(item_live);
		TEST_ASSERT_EQUALS(std::string("item 999001"), Run("return trade('npc_1')"));
		TEST_ASSERT_EQUALS(std::string("no say"), Run("return say('npc_1', 'hail')"));
		TEST_ASSERT_EQUALS(Zq::Instance().Seen(), static_cast<uint32>(2));

		// a version that changes only items leaves the quest pair out
		source->name_reads.clear();
		TEST_ASSERT(swap.Offer(Notice(7, 3, c::DomainBit(c::kDomainItems)), 2, 2000, 5000));
		TEST_ASSERT(source->name_reads.empty());
		TEST_ASSERT(swap.Swap(2, 2000, 5000).has_value());
		TEST_ASSERT_EQUALS(Zq::Instance().Seen(), static_cast<uint32>(2));
	}

	// a script that loads between a prepare and its swap attaches to what the zone holds; the swap brings the
	// prepared version to it too, and the next version the newer one
	void LoadDuringPrepareTest()
	{
		auto& z = Zq::Instance();
		source->Say("q/A", "Hello A", 1);
		source->Say("q/B", "Hello B", 1);
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/A')"));
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_9", "quest.data('q/B')"));
		source->Say("q/A", "Hello A v2", 2);
		source->Say("q/B", "Hello B v2", 2);
		std::string error;
		TEST_ASSERT(z.Prepare(7, 2, false, error));
		// a newer A is published before the swap, and another NPC script naming A loads: it is not read again
		source->Say("q/A", "Hello A v3", 3);
		source->name_reads.clear();
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_2", "quest.data('q/A')"));
		TEST_ASSERT(source->name_reads.empty());
		TEST_ASSERT_EQUALS(std::string("say Hello A"), Run("return say('npc_2', 'hail')"));
		z.Swap();
		TEST_ASSERT_EQUALS(std::string("say Hello A v2"), Run("return say('npc_1', 'hail')"));
		TEST_ASSERT_EQUALS(std::string("say Hello B v2"), Run("return say('npc_9', 'hail')"));
		// the next version brings v3
		TEST_ASSERT(z.Prepare(7, 3, false, error));
		z.Swap();
		TEST_ASSERT_EQUALS(std::string("say Hello A v3"), Run("return say('npc_2', 'hail')"));
	}

	// #questdata's lines and the trace
	void DescribeTest()
	{
		auto& z = Zq::Instance();
		source->Say("q/A", "Hello A", 4);
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/A')\nfunction event_trade(e) end"));
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_2", "function event_say(e) end"));
		TEST_ASSERT((z.NamesOf("npc_1") == std::vector<std::string>{"q/A"}));
		TEST_ASSERT(z.NamesOf("npc_2").empty());
		TEST_ASSERT(z.NamesOf("npc_404").empty());
		const auto lines = z.Describe("q/A", "npc_1");
		TEST_ASSERT_EQUALS(lines.size(), static_cast<size_t>(4));
		TEST_ASSERT(Has(lines[0], "published at content version 4"));
		TEST_ASSERT(Has(lines[1], "1 say rules, 0 trade rules"));
		TEST_ASSERT(Has(lines[2], "say in npc_1: this quest data"));
		TEST_ASSERT(Has(lines[3], "trade in npc_1: Lua"));
		std::vector<std::string> traced;
		z.SetTrace([&](const std::string& name, const std::string& event, const std::string& text) {
			traced.push_back(name + " " + event + " " + text);
		});
		TEST_ASSERT_EQUALS(std::string("ok"), Run("say('npc_1', 'hail') say('npc_1', 'bye')"));
		const std::string all = Strings_Join(traced);
		TEST_ASSERT_EQUALS(all, std::string("q/A say rule 1 fired; q/A say no rule matched"));
		z.SetTrace(nullptr);
		Run("say('npc_1', 'hail')");
		TEST_ASSERT_EQUALS(traced.size(), static_cast<size_t>(2));
	}

	// #reloadquests: a new state forgets everything and reads again at its first quest.data; a prepare made for
	// the old state is not swapped into the new one
	void NewStateTest()
	{
		auto& z = Zq::Instance();
		source->Say("q/A", "Hello A", 1);
		source->zone_names["qeynos"] = {"q/A"};
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/A')"));
		source->Say("q/A", "Hello A v2", 2);
		std::string error;
		TEST_ASSERT(z.Prepare(7, 2, false, error));
		served = {7, 1};
		NewState();
		TEST_ASSERT_EQUALS(z.LoadedCount(), static_cast<size_t>(0));
		z.Swap(); // nothing staged for this state
		TEST_ASSERT_EQUALS(z.Seen(), static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/A')"));
		TEST_ASSERT_EQUALS(source->zone_reads, 2);
		TEST_ASSERT_EQUALS(std::string("say Hello A v2"), Run("return say('npc_1', 'hail')"));
	}

	// the Find window's flags (slice Q10): what the state holds, not what is published; a refused version changes
	// nothing until it swaps
	void RunningTest()
	{
		auto& z = Zq::Instance();
		bool say = true, trade = true;
		auto running = [&](const std::string& name) {
			say = trade = true;
			const bool read = z.Running(name, say, trade);
			return std::string(read ? "read" : "unread") + (say ? " say" : "") + (trade ? " trade" : "");
		};
		source->Say("q/A", "Hello A", 1);
		source->Trade("q/B", 13305, 1);
		source->zone_names["qeynos"] = {"q/A", "q/B"};
		// nothing loaded yet: the caller reads the published rows
		TEST_ASSERT_EQUALS(running("q/A"), std::string("unread"));
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_1", "quest.data('q/A')"));
		TEST_ASSERT_EQUALS(std::string("ok"), Load("npc_3", "quest.data('q/C')")); // not published
		TEST_ASSERT_EQUALS(running("q/A"), std::string("read say"));
		TEST_ASSERT_EQUALS(running("q/B"), std::string("read trade")); // the batch loaded it, its script has not loaded
		TEST_ASSERT_EQUALS(running("q/C"), std::string("read"));       // attached, nothing held: no flags
		TEST_ASSERT_EQUALS(running("q/D"), std::string("unread"));

		// v2: A becomes trade-only and C is published, but B's body is corrupt: the prepare fails, the old flags stay
		int swaps = 0;
		z.SetOnSwap([&] { ++swaps; });
		source->Trade("q/A", 13305, 2);
		source->Say("q/C", "Hello C", 2);
		source->Say("q/B", "Hello B", 2);
		source->rows["q/B"].body += " ";
		std::string error;
		TEST_ASSERT(!z.Prepare(7, 2, false, error));
		z.Swap();
		TEST_ASSERT_EQUALS(swaps, 0);
		TEST_ASSERT_EQUALS(running("q/A"), std::string("read say"));
		TEST_ASSERT_EQUALS(running("q/B"), std::string("read trade"));
		TEST_ASSERT_EQUALS(running("q/C"), std::string("read"));

		// repaired: a prepare holds the new flags back until the swap, which calls the hook
		source->Say("q/B", "Hello B", 2);
		TEST_ASSERT(z.Prepare(7, 2, false, error));
		TEST_ASSERT_EQUALS(running("q/A"), std::string("read say"));
		z.Swap();
		TEST_ASSERT_EQUALS(swaps, 1);
		TEST_ASSERT_EQUALS(running("q/A"), std::string("read trade"));
		TEST_ASSERT_EQUALS(running("q/B"), std::string("read say"));
		TEST_ASSERT_EQUALS(running("q/C"), std::string("read say"));

		// a disabled quest (compiled without rules) and a tombstone: held with no flags, and no longer held
		source->rows.erase("q/A");
		{
			const auto r = hs::quests::data::Compile(
				R"({"format": 1, "name": "q/A", "enabled": false, "say": [{"keywords": [{"text": "hail"}], "actions": [{"kind": "say", "form": "say", "text": "off"}]}]})"
			);
			TEST_ASSERT(!r.has_say && !r.has_trade);
			hs::quests::data::PublishedRow p;
			p.name    = "q/A";
			p.version = 3;
			p.body    = r.body;
			p.hash    = r.hash;
			source->rows["q/A"] = p;
		}
		source->Remove("q/C", 3);
		TEST_ASSERT(z.Prepare(7, 3, false, error));
		z.Swap();
		TEST_ASSERT_EQUALS(swaps, 2);
		TEST_ASSERT_EQUALS(running("q/A"), std::string("read"));
		TEST_ASSERT_EQUALS(running("q/C"), std::string("read"));

		// a new state has read nothing
		NewState();
		TEST_ASSERT_EQUALS(running("q/B"), std::string("unread"));
	}

	static hs::content::VersionNotice Notice(uint64 set, uint32 version, uint32 domains)
	{
		hs::content::VersionNotice n;
		n.set_id  = set;
		n.version = version;
		n.domains = domains;
		return n;
	}

	// the pair as zone/quest_data_zone.cpp registers it
	static void AddQuestPair(hs::content::ZoneSwap& swap)
	{
		swap.AddPair({hs::content::DomainBit(hs::content::kDomainQuests),
			[&swap](std::string& error) {
				const auto& n = swap.Pending();
				return Zq::Instance().Prepare(n.set_id, n.version, n.domains == 0, error);
			},
			[] { Zq::Instance().Swap(); }, [] { Zq::Instance().Drop(); }});
	}
};
