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

// hs-control's quest checks (hs-control/quests/lua_check, docs/server/management.md "Lua check", slice M4b): a
// syntax error's line, Lua 5.5's words, the limits, and the header check (a new collision is an error, an old one a
// warning, a stale attach recomputed from the body).

#include "cppunit/cpptest.h"
#include "hs-control/quests/lua_check.h"

#include <string>
#include <vector>

class QuestCheckTest : public Test::Suite {
public:
	QuestCheckTest()
	{
		TEST_ADD(QuestCheckTest::SyntaxLineTest);
		TEST_ADD(QuestCheckTest::Lua55WordsTest);
		TEST_ADD(QuestCheckTest::NothingRunsTest);
		TEST_ADD(QuestCheckTest::LimitsTest);
		TEST_ADD(QuestCheckTest::PlaceTest);
		TEST_ADD(QuestCheckTest::NewCollisionIsErrorTest);
		TEST_ADD(QuestCheckTest::OldCollisionIsWarningTest);
		TEST_ADD(QuestCheckTest::StaleAttachRecomputedTest);
		TEST_ADD(QuestCheckTest::ByPathWarningTest);
		TEST_ADD(QuestCheckTest::DeleteAndModulesTest);
	}

private:
	using Problem = hs::control::quests::Problem;
	using Stored  = hs::control::quests::Stored;

	static std::string Header(const std::string& file)
	{
		return "quest.npc({zone = \"qeynos2\", file = \"" + file + "\"}, {say = function(e) end})\n";
	}

	static Stored Current(const std::string& path, const std::string& attach)
	{
		Stored s;
		s.path       = path;
		s.checksum   = "sum-" + path;
		s.attach     = attach;
		s.attach_sum = s.checksum;
		return s;
	}

	static size_t Count(const std::vector<Problem>& p, const std::string& kind, bool error)
	{
		size_t n = 0;
		for (const auto& x : p) {
			n += x.kind == kind && x.error == error;
		}
		return n;
	}

