#pragma once

// The quest data engine (zone/lua/hs_quest_data.lua; docs/server/quest-data.md section 4) on a bare Lua state with
// the zone's 5.1 compatibility and perlre, mocks of the event table, quest.*, eq.* and quest.handin, and bodies made
// by the real compiler (common/quest_data_compile.h).

#include "common/quest_data_compile.h"
#include "cppunit/cpptest.h"
#include "zone/lua_compat.h"

#include "lua.hpp"

#include "hs_perl_lua.h"       // zone/lua/hs_perl.lua, embedded by tests/CMakeLists.txt
#include "hs_quest_data_lua.h" // zone/lua/hs_quest_data.lua

#include <string>

namespace quest_data_engine_test {

// The mocks. Every call the engine makes that changes the world is written to LOG as "name arg arg ...";
// take() returns LOG joined by " | " and empties it. STATE is what the queries answer.
inline const char* kPrelude = R"lua(
LOG = {}
QG_READS = 0
local function rec(name, ...)
	local parts = { name }
	for i = 1, select("#", ...) do parts[#parts + 1] = tostring((select(i, ...))) end
	LOG[#LOG + 1] = table.concat(parts, " ")
end
function take()
	local s = table.concat(LOG, " | ")
	LOG = {}
	return s
end
function check(want, got, what)
	if want ~= got then
		error(string.format("%s: expected [%s], got [%s]", what or "check", tostring(want), tostring(got)), 2)
	end
end
function reset_state()
	STATE = { level = 50, class = 1, race = 1, base_race = 2, deity = 396, gm = false, faction = 5, client_faction = 4,
		globals = {}, buckets = {}, tasks = {}, spells = {} }
	HANDIN = nil
	QG_READS = 0
	LOG = {}
end
reset_state()

local function object(kind, methods)
	return setmetatable({}, { __index = function(_, name)
		if methods[name] then return methods[name] end
		return function(_, ...) rec(kind .. ":" .. name, ...) end
	end })
end

client = object("client", {
	GetName = function() return "Tester00" end,
	GetCleanName = function() return "Tester" end,
	GetRaceName = function() return "Human" end,
	GetClassName = function() return "Warrior" end,
	GetLevel = function() return STATE.level end,
	GetClass = function() return STATE.class end,
	GetRace = function() return STATE.race end,
	GetBaseRace = function() return STATE.base_race end,
	GetDeity = function() return STATE.deity end,
	GetGM = function() return STATE.gm end,
	GetFaction = function() return STATE.client_faction end,
	GetBucket = function(_, key) return STATE.buckets[key] or "" end,
	IsTaskActive = function(_, task) return STATE.tasks[task] ~= nil end,
	IsTaskActivityActive = function(_, task, activity) return STATE.tasks[task] == activity end,
	HasSpellScribed = function(_, spell) return STATE.spells[spell] == true end,
	GetID = function() return 101 end,
	CharacterID = function() return 7 end,
})
npc = object("npc", {
	GetCleanName = function() return "Captain Tillin" end,
	GetNPCTypeID = function() return 1077 end,
})

-- the trade: HANDIN = {items = {[id] = count}, money = {platinum = n, ...}}; quest.handin as NPC::CheckHandin: the
-- money exactly, the items taken out of the one bucket of the event
local function handin(required)
	local h = HANDIN
	if not h then return false end
	for _, c in ipairs({ "platinum", "gold", "silver", "copper" }) do
		if (h.money[c] or 0) ~= (required[c] or 0) then return false end
	end
	for k, n in pairs(required) do
		local id = tonumber(k)
		if id and (h.items[id] or 0) < n then return false end
	end
	for k, n in pairs(required) do
		local id = tonumber(k)
		if id then h.items[id] = h.items[id] - n end
	end
	h.money = {}
	rec("handin")
	return true
end

quest = setmetatable({
	faction_level = function() return STATE.faction end,
	handin = handin,
	ChooseRandom = function(first, ...) rec("ChooseRandom", first, ...) return first end,
}, { __index = function(_, name) return function(...) rec("quest." .. name, ...) end end })

eq = setmetatable({
	get_qglobals = function(a, b) QG_READS = QG_READS + 1 return STATE.globals end,
	say_link = function(text, silent, label)
		return "[" .. (label or text) .. (silent and ",silent" or "") .. "]"
	end,
	get_zone_id = function() return 2 end,
}, { __index = function(_, name) return function(...) rec("eq." .. name, ...) end end })

math.random = function(m) rec("random", m) return m end

function event(message) return { self = npc, other = client, message = message } end
function trade(items, money)
	HANDIN = { items = items or {}, money = money or {} }
	return { self = npc, other = client }
end
function items_left()
	local ids = {}
	for id, n in pairs(HANDIN.items) do if n > 0 then ids[#ids + 1] = id .. "x" .. n end end
	table.sort(ids)
	return table.concat(ids, ",")
end

D = require("hs_quest_data")
P = require("hs_perl")

-- publish one or more bodies now: publish{name = BODY, ...}
function publish(changes)
	local ok, err = D.prepare(changes)
	assert(ok, err)
	D.commit()
end
)lua";

inline std::string SayQuest(const std::string& name, const std::string& rules, const std::string& extra = "")
{
	return R"({"format": 1, "name": ")" + name + R"(", )" + extra + R"("say": [)" + rules + "]}";
}

inline std::string TradeQuest(const std::string& name, const std::string& rules, const std::string& extra = "")
{
	return R"({"format": 1, "name": ")" + name + R"(", )" + extra + R"("trade": [)" + rules + "]}";
}

inline int PreloadText(lua_State* L, const char* text, size_t size, const char* name)
{
	if (luaL_loadbuffer(L, text, size, name) != LUA_OK) {
		return lua_error(L);
	}
	lua_call(L, 0, 1);
	return 1;
}

inline int PreloadHsPerl(lua_State* L) { return PreloadText(L, kHsPerlLua, sizeof(kHsPerlLua) - 1, "=hs_perl"); }
inline int PreloadEngine(lua_State* L)
{
	return PreloadText(L, kHsQuestDataLua, sizeof(kHsQuestDataLua) - 1, "=hs_quest_data");
}

} // namespace quest_data_engine_test

class QuestDataEngineTest : public Test::Suite {
	typedef void (QuestDataEngineTest::*TestFunction)(void);
public:
	QuestDataEngineTest()
	{
		TEST_ADD(QuestDataEngineTest::KeywordMatchTest);
		TEST_ADD(QuestDataEngineTest::StopTest);
		TEST_ADD(QuestDataEngineTest::KeywordlessRuleTest);
		TEST_ADD(QuestDataEngineTest::ConditionOrderTest);
		TEST_ADD(QuestDataEngineTest::ConditionKindsTest);
		TEST_ADD(QuestDataEngineTest::FactionNilTest);
		TEST_ADD(QuestDataEngineTest::QglobalsOncePerEventTest);
		TEST_ADD(QuestDataEngineTest::CondWhenBeforeTest);
		TEST_ADD(QuestDataEngineTest::CondWhenAfterTest);
		TEST_ADD(QuestDataEngineTest::ExactMoneyTest);
		TEST_ADD(QuestDataEngineTest::CashRandomTest);
		TEST_ADD(QuestDataEngineTest::ReturnItemsTest);
		TEST_ADD(QuestDataEngineTest::TemplateTest);
		TEST_ADD(QuestDataEngineTest::ActionsTest);
		TEST_ADD(QuestDataEngineTest::HooksTest);
		TEST_ADD(QuestDataEngineTest::PerlHandlersHookTest);
		TEST_ADD(QuestDataEngineTest::ErrorStopsActionsTest);
		TEST_ADD(QuestDataEngineTest::PrepareAllOrNoneTest);
		TEST_ADD(QuestDataEngineTest::CommitDiscardTest);
		TEST_ADD(QuestDataEngineTest::HandlersFollowDataTest);
		TEST_ADD(QuestDataEngineTest::LuaSayKeptTest);
		TEST_ADD(QuestDataEngineTest::AttachBeforePublishTest);
		TEST_ADD(QuestDataEngineTest::LuaAfterAttachTest);
		TEST_ADD(QuestDataEngineTest::OtherQuestKeptTest);
	}

	~QuestDataEngineTest() override
	{
		if (L) {
			lua_close(L);
		}
	}

private:
	lua_State* L = nullptr;

	void setup() override
	{
		using namespace quest_data_engine_test;
		L = luaL_newstate();
		luaL_openlibs(L);
		TEST_ASSERT(LuaOpenCompat51(L).empty());
		lua_getglobal(L, "package");
		lua_getfield(L, -1, "preload");
		lua_pushcfunction(L, PreloadHsPerl);
		lua_setfield(L, -2, "hs_perl");
		lua_pushcfunction(L, PreloadEngine);
		lua_setfield(L, -2, "hs_quest_data");
		lua_pop(L, 2);
		TEST_ASSERT_EQUALS(std::string("ok"), Run(kPrelude));
	}

	void tear_down() override
	{
		lua_close(L);
		L = nullptr;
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

	// Compiles a document and sets the Lua global `var` to its body.
	void Body(const char* var, const std::string& json)
	{
		const auto r = hs::quests::data::Compile(json);
		if (!r.ok()) {
			TEST_FAIL(("does not compile: " + r.errors.front()).c_str());
			return;
		}
		lua_pushlstring(L, r.body.data(), r.body.size());
		lua_setglobal(L, var);
	}

	void KeywordMatchTest()
	{
		using namespace quest_data_engine_test;
		Body("B", SayQuest("t/Kw",
			R"({"keywords": [{"match": "contains", "text": "Dog"}], "stop": false, "actions": [{"kind": "ding"}]},)"
			R"({"keywords": [{"match": "contains", "text": "50%"}], "stop": false, "actions": [{"kind": "exp", "amount": 50}]},)"
			R"({"keywords": [{"match": "pattern", "text": "^car%a"}], "stop": false, "actions": [{"kind": "exp", "amount": 1}]},)"
			R"({"keywords": [{"match": "regex", "text": "\\bbird(s)?\\b"}], "stop": false, "actions": [{"kind": "exp", "amount": 2}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Kw"] = B}
			local q = D.quests["t/Kw"]
			D.say(q, event("hot DOGS")) check("client:SendSound", take(), "contains ignores case")
			D.say(q, event("50% off")) check("client:AddEXP 50", take(), "contains is plain")
			D.say(q, event("5000 off")) check("", take(), "contains has no pattern")
			D.say(q, event("CART")) check("client:AddEXP 1", take(), "pattern made case-free")
			D.say(q, event("a cart")) check("", take(), "pattern anchor")
			D.say(q, event("Birds!")) check("client:AddEXP 2", take(), "regex with i")
			D.say(q, event("birdsong")) check("", take(), "regex word boundary")
		)lua"));
	}

	void StopTest()
	{
		using namespace quest_data_engine_test;
		Body("B", SayQuest("t/Stop",
			R"({"keywords": [{"text": "hail"}], "stop": false, "actions": [{"kind": "exp", "amount": 1}]},)"
			R"({"keywords": [{"text": "hail"}], "stop": true, "actions": [{"kind": "exp", "amount": 2}]},)"
			R"({"keywords": [{"text": "hail"}], "stop": true, "actions": [{"kind": "exp", "amount": 3}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Stop"] = B}
			D.say(D.quests["t/Stop"], event("Hail"))
			check("client:AddEXP 1 | client:AddEXP 2", take())
		)lua"));
	}

	void KeywordlessRuleTest()
	{
		using namespace quest_data_engine_test;
		Body("B", SayQuest("t/Else",
			R"({"keywords": [{"text": "hail"}], "actions": [{"kind": "exp", "amount": 1}]},)"
			R"({"actions": [{"kind": "exp", "amount": 9}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Else"] = B}
			local q = D.quests["t/Else"]
			D.say(q, event("hail")) check("client:AddEXP 1", take())
			D.say(q, event("anything")) check("client:AddEXP 9", take())
			D.say(q, event("")) check("client:AddEXP 9", take())
		)lua"));
	}

