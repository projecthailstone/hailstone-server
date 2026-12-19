#pragma once

// The Client member checklist (docs/server/zone-state.md 3.11.1, 16.14; slice S5-16): every data member of class
// Client (zone/client.h) has a row in kClientMembers (zone/zone_state_client.cpp) that says how a load treats it, and
// every row names a member. A member added to Client without a row fails here, so the zone state never forgets one.
// The test reads both files through HS_SOURCE_DIR, as the other lint tests do.

#include "cppunit/cpptest.h"

#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef HS_SOURCE_DIR
#define HS_SOURCE_DIR "."
#endif

class ZoneStateClientMembersTest : public Test::Suite {
public:
	ZoneStateClientMembersTest()
	{
		TEST_ADD(ZoneStateClientMembersTest::ParserTest);
		TEST_ADD(ZoneStateClientMembersTest::EveryMemberHasARowTest);
		TEST_ADD(ZoneStateClientMembersTest::RowsWellFormedTest);
	}

	// The data members of `class Client : public Mob`: declarations at brace depth 1 outside parentheses, not
	// functions, types, statics, friends or aliases. Comma declarators give one name each.
	static std::vector<std::string> ClientMembers(const std::string &header)
	{
		std::vector<std::string> out;
		std::istringstream in(header);
		std::string line;
		bool found = false, started = false, in_comment = false;
		int depth = 0, paren = 0;
		static const std::regex skip_re(R"(^(using|typedef|friend|enum|struct|class|static|template|#)\b)");
		static const std::regex ident_re(R"([A-Za-z_]\w*)");
		static const std::regex string_re(R"("(\\.|[^"\\])*")");
		static const std::regex char_re(R"('(\\.|[^'\\])*')");
		static const std::regex brace_init_re(R"(\{[^}]*\})");
		static const std::regex eq_init_re(R"(=.*)");
		static const std::regex array_re(R"(\[[^\]]*\])");
		static const std::regex bitfield_re(R"(:\s*\d+$)");
		static const std::regex template_re(R"(<[^<>]*>)");
		while (std::getline(in, line)) {
			if (!found) {
				if (line.rfind("class Client : public Mob", 0) != 0) {
					continue;
				}
				found = true;
			}
			std::string l = line;
			if (in_comment) {
				const auto end = l.find("*/");
				if (end == std::string::npos) {
					continue;
				}
				l = l.substr(end + 2);
				in_comment = false;
			}
			for (auto open = l.find("/*"); open != std::string::npos; open = l.find("/*")) {
				const auto end = l.find("*/", open + 2);
				if (end == std::string::npos) {
					l = l.substr(0, open);
					in_comment = true;
					break;
				}
				l = l.substr(0, open) + " " + l.substr(end + 2);
			}
			if (const auto c = l.find("//"); c != std::string::npos) {
				l = l.substr(0, c);
			}
			l = std::regex_replace(l, string_re, "\"\"");
			l = std::regex_replace(l, char_re, "''");

			if (started && depth == 1 && paren == 0) {
				std::string s = Trim(l);
				if (!s.empty() && s.back() == ';' && !std::regex_search(s, skip_re)) {
					const std::string head = s.substr(0, s.find_first_of("={"));
					if (head.find('(') == std::string::npos && head.find("operator") == std::string::npos) {
						std::string decl = s.substr(0, s.size() - 1);
						decl = std::regex_replace(decl, brace_init_re, "");
						decl = std::regex_replace(decl, eq_init_re, "");
						decl = std::regex_replace(decl, array_re, "");
						decl = std::regex_replace(Trim(decl), bitfield_re, "");
						for (std::string prev; prev != decl;) {
							prev = decl;
							decl = std::regex_replace(decl, template_re, "");
						}
						std::stringstream parts(decl);
						std::string part;
						while (std::getline(parts, part, ',')) {
							std::string last;
							for (std::sregex_iterator it(part.begin(), part.end(), ident_re), e; it != e; ++it) {
								last = it->str();
							}
							if (!last.empty()) {
								out.push_back(last);
							}
						}
					}
				}
			}
			for (char ch : l) {
				if (ch == '{') {
					++depth;
					started = true;
				} else if (ch == '}') {
					--depth;
				} else if (ch == '(') {
					++paren;
				} else if (ch == ')') {
					--paren;
				}
			}
			if (started && depth == 0) {
				break;
			}
		}
		return out;
	}

	// The rows of kClientMembers: {"name", Treat::kX, "why"}.
	static std::vector<std::pair<std::string, std::string>> TableRows(const std::string &source)
	{
		std::vector<std::pair<std::string, std::string>> out;
		const auto begin = source.find("kClientMembers[] = {");
		if (begin == std::string::npos) {
			return out;
		}
		const auto end = source.find("\n};", begin);
		const std::string body = source.substr(begin, end - begin);
		static const std::regex row_re(R"re(\{"(\w+)",\s*Treat::(k\w+),\s*"([^"]*)"\})re");
		for (std::sregex_iterator it(body.begin(), body.end(), row_re), e; it != e; ++it) {
			out.emplace_back((*it)[1].str(), (*it)[2].str() + "|" + (*it)[3].str());
		}
		return out;
	}

private:
	static std::string Trim(const std::string &s)
	{
		const auto a = s.find_first_not_of(" \t\r");
		if (a == std::string::npos) {
			return "";
		}
		const auto b = s.find_last_not_of(" \t\r");
		return s.substr(a, b - a + 1);
	}

	static std::string ReadSource(const std::string &rel)
	{
		std::ifstream in(std::string(HS_SOURCE_DIR) + "/" + rel, std::ios::binary);
		std::stringstream ss;
		ss << in.rdbuf();
		return ss.str();
	}

	void ParserTest()
	{
		const std::string header =
			"class Other {\n\tint not_me;\n};\n"
			"class Client : public Mob\n{\npublic:\n"
			"\tvoid Func(int a,\n\t\tint b);\n"
			"\tint plain;\n"
			"\tstd::map<int, std::string> templated; // a comment; int fake;\n"
			"\tuint32 one, two = 3;\n"
			"\tchar arr[64];\n"
			"\tbool bits : 1;\n"
			"\t/* int commented; */\n"
			"\tstatic int shared;\n"
			"\tfriend class Mob;\n"
			"\tusing X = int;\n"
			"\tstruct Inner {\n\t\tint inner_field;\n\t};\n"
			"\tTimer t{1000};\n"
			"\tint Inline() { int local; return local; }\n"
			"};\n"
			"int after;\n";
		const std::vector<std::string> want = {"plain", "templated", "one", "two", "arr", "bits", "t"};
		TEST_ASSERT(ClientMembers(header) == want);
	}

	void EveryMemberHasARowTest()
	{
		const std::string header = ReadSource("zone/client.h");
		const std::string source = ReadSource("zone/zone_state_client.cpp");
		TEST_ASSERT_MSG(!header.empty(), "zone/client.h not found under HS_SOURCE_DIR");
		TEST_ASSERT_MSG(!source.empty(), "zone/zone_state_client.cpp not found under HS_SOURCE_DIR");
		const std::vector<std::string> members = ClientMembers(header);
		TEST_ASSERT_MSG(members.size() > 200, "zone/client.h: the parser found too few Client members");
		std::set<std::string> rows;
		for (const auto &[name, rest] : TableRows(source)) {
			rows.insert(name);
		}
		const std::set<std::string> have(members.begin(), members.end());
		for (const auto &m : have) {
			if (!rows.count(m)) {
				TEST_FAIL(("Client member " + m + " has no row in kClientMembers (zone/zone_state_client.cpp): "
					"say how the zone state treats it").c_str());
			}
		}
		for (const auto &r : rows) {
			if (!have.count(r)) {
				TEST_FAIL(("kClientMembers names " + r + ", which is not a member of Client").c_str());
			}
		}
	}

	void RowsWellFormedTest()
	{
		const auto rows = TableRows(ReadSource("zone/zone_state_client.cpp"));
		std::set<std::string> seen;
		static const std::set<std::string> treats = {"kCarried", "kDb", "kRebuilt", "kSession", "kNotCarried"};
		for (const auto &[name, rest] : rows) {
			TEST_ASSERT_MSG(seen.insert(name).second, ("kClientMembers has " + name + " twice").c_str());
			const std::string treat = rest.substr(0, rest.find('|'));
			const std::string why   = rest.substr(rest.find('|') + 1);
			TEST_ASSERT_MSG(treats.count(treat), ("kClientMembers: " + name + " has treat " + treat).c_str());
			TEST_ASSERT_MSG(!why.empty(), ("kClientMembers: " + name + " says nothing").c_str());
		}
	}
};