	void SyntaxLineTest()
	{
		using namespace hs::control::quests;
		int         line = 0;
		std::string message;
		TEST_ASSERT(CompileLua("a.lua", "local x = 1\nreturn x\n", line, message));
		TEST_ASSERT(!CompileLua("qeynos2/Guard_Bob.lua", "local x = 1\n\nif x then\n  y = \nend\n", line, message));
		TEST_ASSERT_EQUALS(line, 5);
		TEST_ASSERT(message.find("unexpected symbol") != std::string::npos || message.find("near") != std::string::npos);
		TEST_ASSERT(message.find("Guard_Bob") == std::string::npos); // the path:line: prefix is taken off

		const auto p = CheckScript("qeynos2/x.lua", "function f(\n");
		TEST_ASSERT_EQUALS(p.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(p[0].kind, std::string("syntax"));
		TEST_ASSERT(p[0].error);
		TEST_ASSERT(p[0].line >= 1);
		// a path long enough for Lua to shorten the chunk name still gives the line
		const std::string long_path = std::string(200, 'a') + ".lua";
		TEST_ASSERT(!CompileLua(long_path, "\n\n\nlocal = 1", line, message));
		TEST_ASSERT_EQUALS(line, 4);
	}

	void Lua55WordsTest()
	{
		using namespace hs::control::quests;
		int         line = 0;
		std::string message;
		// the zone's Lua 5.5 is built with LUA_COMPAT_GLOBAL: "global" is a declaration where it starts one and stays
		// a name elsewhere, so old scripts using it as a variable still load
		TEST_ASSERT(CompileLua("a.lua", "local global = 1\nreturn global\n", line, message));
		TEST_ASSERT(CompileLua("a.lua", "global function f() end\n", line, message));
		TEST_ASSERT(CompileLua("a.lua", "global x\nx = 1\n", line, message));
		// reserved words are reserved
		TEST_ASSERT(!CompileLua("a.lua", "local goto = 1\n", line, message));
		TEST_ASSERT_EQUALS(line, 1);
		TEST_ASSERT(!CompileLua("a.lua", "local function end() end\n", line, message));
		// 5.4 forms compile too
		TEST_ASSERT(CompileLua("a.lua", "local x <const> = 1\nlocal y <close> = nil\n", line, message));
		// text only: a precompiled chunk is refused
		TEST_ASSERT(!CompileLua("a.lua", std::string("\x1bLua\x55", 5), line, message));
	}

	void NothingRunsTest()
	{
		using namespace hs::control::quests;
		int         line = 0;
		std::string message;
		// compiled, never run: a script that would fail or loop when run still checks clean
		TEST_ASSERT(CompileLua("a.lua", "error('boom')\nwhile true do end\n", line, message));
		TEST_ASSERT(CheckScript("a.lua", "os.exit(1)\n").empty());
	}

	void LimitsTest()
	{
		using namespace hs::control::quests;
		auto p = CheckScript("a.lua", std::string(kMaxScriptBytes + 1, ' '));
		TEST_ASSERT_EQUALS(Count(p, "limit", true), static_cast<size_t>(1));
		TEST_ASSERT(CheckScript("a.lua", std::string(kMaxScriptBytes, ' ')).empty());
		TEST_ASSERT_EQUALS(Count(CheckScript("../x.lua", "return 1"), "limit", true), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(Count(CheckScript(".git/config", "x"), "limit", true), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(Count(CheckScript(std::string(256, 'a'), "x"), "limit", true), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(Count(CheckScript("", "x"), "limit", true), static_cast<size_t>(1));
		// other files: UTF-8 only, never compiled
		TEST_ASSERT(CheckScript("mods/load_order.txt", "a.lua\nb.lua\n").empty());
		TEST_ASSERT_EQUALS(Count(CheckScript("mods/load_order.txt", "a\xff"), "utf8", true), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(Count(CheckScript("mods/load_order.txt", "\xc0\x80"), "utf8", true), static_cast<size_t>(1));
		TEST_ASSERT(CheckScript("mods/notes.txt", "caf\xc3\xa9").empty());
	}

	void PlaceTest()
	{
		using namespace hs::control::quests;
		TEST_ASSERT_EQUALS(ExtensionOf("qeynos2/Guard_Bob.lua"), std::string(".lua"));
		TEST_ASSERT_EQUALS(ExtensionOf("a.b/c"), std::string());
		TEST_ASSERT_EQUALS(PlaceOf("moved/Bob.lua", "qeynos2/Guard_Bob"), std::string("qeynos2/Guard_Bob.lua"));
		TEST_ASSERT_EQUALS(PlaceOf("qeynos2/Old.lua", ""), std::string("qeynos2/Old.lua"));
		TEST_ASSERT_EQUALS(PlaceOf("lua_modules/x.lua", "qeynos2/x"), std::string("lua_modules/x.lua"));
		TEST_ASSERT(ModulePath("plugins/a.lua") && ModulePath("mods/load_order.txt") && !ModulePath("global/a.lua"));
	}

	void NewCollisionIsErrorTest()
	{
		using namespace hs::control::quests;
		const std::vector<Stored> stored{Current("qeynos2/Guard_Bob.lua", "qeynos2/Guard_Bob"), Current("qeynos2/Other.lua", "")};
		// a new script whose header names Guard_Bob's place
		auto p = CheckHeaders({{"moved/Bob2.lua", Header("Guard_Bob")}}, stored);
		TEST_ASSERT_EQUALS(Count(p, "header", true), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(p[0].path, std::string("moved/Bob2.lua"));
		TEST_ASSERT(p[0].message.find("qeynos2/Guard_Bob.lua") != std::string::npos);
		// a header taking the place of a script that attaches by its path collides too
		p = CheckHeaders({{"moved/x.lua", Header("Other")}}, stored);
		TEST_ASSERT_EQUALS(Count(p, "header", true), static_cast<size_t>(1));
		// editing the script in its place is fine
		p = CheckHeaders({{"qeynos2/Guard_Bob.lua", Header("Guard_Bob") + "-- v2\n"}}, stored);
		TEST_ASSERT_EQUALS(Count(p, "header", true), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(Count(p, "header", false), static_cast<size_t>(0));
		// two new scripts of one change set on one place: both reported
		p = CheckHeaders({{"a/1.lua", Header("New")}, {"a/2.lua", Header("New")}}, stored);
		TEST_ASSERT_EQUALS(Count(p, "header", true), static_cast<size_t>(2));
	}

	void OldCollisionIsWarningTest()
	{
		using namespace hs::control::quests;
		const std::vector<Stored> stored{
			Current("qeynos2/Guard_Bob.lua", "qeynos2/Guard_Bob"), Current("moved/Bob.lua", "qeynos2/Guard_Bob")
		};
		auto p = CheckHeaders({{"moved/Bob.lua", Header("Guard_Bob") + "-- edited\n"}}, stored);
		TEST_ASSERT_EQUALS(Count(p, "header", true), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(Count(p, "header", false), static_cast<size_t>(1));
		TEST_ASSERT(p[0].message.find("already so") != std::string::npos);
		// a third script joining the old collision is new
		p = CheckHeaders({{"third.lua", Header("Guard_Bob")}}, stored);
		TEST_ASSERT_EQUALS(Count(p, "header", true), static_cast<size_t>(1));
		// moving one away ends it: no problem
		p = CheckHeaders({{"moved/Bob.lua", Header("Elsewhere")}}, stored);
		TEST_ASSERT(p.empty());
		// collisions this change set does not touch are not its problem
		p = CheckHeaders({{"qeynos2/Unrelated.lua", Header("Unrelated")}}, stored);
		TEST_ASSERT(p.empty());
	}

	void StaleAttachRecomputedTest()
	{
		using namespace hs::control::quests;
		// attach was computed for an older body: the body's own header counts
		Stored stale     = Current("moved/Bob.lua", "qeynos2/Elsewhere");
		stale.attach_sum = std::string("an older checksum");
		stale.body       = Header("Guard_Bob");
		TEST_ASSERT(StaleAttach(stale));
		auto p = CheckHeaders({{"new/x.lua", Header("Guard_Bob")}}, {stale});
		TEST_ASSERT_EQUALS(Count(p, "header", true), static_cast<size_t>(1));
		p = CheckHeaders({{"new/x.lua", Header("Elsewhere")}}, {stale});
		TEST_ASSERT_EQUALS(Count(p, "header", true), static_cast<size_t>(0));
		// never computed (NULL attach) is stale too
		Stored never;
		never.path     = "q/a.lua";
		never.checksum = "s";
		never.body     = Header("Guard_Bob");
		TEST_ASSERT(StaleAttach(never));
		p = CheckHeaders({{"new/x.lua", Header("Guard_Bob")}}, {never});
		TEST_ASSERT_EQUALS(Count(p, "header", true), static_cast<size_t>(1));
		TEST_ASSERT(!StaleAttach(Current("q/b.lua", "")));
	}

	void ByPathWarningTest()
	{
		using namespace hs::control::quests;
		auto p = CheckHeaders({{"qeynos2/Plain.lua", std::string("function event_say(e) end\n")}}, {});
		TEST_ASSERT_EQUALS(Count(p, "header", false), static_cast<size_t>(1));
		TEST_ASSERT(p[0].message.find("attaches by its path") != std::string::npos);
		TEST_ASSERT(CheckHeaders({{"qeynos2/H.lua", Header("H")}}, {}).empty());
	}

	void DeleteAndModulesTest()
	{
		using namespace hs::control::quests;
		const std::vector<Stored> stored{
			Current("qeynos2/Guard_Bob.lua", "qeynos2/Guard_Bob"), Current("lua_modules/Guard_Bob.lua", "")
		};
		// deleting the holder frees the place
		auto p = CheckHeaders({{"qeynos2/Guard_Bob.lua", std::nullopt}, {"moved/Bob.lua", Header("Guard_Bob")}}, stored);
		TEST_ASSERT(p.empty());
		// modules never collide, nor get the by-path warning
		p = CheckHeaders({{"lua_modules/x.lua", std::string("return {}\n")}, {"plugins/qeynos2/Guard_Bob.lua", Header("Guard_Bob")}}, stored);
		TEST_ASSERT(p.empty());
	}
};