	void ConditionOrderTest()
	{
		using namespace quest_data_engine_test;
		Body("B", SayQuest("t/Order",
			R"({"conditions": [{"kind": "hook", "name": "first"}, {"kind": "hook", "name": "second"}], "stop": false,)"
			R"( "actions": [{"kind": "exp", "amount": 1}]},)"
			R"({"conditions": [{"kind": "hook", "name": "first", "not": true}], "actions": [{"kind": "exp", "amount": 2}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Order"] = B}
			local first_answer = false
			local hooks = {
				first = function(e) LOG[#LOG + 1] = "first" return first_answer end,
				second = function(e) LOG[#LOG + 1] = "second" return true end,
			}
			local q = D.quests["t/Order"]
			D.say(q, event("x"), hooks)
			check("first | first | client:AddEXP 2", take(), "a false condition stops the rest of its rule")
			first_answer = 1 -- any true Lua value
			D.say(q, event("x"), hooks)
			check("first | second | client:AddEXP 1 | first", take(), "all conditions, then not")
		)lua"));
	}

	void ConditionKindsTest()
	{
		using namespace quest_data_engine_test;
		// one rule per condition, each rewarding its number in exp; stop false so every rule is tested
		const char* conds[] = {
			R"({"kind": "level", "op": "ge", "value": 50})",
			R"({"kind": "class", "op": "ne", "class": 1})",
			R"({"kind": "race", "form": "race", "op": "eq", "race": 1})",
			R"({"kind": "race", "form": "base", "op": "eq", "race": 1})",
			R"({"kind": "deity", "op": "eq", "deity": 396})",
			R"({"kind": "gm", "value": true})",
			R"({"kind": "qglobal", "name": "a", "op": "set"})",
			R"({"kind": "qglobal", "name": "a", "op": "eq", "value": 3})",
			R"({"kind": "qglobal", "name": "a", "op": "gt", "value": 2})",
			R"({"kind": "qglobal", "name": "b", "op": "unset"})",
			R"({"kind": "bucket", "key": "k", "op": "eq", "value": "v"})",
			R"({"kind": "task_active", "task": 5})",
			R"({"kind": "task_activity", "task": 5, "activity": 2})",
			R"({"kind": "spell_scribed", "spell": 200})",
			R"({"kind": "faction", "form": "client", "op": "le", "level": 4})",
			R"({"kind": "faction", "form": "quest", "op": "le", "level": 4})",
		};
		std::string rules;
		int n = 0;
		for (const char* c : conds) {
			++n;
			rules += std::string(n > 1 ? "," : "") + R"({"stop": false, "conditions": [)" + c +
				R"(], "actions": [{"kind": "exp", "amount": )" + std::to_string(n) + "}]}";
		}
		Body("B", SayQuest("t/Kinds", rules));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Kinds"] = B}
			local q = D.quests["t/Kinds"]
			local function fired()
				D.say(q, event("x"))
				local out = {}
				for n in take():gmatch("AddEXP (%d+)") do out[#out + 1] = n end
				return table.concat(out, ",")
			end
			check("1,3,5,10,15", fired(), "defaults")
			STATE.class = 2 STATE.base_race = 1 STATE.gm = true STATE.globals = { a = "3", b = "" }
			STATE.buckets.k = "v" STATE.tasks[5] = 2 STATE.spells[200] = true STATE.faction = 4
			check("1,2,3,4,5,6,7,8,9,11,12,13,14,15,16", fired(), "all changed")
			STATE.globals = { a = "3abc" } -- numbers as P.n: 3; text as P.s: not "3"
			check("1,2,3,4,5,6,7,9,10,11,12,13,14,15,16", fired(), "qglobal: eq compares text (P.s), gt numbers (P.n)")
		)lua"));
	}

	void FactionNilTest()
	{
		using namespace quest_data_engine_test;
		Body("B", SayQuest("t/Fac",
			R"({"stop": false, "conditions": [{"kind": "faction", "form": "quest", "op": "lt", "level": 1}], "actions": [{"kind": "exp", "amount": 1}]},)"
			R"({"stop": false, "conditions": [{"kind": "faction", "form": "quest", "op": "ge", "level": 1}], "actions": [{"kind": "exp", "amount": 2}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Fac"] = B}
			STATE.faction = nil
			D.say(D.quests["t/Fac"], event("x"))
			check("client:AddEXP 1", take(), "no faction compares as 0")
			STATE.faction = 1
			D.say(D.quests["t/Fac"], event("x"))
			check("client:AddEXP 2", take())
		)lua"));
	}

