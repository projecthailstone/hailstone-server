#pragma once

// Quest data compiler, validation and kind registry (common/quest_data_compile.h, common/quest_data_kinds.h,
// common/quest_data_refs.h; docs/server/quest-data.md sections 3 and 6): golden compiled text, every error and
// warning, limits, templates, escaping, and that the compiled text loads in an empty environment.

#include "common/content_feed.h"
#include "common/json/json.h"
#include "common/quest_data_compile.h"
#include "common/quest_data_kinds.h"
#include "common/quest_data_refs.h"
#include "cppunit/cpptest.h"

#include "lua.hpp"

#include <map>
#include <regex>
#include <set>
#include <string>
#include <vector>

namespace quest_data_compile_test {

namespace qd = hs::quests::data;

// a fake content database
class FakeRefs : public qd::RefLookup {
public:
	std::map<qd::kinds::Ref, std::set<uint32>> have;
	std::set<uint32> retired; // missing for reward use
	std::map<uint32, int> stacks;
	std::set<std::string> referenced;
	bool known = false;

	bool Existing(qd::kinds::Ref ref, bool reward, const std::set<uint32>& ids, std::set<uint32>& out,
		std::string&) override
	{
		for (auto id : ids) {
			if (have[ref].count(id) && !(reward && retired.count(id))) {
				out.insert(id);
			}
		}
		return true;
	}
	bool StackSizes(const std::set<uint32>& ids, std::map<uint32, int>& out, std::string&) override
	{
		for (auto id : ids) {
			if (stacks.count(id)) {
				out[id] = stacks[id];
			}
		}
		return true;
	}
	bool ReferencedNames(std::set<std::string>& out, bool& k, std::string&) override
	{
		out = referenced;
		k = known;
		return true;
	}
};

inline const char* kTillin = R"({
	"format": 1,
	"name": "qeynos/Captain_Tillin",
	"title": "",
	"return_items": "always",
	"enabled": true,
	"notes": "",
	"say": [
		{
			"keywords": [{"match": "contains", "text": "Hail"}],
			"stop": true,
			"conditions": [],
			"actions": [
				{"kind": "say", "form": "say", "text": "Hail, {name}! Spend your time wisely in the city of [Qeynos]."}
			]
		},
		{
			"keywords": [{"match": "contains", "text": "qeynos"}],
			"stop": true,
			"conditions": [],
			"actions": [{"kind": "say", "form": "quest_say", "text": "The city."}]
		}
	],
	"trade": [
		{
			"items": [{"item": 13915, "count": 4}],
			"money": {"platinum": 0, "gold": 0, "silver": 0, "copper": 0},
			"stop": true,
			"conditions_when": "before",
			"conditions": [],
			"actions": [
				{"kind": "say", "form": "say", "text": "Very good!"},
				{"kind": "item", "form": "client", "item": 10070},
				{"kind": "ding"},
				{"kind": "faction", "form": "client", "faction": 219, "value": 4, "temp": 0},
				{"kind": "exp", "amount": 28000}
			]
		},
		{
			"items": [{"item": 18912, "count": 1}],
			"money": {"platinum": 0, "gold": 0, "silver": 0, "copper": 0},
			"stop": true,
			"conditions_when": "before",
			"conditions": [],
			"actions": [
				{"kind": "ding"},
				{"kind": "exp", "amount": 500},
				{"kind": "cash_random", "form": "client", "copper": 10, "silver": 10, "gold": 10, "platinum": 10}
			]
		}
	]
})";

inline const char* kTillinBody = R"(return {format=1,name="qeynos/Captain_Tillin",return_items="always",hooks={},)"
	R"(say={{stop=true,kw={{"c","hail"}},cond={},act={{"say",form="say",t={"Hail, ",{"name"},"! Spend your time wisely in the city of [Qeynos]."}}}},)"
	R"({stop=true,kw={{"c","qeynos"}},cond={},act={{"say",form="quest_say",t={"The city."}}}}},)"
	R"(trade={{stop=true,when="before",items={["13915"]=4},money={0,0,0,0},cond={},act={{"say",form="say",t={"Very good!"}},)"
	R"({"item",form="client",item=10070},{"ding"},{"faction",form="client",faction=219,value=4,temp=0},{"exp",amount=28000}}},)"
	R"({stop=true,when="before",items={["18912"]=1},money={0,0,0,0},cond={},act={{"ding"},{"exp",amount=500},)"
	R"({"cash_random",form="client",copper=10,silver=10,gold=10,platinum=10}}}}})";

inline const char* kGates = R"({"format": 1, "name": "test/Gates", "return_items": "rule",
	"say": [
		{"keywords": [{"match": "pattern", "text": "dog%s"}, {"match": "regex", "text": "\\bcat(s)?\\b"}], "stop": false,
		 "conditions": [
			{"kind": "faction", "form": "quest", "op": "le", "level": 5},
			{"kind": "qglobal", "name": "FindTomer", "op": "eq", "value": "1", "not": true},
			{"kind": "hook", "name": "escort_free"}
		 ],
		 "actions": [
			{"kind": "say", "form": "message", "color": 15, "text": "Go {link:north|North} or {silent:south|South}, {{ok}}."},
			{"kind": "hook", "name": "after_say"},
			{"kind": "qglobal_set", "form": "tar", "name": "x", "value": 2, "duration": "F", "npc": "self", "char": "self", "zone": 22}
		 ]},
		{"stop": true, "actions": [
			{"kind": "spawn", "form": "unique", "npc_type": 1234, "grid": 0, "x": 1.5, "y": -2, "z": 3.25, "heading": 128}
		]}
	],
	"trade": [
		{"items": [], "money": {"platinum": 1, "gold": 0, "silver": 0, "copper": 5}, "conditions_when": "after",
		 "conditions": [{"kind": "level", "op": "ge", "value": 20}],
		 "actions": [{"kind": "item_random", "items": [1001, 1002, 1003]}]}
	]})";

