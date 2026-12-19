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

// The deploy plan (docs/server/hot-patch-ops.md 4.7 and 7.2 phase 1, slice D5-6a): every row of the compatibility
// table, the port blocks (a full pool refuses or sequences the patch; no T host above max_zones), one-way detection
// from the per-section majors, the canary and the host pairs, and the cluster picture hs-control builds from the node
// tables and world's zone list.

#include "hs-control/deploy_plan.h"
#include "hs-control/deploys.h"
#include "hs-control/node_links.h"

#include "common/hs_release.h"

#include "cppunit/cpptest.h"

#include <filesystem>
#include <fstream>
#include <random>
#include <string>

class DeployPlanTest : public Test::Suite {
public:
	DeployPlanTest()
	{
		TEST_ADD(DeployPlanTest::RowsTest);
		TEST_ADD(DeployPlanTest::ReleaseRowTest);
		TEST_ADD(DeployPlanTest::ServertalkTest);
		TEST_ADD(DeployPlanTest::ZoneStateTest);
		TEST_ADD(DeployPlanTest::ClientTest);
		TEST_ADD(DeployPlanTest::ContentLayoutTest);
		TEST_ADD(DeployPlanTest::DbTest);
		TEST_ADD(DeployPlanTest::PortsTest);
		TEST_ADD(DeployPlanTest::MaxZonesTest);
		TEST_ADD(DeployPlanTest::CanaryTest);
		TEST_ADD(DeployPlanTest::ZonesAndControlTest);
		TEST_ADD(DeployPlanTest::ClusterTest);
		TEST_ADD(DeployPlanTest::HelpersTest);
		TEST_ADD(DeployPlanTest::ReleaseFilesTest);
	}

	~DeployPlanTest() override
	{
		for (const auto& d : m_dirs) {
			std::error_code ec;
			std::filesystem::remove_all(d, ec);
		}
	}

private:
	using json = nlohmann::json;
	std::vector<std::filesystem::path> m_dirs;

	static constexpr const char* kR = "1111111111111111111111111111111111111111";
	static constexpr const char* kT = "2222222222222222222222222222222222222222";


	static json Manifest(const char* sha)
	{
		return json{
			{"format", 1}, {"sha", sha}, {"release", sha}, {"build_id", std::string(sha).substr(0, 12)}, {"dev", false},
			{"built_at", "2026-12-13T00:00:00Z"},
			{"servertalk", {{"version", 1}, {"min_peer", 1}}},
			{"zone_state", json::object()},
			{"content_build_hash", "00000000000000aa"},
			{"segment_format", 1},
			{"hailstone", {{"protocol", 1}, {"min_client", 1}, {"caps", 15}, {"server_caps", 4}}},
			{"db", {{"server", 9330}, {"bots", 9057}, {"custom_newest", 18}, {"custom_required_expand", 18}}},
			{"migrations", json::array()},
			{"migration_lint", {{"passed", true}, {"entries", 342}, {"findings", 0}, {"failing", 0}}},
			{"control_api", 1}, {"node_protocol", 1}, {"submodules", json::object()}, {"vcpkg", json::object()},
			{"binaries", json::object()},
		};
	}

	static hs::control::deploy::Zone Z(const char* name, int players, uint32_t instance = 0, int port = 0)
	{
		hs::control::deploy::Zone z;
		z.short_name = name;
		z.zone_id    = 1;
		z.instance   = instance;
		z.players    = players;
		z.port       = port;
		return z;
	}

	static hs::control::deploy::Host H(const char* name, const char* machine, const char* release,
		std::vector<hs::control::deploy::Zone> zones)
	{
		hs::control::deploy::Host h;
		h.name    = name;
		h.node    = machine;
		h.machine = machine;
		h.release = release;
		h.zones   = std::move(zones);
		return h;
	}

	// A healthy cluster: one machine, two R hosts, world and the DB read, nothing outside hosts.
	static hs::control::deploy::Live Healthy()
	{
		hs::control::deploy::Live l;
		l.machines.push_back(hs::control::deploy::Machine{"m1", 2, 1, 1});
		l.hosts.push_back(H("zonehost-1", "m1", kR, {Z("qeynos", 5), Z("befallen", 0), Z("gfaydark", 2)}));
		l.hosts.push_back(H("zonehost-2", "m1", kR, {Z("freporte", 9)}));
		l.caps_known = true;
		l.caps_held  = {{0, 3}, {1, 3}, {2, 3}};
		l.sessions   = 4;
		l.db_known   = true;
		l.db_server  = 9330;
		l.db_bots    = 9057;
		l.applied.high_water = 18;
		l.control_api   = 1;
		l.node_protocol = 1;
		return l;
	}

	static hs::control::deploy::Plan Make(const json& r, const json& t, const hs::control::deploy::Live& l,
		hs::control::deploy::Options o = {}, hs::control::deploy::Settings s = {})
	{
		return hs::control::deploy::MakePlan(r, t, l, o, s);
	}

	static std::string ResultOf(const hs::control::deploy::Plan& p, const std::string& check)
	{
		const auto* row = p.Find(check);
		return row ? hs::control::deploy::ResultName(row->result) : std::string("missing");
	}

