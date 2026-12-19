#pragma once

// Perl-style regexes shared by the zone's perlre library and world's quest data validation (common/perl_regex.h):
// Perl spellings, a per-thread capped cache, and the input cap.

#include "common/perl_regex.h"
#include "cppunit/cpptest.h"
#include "zone/lua_regex.h"

#include "lua.hpp"

#include <atomic>
#include <string>
#include <thread>
#include <vector>

class PerlRegexTest : public Test::Suite {
public:
	PerlRegexTest()
	{
		TEST_ADD(PerlRegexTest::TranslateTest);
		TEST_ADD(PerlRegexTest::CompileTest);
		TEST_ADD(PerlRegexTest::CacheCapTest);
		TEST_ADD(PerlRegexTest::ThreadsTest);
		TEST_ADD(PerlRegexTest::LongInputTest);
		TEST_ADD(PerlRegexTest::LuaLongInputTest);
		TEST_ADD(PerlRegexTest::LuaInvalidPatternTest);
		TEST_ADD(PerlRegexTest::ClientSayFitsTest);
	}

private:
	static bool Matches(const std::string& rx, const std::string& flags, const std::string& text)
	{
		std::string error;
		auto re = hs::perlre::Compile(rx, flags, error);
		return re && hs::perlre::Search(text.data(), text.data() + text.size(), *re);
	}

	void TranslateTest()
	{
		using hs::perlre::Translate;
		TEST_ASSERT_EQUALS(std::string("^ab$"), Translate("\\Aab\\z", false));
		TEST_ASSERT_EQUALS(std::string("a$"), Translate("a\\Z", false));
		TEST_ASSERT_EQUALS(std::string("a[ \\t]b"), Translate("a\\hb", false));
		TEST_ASSERT_EQUALS(std::string("ab\\d"), Translate("a b # comment\n\\d", true));
		TEST_ASSERT_EQUALS(std::string("a b"), Translate("a b", false));
		TEST_ASSERT(Matches("\\bhail\\b", "i", "HAIL there"));
		TEST_ASSERT(!Matches("^ell", "", "hello"));
		TEST_ASSERT(Matches("\\Ahello\\z", "", "hello"));
		TEST_ASSERT(Matches("h e l l o", "x", "hello"));
	}

	void CompileTest()
	{
		std::string error;
		TEST_ASSERT(!hs::perlre::Compile("(a", "", error));
		TEST_ASSERT(!error.empty());
		error.clear();
		TEST_ASSERT(hs::perlre::Compile("a+", "i", error) != nullptr);
		TEST_ASSERT(error.empty());
		// the same pattern and flags come from the cache
		auto a = hs::perlre::Compile("cached", "i", error);
		auto b = hs::perlre::Compile("cached", "i", error);
		TEST_ASSERT(a.get() == b.get());
		auto c = hs::perlre::Compile("cached", "", error);
		TEST_ASSERT(a.get() != c.get());
	}

	void CacheCapTest()
	{
		hs::perlre::ClearCache();
		std::string error;
		auto held = hs::perlre::Compile("held", "", error);
		for (int i = 0; i < 600; ++i) {
			TEST_ASSERT(hs::perlre::Compile("p" + std::to_string(i), "", error) != nullptr);
			TEST_ASSERT(hs::perlre::CacheSize() <= hs::perlre::kCacheMax);
		}
		// a pattern held across a clear still works
		TEST_ASSERT(std::regex_search("it is held", *held));
		hs::perlre::ClearCache();
		TEST_ASSERT_EQUALS(size_t(0), hs::perlre::CacheSize());
	}