inline const char* kGatesBody = R"(return {format=1,name="test/Gates",return_items="rule",hooks={"after_say","escort_free"},)"
	R"(say={{stop=false,kw={{"p","[dD][oO][gG]%s"},{"r","\\bcat(s)?\\b"}},)"
	R"(cond={{"faction",form="quest",op="le",level=5},{"qglobal",name="FindTomer",op="eq",value="1",["not"]=true},{"hook",name="escort_free"}},)"
	R"(act={{"say",form="message",t={"Go ",{"link","north","North"}," or ",{"silent","south","South"},", {ok}."},color=15},)"
	R"({"hook",name="after_say"},{"qglobal_set",form="tar",name="x",value=2,duration="F",npc="self",char="self",zone=22}}},)"
	R"({stop=true,kw={},cond={},act={{"spawn",form="unique",npc_type=1234,grid=0,x=1.5,y=-2,z=3.25,heading=128}}}},)"
	R"(trade={{stop=true,when="after",items={},money={1,0,0,5},cond={{"level",op="ge",value=20}},act={{"item_random",items={1001,1002,1003}}}}}})";

// a quest with one say rule; `actions` and `extra` are spliced in
inline std::string SayQuest(const std::string& actions, const std::string& keywords = R"([{"text": "hail"}])",
	const std::string& conditions = "[]")
{
	return R"({"format": 1, "name": "t/Q", "say": [{"keywords": )" + keywords + R"(, "conditions": )" + conditions +
		R"(, "actions": )" + actions + "}]}";
}

inline std::string TradeQuest(const std::string& rule)
{
	return R"({"format": 1, "name": "t/Q", "trade": [)" + rule + "]}";
}

inline std::string Repeat(const std::string& s, size_t n)
{
	std::string out;
	for (size_t i = 0; i < n; ++i) {
		out += s;
	}
	return out;
}

inline std::string JsonList(const std::string& item, size_t n)
{
	std::string out = "[";
	for (size_t i = 0; i < n; ++i) {
		out += (i ? "," : "") + item;
	}
	return out + "]";
}

inline bool HasLine(const std::vector<std::string>& lines, const std::string& part)
{
	for (const auto& l : lines) {
		if (l.find(part) != std::string::npos) {
			return true;
		}
	}
	return false;
}

} // namespace quest_data_compile_test

class QuestDataCompileTest : public Test::Suite {
public:
	QuestDataCompileTest()
	{
		TEST_ADD(QuestDataCompileTest::GoldenTest);
		TEST_ADD(QuestDataCompileTest::LoadsInEmptyEnvTest);
		TEST_ADD(QuestDataCompileTest::DisabledTest);
		TEST_ADD(QuestDataCompileTest::EscapingTest);
		TEST_ADD(QuestDataCompileTest::TemplateTest);
		TEST_ADD(QuestDataCompileTest::ReplyLengthTest);
		TEST_ADD(QuestDataCompileTest::LimitsTest);
		TEST_ADD(QuestDataCompileTest::StructureErrorsTest);
		TEST_ADD(QuestDataCompileTest::KeywordTest);
		TEST_ADD(QuestDataCompileTest::CaseFreePatternTest);
		TEST_ADD(QuestDataCompileTest::LuaPatternTest);
		TEST_ADD(QuestDataCompileTest::WarningsTest);
		TEST_ADD(QuestDataCompileTest::ReferencesTest);
		TEST_ADD(QuestDataCompileTest::NameTest);
		TEST_ADD(QuestDataCompileTest::SchemaTest);
		TEST_ADD(QuestDataCompileTest::HashTest);
	}

private:
	using R = hs::quests::data::CompileResult;

	static R Compile(const std::string& json) { return hs::quests::data::Compile(json); }

	static std::string Errors(const R& r)
	{
		std::string out;
		for (const auto& e : r.errors) {
			out += e + "\n";
		}
		return out;
	}

	// true when compiling fails with an error containing `part`
	bool Refused(const std::string& json, const std::string& part)
	{
		const auto r = Compile(json);
		if (r.ok() || !quest_data_compile_test::HasLine(r.errors, part)) {
			std::cerr << "expected an error with [" << part << "], got:\n" << Errors(r);
			return false;
		}
		return r.body.empty();
	}

	bool Accepted(const std::string& json)
	{
		const auto r = Compile(json);
		if (!r.ok()) {
			std::cerr << "expected no error, got:\n" << Errors(r);
		}
		return r.ok() && !r.body.empty();
	}