	std::filesystem::path TempDir()
	{
		static std::mt19937_64 rng{std::random_device{}()};
		auto dir = std::filesystem::temp_directory_path() / fmt::format("hs_deploy_plan_test_{:x}", rng());
		std::filesystem::create_directories(dir);
		m_dirs.push_back(dir);
		return dir;
	}

	// Every row of 4.7 (and the plan's own: release, zones, canary), in order, all passing on a healthy cluster.
	void RowsTest()
	{
		const auto p = Make(Manifest(kR), Manifest(kT), Healthy());
		const std::vector<std::string> want = {"release", "servertalk", "zone_state_forward", "zone_state_back",
			"client_minimum", "client_caps", "content_layout", "db", "ports", "zones", "canary", "control"};
		TEST_ASSERT_EQUALS(want.size(), p.rows.size());
		for (size_t i = 0; i < want.size() && i < p.rows.size(); ++i) {
			TEST_ASSERT_EQUALS(want[i], p.rows[i].check);
			TEST_ASSERT_EQUALS(std::string("pass"), std::string(hs::control::deploy::ResultName(p.rows[i].result)));
		}
		TEST_ASSERT_EQUALS(std::string("ok"), p.verdict);
		TEST_ASSERT(p.Startable());
		TEST_ASSERT(p.refusals.empty());
		const auto j = p.Json();
		TEST_ASSERT_EQUALS(std::string(kR), j["from"].get<std::string>());
		TEST_ASSERT_EQUALS(std::string(kT), j["to"].get<std::string>());
		TEST_ASSERT(j["startable"].get<bool>());
		TEST_ASSERT_EQUALS(want.size(), j["rows"].size());
		TEST_ASSERT_EQUALS(2u, j["pairs"].size());
		TEST_ASSERT_EQUALS(15, j["caps_intersection"].get<int>());
		TEST_ASSERT(j["estimate"]["total_s"].get<int>() > 0);
	}

