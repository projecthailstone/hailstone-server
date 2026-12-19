#pragma once

// The clock-field lint (docs/server/zone-state.md 2.3; slice S5-2): a saved state never holds a process clock
// value, so every name in zone/ assigned from Timer::GetCurrentTime() or steady_clock::now() must be listed in
// tests/zone_state/clock_fields.list with how it is carried ("remaining", "age", or "not carried"). A new one that is
// not listed fails this test.
//
// What it finds: in a .cpp, an assignment statement whose right side reads the clock (a plain local declaration such
// as "uint32 now = Timer::GetCurrentTime();" is left out); in a .h, any name assigned or initialized from the clock (a
// member's default). A value read through a helper (AddonHost::NowMs) is not seen; zone-state.md 2.3 lists those.

#include "cppunit/cpptest.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

class ZoneStateClockLintTest : public Test::Suite {
public:
	ZoneStateClockLintTest()
	{
		TEST_ADD(ZoneStateClockLintTest::ExtractTest);
		TEST_ADD(ZoneStateClockLintTest::ZoneTreeTest);
	}

	// The field a line assigns from the clock, or "" when it assigns none (or only declares a local in a .cpp).
	static std::string ClockField(const std::string &raw_line, bool header)
	{
		std::string line = raw_line;
		const auto comment = line.find("//");
		if (comment != std::string::npos) {
			line.resize(comment);
		}
		if (line.find("GetCurrentTime()") == std::string::npos && line.find("steady_clock::now()") == std::string::npos) {
			return {};
		}
		static const std::string clock = R"((?:Timer::GetCurrentTime\(\)|steady_clock::now\(\)))";
		static const std::regex cpp(
			R"((?:^|[;{(]|\belse\b)\s*(\*?\.?[A-Za-z_]\w*(?:(?:\.|->)[A-Za-z_]\w*|\[[^\]]*\])*)\s*(?:\+=|=)(?!=)[^;]*)" + clock);
		static const std::regex hdr(R"(\b([A-Za-z_]\w*)\s*(?:\+=|=)(?!=)[^;]*)" + clock);
		std::smatch m;
		if (!std::regex_search(line, m, header ? hdr : cpp)) {
			return {};
		}
		std::string target = m[1].str();
		// a[i].b -> a.b: the name is the last identifier outside brackets
		std::string bare;
		int depth = 0;
		for (char c : target) {
			if (c == '[') {
				++depth;
			} else if (c == ']') {
				--depth;
			} else if (depth == 0) {
				bare += c;
			}
		}
		static const std::regex ident(R"([A-Za-z_]\w*)");
		std::string last;
		for (auto it = std::sregex_iterator(bare.begin(), bare.end(), ident); it != std::sregex_iterator(); ++it) {
			last = it->str();
		}
		return last;
	}

private:
	void ExtractTest()
	{
		TEST_ASSERT_EQUALS(ClockField("\tm_pvp_prompt_sent_ms = Timer::GetCurrentTime();", false),
			std::string("m_pvp_prompt_sent_ms"));
		TEST_ASSERT_EQUALS(ClockField("\t\tentity->last_modified = Timer::GetCurrentTime();", false),
			std::string("last_modified"));
		TEST_ASSERT_EQUALS(ClockField("\tAIspells[i].time_cancast = Timer::GetCurrentTime() + d;", false),
			std::string("time_cancast"));
		TEST_ASSERT_EQUALS(ClockField("\tg_pending_transfers[plot_id] = {a, b, Timer::GetCurrentTime() + 5};", false),
			std::string("g_pending_transfers"));
		TEST_ASSERT_EQUALS(ClockField("\t\t.expires = Timer::GetCurrentTime() + kMs,", false), std::string("expires"));
		TEST_ASSERT_EQUALS(ClockField("\tuint32 now = Timer::GetCurrentTime();", false), std::string());
		TEST_ASSERT_EQUALS(ClockField("\tconst auto started = std::chrono::steady_clock::now();", false), std::string());
		TEST_ASSERT_EQUALS(ClockField("\tif (t <= Timer::GetCurrentTime()) {", false), std::string());
		TEST_ASSERT_EQUALS(ClockField("\tif (t == Timer::GetCurrentTime()) {", false), std::string());
		TEST_ASSERT_EQUALS(ClockField("\t// x = Timer::GetCurrentTime();", false), std::string());
		TEST_ASSERT_EQUALS(
			ClockField("\tstd::chrono::steady_clock::time_point m_last = std::chrono::steady_clock::now();", true),
			std::string("m_last"));
		TEST_ASSERT_EQUALS(ClockField("\tm_new_member = Timer::GetCurrentTime();", false), std::string("m_new_member"));
	}

	void ZoneTreeTest()
	{
		namespace fs = std::filesystem;
		const fs::path root = fs::path(HS_SOURCE_DIR) / "zone";
		const fs::path list = fs::path(HS_SOURCE_DIR) / "tests" / "zone_state" / "clock_fields.list";

		std::set<std::pair<std::string, std::string>> allowed;
		std::ifstream lf(list);
		TEST_ASSERT_MSG(lf.good(), ("cannot read " + list.string()).c_str());
		std::string line;
		while (std::getline(lf, line)) {
			if (line.empty() || line[0] == '#') {
				continue;
			}
			std::istringstream ss(line);
			std::string file;
			std::string name;
			std::string treatment;
			ss >> file >> name;
			std::getline(ss, treatment);
			TEST_ASSERT_MSG(!file.empty() && !name.empty() && treatment.find_first_not_of(" \t") != std::string::npos,
				("clock_fields.list: a line needs a file, a name and a treatment: " + line).c_str());
			allowed.insert({file, name});
		}

		std::map<std::pair<std::string, std::string>, std::string> found;
		for (const auto &e : fs::recursive_directory_iterator(root)) {
			if (!e.is_regular_file()) {
				continue;
			}
			const std::string ext = e.path().extension().string();
			if (ext != ".cpp" && ext != ".h") {
				continue;
			}
			const std::string rel = fs::relative(e.path(), root).generic_string();
			std::ifstream f(e.path());
			std::string text;
			int n = 0;
			while (std::getline(f, text)) {
				++n;
				const std::string name = ClockField(text, ext == ".h");
				if (!name.empty()) {
					found.emplace(std::make_pair(rel, name), rel + ":" + std::to_string(n));
				}
			}
		}

		std::string missing;
		for (const auto &[key, where] : found) {
			if (!allowed.count(key)) {
				missing += "\n  " + where + " assigns " + key.second +
					" from the clock: list it in tests/zone_state/clock_fields.list with how it is saved";
			}
		}
		TEST_ASSERT_MSG(missing.empty(), missing.c_str());
	}
};