	// Loads `body` as text with an empty environment and runs it; the result is left on the stack. "" or the error.
	static std::string Load(lua_State* L, const std::string& body)
	{
		if (luaL_loadbufferx(L, body.data(), body.size(), "=quest_data:test", "t") != LUA_OK) {
			return lua_tostring(L, -1);
		}
		lua_newtable(L);
		if (!lua_setupvalue(L, -2, 1)) {
			lua_pop(L, 1);
		}
		if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
			return lua_tostring(L, -1);
		}
		return "";
	}

	static std::string Eval(lua_State* L, const std::string& expr)
	{
		// the loaded table is global `q`
		if (luaL_dostring(L, ("return tostring(" + expr + ")").c_str()) != LUA_OK) {
			std::string e = lua_tostring(L, -1);
			lua_pop(L, 1);
			return "<error> " + e;
		}
		std::string v = lua_tostring(L, -1);
		lua_pop(L, 1);
		return v;
	}

	void GoldenTest()
	{
		using namespace quest_data_compile_test;
		auto r = Compile(kTillin);
		TEST_ASSERT_EQUALS(std::string(), Errors(r));
		TEST_ASSERT_EQUALS(std::string(kTillinBody), r.body);
		TEST_ASSERT(r.has_say && r.has_trade);
		TEST_ASSERT(r.hooks.empty());
		TEST_ASSERT(r.warnings.empty()); // [Qeynos] is answered by say rule 2
		TEST_ASSERT_EQUALS(qd::Fnv1a(r.body), r.hash);
		// the hand-in items and rewards are references
		TEST_ASSERT_EQUALS(size_t(4), r.refs.size()); // hand-ins 13915 and 18912, item 10070, faction 219
		TEST_ASSERT_EQUALS(size_t(2), r.handins.size());

		r = Compile(kGates);
		TEST_ASSERT_EQUALS(std::string(), Errors(r));
		TEST_ASSERT_EQUALS(std::string(kGatesBody), r.body);
		TEST_ASSERT_EQUALS(std::string("after_say,escort_free"), r.HooksText());
		TEST_ASSERT(r.warnings.empty()); // rule 2 has no keywords: it answers every link
		// compiling is deterministic
		TEST_ASSERT_EQUALS(r.body, Compile(kGates).body);
	}

	void LoadsInEmptyEnvTest()
	{
		using namespace quest_data_compile_test;
		lua_State* L = luaL_newstate();
		luaL_openlibs(L);
		for (const char* doc : {kTillin, kGates}) {
			const auto r = Compile(doc);
			TEST_ASSERT_EQUALS(std::string(), Load(L, r.body));
			lua_setglobal(L, "q");
		}
		TEST_ASSERT_EQUALS(std::string("test/Gates"), Eval(L, "q.name"));
		TEST_ASSERT_EQUALS(std::string("link North"), Eval(L, "q.say[1].act[1].t[2][1] .. ' ' .. q.say[1].act[1].t[2][3]"));
		TEST_ASSERT_EQUALS(std::string("true"), Eval(L, "q.say[1].cond[2]['not']"));
		TEST_ASSERT_EQUALS(std::string("1.5 -2 128"), Eval(L, "q.say[2].act[1].x .. ' ' .. q.say[2].act[1].y .. ' ' .. q.say[2].act[1].heading"));
		TEST_ASSERT_EQUALS(std::string("5"), Eval(L, "q.trade[1].money[4]"));
		TEST_ASSERT_EQUALS(std::string("[dD][oO][gG]%s"), Eval(L, "q.say[1].kw[1][2]"));
		TEST_ASSERT_EQUALS(std::string("3"), Eval(L, "string.find('a DOG here', q.say[1].kw[1][2])"));

		// a body that reaches for a global finds nothing in the empty environment
		TEST_ASSERT(Load(L, "return print('x')") != "");
		lua_settop(L, 0);
		// text mode: a binary chunk is refused
		TEST_ASSERT(Load(L, std::string("\x1bLua", 4)) != "");
		lua_close(L);
	}

	void DisabledTest()
	{
		std::string doc = quest_data_compile_test::kTillin;
		doc.replace(doc.find("\"enabled\": true"), 15, "\"enabled\": false");
		const auto r = Compile(doc);
		TEST_ASSERT(r.ok());
		TEST_ASSERT(!r.has_say && !r.has_trade);
		TEST_ASSERT(r.body.find(",say={},trade={}}") != std::string::npos);
		// still validated
		doc.replace(doc.find("\"item\": 10070"), 13, "\"item\": -1");
		TEST_ASSERT(Refused(doc, "trade rule 1 action 2: item -1 is out of range"));
	}

	void EscapingTest()
	{
		using hs::quests::data::LuaQuote;
		TEST_ASSERT_EQUALS(std::string(R"("a]]b")"), LuaQuote("a]]b"));
		TEST_ASSERT_EQUALS(std::string(R"("\"\\\n\r")"), LuaQuote("\"\\\n\r"));
		TEST_ASSERT_EQUALS(std::string(R"("\0001")"), LuaQuote(std::string("\0" "1", 2)));
		TEST_ASSERT_EQUALS(std::string(R"("\001\127\031")"), LuaQuote("\x01\x7f\x1f"));
		TEST_ASSERT_EQUALS(std::string("\"caf\xc3\xa9\""), LuaQuote("caf\xc3\xa9"));

		// hostile reply text round trips through the compiled body
		const std::string hostile = std::string("]] end os.exit() --[[ \"q\" \\ \r\n\t") + std::string("\0", 1) + "9 }";
		Json::Value doc(Json::objectValue);
		doc["format"] = 1;
		doc["name"] = "t/Hostile";
		Json::Value action(Json::objectValue);
		action["kind"] = "say";
		action["form"] = "say";
		action["text"] = hostile + "}"; // "9 }}" is a literal brace
		Json::Value rule(Json::objectValue);
		rule["actions"].append(action);
		doc["say"].append(rule);
		const auto r = hs::quests::data::CompileDocument(doc);
		TEST_ASSERT_EQUALS(std::string(), Errors(r));
		TEST_ASSERT(r.body.find('\n') == std::string::npos);
		lua_State* L = luaL_newstate();
		luaL_openlibs(L);
		TEST_ASSERT_EQUALS(std::string(), Load(L, r.body));
		lua_setglobal(L, "q");
		lua_pushlstring(L, hostile.data(), hostile.size());
		lua_setglobal(L, "want");
		TEST_ASSERT_EQUALS(std::string("true"), Eval(L, "q.say[1].act[1].t[1] == want"));
		lua_close(L);
	}

	void TemplateTest()
	{
		using hs::quests::data::ParseTemplate;
		using hs::quests::data::TemplateMaxLength;
		std::vector<hs::quests::data::TemplatePiece> p;
		std::string e;
		TEST_ASSERT(ParseTemplate("Hi {name}, {cleanname} the {race} {class}; I am {npc}.", p, e));
		TEST_ASSERT_EQUALS(size_t(11), p.size());
		TEST_ASSERT_EQUALS(std::string("name"), p[1].token);
		TEST_ASSERT_EQUALS(size_t(3 + 64 + 2 + 64 + 5 + 32 + 1 + 32 + 7 + 64 + 1), TemplateMaxLength(p));

		TEST_ASSERT(ParseTemplate("{link:abc}", p, e));
		TEST_ASSERT_EQUALS(size_t(2 * 3 + 64), TemplateMaxLength(p));
		TEST_ASSERT(ParseTemplate("{link:abc|de}", p, e));
		TEST_ASSERT(p[0].has_label && p[0].label == "de");
		TEST_ASSERT_EQUALS(size_t(3 + 2 + 64), TemplateMaxLength(p));
		TEST_ASSERT(ParseTemplate("{silent:a}}b||c{{d|L}}}", p, e));
		TEST_ASSERT_EQUALS(std::string("a}b|c{d"), p[0].text);
		TEST_ASSERT_EQUALS(std::string("L}"), p[0].label);
		TEST_ASSERT(ParseTemplate("{{literal}} braces", p, e));
		TEST_ASSERT_EQUALS(size_t(1), p.size());
		TEST_ASSERT_EQUALS(std::string("{literal} braces"), p[0].text);
		TEST_ASSERT_EQUALS(size_t(16), TemplateMaxLength(p));

		TEST_ASSERT(!ParseTemplate("{nmae}", p, e) && e.find("unknown token {nmae}") != std::string::npos);
		TEST_ASSERT(!ParseTemplate("hello {name", p, e) && e.find("unclosed") != std::string::npos);
		TEST_ASSERT(!ParseTemplate("a } b", p, e) && e.find("lone }") != std::string::npos);
		TEST_ASSERT(!ParseTemplate("{link:a|b|c}", p, e) && e.find("second |") != std::string::npos);
		TEST_ASSERT(!ParseTemplate("{link:a{b}", p, e) && e.find("a { inside") != std::string::npos);
		TEST_ASSERT(!ParseTemplate("{link:}", p, e) && e.find("has no text") != std::string::npos);
		TEST_ASSERT(!ParseTemplate("{link:a|}", p, e) && e.find("empty label") != std::string::npos);
		TEST_ASSERT(!ParseTemplate("{link:abc", p, e) && e.find("unclosed") != std::string::npos);
		TEST_ASSERT(!ParseTemplate("{foo:abc}", p, e) && e.find("unknown token") != std::string::npos);
		// link text fits saylink.phrase (64 characters); the label fits SAY_LINK_TEXT_SIZE (256 bytes)
		const std::string p64(64, 'p');
		TEST_ASSERT(ParseTemplate("{link:" + p64 + "}", p, e));
		TEST_ASSERT(!ParseTemplate("{link:" + p64 + "q}", p, e) && e.find("65 characters, more than the 64") != std::string::npos);
		TEST_ASSERT(!ParseTemplate("{silent:" + p64 + "q|x}", p, e) && e.find("saylink phrase") != std::string::npos);
		std::string accented;
		for (int i = 0; i < 64; ++i) accented += "\xc3\xa9"; // 64 characters, 128 bytes
		TEST_ASSERT(ParseTemplate("{link:" + accented + "}", p, e));
		TEST_ASSERT(ParseTemplate("{link:hail|" + std::string(256, 'L') + "}", p, e));
		TEST_ASSERT(!ParseTemplate("{link:hail|" + std::string(257, 'L') + "}", p, e) &&
			e.find("label is 257 bytes, more than 256") != std::string::npos);
		TEST_ASSERT(Refused(quest_data_compile_test::SayQuest(R"([{"kind": "say", "form": "say", "text": "{link:)" +
			std::string(80, 'w') + R"(}"}])"), "saylink phrase"));
		// a bad template refuses the quest, with where it is
		TEST_ASSERT(Refused(quest_data_compile_test::SayQuest(R"([{"kind": "say", "form": "say", "text": "x {who}"}])"),
			"quest t/Q say rule 1 action 1: text: unknown token {who}"));
	}

	void ReplyLengthTest()
	{
		using namespace quest_data_compile_test;
		auto say = [](const std::string& form, const std::string& text, const std::string& extra = "") {
			return SayQuest(R"([{"kind": "say", "form": ")" + form + R"(", "text": ")" + text + "\"" + extra + "}]");
		};
		TEST_ASSERT(Accepted(say("say", Repeat("a", 999))));
		TEST_ASSERT(Refused(say("say", Repeat("a", 1000)), "is up to 1000 bytes with its tokens, more than 999 for form say"));
		for (const char* form : {"quest_say", "emote", "quest_emote", "shout", "me"}) {
			TEST_ASSERT(Refused(say(form, Repeat("a", 1000)), "more than 999"));
		}
		TEST_ASSERT(Accepted(say("message", Repeat("a", 1000), R"(, "color": 15)")));
		TEST_ASSERT(Accepted(say("message", Repeat("a", 4095), R"(, "color": 15)")));
		TEST_ASSERT(Refused(say("message", Repeat("a", 4096), R"(, "color": 15)"), "more than 4095 for form message"));
		// tokens count at their maximum: 935 + 64 = 999 passes, 936 + 64 does not
		TEST_ASSERT(Accepted(say("say", Repeat("a", 935) + "{name}")));
		TEST_ASSERT(Refused(say("say", Repeat("a", 936) + "{name}"), "1000 bytes"));
		TEST_ASSERT(Refused(say("say", ""), "text is empty"));
	}

	void LimitsTest()
	{
		using namespace quest_data_compile_test;
		const std::string item = R"({"item": 1001})";
		auto items = [&](size_t n) {
			std::string out = "[";
			for (size_t i = 0; i < n; ++i) {
				out += (i ? "," : "") + std::string(R"({"item": )") + std::to_string(1001 + i) + "}";
			}
			return out + "]";
		};
		const std::string act = R"("actions": [{"kind": "ding"}])";
		TEST_ASSERT(Accepted(TradeQuest(R"({"items": )" + items(4) + ", " + act + "}")));
		TEST_ASSERT(Refused(TradeQuest(R"({"items": )" + items(5) + ", " + act + "}"),
			"trade rule 1: has 5 hand-in items, more than the 4 slots of an NPC trade"));
		TEST_ASSERT(Refused(TradeQuest(R"({"items": [{"item": 5, "count": 0}]})"), "count 0 is out of range"));
		TEST_ASSERT(Refused(TradeQuest(R"({"items": [{"item": 5}, {"item": 5, "count": 2}]})"), "item 5 is listed twice"));
		TEST_ASSERT(Refused(TradeQuest(R"({"items": [], "money": {"platinum": 0}})"), "has neither items nor money"));
		TEST_ASSERT(Refused(TradeQuest(R"({"actions": []})"), "has neither items nor money"));
		TEST_ASSERT(Accepted(TradeQuest(R"({"money": {"copper": 2147483647}})")));
		TEST_ASSERT(Refused(TradeQuest(R"({"money": {"copper": 2147483648}})"), "copper 2147483648 is out of range"));
		TEST_ASSERT(Refused(TradeQuest(R"({"money": {"copper": -1}})"), "copper -1 is out of range"));

		const std::string ding = R"({"kind": "ding"})";
		TEST_ASSERT(Accepted(SayQuest(JsonList(ding, 64))));
		TEST_ASSERT(Refused(SayQuest(JsonList(ding, 65)), "say rule 1: has 65 actions, more than 64"));
		const std::string gm = R"({"kind": "gm", "value": true})";
		TEST_ASSERT(Accepted(SayQuest("[]", R"([{"text": "a"}])", JsonList(gm, 16))));
		TEST_ASSERT(Refused(SayQuest("[]", R"([{"text": "a"}])", JsonList(gm, 17)), "has 17 conditions, more than 16"));
		const std::string kw = R"({"text": "a"})";
		TEST_ASSERT(Accepted(SayQuest("[]", JsonList(kw, 32))));
		TEST_ASSERT(Refused(SayQuest("[]", JsonList(kw, 33)), "has 33 keywords, more than 32"));
		TEST_ASSERT(Accepted(SayQuest("[]", R"([{"text": ")" + Repeat("k", 255) + "\"}]")));
		TEST_ASSERT(Refused(SayQuest("[]", R"([{"text": ")" + Repeat("k", 256) + "\"}]"), "text must be 1 to 255 bytes"));
		TEST_ASSERT(Refused(SayQuest("[]", R"([{"text": ""}])"), "text must be 1 to 255 bytes"));

		const std::string rule = R"({"keywords": [{"text": "a"}], "stop": false})";
		TEST_ASSERT(Accepted(R"({"format": 1, "name": "t/Q", "say": )" + JsonList(rule, 256) + "}"));
		TEST_ASSERT(Refused(R"({"format": 1, "name": "t/Q", "say": )" + JsonList(rule, 257) + "}", "has 257 say rules, more than 256"));

		auto fac = [](int v) {
			return SayQuest(R"([{"kind": "faction", "form": "quest", "faction": 219, "value": )" + std::to_string(v) +
				R"(, "temp": 0}])");
		};
		TEST_ASSERT(Accepted(fac(2000)));
		TEST_ASSERT(Accepted(fac(-2000)));
		TEST_ASSERT(Refused(fac(2001), "value 2001 is out of range -2000 to 2000"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "exp", "amount": 2147483648}])"), "amount 2147483648 is out of range"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "exp", "amount": -5}])"), "out of range"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "cash_random", "form": "quest", "copper": 1000001, "silver": 0, "gold": 0, "platinum": 0}])"),
			"copper 1000001 is out of range 0 to 1000000"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "spell", "form": "npc_cast", "spell": 45001}])"), "spell 45001 is out of range 1 to 45000"));
		TEST_ASSERT(Refused(SayQuest("[]", R"([{"text": "a"}])", R"([{"kind": "class", "op": "eq", "class": 17}])"),
			"class 17 is out of range 1 to 16"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "item_random", "items": [1]}])"), "items must have 2 to 32 entries"));
	}

	void StructureErrorsTest()
	{
		using namespace quest_data_compile_test;
		TEST_ASSERT(Refused("{", "the JSON does not parse"));
		TEST_ASSERT(Refused(R"({"format": 1, "name": "a", "name": "b"})", "the JSON does not parse"));
		TEST_ASSERT(Refused(R"({"format": 1, "name": "t/Q"} x)", "the JSON does not parse"));
		TEST_ASSERT(Refused("[1]", "the document is not a JSON object"));
		TEST_ASSERT(Refused(R"({"format": 1})", "name is missing"));
		TEST_ASSERT(Refused(R"({"name": "t/Q"})", "quest t/Q: format is missing"));
		TEST_ASSERT(Refused(R"({"format": 2, "name": "t/Q"})", "format 2 is out of range 1 to 1"));
		TEST_ASSERT(Refused(R"({"format": 1, "name": "t/Q", "rules": []})", "quest t/Q: unknown key \"rules\""));
		TEST_ASSERT(Refused(R"({"format": 1, "name": "t/Q", "return_items": "never"})", "return_items must be one of rule,always"));
		TEST_ASSERT(Refused(R"({"format": 1, "name": "t/Q", "enabled": 1})", "enabled must be true or false"));
		TEST_ASSERT(Refused(R"({"format": 1, "name": "t/Q", "say": {}})", "say must be a list"));
		TEST_ASSERT(Refused(R"({"format": 1, "name": "t/Q", "title": ")" + Repeat("t", 129) + "\"}", "title is 129 bytes"));
		TEST_ASSERT(Accepted(R"({"format": 1, "name": "t/Q"})"));

		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "dance"}])"), "say rule 1 action 1: unknown action kind \"dance\""));
		TEST_ASSERT(Refused(SayQuest("[]", R"([{"text": "a"}])", R"([{"kind": "ding"}])"), "unknown condition kind \"ding\""));
		TEST_ASSERT(Refused(SayQuest(R"([{"form": "say"}])"), "kind is missing"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "exp", "amount": 5, "bonus": 1}])"), "unknown key \"bonus\""));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "exp"}])"), "say rule 1 action 1: amount is missing"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "exp", "amount": "5"}])"), "amount must be an integer"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "exp", "amount": 5.0}])"), "amount must be an integer"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "item", "item": 5}])"), "form is missing (one of quest,client)"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "item", "form": "bag", "item": 5}])"), "form must be one of quest,client"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "exp", "form": "quest", "amount": 5}])"), "unknown key \"form\""));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "exp", "amount": 5, "not": true}])"), "unknown key \"not\""));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "say", "form": "say", "text": "x", "color": 3}])"), "color is only for form message"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "say", "form": "message", "text": "x"}])"), "color is missing"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "qglobal_set", "form": "set", "name": "x", "value": 1, "duration": "F", "options": 0, "zone": 1}])"),
			"zone is only for form tar"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "qglobal_set", "form": "tar", "name": "x", "value": 1, "duration": "F", "npc": "self", "char": "me", "zone": 1}])"),
			"char must be \"self\" or an id"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "hook", "name": "1bad"}])"), "name must be a Lua name"));
		TEST_ASSERT(Refused(SayQuest(R"([{"kind": "hook", "name": "a-b"}])"), "name must be a Lua name"));

		const std::string kw = R"([{"text": "a"}])";
		TEST_ASSERT(Accepted(SayQuest("[]", kw, R"([{"kind": "qglobal", "name": "x", "op": "set"}])")));
		TEST_ASSERT(Refused(SayQuest("[]", kw, R"([{"kind": "qglobal", "name": "x", "op": "unset", "value": 1}])"), "value is not used with op unset"));
		TEST_ASSERT(Refused(SayQuest("[]", kw, R"([{"kind": "qglobal", "name": "x", "op": "eq"}])"), "value is missing"));
		TEST_ASSERT(Refused(SayQuest("[]", kw, R"([{"kind": "level", "op": "gte", "value": 5}])"), "op must be one of eq,ne,lt,le,gt,ge"));
		TEST_ASSERT(Refused(SayQuest("[]", kw, R"([{"kind": "class", "op": "lt", "class": 5}])"), "op must be one of eq,ne"));
		TEST_ASSERT(Refused(SayQuest("[]", kw, R"([{"kind": "gm", "value": true, "not": 1}])"), "not must be true or false"));
		TEST_ASSERT(Refused(SayQuest("[]", R"([{"match": "glob", "text": "a"}])"), "match must be one of contains,pattern,regex"));
		TEST_ASSERT(Refused(SayQuest("[]", R"([{"match": "contains"}])"), "keyword 1: text is missing"));
		TEST_ASSERT(Refused(SayQuest("[]", R"([{"text": "a", "case": 1}])"), "unknown key \"case\""));
		TEST_ASSERT(Refused(TradeQuest(R"({"items": [{"item": 5}], "conditions_when": "during"})"), "conditions_when must be one of before,after"));
		TEST_ASSERT(Refused(TradeQuest(R"({"items": [{"count": 2}]})"), "trade rule 1 item 1: item is missing"));
		TEST_ASSERT(Refused(TradeQuest(R"({"items": [{"item": 5}], "money": {"pp": 1}})"), "trade rule 1 money: unknown key \"pp\""));
		TEST_ASSERT(Refused(TradeQuest(R"({"items": [{"item": 5}], "keywords": []})"), "unknown key \"keywords\""));
		// every error is reported, not only the first
		const auto r = Compile(SayQuest(R"([{"kind": "exp"}, {"kind": "dance"}])"));
		TEST_ASSERT_EQUALS(size_t(2), r.errors.size());
	}

	void KeywordTest()
	{
		using namespace quest_data_compile_test;
		auto r = Compile(SayQuest("[]", R"([{"match": "contains", "text": "Hail"}, {"match": "pattern", "text": "^Hi"}, {"match": "regex", "text": "dra?gon"}])"));
		TEST_ASSERT_EQUALS(std::string(), Errors(r));
		TEST_ASSERT(r.body.find(R"(kw={{"c","hail"},{"p","^[hH][iI]"},{"r","dra?gon"}})") != std::string::npos);
		TEST_ASSERT(Refused(SayQuest("[]", R"([{"match": "pattern", "text": "50%"}])"), "keyword 1: pattern \"50%\": malformed pattern (ends with '%')"));
		TEST_ASSERT(Refused(SayQuest("[]", R"([{"match": "pattern", "text": "(a"}])"), "unfinished capture"));
		TEST_ASSERT(Refused(SayQuest("[]", R"([{"match": "regex", "text": "(a"}])"), "keyword 1: regex \"(a\""));
		// a pattern character in a contains keyword is just text
		TEST_ASSERT(Accepted(SayQuest("[]", R"([{"match": "contains", "text": "50%"}])")));
	}

	void CaseFreePatternTest()
	{
		using hs::quests::data::CaseFreePattern;
		// against string_ext.lua's own code, run in Lua
		lua_State* L = luaL_newstate();
		luaL_openlibs(L);
		TEST_ASSERT(luaL_dostring(L, R"lua(
			function cip(s)
				return (s:gsub("(%%?)(.)", function(percent, letter)
					if percent ~= "" or not letter:match("%a") then
						return percent .. letter
					else
						return string.format("[%s%s]", letter:lower(), letter:upper())
					end
				end))
			end)lua") == LUA_OK);
		for (const char* p : {"hail", "Dog%s", "%a+x", "[ab]c", "50%", "%%a", "x.-y", "caf\xc3\xa9 Z", "", "%"}) {
			lua_getglobal(L, "cip");
			lua_pushstring(L, p);
			TEST_ASSERT(lua_pcall(L, 1, 1, 0) == LUA_OK);
			TEST_ASSERT_EQUALS(std::string(lua_tostring(L, -1)), CaseFreePattern(p));
			lua_pop(L, 1);
		}
		lua_close(L);
	}

	void LuaPatternTest()
	{
		using hs::quests::data::LuaPatternProblem;
		const std::vector<std::pair<const char*, const char*>> cases = {
			{"hail", ""}, {"^a.-b$", ""}, {"[%a_]+", ""}, {"[]]", ""}, {"[^]]", ""}, {"%bxy", ""}, {"%f[%w]x", ""},
			{"(a)(b)%2%1", ""}, {"()a", ""}, {"a$b", ""}, {"x*+", ""}, {"[a-z]%d?", ""},
			{"%", "malformed pattern (ends with '%')"},
			{"[a", "malformed pattern (missing ']')"},
			{"[a%", "malformed pattern (missing ']')"},
			{"[%]", "malformed pattern (missing ']')"},
			{"[]", "malformed pattern (missing ']')"},
			{"(a", "unfinished capture"},
			{"((a)", "unfinished capture"},
			{"(()", "unfinished capture"},
			{"a)", "invalid pattern capture"},
			{"%b", "malformed pattern (missing arguments to '%b')"},
			{"%bx", "malformed pattern (missing arguments to '%b')"},
			{"%fx", "missing '[' after '%f' in pattern"},
			{"%1", "invalid capture index %1"},
			{"(a%1)", "invalid capture index %1"},
			{"%0", "invalid capture index %0"},
		};
		lua_State* L = luaL_newstate();
		luaL_openlibs(L);
		for (const auto& [p, want] : cases) {
			TEST_ASSERT_EQUALS_MSG(std::string(want), LuaPatternProblem(p), p);
			// the accepted ones run in Lua without an error; the refused ones raise lstrlib's own message on a subject
			// that reaches the bad spot
			for (const char* subject : {"zz", "a", "aab", "xay"}) {
				lua_getglobal(L, "string");
				lua_getfield(L, -1, "find");
				lua_pushstring(L, subject);
				lua_pushstring(L, p);
				const bool ok = lua_pcall(L, 2, 1, 0) == LUA_OK;
				const std::string error = ok ? "" : lua_tostring(L, -1);
				lua_settop(L, 0);
				if (std::string(want).empty()) {
					TEST_ASSERT_MSG(ok, (std::string(p) + " on " + subject + ": " + error).c_str());
				}
				else if (!ok) {
					TEST_ASSERT_MSG(error.find(want) != std::string::npos, (std::string(p) + ": " + error).c_str());
				}
			}
		}
		lua_close(L);
	}

	void WarningsTest()
	{
		using namespace quest_data_compile_test;
		// dead links: [bracket] and {link:} phrases no say rule matches
		auto r = Compile(R"({"format": 1, "name": "t/Q", "say": [
			{"keywords": [{"text": "hail"}], "actions": [{"kind": "say", "form": "say", "text": "Ask about [dogs] or [cats] or {link:birds|Birds}."}]},
			{"keywords": [{"text": "DOG"}], "actions": [{"kind": "ding"}]},
			{"keywords": [{"match": "regex", "text": "^birds?$"}], "actions": [{"kind": "ding"}]}
		]})");
		TEST_ASSERT(r.ok());
		TEST_ASSERT_EQUALS(size_t(1), r.warnings.size());
		TEST_ASSERT(HasLine(r.warnings, "quest t/Q say rule 1 action 1: [cats] matches no say rule (a dead link)"));

		// no say rules: the script's Lua may answer links; nothing is warned
		r = Compile(TradeQuest(R"({"items": [{"item": 5}], "actions": [{"kind": "say", "form": "say", "text": "Say [nothing]."}]})"));
		TEST_ASSERT(r.ok() && r.warnings.empty());

		// a rule that can never fire
		r = Compile(R"({"format": 1, "name": "t/Q", "say": [
			{"keywords": [{"text": "hail"}, {"text": "hello"}], "actions": [{"kind": "ding"}]},
			{"keywords": [{"text": "Hail"}], "actions": [{"kind": "ding"}]},
			{"keywords": [{"text": "hail"}, {"text": "bye"}], "actions": [{"kind": "ding"}]},
			{"actions": [{"kind": "ding"}]},
			{"keywords": [{"text": "x"}], "actions": [{"kind": "ding"}]}
		]})");
		TEST_ASSERT(r.ok());
		TEST_ASSERT(HasLine(r.warnings, "say rule 2: can never fire: say rule 1"));
		TEST_ASSERT(!HasLine(r.warnings, "say rule 3:"));
		TEST_ASSERT(HasLine(r.warnings, "say rule 5: can never fire: say rule 4"));
		// not when the earlier rule does not stop or has conditions
		r = Compile(R"({"format": 1, "name": "t/Q", "say": [
			{"keywords": [{"text": "hail"}], "stop": false, "actions": [{"kind": "ding"}]},
			{"keywords": [{"text": "hail"}], "conditions": [{"kind": "gm", "value": true}], "actions": [{"kind": "ding"}]},
			{"keywords": [{"text": "hail"}], "actions": [{"kind": "ding"}]}
		]})");
		TEST_ASSERT(r.ok() && r.warnings.empty());
	}

	void ReferencesTest()
	{
		namespace qd = hs::quests::data;
		using namespace quest_data_compile_test;
		FakeRefs refs;
		refs.have[qd::kinds::Ref::Item] = {13915, 10070, 18912, 1001, 1002, 1003, 1004, 20};
		refs.have[qd::kinds::Ref::Faction] = {219};
		refs.stacks = {{1001, 1}, {1002, 0}, {1003, 1}, {1004, 20}, {20, 20}};

		std::vector<R> results;
		results.push_back(Compile(kTillin));
		std::string doc = kTillin;
		doc.replace(doc.find("\"item\": 10070"), 13, "\"item\": 999999999");
		doc.replace(doc.find("qeynos/Captain_Tillin"), 21, "qeynos/Other");
		results.push_back(Compile(doc));
		// 3 + 2 non-stackable items need 5 slots; 20 of a 20-stack needs 1
		results.push_back(Compile(TradeQuest(
			R"({"items": [{"item": 1001, "count": 3}, {"item": 1002, "count": 2}], "actions": [{"kind": "ding"}]},)"
			R"({"items": [{"item": 1003, "count": 3}, {"item": 1004, "count": 20}], "actions": [{"kind": "ding"}]})"
		)));
		std::string error;
		TEST_ASSERT(!results[1].body.empty() && results[1].hash != 0); // compiled before the reference check
		TEST_ASSERT(qd::CheckReferences(results, refs, error));
		TEST_ASSERT_EQUALS(std::string(), Errors(results[0]));
		TEST_ASSERT(!results[0].body.empty() && results[0].hash != 0);
		TEST_ASSERT(!results[1].ok());
		// a reference error refuses the quest: no compiled form left to publish
		TEST_ASSERT(results[1].body.empty() && results[1].hash == 0);
		TEST_ASSERT_EQUALS(std::string("quest qeynos/Other trade rule 1 action 2: item 999999999 does not exist\n"), Errors(results[1]));
		TEST_ASSERT(results[2].ok());
		TEST_ASSERT_EQUALS(size_t(1), results[2].warnings.size());
		TEST_ASSERT(HasLine(results[2].warnings, "quest t/Q trade rule 1: the hand-in needs 5 trade slots, more than the 4"));

		// a retired item is missing as a reward, still fine as a hand-in
		refs.retired = {10070, 13915};
		results = {Compile(kTillin)};
		TEST_ASSERT(qd::CheckReferences(results, refs, error));
		TEST_ASSERT_EQUALS(std::string("quest qeynos/Captain_Tillin trade rule 1 action 2: item 10070 does not exist\n"), Errors(results[0]));
		refs.retired.clear();

		// unknown faction, spell, task and NPC type
		results = {Compile(SayQuest(
			R"([{"kind": "faction", "form": "quest", "faction": 5, "value": 1, "temp": 0}, {"kind": "spell", "form": "selfcast", "spell": 7},)"
			R"( {"kind": "task_assign", "task": 8}, {"kind": "signal", "npc_type": 9, "signal": 1}])"))};
		TEST_ASSERT(qd::CheckReferences(results, refs, error));
		TEST_ASSERT(HasLine(results[0].errors, "action 1: faction 5 does not exist"));
		TEST_ASSERT(HasLine(results[0].errors, "action 2: spell 7 does not exist"));
		TEST_ASSERT(HasLine(results[0].errors, "action 3: task 8 does not exist"));
		TEST_ASSERT(HasLine(results[0].errors, "action 4: NPC type 9 does not exist"));

		// a quest no script names, when that is known
		refs.known = true;
		refs.referenced = {"qeynos/Captain_Tillin"};
		results = {Compile(kTillin), Compile(R"({"format": 1, "name": "t/Lonely"})")};
		TEST_ASSERT(qd::CheckReferences(results, refs, error));
		TEST_ASSERT(results[0].warnings.empty());
		TEST_ASSERT(HasLine(results[1].warnings, "quest t/Lonely: no script calls quest.data(\"t/Lonely\")"));
	}

	void NameTest()
	{
		using hs::quests::data::NameProblem;
		TEST_ASSERT(NameProblem("qeynos/Captain_Tillin").empty());
		TEST_ASSERT(NameProblem("a#b.c-d_e/F9").empty());
		TEST_ASSERT(NameProblem(std::string(64, 'x')).empty());
		TEST_ASSERT(!NameProblem(std::string(65, 'x')).empty());
		TEST_ASSERT(!NameProblem("").empty());
		TEST_ASSERT(!NameProblem("/abs").empty());
		TEST_ASSERT(!NameProblem("a/../b").empty());
		TEST_ASSERT(!NameProblem("a b").empty());
		TEST_ASSERT(!NameProblem("a\\b").empty());
		TEST_ASSERT(Refused(R"({"format": 1, "name": "../x"})", "the name may not contain .."));
	}

	void SchemaTest()
	{
		namespace qd = hs::quests::data;
		const auto text = qd::kinds::SchemaJson();
		TEST_ASSERT_EQUALS(text, qd::kinds::SchemaJson()); // stable
		Json::Value schema;
		Json::CharReaderBuilder b;
		std::string error;
		std::unique_ptr<Json::CharReader> reader(b.newCharReader());
		TEST_ASSERT(reader->parse(text.data(), text.data() + text.size(), &schema, &error));
		const auto& defs = schema["$defs"];
		for (const auto& k : qd::kinds::Conditions()) {
			TEST_ASSERT_MSG(defs.isMember(std::string("condition.") + k.name), k.name);
		}
		for (const auto& k : qd::kinds::Actions()) {
			TEST_ASSERT_MSG(defs.isMember(std::string("action.") + k.name), k.name);
		}
		TEST_ASSERT_EQUALS(qd::kinds::Conditions().size(), size_t(defs["condition"]["oneOf"].size()));
		TEST_ASSERT_EQUALS(qd::kinds::Actions().size(), size_t(defs["action"]["oneOf"].size()));
		TEST_ASSERT_EQUALS(std::string("quest_say"), defs["action.say"]["properties"]["form"]["default"].asString());
		TEST_ASSERT_EQUALS(std::string("quest"), defs["action.faction"]["properties"]["form"]["default"].asString());
		TEST_ASSERT_EQUALS(std::string("item"), defs["action.item"]["properties"]["item"]["x-ref"].asString());
		TEST_ASSERT_EQUALS(4u, defs["trade_rule"]["properties"]["items"]["maxItems"].asUInt());
		TEST_ASSERT_EQUALS(2000, defs["action.faction"]["properties"]["value"]["maximum"].asInt());
		TEST_ASSERT(defs["condition.faction"]["properties"].isMember("not"));
		TEST_ASSERT(!defs["action.faction"]["properties"].isMember("not"));
		TEST_ASSERT(defs["action.say"].isMember("allOf")); // color only for form message
		TEST_ASSERT(schema["required"].size() == 2);
		// the schema refuses what the compiler refuses: a scalar is a bounded string or a 32-bit integer
		const auto& scalar = defs["action.bucket_set"]["properties"]["value"]["oneOf"];
		TEST_ASSERT_EQUALS(2u, scalar.size());
		TEST_ASSERT_EQUALS(std::string("string"), scalar[0]["type"].asString());
		TEST_ASSERT(scalar[0].isMember("maxLength"));
		TEST_ASSERT_EQUALS(std::string("integer"), scalar[1]["type"].asString());
		TEST_ASSERT_EQUALS(Json::Int64(INT32_MAX), scalar[1]["maximum"].asInt64());
		TEST_ASSERT_EQUALS(Json::Int64(INT32_MIN), scalar[1]["minimum"].asInt64());
		TEST_ASSERT(Refused(quest_data_compile_test::SayQuest(R"([{"kind": "bucket_set", "key": "k", "value": 3000000000}])"), "value"));
		TEST_ASSERT_EQUALS(65535u, schema["properties"]["notes"]["maxLength"].asUInt());
		TEST_ASSERT(Refused(R"({"format": 1, "name": "t/Q", "notes": ")" + std::string(65536, 'n') + "\"}", "notes"));
		const auto& not_name = schema["properties"]["name"]["not"]["anyOf"];
		TEST_ASSERT_EQUALS(2u, not_name.size());
		std::regex dots(not_name[0]["pattern"].asString(), std::regex::ECMAScript);
		std::regex slash(not_name[1]["pattern"].asString(), std::regex::ECMAScript);
		std::regex allowed(schema["properties"]["name"]["pattern"].asString(), std::regex::ECMAScript);
		for (const char* n : {"a/../b", "/abs", "..", "a..b", "qeynos/Captain_Tillin", "a.b/c"}) {
			const bool schema_ok = std::regex_search(n, allowed) && !std::regex_search(n, dots) &&
				!std::regex_search(n, slash);
			TEST_ASSERT_MSG(schema_ok == qd::NameProblem(n).empty(), n);
		}

		// every kind has 3.4 / 3.5's names
		for (const char* k : {"faction", "level", "class", "race", "deity", "gm", "qglobal", "bucket", "task_active",
			"task_activity", "spell_scribed", "hook"}) {
			TEST_ASSERT_MSG(qd::kinds::FindCondition(k) != nullptr, k);
		}
		for (const char* k : {"say", "item", "item_random", "exp", "cash", "cash_random", "faction", "ding",
			"quest_reward", "spell", "qglobal_set", "qglobal_delete", "bucket_set", "bucket_delete", "task_assign",
			"task_update", "signal", "depop", "spawn", "timer", "hook"}) {
			TEST_ASSERT_MSG(qd::kinds::FindAction(k) != nullptr, k);
		}
		TEST_ASSERT(qd::kinds::FindAction("dance") == nullptr);
	}

	void HashTest()
	{
		namespace qd = hs::quests::data;
		for (const char* s : {"", "a", "return {}", "caf\xc3\xa9"}) {
			TEST_ASSERT_EQUALS(hs::content::Hash(s), qd::Fnv1a(s));
		}
	}
};
