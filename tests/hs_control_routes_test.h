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

// hs-control slice M7 (docs/server/management.md, "Web GUI", API types): the GUI's route list
// (hs-control/web/src/lib/api-types.ts, between "ROUTES BEGIN" and "ROUTES END") names every route hs-control
// registers, and nothing else. The server's side is `hs-control routes:dump` (api::DumpRoutes).

#include "hs-control/api/api.h"

#include "cppunit/cpptest.h"

#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>

class HsControlRoutesTest : public Test::Suite {
public:
	HsControlRoutesTest()
	{
		TEST_ADD(HsControlRoutesTest::TableTest);
		TEST_ADD(HsControlRoutesTest::CoverageTest);
	}

private:
	static std::set<std::string> ServerRoutes()
	{
		std::set<std::string> out;
		for (const auto& r : hs::control::api::DumpRoutes()) {
			out.insert(r["method"].get<std::string>() + " " + r["path"].get<std::string>());
		}
		return out;
	}

	// The list in api-types.ts; `found` false when the file or its markers are missing.
	static std::set<std::string> GuiRoutes(bool& found)
	{
		std::ifstream in(std::string(HS_SOURCE_DIR) + "/hs-control/web/src/lib/api-types.ts");
		std::stringstream ss;
		ss << in.rdbuf();
		const auto text  = ss.str();
		const auto begin = text.find("ROUTES BEGIN");
		const auto end   = text.find("ROUTES END");
		std::set<std::string> out;
		found = begin != std::string::npos && end != std::string::npos && begin < end;
		if (!found) {
			return out;
		}
		const auto        block = text.substr(begin, end - begin);
		const std::regex  entry("'([A-Z]+) ([^' ]+)'");
		for (std::sregex_iterator it(block.begin(), block.end(), entry), stop; it != stop; ++it) {
			out.insert((*it)[1].str() + " " + (*it)[2].str());
		}
		return out;
	}

	void TableTest()
	{
		const auto table = hs::control::api::DumpRoutes();
		TEST_ASSERT(table.is_array());
		TEST_ASSERT(table.size() > 40);
		bool health = false, ws = false, login = false, cs = false, webhook_set = false, webhook_clear = false;
		std::set<std::string> seen;
		for (const auto& r : table) {
			const auto key = r["method"].get<std::string>() + " " + r["path"].get<std::string>();
			TEST_ASSERT(seen.insert(key).second); // no route registered twice
			if (key == "GET health") {
				health = r["access"] == "open";
			}
			if (key == "GET ws") {
				ws = r["access"] == "open";
			}
			if (key == "POST auth/login") {
				login = r["access"] == "open";
			}
			if (key == "POST changesets/{id}/approve") {
				cs = r["access"] == "session" && r["permissions"].size() == 1 && r["permissions"][0] == "changes.approve";
			}
			if (key == "POST zones/{zone}/start") {
				TEST_ASSERT(r["access"] == "session");
				TEST_ASSERT(r["permissions"].size() == 1 && r["permissions"][0] == "cluster.manage");
			}
			if (key == "GET zones/control/status") {
				TEST_ASSERT(r["access"] == "session");
				TEST_ASSERT(r["permissions"].size() == 1 && r["permissions"][0] == "cluster.read");
			}
			if (key == "POST zones/control/stop") {
				TEST_ASSERT(r["access"] == "session");
				TEST_ASSERT(r["permissions"].size() == 1 && r["permissions"][0] == "cluster.manage");
			}
			if (key == "POST zones/control/restart") {
				TEST_ASSERT(r["access"] == "session");
				TEST_ASSERT(r["permissions"].size() == 1 && r["permissions"][0] == "cluster.manage");
			}
			if (key == "POST zones/control/keep") {
				TEST_ASSERT(r["access"] == "session");
				TEST_ASSERT(r["permissions"].size() == 1 && r["permissions"][0] == "cluster.manage");
			}
			if (key == "PUT configuration/crash-webhook") {
				webhook_set = r["access"] == "session" && r["permissions"] == nlohmann::json::array({"admins.manage", "logs.read"});
			}
			if (key == "DELETE configuration/crash-webhook") {
				webhook_clear = r["access"] == "session" && r["permissions"] == nlohmann::json::array({"admins.manage", "logs.read"});
			}
			if (key == "POST players/inventory/move") {
				TEST_ASSERT(r["access"] == "session");
				TEST_ASSERT(r["permissions"].size() == 1 && r["permissions"][0] == "live.actions.manage");
			}
			if (key == "POST players/inventory/remove") {
				TEST_ASSERT(r["access"] == "session");
				TEST_ASSERT(r["permissions"].size() == 1 && r["permissions"][0] == "live.actions.manage");
			}
			if (key == "POST players/inventory/item") {
				TEST_ASSERT(r["access"] == "session");
				TEST_ASSERT(r["permissions"].size() == 1 && r["permissions"][0] == "live.actions.manage");
			}
			if (key == "POST players/inventory/coin") {
				TEST_ASSERT(r["access"] == "session");
				TEST_ASSERT(r["permissions"].size() == 1 && r["permissions"][0] == "live.actions.manage");
			}
			if (key == "POST players/summon") {
				TEST_ASSERT(r["access"] == "session");
				TEST_ASSERT(r["permissions"].size() == 1 && r["permissions"][0] == "live.actions.manage");
			}
		}
		TEST_ASSERT(health);
		TEST_ASSERT(ws);
		TEST_ASSERT(login);
		TEST_ASSERT(cs);
		TEST_ASSERT(webhook_set);
		TEST_ASSERT(webhook_clear);
	}

	void CoverageTest()
	{
		bool       found = false;
		const auto gui   = GuiRoutes(found);
		TEST_ASSERT(found);
		const auto server = ServerRoutes();
		std::string missing, extra;
		for (const auto& r : server) {
			if (!gui.count(r)) {
				missing += " [" + r + "]";
			}
		}
		for (const auto& r : gui) {
			if (!server.count(r)) {
				extra += " [" + r + "]";
			}
		}
		if (!missing.empty()) {
			std::fprintf(stderr, "api-types.ts lacks:%s\n", missing.c_str());
		}
		if (!extra.empty()) {
			std::fprintf(stderr, "api-types.ts names routes hs-control lacks:%s\n", extra.c_str());
		}
		TEST_ASSERT(missing.empty());
		TEST_ASSERT(extra.empty());
	}
};