	void ReleaseRowTest()
	{
		auto p = Make(Manifest(kR), Manifest(kR), Healthy());
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "release"));
		TEST_ASSERT_EQUALS(std::string("refused"), p.verdict);
		TEST_ASSERT(!p.Startable());

		auto dev = Manifest(kT);
		dev["dev"]     = true;
		dev["release"] = std::string(kT) + "-dev-20261213t000000z";
		p              = Make(Manifest(kR), dev, Healthy());
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "release"));
		hs::control::deploy::Settings s;
		s.allow_dev = true;
		p           = Make(Manifest(kR), dev, Healthy(), {}, s);
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(p, "release"));
		// a dev release of the running commit is another release
		auto r_dev    = Manifest(kR);
		auto t_dev    = Manifest(kR);
		t_dev["dev"]  = true;
		t_dev["release"] = std::string(kR) + "-dev-20261213t000001z";
		auto live     = Healthy();
		p             = Make(r_dev, t_dev, live, {}, s);
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(p, "release"));
	}

	void ServertalkTest()
	{
		auto t = Manifest(kT);
		t["servertalk"] = {{"version", 2}, {"min_peer", 1}};
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(Manifest(kR), t, Healthy()), "servertalk"));
		t["servertalk"] = {{"version", 3}, {"min_peer", 2}}; // T no longer talks to R's 1
		auto p = Make(Manifest(kR), t, Healthy());
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "servertalk"));
		TEST_ASSERT_EQUALS(std::string("refused"), p.verdict);
		auto r = Manifest(kR);
		r["servertalk"] = {{"version", 3}, {"min_peer", 3}}; // R no longer talks to T's 1
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(Make(r, Manifest(kT), Healthy()), "servertalk"));
		auto bad = Manifest(kT);
		bad.erase("servertalk");
		TEST_ASSERT_EQUALS(std::string("unknown"), ResultOf(Make(Manifest(kR), bad, Healthy()), "servertalk"));
	}

	void ZoneStateTest()
	{
		auto sec = [](int write, json reads, bool droppable) {
			return json{{"write", write}, {"reads", reads}, {"droppable", droppable}};
		};
		auto r = Manifest(kR), t = Manifest(kT);
		r["zone_state"] = {{"npcs", sec(1, {1}, false)}, {"corpses", sec(1, {1}, false)}, {"fx", sec(1, {1}, true)}};
		// T reads both majors of npcs, writes 2: forward passes; back is one-way (R reads only 1)
		t["zone_state"] = {{"npcs", sec(2, {1, 2}, false)}, {"corpses", sec(1, {1}, false)}, {"fx", sec(1, {1}, true)}};
		auto p = Make(r, t, Healthy());
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(p, "zone_state_forward"));
		TEST_ASSERT_EQUALS(std::string("one_way"), ResultOf(p, "zone_state_back"));
		TEST_ASSERT_EQUALS(std::string("one_way"), p.verdict);
		TEST_ASSERT(p.one_way);
		TEST_ASSERT(!p.Startable());
		TEST_ASSERT(!p.refusals.empty()); // says to give one_way
		hs::control::deploy::Options o;
		o.one_way = true;
		p = Make(r, t, Healthy(), o);
		TEST_ASSERT_EQUALS(std::string("one_way"), p.verdict);
		TEST_ASSERT(p.Startable());
		TEST_ASSERT(p.refusals.empty());

		// a droppable section's major bump: passes, and it resets on a move back
		t["zone_state"] = {{"npcs", sec(1, {1}, false)}, {"corpses", sec(1, {1}, false)}, {"fx", sec(2, {1, 2}, true)}};
		p = Make(r, t, Healthy());
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(p, "zone_state_back"));
		TEST_ASSERT_EQUALS(std::string("ok"), p.verdict);
		TEST_ASSERT_EQUALS(1u, p.sections_reset.size());
		TEST_ASSERT_EQUALS(std::string("fx"), p.sections_reset[0]);

		// T cannot read R's major: refused (every move would be); a droppable section T lacks is dropped
		t["zone_state"] = {{"npcs", sec(2, {2}, false)}, {"corpses", sec(1, {1}, false)}};
		p = Make(r, t, Healthy());
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "zone_state_forward"));
		t["zone_state"] = {{"npcs", sec(1, {1}, false)}, {"corpses", sec(1, {1}, false)}};
		p = Make(r, t, Healthy());
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(p, "zone_state_forward"));
		TEST_ASSERT_EQUALS(std::string("[\"fx\"]"), p.Find("zone_state_forward")->data["dropped"].dump());
		// a non-droppable section T lacks: refused
		t["zone_state"] = {{"npcs", sec(1, {1}, false)}};
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(Make(r, t, Healthy()), "zone_state_forward"));
		// a new non-droppable section only T writes: R cannot read it back, so one-way
		t["zone_state"] = {{"npcs", sec(1, {1}, false)}, {"corpses", sec(1, {1}, false)}, {"fx", sec(1, {1}, true)},
			{"timers", sec(1, {1}, false)}};
		TEST_ASSERT_EQUALS(std::string("one_way"), ResultOf(Make(r, t, Healthy()), "zone_state_back"));
	}

	void ClientTest()
	{
		auto t = Manifest(kT);
		t["hailstone"]["min_client"] = 2;
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(Make(Manifest(kR), t, Healthy()), "client_minimum"));
		auto r = Manifest(kR);
		r["hailstone"]["min_client"] = 2;
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(r, Manifest(kT), Healthy()), "client_minimum"));

		// a cap bit live sessions hold that T lacks: refused, or drop_caps
		t = Manifest(kT);
		t["hailstone"]["caps"] = 7; // no bit 3
		auto live = Healthy();
		live.caps_held[3] = 2;
		auto p = Make(Manifest(kR), t, live);
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "client_caps"));
		TEST_ASSERT_EQUALS(7u, p.caps_intersection);
		TEST_ASSERT_EQUALS(2, p.Find("client_caps")->data["missing"][0]["players"].get<int>());
		hs::control::deploy::Options o;
		o.drop_caps = true;
		p = Make(Manifest(kR), t, live, o);
		TEST_ASSERT_EQUALS(std::string("drop_caps"), ResultOf(p, "client_caps"));
		TEST_ASSERT_EQUALS(std::string("ok"), p.verdict);
		// nobody holds it: passes
		live.caps_held[3] = 0;
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(Manifest(kR), t, live), "client_caps"));
		// world restarted: sessions it rebuilt from the zones' reports have unknown caps. T lacking a bit R offers
		// is then unknown (they may hold it), or drop_caps counts them as holding it; T keeping every R bit passes.
		live.caps_unknown = 2;
		p = Make(Manifest(kR), t, live);
		TEST_ASSERT_EQUALS(std::string("unknown"), ResultOf(p, "client_caps"));
		TEST_ASSERT_EQUALS(2, p.Find("client_caps")->data["unknown"].get<int>());
		TEST_ASSERT_EQUALS(std::string("refused"), p.verdict);
		TEST_ASSERT_EQUALS(std::string("drop_caps"), ResultOf(Make(Manifest(kR), t, live, o), "client_caps"));
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(Manifest(kR), Manifest(kT), live), "client_caps"));
		live.caps_unknown = 0;
		// world not asked: unknown, which stops a start
		live.caps_known = false;
		p = Make(Manifest(kR), t, live);
		TEST_ASSERT_EQUALS(std::string("unknown"), ResultOf(p, "client_caps"));
		TEST_ASSERT_EQUALS(std::string("refused"), p.verdict);

		// a rollback to a release before W5-4n (hot-patch-ops.md 7.6): the running release offers bit 4 (character
		// select only, HAILSTONE_CAPS_SELECT_ONLY) and the target lacks it. It never blocks: not when a world before
		// the fix still counts it in caps.held, and not for sessions whose caps world does not know.
		auto from = Manifest(kR);
		from["hailstone"]["caps"] = 31;
		auto to = Manifest(kT); // caps 15: no bit 4
		live = Healthy();
		live.caps_held[4] = 3;
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(from, to, live), "client_caps"));
		live.caps_unknown = 2;
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(from, to, live), "client_caps"));
		// a session bit the target lacks still refuses alongside it
		to["hailstone"]["caps"] = 7;
		live.caps_unknown = 0;
		live.caps_held[3] = 1;
		p = Make(from, to, live);
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "client_caps"));
		TEST_ASSERT_EQUALS(static_cast<size_t>(1), p.Find("client_caps")->data["missing"].size());
		TEST_ASSERT_EQUALS(3, p.Find("client_caps")->data["missing"][0]["bit"].get<int>());
	}

	void ContentLayoutTest()
	{
		auto t = Manifest(kT);
		t["content_build_hash"] = "00000000000000bb";
		auto p = Make(Manifest(kR), t, Healthy());
		TEST_ASSERT_EQUALS(std::string("held"), ResultOf(p, "content_layout"));
		TEST_ASSERT(p.publishes_held);
		TEST_ASSERT_EQUALS(std::string("ok"), p.verdict); // allowed: publishes wait
		t = Manifest(kT);
		t["segment_format"] = 2;
		TEST_ASSERT_EQUALS(std::string("held"), ResultOf(Make(Manifest(kR), t, Healthy()), "content_layout"));
		TEST_ASSERT(!Make(Manifest(kR), Manifest(kT), Healthy()).publishes_held);
	}

	void DbTest()
	{
		auto mig = [](const char* set, int v, const char* phase) { return json{{"set", set}, {"version", v}, {"phase", phase}}; };
		auto t   = Manifest(kT);
		t["db"]["custom_newest"]          = 21;
		t["db"]["custom_required_expand"] = 20;
		t["migrations"] = {mig("custom", 19, "expand"), mig("custom", 20, "expand"), mig("custom", 21, "contract")};
		auto p = Make(Manifest(kR), t, Healthy());
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(p, "db"));
		TEST_ASSERT_EQUALS(std::string("[19,20]"), p.migrations["expand"].dump());
		TEST_ASSERT_EQUALS(std::string("[21]"), p.migrations["contract"].dump());

		// an applied entry is not listed again; a data entry is listed
		auto live = Healthy();
		live.applied.rows[19] = hs::migrations::AppliedRow{MigrationPhase::Expand, false};
		t["migrations"] = {mig("custom", 19, "expand"), mig("custom", 20, "expand"), mig("custom", 21, "data")};
		p = Make(Manifest(kR), t, live);
		TEST_ASSERT_EQUALS(std::string("[20]"), p.migrations["expand"].dump());
		TEST_ASSERT_EQUALS(std::string("[21]"), p.migrations["data"].dump());

		// 4.7: T's new migrations passed the linter (hs-release's verdict in release.json), else refused; a dev
		// release above all (built from a worktree, never through CI). No verdict needed when T brings none.
		t["migrations"] = {mig("custom", 19, "expand"), mig("custom", 20, "expand")};
		t["dev"]        = true;
		hs::control::deploy::Settings dev;
		dev.allow_dev = true;
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(Manifest(kR), t, Healthy(), {}, dev), "db"));
		t.erase("migration_lint");
		p = Make(Manifest(kR), t, Healthy(), {}, dev);
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "db"));
		TEST_ASSERT(p.Find("db")->detail.find("no migration linter verdict") != std::string::npos);
		t["migration_lint"] = {{"passed", false}, {"failing", 2}};
		p = Make(Manifest(kR), t, Healthy(), {}, dev);
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "db"));
		TEST_ASSERT(p.Find("db")->detail.find("2 failing") != std::string::npos);
		t["migration_lint"] = {{"passed", nullptr}, {"error", "migration_lint.py or python3 missing"}};
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(Make(Manifest(kR), t, Healthy(), {}, dev), "db"));
		live = Healthy();
		live.applied.high_water = 20; // everything T lists is applied: nothing to lint
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(Manifest(kR), t, live, {}, dev), "db"));
		t = Manifest(kT);
		t["db"]["custom_newest"]          = 21;
		t["db"]["custom_required_expand"] = 20;

		// an offline custom entry: refused
		t["migrations"] = {mig("custom", 19, "expand"), mig("custom", 20, "offline")};
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(Make(Manifest(kR), t, Healthy()), "db"));
		// a required expand entry neither applied nor among T's (listed before T's parent, so known from R's
		// release.json or hs-control's own build): refused
		t["migrations"] = json::array({mig("custom", 19, "expand")});
		live = Healthy();
		live.custom_phases[20] = "expand";
		p = Make(Manifest(kR), t, live);
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "db"));
		TEST_ASSERT(p.Find("db")->detail.find("custom 20") != std::string::npos);
		auto r = Manifest(kR);
		r["migrations"] = json::array({mig("custom", 20, "expand")});
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(Make(r, t, Healthy()), "db"));
		// a version no release.json and no build lists is not an entry: not required
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(Manifest(kR), t, Healthy()), "db"));

		// boot needs only the expand (and unset) entries up to custom_required_expand (CheckBoot): a data entry
		// below it, not applied yet (data runs at commit), does not refuse; neither does an older stale data entry
		t["db"]["custom_newest"]          = 21;
		t["db"]["custom_required_expand"] = 21;
		t["migrations"] = {mig("custom", 20, "data"), mig("custom", 21, "expand")};
		live = Healthy();
		live.custom_phases[12] = "data";
		live.applied.rows[12]  = hs::migrations::AppliedRow{MigrationPhase::Data, true}; // stale
		p = Make(Manifest(kR), t, live);
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(p, "db"));
		TEST_ASSERT_EQUALS(std::string("[21]"), p.migrations["expand"].dump());
		TEST_ASSERT_EQUALS(std::string("[20]"), p.migrations["data"].dump());
		// an older expand entry hs-control's build knows, not applied: refused
		live.custom_phases[15] = "expand";
		live.applied.high_water = 14;
		p = Make(Manifest(kR), t, live);
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "db"));
		TEST_ASSERT(p.Find("db")->detail.find("custom 15") != std::string::npos);
		TEST_ASSERT(p.Find("db")->detail.find("custom 12") == std::string::npos);

		// upstream entries past the DB: offline unless reviewed and marked expand (owner answer 4.36)
		t = Manifest(kT);
		t["db"]["server"] = 9332;
		t["migrations"]   = {mig("server", 9331, "expand"), mig("server", 9332, "offline")};
		p = Make(Manifest(kR), t, Healthy());
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "db"));
		TEST_ASSERT(p.Find("db")->detail.find("server 9332") != std::string::npos);
		TEST_ASSERT(p.Find("db")->detail.find("server 9331") == std::string::npos);
		t["migrations"] = {mig("server", 9331, "expand"), mig("server", 9332, "expand")};
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(Manifest(kR), t, Healthy()), "db"));
		t["migrations"] = json::array(); // not listed at all (no parent release): refused too
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(Make(Manifest(kR), t, Healthy()), "db"));
		// the bots track counts only with bots on
		t = Manifest(kT);
		t["db"]["bots"] = 9058;
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(Manifest(kR), t, Healthy()), "db"));
		live = Healthy();
		live.bots_enabled = true;
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(Make(Manifest(kR), t, live), "db"));
		// the database not read: unknown
		live = Healthy();
		live.db_known = false;
		TEST_ASSERT_EQUALS(std::string("unknown"), ResultOf(Make(Manifest(kR), Manifest(kT), live), "db"));
	}

	// A full port pool refuses; too few blocks for parallel_pairs sequences the pairs.
	void PortsTest()
	{
		auto live = Healthy();
		live.machines[0].free_blocks = 0;
		auto p = Make(Manifest(kR), Manifest(kT), live);
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "ports"));
		TEST_ASSERT_EQUALS(std::string("refused"), p.verdict);

		// two pairs wanted at once, one block free: sequenced, one step each
		hs::control::deploy::Settings s;
		s.parallel_pairs             = 2;
		live.machines[0].free_blocks = 1;
		p = Make(Manifest(kR), Manifest(kT), live, {}, s);
		TEST_ASSERT_EQUALS(std::string("sequenced"), ResultOf(p, "ports"));
		TEST_ASSERT_EQUALS(std::string("ok"), p.verdict);
		TEST_ASSERT_EQUALS(2u, p.pairs.size());
		TEST_ASSERT_EQUALS(0, p.pairs[0].step);
		TEST_ASSERT_EQUALS(1, p.pairs[1].step);
		// two free: both at once
		live.machines[0].free_blocks = 2;
		p = Make(Manifest(kR), Manifest(kT), live, {}, s);
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(p, "ports"));
		TEST_ASSERT_EQUALS(0, p.pairs[1].step);
		// the default (one pair at a time) on one free block: plain pass, steps in order
		live.machines[0].free_blocks = 1;
		p = Make(Manifest(kR), Manifest(kT), live);
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(p, "ports"));
		TEST_ASSERT_EQUALS(1, p.pairs[1].step);
		TEST_ASSERT_EQUALS(std::string("zonehost-1-2222222"), p.pairs[0].t_host);

		// keep_r_hosts: no R host's block comes back before commit, so every T host needs its own block
		hs::control::deploy::Settings keep;
		keep.keep_r_hosts = true;
		live.machines[0].free_blocks = 1; // two R hosts, one block
		p = Make(Manifest(kR), Manifest(kT), live, {}, keep);
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "ports"));
		TEST_ASSERT(p.Find("ports")->detail.find("keep_r_hosts") != std::string::npos);
		live.machines[0].free_blocks = 2;
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(Manifest(kR), Manifest(kT), live, {}, keep), "ports"));
		keep.parallel_pairs = 2; // still enough with both pairs at once
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(Manifest(kR), Manifest(kT), live, {}, keep), "ports"));
		// three R hosts, one free block: the default passes (one pair at a time), keep_r_hosts refuses
		live.hosts.push_back(H("zonehost-3", "m1", kR, {Z("akanon", 1)}));
		live.machines[0].free_blocks = 1;
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(Manifest(kR), Manifest(kT), live), "ports"));
		keep.parallel_pairs = 1;
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(Make(Manifest(kR), Manifest(kT), live, {}, keep), "ports"));
		live.machines[0].free_blocks = 3;
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(Make(Manifest(kR), Manifest(kT), live, {}, keep), "ports"));

		// an R host on a machine without a connected supervisor
		live = Healthy();
		live.hosts.push_back(H("zonehost-9", "m9", kR, {Z("akanon", 0)}));
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(Make(Manifest(kR), Manifest(kT), live), "ports"));
		// a host of a third release
		live = Healthy();
		live.hosts.push_back(H("zonehost-3", "m1", "3333333333333333333333333333333333333333", {}));
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(Make(Manifest(kR), Manifest(kT), live), "ports"));
		// hosts already on T (a resumed deploy) are not paired again
		live = Healthy();
		live.hosts.push_back(H("zonehost-1-2222222", "m1", kT, {Z("akanon", 0)}));
		p = Make(Manifest(kR), Manifest(kT), live);
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(p, "ports"));
		TEST_ASSERT_EQUALS(2u, p.pairs.size());
		// no zone host at all (today's test server): nothing to pair
		live = Healthy();
		live.hosts.clear();
		p = Make(Manifest(kR), Manifest(kT), live);
		TEST_ASSERT_EQUALS(std::string("pass"), ResultOf(p, "ports"));
		TEST_ASSERT(p.pairs.empty());
		TEST_ASSERT(!p.canary);
	}

	// No T host ever gets more than max_zones: an R host above it is split over T hosts that need blocks at once.
	void MaxZonesTest()
	{
		hs::control::deploy::Settings s;
		s.max_zones = 2;
		auto live   = Healthy(); // zonehost-1 holds 3 zones
		live.machines[0].free_blocks = 2;
		auto p = Make(Manifest(kR), Manifest(kT), live, {}, s);
		TEST_ASSERT_EQUALS(std::string("sequenced"), ResultOf(p, "ports"));
		TEST_ASSERT_EQUALS(3u, p.pairs.size());
		for (const auto& pair : p.pairs) {
			TEST_ASSERT(static_cast<int>(pair.zones.size()) <= s.max_zones);
		}
		size_t moved = 0;
		for (const auto& pair : p.pairs) {
			moved += pair.zones.size();
		}
		TEST_ASSERT_EQUALS(4u, moved);
		// the split host's two T hosts share a step; the next pair comes after
		const auto* first = &p.pairs[0];
		const auto* second = &p.pairs[1];
		TEST_ASSERT_EQUALS(first->r_host, second->r_host);
		TEST_ASSERT_EQUALS(2, first->parts);
		TEST_ASSERT_EQUALS(first->step, second->step);
		TEST_ASSERT(p.pairs[2].step > first->step);
		TEST_ASSERT(first->t_host != second->t_host);
		// one free block cannot hold the split: refused
		live.machines[0].free_blocks = 1;
		p = Make(Manifest(kR), Manifest(kT), live, {}, s);
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "ports"));
		for (const auto& pair : p.pairs) {
			TEST_ASSERT(static_cast<int>(pair.zones.size()) <= s.max_zones);
		}
	}

	void CanaryTest()
	{
		// the quietest zone (befallen, 0 players) on zonehost-1; its pair first, the canary first in it
		auto p = Make(Manifest(kR), Manifest(kT), Healthy());
		TEST_ASSERT(p.canary.has_value());
		TEST_ASSERT_EQUALS(std::string("befallen"), p.canary->short_name);
		TEST_ASSERT_EQUALS(std::string("zonehost-1"), p.canary_host);
		TEST_ASSERT_EQUALS(std::string("zonehost-1"), p.pairs[0].r_host);
		TEST_ASSERT(p.pairs[0].canary);
		TEST_ASSERT_EQUALS(std::string("befallen"), p.pairs[0].zones[0].short_name);
		TEST_ASSERT_EQUALS(std::string("gfaydark"), p.pairs[0].zones[1].short_name);
		TEST_ASSERT_EQUALS(std::string("qeynos"), p.pairs[0].zones[2].short_name);

		// named: freporte on zonehost-2, whose pair then goes first
		hs::control::deploy::Options o;
		o.canary = "freporte";
		p = Make(Manifest(kR), Manifest(kT), Healthy(), o);
		TEST_ASSERT_EQUALS(std::string("freporte"), p.canary->short_name);
		TEST_ASSERT_EQUALS(std::string("zonehost-2"), p.pairs[0].r_host);
		// a named zone that no R host holds
		o.canary = "nowhere";
		p = Make(Manifest(kR), Manifest(kT), Healthy(), o);
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "canary"));
		// an instance by short_name:instance; a booting zone is never picked by itself
		auto live = Healthy();
		live.hosts[1].zones.push_back(Z("freporte", 0, 7));
		live.hosts[0].zones[1].booting = true;
		o.canary = "freporte:7";
		p = Make(Manifest(kR), Manifest(kT), live, o);
		TEST_ASSERT_EQUALS(7u, p.canary->instance);
		p = Make(Manifest(kR), Manifest(kT), live);
		TEST_ASSERT_EQUALS(std::string("freporte:7"), p.canary->Key());
	}

	void ZonesAndControlTest()
	{
		auto live = Healthy();
		live.loose.push_back(Z("nexus", 1));
		auto p = Make(Manifest(kR), Manifest(kT), live);
		TEST_ASSERT_EQUALS(std::string("refused"), ResultOf(p, "zones"));
		hs::control::deploy::Options o;
		o.cold_ok = true;
		p = Make(Manifest(kR), Manifest(kT), live, o);
		TEST_ASSERT_EQUALS(std::string("cold"), ResultOf(p, "zones"));
		TEST_ASSERT_EQUALS(1u, p.cold.size());
		TEST_ASSERT_EQUALS(std::string("ok"), p.verdict);

		auto t = Manifest(kT);
		t["control_api"] = 2;
		p = Make(Manifest(kR), t, Healthy());
		TEST_ASSERT_EQUALS(std::string("control_first"), ResultOf(p, "control"));
		TEST_ASSERT(p.control_first);
		TEST_ASSERT_EQUALS(std::string("ok"), p.verdict);
		live = Healthy();
		live.machines[0].node_protocol = 0; // a supervisor of another node protocol
		TEST_ASSERT_EQUALS(std::string("control_first"), ResultOf(Make(Manifest(kR), Manifest(kT), live), "control"));
	}

	// The picture hs-control builds: GET processes' nodes and world's zone list.
	void ClusterTest()
	{
		const json processes = {{"nodes", json::array({
			{{"node", "m1-control"}, {"connected", true}, {"node_protocol", 1},
			 {"port_pool", {{"free", 2}, {"spare", 1}}},
			 {"processes", json::array({
				{{"name", "world"}, {"kind", ""}, {"release", kR}, {"state", "running"}, {"ports", nullptr}},
				{{"name", "zonehost-1"}, {"kind", "zonehost"}, {"release", kR}, {"state", "running"}, {"ports", "7000-7024"}},
				{{"name", "old-host"}, {"kind", "zonehost"}, {"release", kT}, {"state", "stopped"}, {"ports", nullptr}},
				{{"name", "zonehost-2"}, {"kind", "zonehost"}, {"release", kR}, {"state", "running"}, {"ports", "7025-7049"}},
			 })}},
			{{"node", "gone"}, {"connected", false}, {"processes", json::array({
				{{"name", "zonehost-9"}, {"kind", "zonehost"}, {"release", kT}, {"state", "running"}, {"ports", "7050-7074"}},
			})}},
		})}};
		const json zones = json::array({
			{{"short_name", "qeynos"}, {"zone_id", 1}, {"instance", 0}, {"players", 3}, {"port", 7001}, {"booting", false}},
			{{"short_name", "freporte"}, {"zone_id", 9}, {"instance", 0}, {"players", 0}, {"port", 7030}, {"booting", true}},
			{{"short_name", "nexus"}, {"zone_id", 152}, {"instance", 0}, {"players", 0}, {"port", 7501}, {"booting", false}},
			{{"short_name", ""}, {"zone_id", 0}, {"instance", 0}, {"players", 0}, {"port", 7502}, {"booting", false}},
		});
		hs::control::deploy::Live live;
		hs::control::deploy::AddCluster(live, processes, zones);
		TEST_ASSERT_EQUALS(1u, live.machines.size());
		TEST_ASSERT_EQUALS(std::string("m1-control"), live.machines[0].name);
		TEST_ASSERT_EQUALS(2, live.machines[0].free_blocks);
		TEST_ASSERT_EQUALS(2u, live.hosts.size());
		TEST_ASSERT_EQUALS(1u, live.hosts[0].zones.size());
		TEST_ASSERT_EQUALS(std::string("qeynos"), live.hosts[0].zones[0].short_name);
		TEST_ASSERT_EQUALS(1u, live.hosts[1].zones.size());
		TEST_ASSERT(live.hosts[1].zones[0].booting);
		TEST_ASSERT_EQUALS(1u, live.loose.size()); // nexus; the idle zone server is left out
		TEST_ASSERT_EQUALS(std::string("nexus"), live.loose[0].short_name);

		const auto running = hs::control::deploy::RunningReleases(processes, "");
		TEST_ASSERT_EQUALS(1u, running.size()); // the disconnected node's release is not counted
		TEST_ASSERT_EQUALS(std::string(kR), running[0]);
		TEST_ASSERT_EQUALS(2u, hs::control::deploy::RunningReleases(processes, kT).size());

		// Free blocks are those now, not at the node's hello: metrics and exits carry the pool, and blocks the
		// process table shows leased are never counted free even when the pool is older.
		using NodeLinks = hs::control::NodeLinks;
		NodeLinks::Node node;
		node.id = "m1";
		auto blocks = json::array();
		for (int i = 0; i < 4; ++i) {
			blocks.push_back(json{{"low", 7000 + 25 * i}, {"high", 7024 + 25 * i}, {"owner", ""}});
		}
		NodeLinks::ApplyHello(node, json{{"node_protocol", 1}, {"port_pool", {{"free", 4}, {"spare", 1}, {"blocks", blocks}}},
			{"processes", json::array()}}, 1);
		const json table = json::array({
			{{"name", "zonehost-1"}, {"kind", "zonehost"}, {"state", "running"}, {"ports", "7000-7024"}},
			{{"name", "zonehost-2"}, {"kind", "zonehost"}, {"state", "running"}, {"ports", "7025-7049"}},
			{{"name", "isolation"}, {"kind", "zonehost"}, {"state", "running"}, {"ports", "7050-7074"}},
		});
		NodeLinks::ApplyMetrics(node, json{{"processes", table}}, 2); // an older node: no pool in metrics
		auto pick = [](const NodeLinks::Node& n) {
			hs::control::deploy::Live l;
			hs::control::deploy::AddCluster(l, json{{"nodes", json::array({NodeLinks::NodeJson(n)})}}, json::array());
			return l.machines.at(0).free_blocks;
		};
		TEST_ASSERT_EQUALS(1, pick(node)); // 4 blocks, 3 leased in the table
		auto pool = json{{"free", 1}, {"spare", 1}, {"blocks", blocks}};
		NodeLinks::ApplyMetrics(node, json{{"processes", table}, {"port_pool", pool}}, 3);
		TEST_ASSERT_EQUALS(1, node.port_pool.value("free", 0));
		TEST_ASSERT_EQUALS(1, pick(node));
		// wave 15: a release staged after the hello comes with the metrics; metrics without the list keep the last one
		TEST_ASSERT(node.releases.empty());
		NodeLinks::ApplyMetrics(node, json{{"processes", table}, {"releases", json::array({"0123456789abcdef0123456789abcdef01234567"})}}, 4);
		TEST_ASSERT_EQUALS(static_cast<size_t>(1), node.releases.size());
		NodeLinks::ApplyMetrics(node, json{{"processes", table}}, 5);
		TEST_ASSERT_EQUALS(static_cast<size_t>(1), node.releases.size());
		// an exit gives its block back: the pool it carries is kept, the exit list does not keep it
		pool["free"] = 2;
		NodeLinks::ApplyExit(node, json{{"name", "isolation"}, {"state", "stopped"}, {"port_pool", pool}});
		TEST_ASSERT_EQUALS(2, node.port_pool.value("free", 0));
		TEST_ASSERT(!node.exits.front().contains("port_pool"));
		TEST_ASSERT(node.processes[2]["ports"].is_null());
		TEST_ASSERT_EQUALS(2, pick(node));
	}

	void HelpersTest()
	{
		namespace dp = hs::control::deploy;
		auto a = Manifest(kR), b = Manifest(kT);
		b["hailstone"]["caps"] = 5;
		TEST_ASSERT_EQUALS(5u, dp::CapsIntersection({a, b}));
		TEST_ASSERT_EQUALS(15u, dp::CapsIntersection({a}));
		TEST_ASSERT_EQUALS(0u, dp::CapsIntersection({}));

		const std::vector<std::string> names = {kR, kT, std::string(kT) + "-dev-20261213t000000z"};
		std::string error;
		TEST_ASSERT_EQUALS(std::string(kR), dp::ResolveRelease(names, "1111111", error).value_or(""));
		TEST_ASSERT(!dp::ResolveRelease(names, "2222222", error)); // the release and its dev build
		TEST_ASSERT(error.find("2 releases") != std::string::npos);
		TEST_ASSERT_EQUALS(names[2], dp::ResolveRelease(names, names[2], error).value_or(""));
		TEST_ASSERT_EQUALS(std::string(kT), dp::ResolveRelease(names, kT, error).value_or(""));
		TEST_ASSERT(!dp::ResolveRelease(names, "111", error));
		TEST_ASSERT(!dp::ResolveRelease(names, "3333333", error));

		TEST_ASSERT_EQUALS(std::string("zonehost-1-2222222"), dp::THostName("zonehost-1", kT, 1, 1));
		TEST_ASSERT_EQUALS(std::string("zonehost-1-2222222-2"), dp::THostName("zonehost-1", kT, 2, 3));
		TEST_ASSERT(dp::THostName(std::string(80, 'x'), kT, 1, 1).size() <= 64);

		std::vector<std::string> problems;
		auto s = dp::ParseSettings(json{{"deploy", {{"canary_minutes", 3}, {"parallel_pairs", 2}, {"allow_dev", true},
			{"parallel_moves", "x"}}}, {"zone_host", {{"defaults", {{"max_zones", 12}}}}}}, &problems);
		TEST_ASSERT_EQUALS(3, s.canary_minutes);
		TEST_ASSERT_EQUALS(2, s.parallel_pairs);
		TEST_ASSERT_EQUALS(2, s.parallel_moves); // kept
		TEST_ASSERT(s.allow_dev);
		TEST_ASSERT_EQUALS(12, s.max_zones);
		TEST_ASSERT_EQUALS(1u, problems.size());
		s = dp::ParseSettings(json{{"deploy", {{"parallel_pairs", 0}}}}, &problems);
		TEST_ASSERT_EQUALS(1, s.parallel_pairs);
	}

	// Release folders: names, release.json read and checked, current and previous-release.
	void ReleaseFilesTest()
	{
		namespace dp = hs::control::deploy;
		namespace fs = std::filesystem;
		const auto server = TempDir();
		const auto rel    = server / "releases";
		fs::create_directories(rel / kR);
		fs::create_directories(rel / kT);
		fs::create_directories(rel / "not-a-release");
		fs::create_directories(rel / (std::string(kT) + ".partial"));
		{
			std::ofstream(rel / kR / "release.json") << Manifest(kR).dump();
			auto bad = Manifest(kT);
			bad.erase("db");
			std::ofstream(rel / kT / "release.json") << bad.dump();
		}
		const auto names = dp::ReleaseNames(rel);
		TEST_ASSERT_EQUALS(2u, names.size());
		std::string error;
		auto m = dp::ReadManifest(rel, kR, error);
		TEST_ASSERT(m.has_value());
		TEST_ASSERT_EQUALS(std::string(kR), (*m)["release"].get<std::string>());
		TEST_ASSERT(!dp::ReadManifest(rel, kT, error));
		TEST_ASSERT(!error.empty());

		TEST_ASSERT_EQUALS(std::string(), dp::CommittedRelease(server));
		std::error_code ec;
		fs::create_directory_symlink(fs::path("releases") / kR, server / "current", ec);
		TEST_ASSERT(!ec);
		TEST_ASSERT_EQUALS(std::string(kR), dp::CommittedRelease(server));
		fs::create_directories(server / "state");
		std::ofstream(server / "state" / "previous-release") << "releases/" << kT << "\n";
		TEST_ASSERT_EQUALS(std::string(kT), dp::RollbackRelease(server));
	}
};
