#pragma once

// The state generation lint (docs/server/zone-state.md 8.2; slice S5-3): a mutator of NPC state the delta
// fingerprint does not see (loot items and coin, entity variables, special abilities) must bump the entity's state
// generation, or a delta save misses the change. Every function in zone/ that writes one of those fields must call
// BumpStateGeneration(); a header line that writes one must call it on the same line. Constructors and destructors are
// left out (no state was saved for an entity yet, or none will be).
//
// So "a quest AddItem bumps the generation" is checked here for every path into the loot list (NPC::AddItem goes
// through AddLootDrop), and live by zs_npc.quest (#zonestate npc shows the generation before and after).

#include "cppunit/cpptest.h"

#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

class ZoneStateGenerationLintTest : public Test::Suite {
public:
	ZoneStateGenerationLintTest()
	{
		TEST_ADD(ZoneStateGenerationLintTest::MatchTest);
		TEST_ADD(ZoneStateGenerationLintTest::ZoneTreeTest);
	}

	// True when a line (comments stripped) writes a field the generation guards.
	static bool Mutates(const std::string &raw_line)
	{
		std::string line = raw_line;
		const auto comment = line.find("//");
		if (comment != std::string::npos) {
			line.resize(comment);
		}
		static const std::regex re(
			R"(\bm_loot_(copper|silver|gold|platinum)\s*[-+]?=(?!=))"
			R"(|\bm_loot_items\s*\.\s*(push_back|emplace_back|erase|clear|remove|insert|splice|pop_back|pop_front)\b)"
			R"(|\bm_EntityVariables\s*(\[|\.\s*(erase|clear|insert|emplace|insert_or_assign)\b))"
			R"(|\bSpecialAbilities\s*\[[^\]]*\]\s*\.\s*(level|params\s*\[[^\]]*\])\s*[-+]?=(?!=))");
		return std::regex_search(line, re);
	}

	// The function a .cpp line is in: the column-0 "{" before it, the signature above that, the column-0 "}" after.
	struct Function {
		std::string name;
		size_t      open = 0;
		size_t      close = 0;
	};
	static bool Enclosing(const std::vector<std::string> &lines, size_t at, Function &out)
	{
		size_t open = at;
		while (open > 0 && lines[open] != "{" && lines[open].rfind("{", 0) != 0) {
			--open;
		}
		if (lines[open].rfind("{", 0) != 0) {
			return false;
		}
		size_t sig = open;
		while (sig > 0) {
			--sig;
			const std::string &l = lines[sig];
			if (!l.empty() && l[0] != ' ' && l[0] != '\t' && l[0] != '#' && l[0] != '/' && l.find('(') != std::string::npos) {
				break;
			}
		}
		static const std::regex name(R"(([A-Za-z_][\w:~]*)\s*\()");
		std::smatch m;
		if (!std::regex_search(lines[sig], m, name)) {
			return false;
		}
		size_t close = at;
		while (close < lines.size() && lines[close].rfind("}", 0) != 0) {
			++close;
		}
		if (close == lines.size()) {
			return false;
		}
		out = Function{m[1].str(), open, close};
		return true;
	}

private:
	static bool Exempt(const std::string &function)
	{
		static const std::set<std::string> exempt = {"NPC::NPC", "NPC::~NPC", "Mob::Mob", "Mob::~Mob"};
		return exempt.count(function) != 0;
	}

	void MatchTest()
	{
		TEST_ASSERT(Mutates("\tm_loot_items.push_back(item);"));
		TEST_ASSERT(Mutates("\t\t\tcur = m_loot_items.erase(cur);"));
		TEST_ASSERT(Mutates("\tm_loot_copper   = 0;"));
		TEST_ASSERT(Mutates("\tm_loot_platinum += 3;"));
		TEST_ASSERT(Mutates("\tm_EntityVariables[variable_name] = variable_value;"));
		TEST_ASSERT(Mutates("\tm_EntityVariables.erase(v);"));
		TEST_ASSERT(Mutates("\t\tSpecialAbilities[a].level = 0;"));
		TEST_ASSERT(Mutates("\tSpecialAbilities[ability].params[param] = value;"));
		TEST_ASSERT(!Mutates("\tif (m_loot_copper == 0) {"));
		TEST_ASSERT(!Mutates("\tfor (auto &e : m_loot_items) {"));
		TEST_ASSERT(!Mutates("\tauto v = m_EntityVariables.find(name);"));
		TEST_ASSERT(!Mutates("\treturn SpecialAbilities[ability].level;"));
		TEST_ASSERT(!Mutates("\t// m_loot_items.clear();"));

		const std::vector<std::string> src = {"void NPC::AddLootDrop(", "\tuint32 a", ")", "{", "\tint x;",
			"\tm_loot_items.push_back(item);", "}"};
		Function f;
		TEST_ASSERT(Enclosing(src, 5, f));
		TEST_ASSERT_EQUALS(f.name, std::string("NPC::AddLootDrop"));
		TEST_ASSERT_EQUALS(f.open, static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(f.close, static_cast<size_t>(6));
	}

	void ZoneTreeTest()
	{
		namespace fs = std::filesystem;
		const fs::path root = fs::path(HS_SOURCE_DIR) / "zone";
		std::vector<std::string> missing;
		size_t sites = 0;
		for (const auto &e : fs::recursive_directory_iterator(root)) {
			const auto ext = e.path().extension().string();
			if (!e.is_regular_file() || (ext != ".cpp" && ext != ".h")) {
				continue;
			}
			std::ifstream in(e.path());
			std::vector<std::string> lines;
			for (std::string l; std::getline(in, l);) {
				if (!l.empty() && l.back() == '\r') {
					l.pop_back();
				}
				lines.push_back(l);
			}
			const std::string rel = fs::relative(e.path(), HS_SOURCE_DIR).string();
			std::set<std::string> reported;
			for (size_t i = 0; i < lines.size(); ++i) {
				if (!Mutates(lines[i])) {
					continue;
				}
				++sites;
				if (ext == ".h") {
					if (lines[i].find("BumpStateGeneration()") == std::string::npos) {
						missing.push_back(rel + ":" + std::to_string(i + 1));
					}
					continue;
				}
				Function f;
				if (!Enclosing(lines, i, f)) {
					missing.push_back(rel + ":" + std::to_string(i + 1) + " (no enclosing function found)");
					continue;
				}
				if (Exempt(f.name) || reported.count(f.name)) {
					continue;
				}
				bool bumps = false;
				for (size_t k = f.open; k <= f.close && !bumps; ++k) {
					bumps = lines[k].find("BumpStateGeneration()") != std::string::npos;
				}
				if (!bumps) {
					reported.insert(f.name);
					missing.push_back(rel + ":" + std::to_string(i + 1) + " in " + f.name);
				}
			}
		}
		std::ostringstream msg;
		msg << "these write NPC state without BumpStateGeneration() (zone-state.md 8.2):";
		for (const auto &m : missing) {
			msg << " " << m;
		}
		TEST_ASSERT_MSG(missing.empty(), msg.str().c_str());
		TEST_ASSERT(sites >= 20); // the scan found the known sites (a moved tree would find none and pass silently)
	}
};
