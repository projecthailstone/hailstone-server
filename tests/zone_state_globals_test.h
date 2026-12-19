#pragma once

// The singleton decisions (docs/server/zone-state.md 2.5; slice S5-10): every per-zone global or singleton of the
// zone program (class Z in utils/scripts/hs_globals_allow.txt, which H5-1's scanner keeps equal to the binary) and
// every shared reloadable one (class V) has a zone-state treatment in tests/zone_state/zone_globals.list: carried,
// rebuilt or not carried. A new one fails this test until its treatment is decided.

#include "cppunit/cpptest.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>

class ZoneStateGlobalsTest : public Test::Suite {
public:
	ZoneStateGlobalsTest()
	{
		TEST_ADD(ZoneStateGlobalsTest::EveryGlobalDecidedTest);
	}

private:
	// name -> the rest of the line after the first tab
	static bool ReadTabbed(const std::filesystem::path &path, std::map<std::string, std::string> &out, std::string &error)
	{
		std::ifstream f(path);
		if (!f.good()) {
			error = "cannot read " + path.string();
			return false;
		}
		std::string line;
		while (std::getline(f, line)) {
			if (line.empty() || line[0] == '#') {
				continue;
			}
			const auto tab = line.find('\t');
			if (tab == std::string::npos || tab == 0) {
				error = path.filename().string() + ": a line without a name and a tab: " + line;
				return false;
			}
			if (!out.emplace(line.substr(0, tab), line.substr(tab + 1)).second) {
				error = path.filename().string() + ": listed twice: " + line.substr(0, tab);
				return false;
			}
		}
		return true;
	}

	void EveryGlobalDecidedTest()
	{
		namespace fs = std::filesystem;
		const fs::path root = fs::path(HS_SOURCE_DIR);
		std::map<std::string, std::string> allow;
		std::map<std::string, std::string> decided;
		std::string error;
		TEST_ASSERT_MSG(ReadTabbed(root / "utils" / "scripts" / "hs_globals_allow.txt", allow, error), error.c_str());
		TEST_ASSERT_MSG(ReadTabbed(root / "tests" / "zone_state" / "zone_globals.list", decided, error), error.c_str());

		std::set<std::string> wanted;
		for (const auto &[name, rest] : allow) {
			const std::string cls = rest.substr(0, rest.find('\t'));
			if (cls == "Z" || cls == "V") {
				wanted.insert(name);
			}
		}

		std::string problems;
		for (const auto &name : wanted) {
			if (!decided.count(name)) {
				problems += "\n  " + name + ": a class Z or V global with no zone-state treatment in "
					"tests/zone_state/zone_globals.list (carried, rebuilt or not carried)";
			}
		}
		for (const auto &[name, treatment] : decided) {
			if (!wanted.count(name)) {
				problems += "\n  " + name + ": in zone_globals.list but not a class Z or V global of hs_globals_allow.txt";
			}
			const bool ok = treatment.rfind("carried", 0) == 0 || treatment.rfind("rebuilt", 0) == 0 ||
				treatment.rfind("not carried", 0) == 0;
			if (!ok) {
				problems += "\n  " + name + ": the treatment must start with carried, rebuilt or not carried";
			}
		}
		TEST_ASSERT_MSG(problems.empty(), problems.c_str());
	}
};