	void ThreadsTest()
	{
		hs::perlre::ClearCache();
		std::string error;
		hs::perlre::Compile("main", "", error);
		std::atomic<int> failures{0};
		std::atomic<size_t> seen{0};
		auto work = [&](int seed) {
			std::string e;
			for (int i = 0; i < 2000; ++i) {
				const auto rx = "w" + std::to_string((i * 7 + seed) % 300) + "x?";
				auto re = hs::perlre::Compile(rx, "i", e);
				const auto text = "say W" + std::to_string((i * 7 + seed) % 300) + "X now";
				if (!re || !hs::perlre::Search(text.data(), text.data() + text.size(), *re)) {
					++failures;
				}
				if (hs::perlre::CacheSize() > hs::perlre::kCacheMax) {
					++failures;
				}
			}
			seen += hs::perlre::CacheSize();
		};
		std::thread t1(work, 1);
		std::thread t2(work, 2);
		t1.join();
		t2.join();
		TEST_ASSERT_EQUALS(0, failures.load());
		TEST_ASSERT(seen.load() > 0);
		// the threads' caches were their own
		TEST_ASSERT_EQUALS(size_t(1), hs::perlre::CacheSize());
	}

	void LongInputTest()
	{
		std::string text(hs::perlre::kMaxInput, 'a');
		TEST_ASSERT(Matches("(.*)", "", text));
		text += 'a';
		TEST_ASSERT(!Matches("(.*)", "", text));
		TEST_ASSERT(!Matches("a", "", std::string(100000, 'a')));
		TEST_ASSERT(hs::perlre::Matchable(hs::perlre::kMaxInput));
		TEST_ASSERT(!hs::perlre::Matchable(hs::perlre::kMaxInput + 1));
	}

	void LuaLongInputTest()
	{
		// the zone's perlre library caps match and matchall (what players type); subst and split work on long text the
		// quest builds (DiaWind popup markup, Multiple_QGlobals comma lists)
		lua_State* L = luaL_newstate();
		luaL_openlibs(L);
		luaL_requiref(L, "perlre", luaopen_perlre, 1);
		lua_pop(L, 1);
		const char* code = R"lua(
			local long = string.rep("a", 5000)
			local short = string.rep("a", 4096)
			local s, n = perlre.subst(long, "a", "b", "g")
			local t = perlre.split(",", string.rep("x,", 3000))
			return tostring(perlre.match(long, "(.*)")) .. " " .. #perlre.matchall(long, "a", "g") .. " " ..
				tostring(s == string.rep("b", 5000)) .. " " .. n .. " " .. #t .. " " .. t[3000] .. " " ..
				tostring(perlre.match(short, "(.*)") ~= nil) .. " " .. #perlre.matchall(short, "a", "g")
		)lua";
		const int status = luaL_dostring(L, code);
		const char* result = lua_tostring(L, -1);
		TEST_ASSERT_MSG(status == LUA_OK, result ? result : "Lua returned no diagnostic");
		TEST_ASSERT_EQUALS(std::string("nil 0 true 5000 3000 x true 4096"), std::string(result ? result : ""));
		lua_close(L);
	}

	void LuaInvalidPatternTest()
	{
		lua_State* L = luaL_newstate();
		luaL_openlibs(L);
		luaL_requiref(L, "perlre", luaopen_perlre, 1);
		lua_pop(L, 1);
		const auto invalid = R"lua(
			assert(not pcall(perlre.match, "x", "(a"))
			local bad = string.rep("x", 128) .. "("
			for _, f in ipairs({perlre.match, perlre.matchall, perlre.subst, perlre.split}) do
				local ok, err = pcall(f, bad, bad, "1")
				assert(not ok and string.find(err, "bad regex", 1, true))
			end
			assert(perlre.match("ok", "ok")[0] == "ok")
		)lua";
		TEST_ASSERT(luaL_dostring(L, invalid) == LUA_OK);
		lua_close(L);
	}

	void ClientSayFitsTest()
	{
		// a stock RoF2 say is at most 2,111 bytes (CEverQuest::ChatText is char[2112]); the cap stays above it
		TEST_ASSERT(hs::perlre::kMaxInput >= 2111);
		TEST_ASSERT(Matches("^(.*)$", "", std::string(2111, 'a')));
	}
};
