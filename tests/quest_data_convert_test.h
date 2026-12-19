#pragma once

// The converter's output (utils/quests/convert/lua2data.py, docs/server/quest-data.md section 7, slice Q4) as the
// server reads it: every quest data file the converter fixtures expect (utils/quests/convert/tests/expected/quest_data)
// is already canonical (quests:import would store the same bytes, so an export after the import gives no diff), and
// compiles without an error, so the publish would take it. The Python side (utils/quests/convert/tests) checks that
// the converter still writes exactly these files; utils/quests/convert/tests/run.sh runs them with the quest runner.

#include "common/quest_data_compile.h"
#include "common/quest_data_store.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifndef HS_TEST_FIXTURES
#define HS_TEST_FIXTURES "tests/fixtures"
#endif

class QuestDataConvertTest : public Test::Suite {
public:
	QuestDataConvertTest()
	{
		TEST_ADD(QuestDataConvertTest::FixturesFoundTest);
		TEST_ADD(QuestDataConvertTest::CanonicalTest);
		TEST_ADD(QuestDataConvertTest::CompileTest);
		TEST_ADD(QuestDataConvertTest::TillinTest);
	}

private:
	static std::filesystem::path Dir()
	{
		return std::filesystem::path(HS_TEST_FIXTURES) / ".." / ".." / "utils" / "quests" / "convert" / "tests" /
		       "expected" / "quest_data";
	}

	// name -> file contents of every expected .json
	static std::vector<std::pair<std::string, std::string>> Files()
	{
		std::vector<std::pair<std::string, std::string>> out;
		std::error_code ec;
		for (std::filesystem::recursive_directory_iterator it(Dir(), ec), end; !ec && it != end; it.increment(ec)) {
			if (!it->is_regular_file() || it->path().extension() != ".json") {
				continue;
			}
			std::ifstream in(it->path(), std::ios::binary);
			std::ostringstream s;
			s << in.rdbuf();
			auto rel = std::filesystem::relative(it->path(), Dir()).generic_string();
			out.emplace_back(rel.substr(0, rel.size() - 5), s.str());
		}
		std::sort(out.begin(), out.end());
		return out;
	}

	void FixturesFoundTest()
	{
		// one per convertible fixture in utils/quests/convert/tests/root (conv/, Tillin, Aenia, and the two refuse/
		// scripts whose say or trade still converts)
		TEST_ASSERT(Files().size() >= 12);
	}

	void CanonicalTest()
	{
		for (const auto& [name, json] : Files()) {
			std::string canonical, error;
			const bool  parsed = hs::quests::data::Canonicalize(json, canonical, error);
			if (!parsed) {
				std::cerr << name << ": " << error << std::endl;
			}
			TEST_ASSERT(parsed);
			if (canonical != json) {
				std::cerr << name << ": the converter's JSON is not canonical" << std::endl;
			}
			TEST_ASSERT(canonical == json);
		}
	}

	void CompileTest()
	{
		for (const auto& [name, json] : Files()) {
			const auto r = hs::quests::data::Compile(json);
			for (const auto& e : r.errors) {
				std::cerr << name << ": " << e << std::endl;
			}
			TEST_ASSERT(r.ok());
			TEST_ASSERT(!r.body.empty());
		}
	}

	void TillinTest()
	{
		for (const auto& [name, json] : Files()) {
			if (name != "qeynos/Captain_Tillin") {
				continue;
			}
			const auto r = hs::quests::data::Compile(json);
			TEST_ASSERT(r.ok());
			// the random coins and the executioner's spawn are data (quest-data.md 3.5)
			TEST_ASSERT(r.body.find("{\"cash_random\",form=\"client\"") != std::string::npos);
			TEST_ASSERT(r.body.find("{\"spawn\",form=\"spawn2\",npc_type=1202") != std::string::npos);
			TEST_ASSERT(r.body.find("return_items=\"always\"") != std::string::npos);
			return;
		}
		TEST_ASSERT(false); // Tillin's expected data is missing
	}
};
