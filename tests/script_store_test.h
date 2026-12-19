#pragma once

// Quests in the content database (common/database/script_store.h): how on-disk paths map to stored keys, which
// keys may be exported, and that the store answers instead of the disk when it is on.

#include "common/database/script_store.h"
#include "common/database.h"
#include "cppunit/cpptest.h"

#include <string>

class ScriptStoreTest : public Test::Suite {
public:
	ScriptStoreTest()
	{
		TEST_ADD(ScriptStoreTest::KeyTest);
		TEST_ADD(ScriptStoreTest::FailedReloadTest);
		TEST_ADD(ScriptStoreTest::ExistsTest);
		TEST_ADD(ScriptStoreTest::SafeKeyTest);
		TEST_ADD(ScriptStoreTest::ChecksumTest);
		TEST_ADD(ScriptStoreTest::AttachStemTest);
		TEST_ADD(ScriptStoreTest::AttachTest);
		TEST_ADD(ScriptStoreTest::HandlersTest);
		TEST_ADD(ScriptStoreTest::StaleTest);
		TEST_ADD(ScriptStoreTest::HandlersOfTest);
		TEST_ADD(ScriptStoreTest::DataNameTest);
		TEST_ADD(ScriptStoreTest::DataNameOfTest);
	}

	~ScriptStoreTest() override { Store().SetForTest({}, {}); }

private:
	static hs::quests::ScriptStore& Store() { return hs::quests::ScriptStore::Instance(); }

	void FailedReloadTest()
	{
		Database db, other;
		db.SetStatementHookForTest([](std::string_view) -> uint32 { return 1142; });
		other.SetStatementHookForTest([](std::string_view) -> uint32 { return 1142; });
		hs::quests::ScriptStore store;
		store.SetForTest({{"quests", ""}}, {"qeytoqrg/player.lua"}, {}, {}, {}, &db);
		store.Load(db);
		TEST_ASSERT(store.Enabled());
		TEST_ASSERT(store.Exists("quests/qeytoqrg/player.lua"));
		store.Load(other);
		TEST_ASSERT(!store.Enabled());
		TEST_ASSERT(store.LoadedFrom() == &other);
	}

	static void Setup()
	{
		// as on the test server: lua_modules and plugins sit inside the quests folder, mods beside it
		Store().SetForTest(
			{
				{"quests", ""},
				{"quests/lua_modules", "lua_modules/"},
				{"/srv/plugins", "plugins/"},
				{"mods", "mods/"},
			},
			{"qeynos2/Guard_Bob.lua", "global/global_player.lua", "lua_modules/items.lua", "plugins/check_handin.pl"}
		);
	}

	void KeyTest()
	{
		Setup();
		auto& s = Store();
		TEST_ASSERT_EQUALS(s.Key("quests/qeynos2/Guard_Bob.lua"), std::string("qeynos2/Guard_Bob.lua"));
		TEST_ASSERT_EQUALS(s.Key("./quests/qeynos2/v0/10.lua"), std::string("qeynos2/v0/10.lua"));
		TEST_ASSERT_EQUALS(s.Key("quests/lua_modules/items.lua"), std::string("lua_modules/items.lua"));
		TEST_ASSERT_EQUALS(s.Key("/srv/plugins/check_handin.pl"), std::string("plugins/check_handin.pl"));
		TEST_ASSERT_EQUALS(s.Key("mods/load_order.txt"), std::string("mods/load_order.txt"));
		TEST_ASSERT_EQUALS(s.Key("quests/a/../global/x.lua"), std::string("global/x.lua"));
		// under no script folder, or the folder itself
		TEST_ASSERT_EQUALS(s.Key("maps/qeynos2.map"), std::string());
		TEST_ASSERT_EQUALS(s.Key("questsx/a.lua"), std::string());
		TEST_ASSERT_EQUALS(s.Key("quests"), std::string());
	}

