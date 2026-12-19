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

// The test server's cutover to hs-node (slice D5-4b, docs/server/hot-patch-ops.md 6.7): the settings
// utils/node/cutover/cutover.json writes into hailstorm.json and eqemu_config.json, read back by the readers that use
// them (hs-node's node block, world's world.leader, hs-control's control block, a zone host's zone_host block,
// hs-control's cold-start plan), and hs-cutover's own shell tests (the cutover and the way back on a copy of the test
// server's files).

#include "common/hs_world_leader.h"
#include "common/json/json.h"
#include "common/json/json.hpp"
#include "cppunit/cpptest.h"
#include "hs-control/cluster.h"
#include "hs-control/cold_start.h"
#include "hs-control/control_config.h"
#include "hs-node/node_core.h"
#include "zone/zone_host.h"

#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <uv.h>
#else
#include <sys/wait.h>
#endif

#ifndef HS_SOURCE_DIR
#define HS_SOURCE_DIR "."
#endif

class HsCutoverTest : public Test::Suite {
public:
	HsCutoverTest()
	{
		TEST_ADD(HsCutoverTest::NodeBlock);
		TEST_ADD(HsCutoverTest::Processes);
		TEST_ADD(HsCutoverTest::WorldFence);
		TEST_ADD(HsCutoverTest::ControlAndHosts);
		TEST_ADD(HsCutoverTest::WorldPoolOffNodePool);
#ifndef _WIN32
		TEST_ADD(HsCutoverTest::ShellTests);
#endif
	}

private:
	static std::string Read(const std::string& rel)
	{
		std::ifstream     f(std::string(HS_SOURCE_DIR) + "/" + rel, std::ios::binary);
		std::stringstream ss;
		ss << f.rdbuf();
		return ss.str();
	}

	static nlohmann::json Template() { return nlohmann::json::parse(Read("utils/node/cutover/cutover.json")); }

	static nlohmann::json Substitute(nlohmann::json v)
	{
		if (v.is_string() && (v == "@SERVER_ADDRESS@" || v == "@LOCAL_ADDRESS@")) {
			return "10.9.8.7";
		}
		if (v.is_object() || v.is_array()) {
			for (auto& x : v) {
				x = Substitute(x);
			}
		}
		return v;
	}

	// The test server's hailstorm.json after the cutover (its keys before it: the fixture's)
	static nlohmann::json Applied(const char* file, const char* fixture)
	{
		auto out = nlohmann::json::parse(Read(std::string("utils/node/cutover/tests/fixture/") + fixture));
		const auto t = Template(); // kept: a range-for over Template()[file] would read a destroyed temporary
		for (const auto& s : t[file]) {
			nlohmann::json* at = &out; // by key: a pointer would make "1" (zone_host.hosts.1) an array index
			for (const auto& k : s["path"]) {
				if (!at->is_object()) {
					*at = nlohmann::json::object();
				}
				at = &(*at)[k.get<std::string>()];
			}
			*at = Substitute(s["value"]);
		}
		return out;
	}
	static nlohmann::json Hailstorm() { return Applied("hailstorm.json", "hailstorm.json"); }

	static Json::Value JsonCpp(const nlohmann::json& j)
	{
		Json::Value             v;
		Json::CharReaderBuilder b;
		std::string             errs;
		std::istringstream      in(j.dump());
		Json::parseFromStream(b, in, &v, &errs);
		return v;
	}

	static hs::node::NodeConfig Node(std::vector<std::string>& errors, std::vector<std::string>& warnings)
	{
		hs::node::NodeConfig c;
		hs::node::ParseNodeConfig(Hailstorm().dump(), c, errors, warnings);
		return c;
	}

	static const hs::node::ProcessSpec* Find(const hs::node::NodeConfig& c, const std::string& name)
	{
		for (const auto& p : c.processes) {
			if (p.name == name) {
				return &p;
			}
		}
		return nullptr;
	}