	void QglobalsOncePerEventTest()
	{
		using namespace quest_data_engine_test;
		Body("B", SayQuest("t/Qg",
			R"({"stop": false, "conditions": [{"kind": "qglobal", "name": "a", "op": "unset"}], "actions": [{"kind": "ding"}]},)"
			R"({"stop": false, "conditions": [{"kind": "qglobal", "name": "b", "op": "unset"}], "actions": [{"kind": "ding"}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Qg"] = B}
			D.say(D.quests["t/Qg"], event("x"))
			check(1, QG_READS, "read once per event")
			D.say(D.quests["t/Qg"], event("x"))
			check(2, QG_READS, "and again for the next event")
		)lua"));
	}

	void CondWhenBeforeTest()
	{
		using namespace quest_data_engine_test;
		Body("B", TradeQuest("t/Before",
			R"({"items": [{"item": 100, "count": 2}], "conditions_when": "before",)"
			R"( "conditions": [{"kind": "level", "op": "ge", "value": 60}], "actions": [{"kind": "exp", "amount": 1}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Before"] = B}
			D.trade(D.quests["t/Before"], trade({ [100] = 2 }))
			check("", take(), "condition false: no hand-in")
			check("100x2", items_left(), "items kept")
			STATE.level = 60
			D.trade(D.quests["t/Before"], trade({ [100] = 2 }))
			check("handin | client:AddEXP 1", take())
			check("", items_left())
		)lua"));
	}

	void CondWhenAfterTest()
	{
		using namespace quest_data_engine_test;
		Body("B", TradeQuest("t/After",
			R"({"items": [{"item": 100, "count": 2}], "conditions_when": "after",)"
			R"( "conditions": [{"kind": "level", "op": "ge", "value": 60}], "actions": [{"kind": "exp", "amount": 1}]},)"
			R"({"items": [{"item": 100, "count": 2}], "actions": [{"kind": "exp", "amount": 2}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/After"] = B}
			D.trade(D.quests["t/After"], trade({ [100] = 2 }))
			check("handin", take(), "hand-in first, then the condition is false: no actions")
			check("", items_left(), "the items are used up, so the next rule cannot take them")
			STATE.level = 60
			D.trade(D.quests["t/After"], trade({ [100] = 3 }))
			check("handin | client:AddEXP 1", take())
			check("100x1", items_left())
		)lua"));
	}

	void ExactMoneyTest()
	{
		using namespace quest_data_engine_test;
		Body("B", TradeQuest("t/Money",
			R"({"money": {"platinum": 1, "gold": 0, "silver": 0, "copper": 5}, "actions": [{"kind": "exp", "amount": 1}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Money"] = B}
			local q = D.quests["t/Money"]
			D.trade(q, trade({}, { platinum = 1, copper = 6 })) check("", take(), "more money")
			D.trade(q, trade({}, { platinum = 1 })) check("", take(), "less money")
			D.trade(q, trade({}, { platinum = 1, copper = 5 })) check("handin | client:AddEXP 1", take(), "exact")
		)lua"));
	}

	void CashRandomTest()
	{
		using namespace quest_data_engine_test;
		Body("B", SayQuest("t/Cash",
			R"({"actions": [{"kind": "cash_random", "form": "client", "copper": 10, "silver": 0, "gold": 7, "platinum": 3},)"
			R"({"kind": "cash_random", "form": "quest", "copper": 0, "silver": 2, "gold": 0, "platinum": 0}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Cash"] = B}
			D.say(D.quests["t/Cash"], event("x"))
			check("random 10 | random 7 | random 3 | client:GiveCash 10 0 7 3 | random 2 | quest.givecash 0 2 0 0", take(),
				"each coin math.random(max) in copper, silver, gold, platinum order; 0 where the maximum is 0")
		)lua"));
	}

	void ReturnItemsTest()
	{
		using namespace quest_data_engine_test;
		const char* rule = R"({"items": [{"item": 100, "count": 1}], "actions": [{"kind": "ding"}]})";
		Body("A", TradeQuest("t/Always", rule, R"("return_items": "always", )"));
		Body("R", TradeQuest("t/Rule", rule, R"("return_items": "rule", )"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Always"] = A, ["t/Rule"] = R}
			D.trade(D.quests["t/Always"], trade({ [200] = 1 }))
			check("npc:ReturnHandinItems " .. tostring(client), take(), "always returns, even when nothing fired")
			D.trade(D.quests["t/Rule"], trade({ [100] = 1 }))
			check("handin | client:SendSound", take(), "rule leaves it to the server")
		)lua"));
	}

	void TemplateTest()
	{
		using namespace quest_data_engine_test;
		Body("B", SayQuest("t/Tpl",
			R"({"actions": [{"kind": "say", "form": "say", "text": "{name}/{cleanname}/{race}/{class}/{npc}: {link:north} {link:south|South} {silent:east} {silent:west|West} {{ok}}"}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Tpl"] = B}
			D.say(D.quests["t/Tpl"], event("x"))
			check("npc:Say Tester00/Tester/Human/Warrior/Captain Tillin: [north] [South] [east,silent] [West,silent] {ok}", take())
		)lua"));
	}

	void ActionsTest()
	{
		using namespace quest_data_engine_test;
		Body("B", SayQuest("t/Acts", R"({"actions": [)"
			R"({"kind": "say", "form": "quest_say", "text": "a"}, {"kind": "say", "form": "emote", "text": "b"},)"
			R"({"kind": "say", "form": "quest_emote", "text": "c"}, {"kind": "say", "form": "shout", "text": "d"},)"
			R"({"kind": "say", "form": "message", "color": 15, "text": "e"}, {"kind": "say", "form": "me", "text": "f"},)"
			R"({"kind": "item", "form": "client", "item": 10}, {"kind": "item", "form": "quest", "item": 11, "charges": 3},)"
			R"({"kind": "item_random", "items": [12, 13]}, {"kind": "cash", "form": "client", "copper": 1, "silver": 2, "gold": 3, "platinum": 4},)"
			R"({"kind": "faction", "form": "quest", "faction": 219, "value": -5, "temp": 1}, {"kind": "faction", "form": "client", "faction": 220, "value": 4, "temp": 0},)"
			R"({"kind": "quest_reward", "copper": 5, "item": 14}, {"kind": "spell", "form": "npc_cast", "spell": 278},)"
			R"({"kind": "spell", "form": "selfcast", "spell": 279},)"
			R"({"kind": "qglobal_set", "form": "set", "name": "g", "value": 2, "options": 0, "duration": "F"},)"
			R"({"kind": "qglobal_set", "form": "tar", "name": "h", "value": "x", "duration": "D1", "npc": "self", "char": "self", "zone": "self"},)"
			R"({"kind": "qglobal_set", "form": "tar", "name": "i", "value": "y", "duration": "F", "npc": 5, "char": 6, "zone": 7},)"
			R"({"kind": "qglobal_delete", "name": "g"}, {"kind": "bucket_set", "key": "k", "value": 9},)"
			R"({"kind": "bucket_set", "key": "k", "value": "v", "expires": "1h"}, {"kind": "bucket_delete", "key": "k"},)"
			R"({"kind": "task_assign", "task": 55}, {"kind": "task_update", "task": 55, "activity": 1, "count": 2},)"
			R"({"kind": "signal", "npc_type": 1234, "signal": 7}, {"kind": "signal", "npc_type": 1234, "signal": 8, "delay": 500},)"
			R"({"kind": "depop", "form": "now"}, {"kind": "depop", "form": "timer"},)"
			R"({"kind": "spawn", "form": "spawn2", "npc_type": 1, "grid": 2, "x": 1.5, "y": -2, "z": 3, "heading": 128},)"
			R"({"kind": "spawn", "form": "unique", "npc_type": 1, "grid": 0, "x": 0, "y": 0, "z": 0, "heading": 0},)"
			R"({"kind": "timer", "name": "t", "seconds": 1.5}, {"kind": "exp", "amount": 5}, {"kind": "ding"}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Acts"] = B}
			D.say(D.quests["t/Acts"], event("x"))
			local want = {
				"quest.say a", "npc:Emote b", "quest.emote c", "npc:Shout d", "client:Message 15 e", "quest.me f",
				"client:SummonItem 10", "quest.summonitem 11 3", "ChooseRandom 12 13", "quest.summonitem 12",
				"client:GiveCash 1 2 3 4", "quest.faction 219 -5 1", "client:Faction 220 4 0",
				"client:QuestReward table table", "npc:CastSpell 278 101", "quest.selfcast 279",
				"quest.setglobal g 2 0 F", "quest.targlobal h x D1 1077 7 2", "quest.targlobal i y F 5 6 7",
				"quest.delglobal g", "client:SetBucket k 9", "client:SetBucket k v 1h", "client:DeleteBucket k",
				"client:AssignTask 55", "client:UpdateTaskActivity 55 1 2", "eq.signal 1234 7", "eq.signal 1234 8 500",
				"eq.depop", "eq.depop_with_timer", "eq.spawn2 1 2 0 1.5 -2 3 128", "eq.unique_spawn 1 0 0 0 0 0 0",
				"eq.set_timer t 1500", "client:AddEXP 5", "client:SendSound",
			}
			local got = take():gsub("table: 0x%x+", "table"):gsub("table: %x+", "table")
			check(table.concat(want, " | "), got)
		)lua"));
	}

	void HooksTest()
	{
		using namespace quest_data_engine_test;
		Body("B", SayQuest("t/Hooks",
			R"({"conditions": [{"kind": "hook", "name": "ready"}], "actions": [{"kind": "hook", "name": "act"}, {"kind": "ding"}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Hooks"] = B}
			local env = {}
			local seen
			local hooks = {
				ready = function(e) return e.message == "go" end,
				act = function(e) seen = e.message end,
			}
			check(true, D.attach("t/Hooks", env, hooks))
			env.event_say(event("go"))
			check("go", seen, "the hook gets the event table")
			check("client:SendSound", take())
			env.event_say(event("stay"))
			check("", take())
			local ok, err = pcall(D.attach, "t/Hooks", {}, { ready = function() return true end })
			check(false, ok)
			check("quest data t/Hooks names hook act, which the script does not define", err)
			ok, err = pcall(D.say, D.quests["t/Hooks"], event("go"), {})
			check("quest data t/Hooks: hook ready is missing", err)
		)lua"));
	}

	void PerlHandlersHookTest()
	{
		using namespace quest_data_engine_test;
		Body("B", SayQuest("t/Perl",
			R"({"conditions": [{"kind": "hook", "name": "flagged"}], "actions": [{"kind": "hook", "name": "greet"}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Perl"] = B}
			local env = {}
			D.attach("t/Perl", env, P.handlers({
				flagged = function(e) return P.n(P.qglobals(e)["flag"]) == 1 end,
				greet = function(e) P.client(e):Message(15, "flag " .. P.s(P.qglobals(e)["flag"]) .. " " .. tostring(P.E == e)) end,
			}))
			-- an outer event is running (a hand-in that makes this NPC talk); it has read its own qglobals
			local outer = { self = npc, other = client }
			P.begin(outer, "npc")
			STATE.globals = { flag = "outer" }
			local outer_q = P.qglobals(outer)
			STATE.globals = { flag = "1" }
			local inner = event("x")
			env.event_say(inner)
			check("client:Message 15 flag 1 true", take(), "the hook sees this event's qglobals")
			check(outer, P.E, "the interrupted event is back")
			check(outer_q, P.qglobals(outer), "with its qglobals")
			check("outer", P.qglobals(outer).flag)
		)lua"));
	}

	void ErrorStopsActionsTest()
	{
		using namespace quest_data_engine_test;
		Body("B", SayQuest("t/Err",
			R"({"actions": [{"kind": "exp", "amount": 1}, {"kind": "hook", "name": "boom"}, {"kind": "exp", "amount": 2}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Err"] = B}
			local ok, err = pcall(D.say, D.quests["t/Err"], event("x"), { boom = function() error("boom", 0) end })
			check(false, ok)
			check("boom", err)
			check("client:AddEXP 1", take(), "the actions after the error do not run")
		)lua"));
	}

	void PrepareAllOrNoneTest()
	{
		using namespace quest_data_engine_test;
		Body("A", SayQuest("t/A", R"({"actions": [{"kind": "exp", "amount": 1}]})"));
		Body("A2", SayQuest("t/A", R"({"actions": [{"kind": "exp", "amount": 2}]})"));
		Body("C", SayQuest("t/C", R"({"actions": [{"kind": "exp", "amount": 3}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/A"] = A}
			local ok, err = D.prepare{["t/A"] = A2, ["t/B"] = "return {", ["t/C"] = C}
			check(nil, ok)
			check(true, err:find("^t/B: ") ~= nil, "names the quest: " .. err)
			check(nil, D.staged, "nothing staged")
			check(0, D.commit(), "nothing to commit")
			D.say(D.quests["t/A"], event("x"))
			check("client:AddEXP 1", take(), "the old table stays")
			check(nil, D.quests["t/C"])
			ok, err = D.prepare{["t/C"] = A2}
			check("t/C: not a compiled quest of format 1 named t/C", err, "a body must be the quest it is published as")
			ok, err = D.prepare{["t/C"] = "return {format=2,name='t/C',say={},trade={}}"}
			check(nil, ok, "format")
			ok, err = D.prepare{["t/C"] = "string.rep('x', 3)"}
			check(nil, ok, "an empty environment: " .. tostring(err))
			ok, err = D.prepare{["t/C"] = string.dump(function() return {} end)}
			check(nil, ok, "text only")
		)lua"));
	}

	void CommitDiscardTest()
	{
		using namespace quest_data_engine_test;
		Body("A", SayQuest("t/A", R"({"actions": [{"kind": "exp", "amount": 1}]})"));
		Body("A2", SayQuest("t/A", R"({"actions": [{"kind": "exp", "amount": 2}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/A"] = A}
			local env = {}
			D.attach("t/A", env)
			assert(D.prepare{["t/A"] = A2})
			env.event_say(event("x"))
			check("client:AddEXP 1", take(), "prepared is not live")
			D.discard()
			check(0, D.commit())
			env.event_say(event("x"))
			check("client:AddEXP 1", take(), "discarded")
			assert(D.prepare{["t/A"] = A2})
			check(1, D.commit())
			env.event_say(event("x"))
			check("client:AddEXP 2", take(), "committed: the same handler runs the new rules")
		)lua"));
	}

	void HandlersFollowDataTest()
	{
		using namespace quest_data_engine_test;
		Body("V1", SayQuest("t/Live", R"({"actions": [{"kind": "exp", "amount": 1}]})"));
		Body("V2", R"({"format": 1, "name": "t/Live", "say": [{"actions": [{"kind": "exp", "amount": 1}]}],)"
			R"( "trade": [{"items": [{"item": 100, "count": 1}], "actions": [{"kind": "exp", "amount": 2}]}]})");
		Body("V3", TradeQuest("t/Live", R"({"items": [{"item": 100, "count": 1}], "actions": [{"kind": "exp", "amount": 3}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Live"] = V1}
			local a, b = {}, {}
			D.attach("t/Live", a)
			D.attach("t/Live", b)
			check("function", type(a.event_say))
			check(nil, a.event_trade, "no trade rules, no trade handler")
			check("t/Live", D.owner(a.event_say))
			publish{["t/Live"] = V2}
			check("function", type(b.event_trade), "a first trade rule adds the handler")
			b.event_trade(trade({ [100] = 1 }))
			check("handin | client:AddEXP 2", take())
			publish{["t/Live"] = V3}
			check(nil, a.event_say, "no say rules left: the handler goes")
			check("function", type(a.event_trade))
			publish{["t/Live"] = false}
			check(nil, a.event_trade, "deleted")
			check(nil, D.quests["t/Live"])
			publish{["t/Live"] = V1}
			check("function", type(a.event_say), "still attached: published again, it answers again")
		)lua"));
	}

	void LuaSayKeptTest()
	{
		using namespace quest_data_engine_test;
		Body("T", TradeQuest("t/Mixed", R"({"items": [{"item": 100, "count": 1}], "actions": [{"kind": "ding"}]})"));
		Body("S", R"({"format": 1, "name": "t/Mixed", "say": [{"actions": [{"kind": "exp", "amount": 1}]}],)"
			R"( "trade": [{"items": [{"item": 100, "count": 1}], "actions": [{"kind": "ding"}]}]})");
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Mixed"] = T}
			local lua_say = function(e) end
			local env = { event_say = lua_say }
			D.attach("t/Mixed", env)
			check("function", type(env.event_trade))
			publish{["t/Mixed"] = S}
			check(lua_say, env.event_say, "a say the script defines stays")
			check(true, (D.logged[#D.logged] or ""):find("defines say in Lua", 1, true) ~= nil, "and the zone is told once")
			local logged = #D.logged
			publish{["t/Mixed"] = S}
			check(logged, #D.logged, "once")
			local ok, err = pcall(D.attach, "t/Mixed", { event_say = lua_say })
			check("say is quest data t/Mixed; remove one", err, "at load, both is an error")
			local twice = {}
			D.attach("t/Mixed", twice)
			publish{["t/Other"] = S:gsub("t/Mixed", "t/Other")}
			ok, err = pcall(D.attach, "t/Other", twice)
			check("say is quest data t/Mixed and t/Other; remove one", err)
		)lua"));
	}

	void AttachBeforePublishTest()
	{
		using namespace quest_data_engine_test;
		Body("B", SayQuest("t/Later", R"({"actions": [{"kind": "exp", "amount": 1}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			local env = {}
			check(false, D.attach("t/Later", env), "not published yet")
			check(nil, env.event_say)
			publish{["t/Later"] = B}
			env.event_say(event("x"))
			check("client:AddEXP 1", take(), "an apply that publishes it switches it on")
		)lua"));
	}
	void LuaAfterAttachTest()
	{
		using namespace quest_data_engine_test;
		Body("S", SayQuest("t/Late", R"({"actions": [{"kind": "exp", "amount": 1}]})"));
		Body("T", TradeQuest("t/LateT", R"({"items": [{"item": 100, "count": 1}], "actions": [{"kind": "ding"}]})"));
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/Late"] = S, ["t/LateT"] = T}
			local env = {}
			D.attach("t/Late", env)
			check(true, D.check(env), "untouched: fine")
			env.event_say = function(e) end -- function event_say(e) after quest.data
			local ok, err = D.check(env)
			check(nil, ok)
			check("say is quest data t/Late; remove one", err, "a handler defined after quest.data fails the load")
			local trade_only = {}
			D.attach("t/LateT", trade_only)
			trade_only.event_say = function(e) end
			check(true, D.check(trade_only), "a Lua say beside data with no say rules is fine")
			local cleared = {}
			D.attach("t/Late", cleared)
			cleared.event_say = nil
			check(true, D.check(cleared))
			check("t/Late", D.owner(cleared.event_say), "a removed handler is put back")
		)lua"));
	}

	void OtherQuestKeptTest()
	{
		using namespace quest_data_engine_test;
		Body("A", SayQuest("t/QA", R"({"actions": [{"kind": "exp", "amount": 1}]})"));
		Body("B1", TradeQuest("t/QB", R"({"items": [{"item": 100, "count": 1}], "actions": [{"kind": "ding"}]})"));
		Body("B2", R"({"format": 1, "name": "t/QB", "say": [{"actions": [{"kind": "exp", "amount": 2}]}],)"
			R"( "trade": [{"items": [{"item": 100, "count": 1}], "actions": [{"kind": "ding"}]}]})");
		TEST_ASSERT_EQUALS(std::string("ok"), Run(R"lua(
			publish{["t/QA"] = A, ["t/QB"] = B1}
			local env = {}
			D.attach("t/QA", env)
			D.attach("t/QB", env)
			check("t/QA", D.owner(env.event_say))
			check("t/QB", D.owner(env.event_trade))
			local logged = #D.logged
			publish{["t/QB"] = B2}
			check("t/QA", D.owner(env.event_say), "the say stays t/QA's")
			check(logged + 1, #D.logged, "and the zone is told")
			check(true, (D.logged[#D.logged] or ""):find("say is quest data t/QA in this script; t/QB's say rules are not used there", 1, true) ~= nil, D.logged[#D.logged])
			publish{["t/QB"] = B2}
			check(logged + 1, #D.logged, "once")
			local ok, err = D.check(env)
			check("say is quest data t/QA and t/QB; remove one", err, "and the next load refuses it")
		)lua"));
	}
};