	void ExistsTest()
	{
		Setup();
		auto& s = Store();
		TEST_ASSERT(s.Enabled());
		TEST_ASSERT(s.Exists("quests/qeynos2/Guard_Bob.lua"));
		TEST_ASSERT(s.Exists("quests/lua_modules/items.lua"));
		// on: a script folder path the store lacks does not exist, whatever is on disk
		TEST_ASSERT(!s.Exists("quests/qeynos2/Guard_Bob.pl"));
		TEST_ASSERT(!s.Exists("quests/global/global_npc.lua"));
		TEST_ASSERT_EQUALS(s.List("plugins/").size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(s.List("").size(), static_cast<size_t>(4));

		// off: everything is the disk's
		s.SetForTest({{"quests", ""}}, {});
		TEST_ASSERT(!s.Enabled());
		TEST_ASSERT(!s.Exists("quests/qeynos2/Guard_Bob.lua"));
	}

	void AttachStemTest()
	{
		using hs::quests::ScriptStore;
		auto stem = [](const std::string& body) { return ScriptStore::AttachStem(body); };
		TEST_ASSERT_EQUALS(stem("-- x\nlocal P = require('hs_perl')\nquest.npc({zone = \"qeynos2\", file = \"Guard_Bob\"}, P.handlers({\n"), std::string("qeynos2/Guard_Bob"));
		TEST_ASSERT_EQUALS(stem("quest.npc(1234, {say = function(e) end})"), std::string("global/1234"));
		TEST_ASSERT_EQUALS(stem("quest.npc({zone = 'qeynos2', id = 10}, {})"), std::string("qeynos2/10"));
		TEST_ASSERT_EQUALS(stem("quest.npc({zone = \"qeynos2\", name = \"Guard Bob\"}, {})"), std::string("qeynos2/Guard_Bob"));
		TEST_ASSERT_EQUALS(stem("quest.npc({zone = \"droga\", version = 1, file = \"a_goblin\"}, {})"), std::string("droga/v1/a_goblin"));
		TEST_ASSERT_EQUALS(stem("quest.npc({zone = \"qeynos2\", default = true}, {})"), std::string("qeynos2/default"));
		TEST_ASSERT_EQUALS(stem("quest.player({zone = \"droga\", version = 1}, {})"), std::string("droga/v1/player"));
		TEST_ASSERT_EQUALS(stem("quest.player({}, {})"), std::string("global/player"));
		TEST_ASSERT_EQUALS(stem("quest.global_npc({}, {})"), std::string("global/global_npc"));
		TEST_ASSERT_EQUALS(stem("quest.item({file = \"CHRMIntGain\"}, {})"), std::string("global/items/CHRMIntGain"));
		TEST_ASSERT_EQUALS(stem("quest.spell(2522, {})"), std::string("global/spells/2522"));
		TEST_ASSERT_EQUALS(stem("quest.encounter({zone = \"pod\", name = \"boss\"}, {})"), std::string("pod/encounters/boss"));
		// no header, a computed target, or a target that would leave its folder: attaches by path
		TEST_ASSERT_EQUALS(stem("function event_say(e)\n  quest.npc({zone = \"a\", file = \"b\"}, {})\nend"), std::string());
		TEST_ASSERT_EQUALS(stem("quest.npc({zone = z, file = \"b\"}, {})"), std::string());
		TEST_ASSERT_EQUALS(stem("quest.npc({zone = \"..\", file = \"b\"}, {})"), std::string());
		TEST_ASSERT_EQUALS(stem("quest.npc({zone = \"a\", file = \"b/../../c\"}, {})"), std::string());
		TEST_ASSERT_EQUALS(stem("quest.say(\"hi\")\nquest.npc(7, {})"), std::string("global/7"));
	}

	void AttachTest()
	{
		// a header attaches a script wherever it is stored; its own path no longer finds it
		Store().SetForTest(
			{{"quests", ""}, {"quests/lua_modules", "lua_modules/"}},
			{"moved/Bob.lua", "qeynos2/Guard_Bob.lua", "qeynos2/Old.lua", "lua_modules/items.lua"},
			{{"moved/Bob.lua", "qeynos2/Guard_Bob"}, {"qeynos2/Guard_Bob.lua", "qeynos2/Guard_Bob"}}
		);
		// two headers claim one place: the first key in order wins, the other is not used
		TEST_ASSERT_EQUALS(Store().Resolve("qeynos2/Guard_Bob.lua"), std::string("moved/Bob.lua"));
		TEST_ASSERT(!Store().Exists("quests/moved/Bob.lua"));
		TEST_ASSERT(Store().Exists("quests/qeynos2/Guard_Bob.lua"));
		TEST_ASSERT(Store().Exists("quests/qeynos2/Old.lua"));
		TEST_ASSERT(Store().Exists("quests/lua_modules/items.lua"));
		TEST_ASSERT_EQUALS(Store().Resolve("qeynos2/Old.lua"), std::string("qeynos2/Old.lua"));
	}

	void SafeKeyTest()
	{
		using hs::quests::ScriptStore;
		TEST_ASSERT(ScriptStore::SafeKey("qeynos2/Guard_Bob.lua"));
		TEST_ASSERT(ScriptStore::SafeKey("global/#Kai.pl"));
		TEST_ASSERT(ScriptStore::SafeKey("README.md"));
		TEST_ASSERT(!ScriptStore::SafeKey(""));
		TEST_ASSERT(!ScriptStore::SafeKey("/etc/passwd"));
		TEST_ASSERT(!ScriptStore::SafeKey("../outside.lua"));
		TEST_ASSERT(!ScriptStore::SafeKey("a/../../outside.lua"));
		TEST_ASSERT(!ScriptStore::SafeKey("a/./b.lua"));
		TEST_ASSERT(!ScriptStore::SafeKey("a//b.lua"));
		TEST_ASSERT(!ScriptStore::SafeKey(".git/config"));
		TEST_ASSERT(!ScriptStore::SafeKey("zone/.hidden.lua"));
		TEST_ASSERT(!ScriptStore::SafeKey("a\\b.lua"));
	}

	void ChecksumTest()
	{
		// MariaDB's MD5() gives the same lower-case hex, so tools may write the checksum in SQL
		TEST_ASSERT_EQUALS(hs::quests::ScriptStore::Checksum(""), std::string("d41d8cd98f00b204e9800998ecf8427e"));
		TEST_ASSERT_EQUALS(hs::quests::ScriptStore::Checksum("abc"), std::string("900150983cd24fb0d6963f7d28e17f72"));
		TEST_ASSERT_EQUALS(hs::quests::ScriptStore::Checksum(std::string("a\0b", 3)).size(), static_cast<size_t>(32));
	}

	void HandlersTest()
	{
		using hs::quests::ScriptStore;
		const uint8_t trade = ScriptStore::kHandlerTrade, say = ScriptStore::kHandlerSay;
		auto h = [](const std::string& body) { return static_cast<int>(ScriptStore::Handlers(body)); };
		// classic Lua quests
		TEST_ASSERT_EQUALS(h("function event_say(e)\n  e.self:Say('Hail.')\nend\n"), static_cast<int>(say));
		TEST_ASSERT_EQUALS(h("function event_trade(e)\nend\nfunction  event_say(e)\nend"), static_cast<int>(trade | say));
		TEST_ASSERT_EQUALS(h("event_trade = function(e) end"), static_cast<int>(trade));
		TEST_ASSERT_EQUALS(h("local M = {}\nM.event_say=function(e) end"), static_cast<int>(say));
		// the quest format: say = and trade = in the quest.npc(...) table
		TEST_ASSERT_EQUALS(
			h("quest.npc({zone = \"qeynos2\", file = \"Guard_Bob\"}, {\n\tsay = function(e) end,\n\ttrade = function(e) end,\n})"),
			static_cast<int>(trade | say)
		);
		TEST_ASSERT_EQUALS(h("quest.npc(1234, {say=function(e) end})"), static_cast<int>(say));
		// only the table's own top-level keys count: a local, a field or a key of a nested table inside a handler
		// is not a handler
		TEST_ASSERT_EQUALS(
			h("quest.npc({zone = \"qeynos2\", file = \"Merchant\"}, {\n"
			  "\ttrade = function(e)\n"
			  "\t\tlocal say = \"Thanks, \" .. e.other:GetName()\n"
			  "\t\tlocal t = {say = 1}; t.say = 2\n"
			  "\t\tif e.self then for i = 1, 2 do say = say .. \",\" end end\n"
			  "\t\te.self:Say(say)\n"
			  "\tend,\n"
			  "})\n"
			  "local say = 3\n"),
			static_cast<int>(trade)
		);
		// ["say"] = and ['trade'] = are keys too; strings and comments holding a comma or a brace are skipped
		TEST_ASSERT_EQUALS(
			h("quest.npc({zone = \"qeynos2\", name = \"Guard, Bob\"}, { -- {, }\n"
			  "\t[\"say\"] = function(e) e.self:Say(\"a, b } c\") end;\n"
			  "\t['trade'] = function(e) local s = [[ ,} ]] --[[ , } ]] end\n"
			  "})"),
			static_cast<int>(trade | say)
		);
		// a key after a handler with nested blocks is still found; a value without a key is passed over
		TEST_ASSERT_EQUALS(
			h("quest.npc(7, {\n"
			  "\tspawn = function(e) repeat if x then do end end until true while false do end end,\n"
			  "\t\"positional\", {1, 2},\n"
			  "\tsay = function(e) end,\n"
			  "})"),
			static_cast<int>(say)
		);
		// a handler table that is not a literal has no keys to read
		TEST_ASSERT_EQUALS(h("quest.npc(7, handlers)\nhandlers.say = 1"), 0);
		// say = without a quest.npc header is a variable, not a handler
		TEST_ASSERT_EQUALS(h("local say = 1\nlocal trade = 2"), 0);
		// a comment naming a handler counts, as it did for hailstone.lua's grep
		TEST_ASSERT_EQUALS(h("-- no event_say here: function event_say is elsewhere"), static_cast<int>(say));
		// Perl, as the script read it
		TEST_ASSERT_EQUALS(h("sub EVENT_ITEM {\n}\nsub EVENT_SAY {\n}"), static_cast<int>(trade | say));
		// none: other handlers, longer names, comparisons, a data quest stub
		TEST_ASSERT_EQUALS(h("function event_spawn(e) end\nfunction event_combat(e) end"), 0);
		TEST_ASSERT_EQUALS(h("function event_say_more(e) end\nfunction my_event_trade(e) end"), 0);
		TEST_ASSERT_EQUALS(h("if e.event_say == nil then end"), 0);
		TEST_ASSERT_EQUALS(h("quest.npc({zone = \"qeynos\", file = \"Captain_Tillin\"}, quest.data(\"tillin\"))"), 0);
		TEST_ASSERT_EQUALS(h("quest.npc(5, { saying = 1, trade_count = 2 })"), 0);
		TEST_ASSERT_EQUALS(h(""), 0);
	}

	void StaleTest()
	{
		using hs::quests::ScriptStore;
		const std::string sum = "900150983cd24fb0d6963f7d28e17f72";
		// current attach_sum and handlers: kept
		TEST_ASSERT(!ScriptStore::IsStale(sum, sum.c_str(), false));
		// handlers NULL (the column was just added, or a tool wrote the row without it): read again
		TEST_ASSERT(ScriptStore::IsStale(sum, sum.c_str(), true));
		// the body changed since it was read, or it was never read
		TEST_ASSERT(ScriptStore::IsStale(sum, "d41d8cd98f00b204e9800998ecf8427e", false));
		TEST_ASSERT(ScriptStore::IsStale(sum, nullptr, false));
		TEST_ASSERT(ScriptStore::IsStale(sum, nullptr, true));
	}

	void HandlersOfTest()
	{
		Store().SetForTest(
			{{"quests", ""}},
			{"moved/Bob.lua", "qeynos2/Talker.lua", "qeynos2/Quiet.lua"},
			{{"moved/Bob.lua", "qeynos2/Guard_Bob"}},
			{{"moved/Bob.lua", 3}, {"qeynos2/Talker.lua", 2}, {"qeynos2/Quiet.lua", 0}}
		);
		auto& s = Store();
		// a lookup key resolves to the stored key that holds the mask
		TEST_ASSERT_EQUALS(static_cast<int>(s.HandlersOf(s.Resolve("qeynos2/Guard_Bob.lua"))), 3);
		TEST_ASSERT_EQUALS(static_cast<int>(s.HandlersOf("qeynos2/Talker.lua")), 2);
		TEST_ASSERT_EQUALS(static_cast<int>(s.HandlersOf("qeynos2/Quiet.lua")), 0);
		TEST_ASSERT_EQUALS(static_cast<int>(s.HandlersOf("qeynos2/Nobody.lua")), 0);
		TEST_ASSERT_EQUALS(static_cast<int>(s.HandlersOf("")), 0);
		// SetForTest (like Load) starts over
		s.SetForTest({{"quests", ""}}, {"qeynos2/Talker.lua"});
		TEST_ASSERT_EQUALS(static_cast<int>(s.HandlersOf("qeynos2/Talker.lua")), 0);
	}

	// the stored data_name the Find window joins (quest-data.md 10, slice Q10)
	void DataNameOfTest()
	{
		Store().SetForTest(
			{{"quests", ""}},
			{"moved/Tillin.lua", "qeynos/Captain_Tillin.lua", "qeynos/Plain.lua"},
			{{"moved/Tillin.lua", "qeynos/Other_Tillin"}},
			{{"qeynos/Plain.lua", 2}},
			{{"moved/Tillin.lua", "qeynos/Other_Tillin"}, {"qeynos/Captain_Tillin.lua", "qeynos/Captain_Tillin"},
			 {"qeynos/Plain.lua", ""}}
		);
		auto& s = Store();
		// a header-attached script: the lookup key resolves to the stored key that holds the name
		TEST_ASSERT_EQUALS(s.DataNameOf(s.Resolve("qeynos/Other_Tillin.lua")), std::string("qeynos/Other_Tillin"));
		TEST_ASSERT_EQUALS(s.DataNameOf("qeynos/Captain_Tillin.lua"), std::string("qeynos/Captain_Tillin"));
		// a stub's handlers are 0: its flags come only from the data
		TEST_ASSERT_EQUALS(static_cast<int>(s.HandlersOf("qeynos/Captain_Tillin.lua")), 0);
		TEST_ASSERT_EQUALS(s.DataNameOf("qeynos/Plain.lua"), std::string());
		TEST_ASSERT_EQUALS(s.DataNameOf("qeynos/Nobody.lua"), std::string());
		TEST_ASSERT_EQUALS(s.DataNameOf(""), std::string());
		// SetForTest (like Load) starts over
		s.SetForTest({{"quests", ""}}, {"qeynos/Captain_Tillin.lua"});
		TEST_ASSERT_EQUALS(s.DataNameOf("qeynos/Captain_Tillin.lua"), std::string());
	}

	// quest_scripts.data_name (quest-data.md 10, slice Q6): the literal name of a script's quest.data call
	void DataNameTest()
	{
		using hs::quests::ScriptStore;
		auto d = [](const std::string& body) { return ScriptStore::DataName(body); };
		// the converter's stub, and data plus Lua
		TEST_ASSERT_EQUALS(d("-- say and trade are quest data\nquest.data(\"qeynos2/Aenia_Ghenson\")\n"), std::string("qeynos2/Aenia_Ghenson"));
		TEST_ASSERT_EQUALS(
			d("local P = require(\"hs_perl\")\nquest.data('eastkarana/Teloa', P.handlers({\n\tescort_free = function(e) end,\n}))\n"),
			std::string("eastkarana/Teloa")
		);
		TEST_ASSERT_EQUALS(d("  quest.data ( \"a/b-c.d#1\" )"), std::string("a/b-c.d#1"));
		TEST_ASSERT_EQUALS(d("quest.data\"x\""), std::string("x"));
		// the first call counts
		TEST_ASSERT_EQUALS(d("quest.data(\"one\")\nquest.data(\"two\")"), std::string("one"));
		// a computed name is not recorded
		TEST_ASSERT_EQUALS(d("quest.data(\"qeynos/\" .. name)"), std::string());
		TEST_ASSERT_EQUALS(d("quest.data(NAME)"), std::string());
		TEST_ASSERT_EQUALS(d("quest.data(\"esc\\\"aped\")"), std::string());
		// nor a name that cannot be a quest's
		TEST_ASSERT_EQUALS(d("quest.data(\"" + std::string(65, 'a') + "\")"), std::string());
		TEST_ASSERT_EQUALS(d("quest.data(\"" + std::string(64, 'a') + "\")"), std::string(64, 'a'));
		TEST_ASSERT_EQUALS(d("quest.data(\"a/../b\")"), std::string());
		TEST_ASSERT_EQUALS(d("quest.data(\"/abs\")"), std::string());
		TEST_ASSERT_EQUALS(d("quest.data(\"sp ace\")"), std::string());
		TEST_ASSERT_EQUALS(d("quest.data(\"\")"), std::string());
		// not at the start of a line, another name, or no call at all
		TEST_ASSERT_EQUALS(d("-- quest.data(\"commented\")"), std::string());
		TEST_ASSERT_EQUALS(d("local x = quest.data(\"inline\")"), std::string());
		TEST_ASSERT_EQUALS(d("quest.data_x(\"other\")"), std::string());
		TEST_ASSERT_EQUALS(d("quest.npc({zone = \"qeynos\", file = \"Bob\"}, {say = function(e) end})"), std::string());
		TEST_ASSERT_EQUALS(d(""), std::string());
	}
};