	// hs-node reads the node block without a problem: the pool 7000-7099 is 4 blocks of 25, one kept spare
	void NodeBlock()
	{
		std::vector<std::string> errors, warnings;
		const auto               c = Node(errors, warnings);
		for (const auto& e : errors) {
			std::printf("node error: %s\n", e.c_str());
		}
		for (const auto& w : warnings) {
			std::printf("node warning: %s\n", w.c_str());
		}
		TEST_ASSERT(errors.empty());
		TEST_ASSERT(warnings.empty());
		TEST_ASSERT_EQUALS(c.id, std::string("hst"));
		TEST_ASSERT(c.port_low == 7000 && c.port_high == 7099);
		TEST_ASSERT(c.block == 25 && c.spare_blocks == 1);
		TEST_ASSERT(c.crash_limit == 3 && c.crash_window_s == 300 && c.hang_kill_ms == 3000);
		TEST_ASSERT(c.control.size() == 1 && c.control[0] == "127.0.0.1:3011");

		hs::node::PortPool pool(c.port_low, c.port_high, c.block, c.spare_blocks);
		TEST_ASSERT_EQUALS(pool.Blocks(), 4);
		// both hosts get a block and leave two free, one of them the spare (a T host's or an isolation host's)
		const auto one = pool.Take("zonehost-1", false);
		const auto two = pool.Take("zonehost-2", false);
		TEST_ASSERT(one && one->low == 7000 && one->high == 7024);
		TEST_ASSERT(two && two->low == 7025 && two->high == 7049);
		TEST_ASSERT_EQUALS(pool.Free(), 2);
		TEST_ASSERT(pool.Take("iso", false).has_value());
		TEST_ASSERT(!pool.Take("t-host", false).has_value()); // the spare is kept
		TEST_ASSERT(pool.Take("t-host", true).has_value());
	}

	// login, world and its standby world-b, ucs, hs-control, two zone hosts, the isolation host (H5-7: not started with
	// the node) and Spire's UI; the hosts after world, with a block and the watchdog
	void Processes()
	{
		std::vector<std::string> errors, warnings;
		const auto               c = Node(errors, warnings);
		std::set<std::string>    names;
		for (const auto& p : c.processes) {
			names.insert(p.name);
			TEST_ASSERT_EQUALS(p.autostart, p.name != "zonehost-3"); // hs-control starts the isolation host
			TEST_ASSERT(p.restart == hs::node::RestartMode::Always);
			TEST_ASSERT(p.release.empty()); // the server's own bin/ (runtime/bin), as Spire's launcher ran it
		}
		TEST_ASSERT(names == (std::set<std::string>{"login", "world", "world-b", "ucs", "hs-control", "zonehost-1", "zonehost-2", "zonehost-3", "spire"}));
		// the standby world (D5-5): the same binary; its holder id gets "-world-b" from HS_NODE_NAME
		const auto* world_b = Find(c, "world-b");
		TEST_ASSERT(world_b && world_b->bin == "bin/world" && world_b->ready_tcp == "127.0.0.1:9001" && world_b->env.empty());
		TEST_ASSERT(world_b && hs::control::cold_start::IsWorld(hs::node::SpecJson(*world_b)));

		const auto* world = Find(c, "world");
		TEST_ASSERT(world && world->bin == "bin/world" && world->ready_tcp == "127.0.0.1:9001");
		// hs-control's cold-start plan finds world by its binary's name, and the hosts by their kind
		TEST_ASSERT(world && hs::control::cold_start::IsWorld(hs::node::SpecJson(*world)));
		for (const char* h : {"zonehost-1", "zonehost-2", "zonehost-3"}) {
			const auto* p = Find(c, h);
			TEST_ASSERT(p != nullptr);
			if (!p) {
				continue;
			}
			TEST_ASSERT_EQUALS(p->kind, std::string("zonehost"));
			TEST_ASSERT_EQUALS(p->ports, std::string("block"));
			TEST_ASSERT(p->watchdog);
			TEST_ASSERT(p->after == std::vector<std::string>{"world"});
			TEST_ASSERT_EQUALS(p->stop_timeout_s, 120);
			TEST_ASSERT(hs::control::cold_start::IsZone(hs::node::SpecJson(*p)));
			TEST_ASSERT(!hs::control::cold_start::IsWorld(hs::node::SpecJson(*p)));
			const auto args = hs::node::ExpandArgs(p->args, {{"ports", "7025-7049"}});
			TEST_ASSERT(args.size() == 4 && args[0] == "--host" && args[1] == std::string(h).substr(9) && args[3] == "7025-7049");
			// the zone host binary takes those arguments
			std::vector<std::string> argv{"zonehost"};
			argv.insert(argv.end(), args.begin(), args.end());
			std::vector<char*> cargv;
			for (auto& a : argv) {
				cargv.push_back(a.data());
			}
			cargv.push_back(nullptr);
			hs::zonehost::Options o;
			std::string           why;
			TEST_ASSERT(hs::zonehost::ParseOptions(static_cast<int>(argv.size()), cargv.data(), o, &why));
		}
		// hs-control listens on the container's address (published on the host's 127.0.0.1:3005, as before the
		// cutover): a shell finds it; the awk program's braces are not one of hs-node's placeholders
		const auto* control = Find(c, "hs-control");
		TEST_ASSERT(control && control->bin == "/bin/sh" && control->ready_tcp == "127.0.0.1:3011");
		if (control) {
			const auto args = hs::node::ExpandArgs(control->args, {{"name", "hs-control"}, {"server", "/server"}});
			TEST_ASSERT(args.size() == 2 && args[0] == "-c");
			TEST_ASSERT(args.size() == 2 && args[1] == "exec bin/hs-control --listen \"$(hostname -i | awk '{print $1}')\"");
		}
		const auto* spire = Find(c, "spire");
		TEST_ASSERT(spire && spire->bin == "spire" && spire->args == (std::vector<std::string>{"http:serve", "--port", "3000"}));
	}

