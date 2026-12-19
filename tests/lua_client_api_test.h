#pragma once

// Step 4 wave 8 slice W7F: the Lua client methods the Perl-converted quests call are bound (zone/lua_client.cpp).
// plugin.check_hasitem (133 quests) and global/items/CHRMFewContainers call client:GetItemAt and GetAugmentAt, which
// the Perl API had for clients but Lua only for bots; pl2lua.py's signature table is by name, not by class, and the
// quest runner's mock answers any GetItemAt, so neither caught it. The Q8 smoke logs showed it live
// ("attempt to call a nil value (method 'GetItemAt')").

#include "cppunit/cpptest.h"

#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>

#ifndef HS_SOURCE_DIR
#define HS_SOURCE_DIR "."
#endif

class LuaClientApiTest : public Test::Suite {
public:
	LuaClientApiTest() { TEST_ADD(LuaClientApiTest::BoundTest); }

private:
	void BoundTest()
	{
		const auto    path = std::filesystem::path(HS_SOURCE_DIR) / "zone" / "lua_client.cpp";
		std::ifstream f(path, std::ios::binary);
		TEST_ASSERT_MSG(f.good(), "zone/lua_client.cpp not found under HS_SOURCE_DIR");
		std::ostringstream ss;
		ss << f.rdbuf();
		const std::string text = ss.str();

		// the names bound on Lua_Client: .def("Name", (... (Lua_Client::*)(...)) ...
		static const std::regex def(R"re(\.def\("(\w+)",\s*\([^()]*\(Lua_Client::\*\))re");
		std::set<std::string>   bound;
		for (auto it = std::sregex_iterator(text.begin(), text.end(), def); it != std::sregex_iterator(); ++it) {
			bound.insert((*it)[1].str());
		}
		TEST_ASSERT(bound.size() > 300); // the file was read and parsed

		for (const char* name : {"GetItemAt", "GetAugmentAt", "GetItemIDAt", "GetAugmentIDAt", "HasItemOnCorpse"}) {
			TEST_ASSERT_MSG(bound.count(name) == 1, (std::string("Lua_Client does not bind ") + name).c_str());
		}
	}
};