	// world.leader.fence true, read without a warning
	void WorldFence()
	{
		std::vector<std::string> warnings;
		const auto               c = hs::world_leader::ParseConfig(JsonCpp(Hailstorm()["world"]["leader"]), warnings);
		TEST_ASSERT(c.fence);
		TEST_ASSERT(warnings.empty());
	}

	// hs-control's control block (its 3011 listener on loopback, the earlier keys kept), and both hosts' settings
	void ControlAndHosts()
	{
		const auto                  hs = Hailstorm();
		hs::control::ControlConfig  cc;
		hs::control::ConfigProblems problems;
		hs::control::ParseControlConfig(hs.dump(), cc, problems);
		TEST_ASSERT(problems.errors.empty());
		TEST_ASSERT(problems.warnings.empty());
		TEST_ASSERT_EQUALS(cc.host_port, 3011);
		TEST_ASSERT_EQUALS(cc.host_listen, std::string("127.0.0.1"));
		TEST_ASSERT(cc.allow_non_loopback_listen);
		TEST_ASSERT_EQUALS(cc.quests_git, std::string("quests-git"));
		TEST_ASSERT(hs::control::CheckListenAddress(cc.host_listen, cc.allow_non_loopback_listen).empty());

		const auto defaults = JsonCpp(hs["zone_host"]["defaults"]);
		const auto hosts    = JsonCpp(hs["zone_host"]["hosts"]);
		for (const char* h : {"1", "2", "3"}) {
			std::vector<std::string> problems_h;
			const auto               s = hs::zonehost::ParseSettings(defaults, hosts, h, &problems_h);
			TEST_ASSERT(problems_h.empty());
			TEST_ASSERT_EQUALS(s.control, std::string("127.0.0.1:3011"));
			TEST_ASSERT_EQUALS(s.address, std::string("10.9.8.7"));
			TEST_ASSERT_EQUALS(s.local_address, std::string("10.9.8.7"));
			TEST_ASSERT_EQUALS(s.machine, std::string("hst"));
			// H5-7: host 3 is the isolation host (one zone), the others ordinary
			TEST_ASSERT_EQUALS(s.isolation, std::string(h) == "3");
			if (s.isolation) {
				TEST_ASSERT_EQUALS(s.max_zones, 1u);
			}
		}
		// hs-control reads the same: one isolation entry, process zonehost-3
		const auto iso = hs::control::Cluster::IsolationEntries(hs.dump());
		TEST_ASSERT(iso.size() == 1 && iso[0].host == "3" && iso[0].process == "zonehost-3" && iso[0].machine == "hst");
		TEST_ASSERT(!hs["zone_host"].contains("boot_order"));
	}

	// eqemu_config.json: Spire's launcher off, no idle zones, and world's own pool (a zone started by hand) off
	// hs-node's 7000-7099
	void WorldPoolOffNodePool()
	{
		const auto cfg = Applied("eqemu_config.json", "eqemu_config.json");
		TEST_ASSERT(cfg["spire"]["launcher_start"] == false);
		TEST_ASSERT(cfg["web-admin"]["launcher"]["minZoneProcesses"] == 0);
		const int low  = std::stoi(cfg["server"]["zones"]["ports"]["low"].get<std::string>());
		const int high = std::stoi(cfg["server"]["zones"]["ports"]["high"].get<std::string>());
		std::vector<std::string> errors, warnings;
		const auto               c = Node(errors, warnings);
		TEST_ASSERT(low <= high);
		TEST_ASSERT(high < c.port_low || low > c.port_high);
	}

#ifndef _WIN32
	void ShellTests()
	{
		const std::string script = std::string(HS_SOURCE_DIR) + "/utils/node/cutover/tests/run_tests.sh";
		FILE*             p      = popen(("bash '" + script + "' 2>&1").c_str(), "r");
		TEST_ASSERT(p != nullptr);
		if (!p) {
			return;
		}
		std::string out;
		char        buf[512];
		while (fgets(buf, sizeof(buf), p)) {
			out += buf;
		}
		const int  rc = pclose(p);
		const bool ok = rc == 0;
		if (!ok) {
			std::printf("%s\n", out.c_str());
		}
		TEST_ASSERT(ok);
		TEST_ASSERT(out.find(" passed, 0 failed") != std::string::npos);
	}
#endif
};
