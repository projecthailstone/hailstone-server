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

// Placement (docs/server/zone-hosts.md 6.3, 6.4; slice H5-7; common/hs_placement.h and hs-control/cluster.h):
// weights and busy zones, the primary and backup choices (caps honoured, a backup never the primary and on another
// machine when there is one, busy zones spread), the rebalancer's advice and its windows, isolation (an isolation host
// never takes a second zone or a backup role), counted crashes, the recompute, the push to world and its boot hints,
// the drain's warnings and deadline, the SQL and migrations 35/36 (runtime schema on a split server), and hs-control's
// Cluster with stand-in I/O (drain, undrain, isolate with and without a configured isolation host, clear, the idle
// isolation host stopped, crash-loop failed, GET cluster's body).

#include "common/database/database_update.h"
#include "common/database/db_roles.h"
#include "common/hs_control_protocol.h"
#include "common/hs_host_protocol.h"
#include "common/hs_placement.h"
#include "common/hs_zone_copy.h"
#include "common/json/json.hpp"
#include "common/version.h"
#include "cppunit/cpptest.h"
#include "hs-control/cluster.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

extern std::vector<ManifestEntry> manifest_entries_custom;

class PlacementTest : public Test::Suite {
public:
	PlacementTest()
	{
		TEST_ADD(PlacementTest::WeightTest);
		TEST_ADD(PlacementTest::HostsFromTest);
		TEST_ADD(PlacementTest::PrimaryTest);
		TEST_ADD(PlacementTest::BackupTest);
		TEST_ADD(PlacementTest::IsolationHostTest);
		TEST_ADD(PlacementTest::RebalanceTest);
		TEST_ADD(PlacementTest::RecomputeTest);
		TEST_ADD(PlacementTest::CountedZoneTest);
		TEST_ADD(PlacementTest::PushTest);
		TEST_ADD(PlacementTest::DrainStepTest);
		TEST_ADD(PlacementTest::SqlTest);
		TEST_ADD(PlacementTest::MigrationTest);
		TEST_ADD(PlacementTest::IsolationEntriesTest);
		TEST_ADD(PlacementTest::ClusterRecomputeTest);
		TEST_ADD(PlacementTest::ClusterDrainTest);
		TEST_ADD(PlacementTest::ClusterIsolateTest);
		TEST_ADD(PlacementTest::ClusterStartIsolationTest);
		TEST_ADD(PlacementTest::ClusterIdleIsolationTest);
		TEST_ADD(PlacementTest::ClusterPendingStopTest);
		TEST_ADD(PlacementTest::ClusterKeepIsolationUpTest);
		TEST_ADD(PlacementTest::ClusterStoppingIsolationTest);
		TEST_ADD(PlacementTest::SerialLaneTest);
	}

	~PlacementTest() override { hs::db::Configure("", ""); }

private:
	using json = nlohmann::json;

	static hs::placement::ZoneLoad Zone(const std::string& zone, uint32_t id, double weight = 1.0, bool busy = false,
	                                    uint32_t instance = 0)
	{
		hs::placement::ZoneLoad z;
		z.zone        = zone;
		z.zone_id     = id;
		z.instance_id = instance;
		z.weight      = weight;
		z.busy        = busy;
		return z;
	}

	static hs::placement::HostView Host(const std::string& name, const std::string& machine,
	                                    std::vector<hs::placement::ZoneLoad> zones = {}, uint32_t max_zones = 20,
	                                    uint32_t max_busy = 2)
	{
		hs::placement::HostView h;
		h.name           = name;
		h.machine        = machine;
		h.connected      = true;
		h.accepting      = true;
		h.max_zones      = max_zones;
		h.max_busy_zones = max_busy;
		h.zones          = std::move(zones);
		return h;
	}

	static hs::placement::HostView Iso(const std::string& name, const std::string& machine,
	                                   std::vector<hs::placement::ZoneLoad> zones = {})
	{
		auto h      = Host(name, machine, std::move(zones), 1, 1);
		h.isolation = true;
		return h;
	}

	static std::string Escape(const std::string& s)
	{
		std::string out;
		for (char c : s) {
			if (c == '\'') {
				out += '\\';
			}
			out += c;
		}
		return out;
	}

	void WeightTest()
	{
		using namespace hs::placement;
		TEST_ASSERT(std::fabs(ZoneWeight(0, 0, 0) - 1.0) < 1e-9);
		// 1 + 30/10 + 400/200 + 10/5 = 8
		TEST_ASSERT(std::fabs(ZoneWeight(30, 400, 10) - 8.0) < 1e-9);
		TEST_ASSERT(!IsBusy(39, 19.9));
		TEST_ASSERT(IsBusy(40, 0));
		TEST_ASSERT(IsBusy(0, 20));
		TEST_ASSERT_EQUALS(ZoneText("qeynos2", 0), std::string("qeynos2"));
		TEST_ASSERT_EQUALS(ZoneText("qeynos2", 5), std::string("qeynos2@5"));
		TEST_ASSERT_EQUALS(ZoneKey(2, 0), std::string("2@0"));

		// the 5-minute average
		WeightAverager w;
		TEST_ASSERT(std::fabs(w.Average("1@0", 1000, 3.0) - 3.0) < 1e-9); // none: the fallback
		w.Add("1@0", 1000, 1.0);
		w.Add("1@0", 1100, 5.0);
		TEST_ASSERT(std::fabs(w.Average("1@0", 1100) - 3.0) < 1e-9);
		w.Add("1@0", 1350, 5.0); // the sample at 1000 is out of the window
		TEST_ASSERT(std::fabs(w.Average("1@0", 1350) - 5.0) < 1e-9);
		TEST_ASSERT(std::fabs(w.Average("1@0", 2000, 7.0) - 7.0) < 1e-9);
		w.Forget("1@0");
		TEST_ASSERT_EQUALS(w.Size(), 0u);

		HostView h = Host("1", "m", {Zone("a", 1, 2.0, true), Zone("b", 2, 1.5)}, 3, 2);
		TEST_ASSERT(std::fabs(h.Load() - 3.5) < 1e-9);
		TEST_ASSERT_EQUALS(h.BusyZones(), 1u);
		TEST_ASSERT_EQUALS(h.FreeSlots(), 1u);
		TEST_ASSERT(h.Usable());
		h.accepting = false;
		TEST_ASSERT(!h.Usable());
	}

	void HostsFromTest()
	{
		// HostLinks' JSON with world's zone list: players come from world, npcs and tick from metrics
		const json hosts = json::array({
			json{{"host", "2"}, {"machine", "m73"}, {"connected", true}, {"accepting", false}, {"max_zones", 20},
			     {"max_busy_zones", 2}, {"zones", json::array({json{{"zone", "qeynos"}, {"zone_id", 1}},
			                                                   json{{"zone", "qeynos2"}, {"zone_id", 2}, {"static", true}}})},
			     {"metrics", json{{"zones", json::array({json{{"zone", "qeynos"}, {"instance_id", 0}, {"npcs", 200},
			                                                  {"tick_ms", json{{"p95", 5.0}}}}})}}}},
			json{{"host", "1"}, {"machine", "m72"}, {"connected", true}, {"isolation", true}, {"max_zones", 1}},
			json{{"machine", "x"}}, // no name: skipped
		});
		const json world = json::array({json{{"zone_id", 1}, {"short_name", "qeynos"}, {"instance", 0}, {"players", 40}}});
		const auto v     = hs::placement::HostsFrom(hosts, world);
		TEST_ASSERT_EQUALS(v.size(), 2u);
		TEST_ASSERT_EQUALS(v[0].name, std::string("1")); // sorted by name
		TEST_ASSERT(v[0].isolation);
		TEST_ASSERT(!v[0].Usable());
		const auto& h = v[1];
		TEST_ASSERT(!h.accepting);
		TEST_ASSERT_EQUALS(h.zones.size(), 2u);
		TEST_ASSERT_EQUALS(h.zones[0].players, 40u);
		TEST_ASSERT_EQUALS(h.zones[0].npcs, 200u);
		// 1 + 4 + 1 + 1 = 7, busy at 40 players
		TEST_ASSERT(std::fabs(h.zones[0].weight - 7.0) < 1e-9);
		TEST_ASSERT(h.zones[0].busy);
		TEST_ASSERT(h.zones[1].is_static);
		TEST_ASSERT(!h.zones[1].busy);
		TEST_ASSERT(hs::placement::HostsFrom(json::object(), json()).empty());
	}

	void PrimaryTest()
	{
		using namespace hs::placement;
		std::vector<HostView> hosts{
			Host("1", "m", {Zone("a", 1, 3.0)}),
			Host("2", "m", {Zone("b", 2, 1.0)}),
			Iso("3", "m"), // never a primary for a new zone
		};
		TEST_ASSERT_EQUALS(ChoosePrimary(hosts, false)->name, std::string("2"));
		// caps: a full host is skipped
		hosts[1].max_zones = 1;
		TEST_ASSERT_EQUALS(ChoosePrimary(hosts, false)->name, std::string("1"));
		hosts[1].max_zones = 20;
		// busy zones spread: a host at its busy cap takes no busy zone
		hosts[1].zones.push_back(Zone("c", 3, 1.0, true));
		hosts[1].zones.push_back(Zone("d", 4, 1.0, true));
		TEST_ASSERT_EQUALS(ChoosePrimary(hosts, true)->name, std::string("1"));
		hosts[0].zones.push_back(Zone("e", 5, 1.0, true));
		hosts[0].zones.push_back(Zone("f", 6, 1.0, true));
		TEST_ASSERT(ChoosePrimary(hosts, true) == nullptr);
		// a draining or disconnected host is never chosen
		hosts[0].accepting = false;
		hosts[1].connected = false;
		TEST_ASSERT(ChoosePrimary(hosts, false) == nullptr);
		// ties: the most free slots, then the name
		std::vector<HostView> even{Host("b", "m", {}, 10), Host("a", "m", {}, 10), Host("c", "m", {}, 12)};
		TEST_ASSERT_EQUALS(ChoosePrimary(even, false)->name, std::string("c"));
		even[2].max_zones = 10;
		TEST_ASSERT_EQUALS(ChoosePrimary(even, false)->name, std::string("a"));

		// ten zones placed one by one on two equal hosts end 5/5
		std::vector<HostView> two{Host("1", "m"), Host("2", "m")};
		for (uint32_t i = 1; i <= 10; ++i) {
			auto* p = const_cast<HostView*>(ChoosePrimary(two, false));
			p->zones.push_back(Zone("z", i));
		}
		TEST_ASSERT_EQUALS(two[0].zones.size(), 5u);
		TEST_ASSERT_EQUALS(two[1].zones.size(), 5u);
	}

	void BackupTest()
	{
		using namespace hs::placement;
		std::vector<HostView> hosts{
			Host("1", "m73", {Zone("a", 1, 1.0)}),
			Host("2", "m73"),
			Host("3", "m72", {Zone("b", 2, 5.0)}),
			Iso("4", "m72"),
		};
		// never the primary; another machine first, even when busier; never an isolation host
		TEST_ASSERT_EQUALS(ChooseBackup(hosts, "1")->name, std::string("3"));
		TEST_ASSERT_EQUALS(ChooseBackup(hosts, "3")->name, std::string("2"));
		hosts[2].connected = false;
		TEST_ASSERT_EQUALS(ChooseBackup(hosts, "1")->name, std::string("2")); // the same machine when no other
		hosts[1].accepting = false;
		TEST_ASSERT(ChooseBackup(hosts, "1") == nullptr);
	}

	void IsolationHostTest()
	{
		using namespace hs::placement;
		std::vector<HostView> hosts{Host("1", "m73"), Iso("8", "m73"), Iso("9", "m72")};
		std::vector<Placement> rows;
		// prefers the backup's machine, else the name
		TEST_ASSERT_EQUALS(ChooseIsolationHost(hosts, rows, "1@0", "m72")->name, std::string("9"));
		TEST_ASSERT_EQUALS(ChooseIsolationHost(hosts, rows, "1@0", "")->name, std::string("8"));
		// one named by another isolated zone is taken; one that runs another zone is not free
		Placement other;
		other.zone_id  = 2;
		other.primary  = "9";
		other.isolated = true;
		rows.push_back(other);
		TEST_ASSERT_EQUALS(ChooseIsolationHost(hosts, rows, "1@0", "m72")->name, std::string("8"));
		hosts[1].zones.push_back(Zone("c", 3));
		TEST_ASSERT(ChooseIsolationHost(hosts, rows, "1@0", "") == nullptr);
		// the zone itself running there is fine, and a host already named for the zone is kept
		hosts[1].zones[0] = Zone("a", 1);
		TEST_ASSERT_EQUALS(ChooseIsolationHost(hosts, rows, "1@0", "")->name, std::string("8"));
		Placement mine;
		mine.zone_id  = 1;
		mine.primary  = "8";
		mine.isolated = true;
		rows.push_back(mine);
		TEST_ASSERT_EQUALS(ChooseIsolationHost(hosts, rows, "1@0", "m72")->name, std::string("8"));
		// an isolation host is never a primary for another zone nor a backup
		TEST_ASSERT_EQUALS(ChoosePrimary(hosts, false)->name, std::string("1"));
		TEST_ASSERT(ChooseBackup(hosts, "1") == nullptr);
	}

	void RebalanceTest()
	{
		using namespace hs::placement;
		const int64_t now = 100000;
		// even: nothing
		std::vector<HostView> hosts{Host("1", "m", {Zone("a", 1, 2.0), Zone("b", 2, 2.0)}),
		                            Host("2", "m", {Zone("c", 3, 2.0), Zone("d", 4, 2.0)})};
		auto m = Rebalance(hosts, {}, {}, now);
		TEST_ASSERT(!m.any);
		TEST_ASSERT(m.note.empty());

		// host 1 at 9 with the mean at 5 (over 1.5 x): the lightest zone that brings it down without the target over
		hosts = {Host("1", "m", {Zone("a", 1, 1.0), Zone("b", 2, 3.0), Zone("e", 5, 5.0)}), Host("2", "m", {Zone("c", 3, 1.0)}),
		         Host("3", "m")};
		// loads 9, 1, 0: mean 3.33, 1.5 x = 5
		m = Rebalance(hosts, {}, {}, now);
		TEST_ASSERT(m.any);
		TEST_ASSERT_EQUALS(m.from, std::string("1"));
		TEST_ASSERT_EQUALS(m.to, std::string("3"));
		TEST_ASSERT_EQUALS(m.zone_id, 1u);
		TEST_ASSERT_EQUALS(m.reason, std::string("load"));
		const auto j = MoveAdviceJson(m);
		TEST_ASSERT_EQUALS(j["move"]["to"].get<std::string>(), std::string("3"));

		// a pinned zone never moves; a zone moved in the last 10 minutes neither
		std::vector<Placement> rows(2);
		rows[0].zone_id = 1;
		rows[0].pinned  = true;
		rows[1].zone_id  = 2;
		rows[1].moved_at = now - 60;
		m = Rebalance(hosts, rows, {}, now);
		TEST_ASSERT(m.any);
		TEST_ASSERT_EQUALS(m.zone_id, 5u);
		rows[1].moved_at = now - kZoneMoveGapS;
		m = Rebalance(hosts, rows, {}, now);
		TEST_ASSERT_EQUALS(m.zone_id, 2u);

		// at most one move per host per 5 minutes (source or target)
		m = Rebalance(hosts, {}, {{"1", now - 100}}, now);
		TEST_ASSERT(!m.any);
		TEST_ASSERT(m.note.find("last 5 minutes") != std::string::npos);
		m = Rebalance(hosts, {}, {{"3", now - 100}}, now);
		TEST_ASSERT(m.any);
		TEST_ASSERT_EQUALS(m.to, std::string("2"));
		m = Rebalance(hosts, {}, {{"1", now - kHostMoveGapS}}, now);
		TEST_ASSERT(m.any);

		// a cap: more zones than max_zones (a host's cap lowered) moves one even when the load is even
		hosts = {Host("1", "m", {Zone("a", 1, 1.0), Zone("b", 2, 1.0)}, 1), Host("2", "m", {Zone("c", 3, 1.0), Zone("d", 4, 1.0)})};
		m     = Rebalance(hosts, {}, {}, now);
		TEST_ASSERT(m.any);
		TEST_ASSERT_EQUALS(m.reason, std::string("cap"));
		TEST_ASSERT_EQUALS(m.from, std::string("1"));
		// too many busy zones: a busy one goes only where a busy slot is free
		hosts = {Host("1", "m", {Zone("a", 1, 2.0, true), Zone("b", 2, 2.0, true), Zone("c", 3, 2.0, true)}),
		         Host("2", "m", {Zone("d", 4, 2.0, true), Zone("e", 5, 2.0, true)}), Host("3", "m", {Zone("f", 6, 4.0)})};
		m = Rebalance(hosts, {}, {}, now);
		TEST_ASSERT(m.any);
		TEST_ASSERT_EQUALS(m.to, std::string("3"));
		// no target: advice says why
		hosts[2].zones.push_back(Zone("g", 7, 1.0, true));
		hosts[2].zones.push_back(Zone("h", 8, 1.0, true));
		m = Rebalance(hosts, {}, {}, now);
		TEST_ASSERT(!m.any);
		TEST_ASSERT(m.note.find("no other host") != std::string::npos);
		// isolation hosts are left out; a lone usable host has nothing to compare to
		hosts = {Host("1", "m", {Zone("a", 1, 9.0)}), Iso("9", "m")};
		TEST_ASSERT(!Rebalance(hosts, {}, {}, now).any);
		TEST_ASSERT(MoveAdviceJson(Rebalance(hosts, {}, {}, now))["move"].is_null());
	}

	void RecomputeTest()
	{
		using namespace hs::placement;
		std::vector<HostView> hosts{Host("1", "m73", {Zone("qeynos", 1, 2.0), Zone("qeynos2", 2)}), Host("2", "m73"),
		                            Host("3", "m72")};
		hosts[0].zones[1].is_static = true;
		std::map<std::string, Placement> rows;
		auto out = Recompute(hosts, rows, 500);
		TEST_ASSERT(out.changed);
		TEST_ASSERT_EQUALS(out.upsert.size(), 2u);
		TEST_ASSERT_EQUALS(rows.size(), 2u);
		auto& q = rows["1@0"];
		TEST_ASSERT_EQUALS(q.primary, std::string("1"));
		TEST_ASSERT_EQUALS(q.backup, std::string("3")); // another machine
		TEST_ASSERT_EQUALS(q.zone, std::string("qeynos"));
		TEST_ASSERT(std::fabs(q.weight - 2.0) < 1e-9);
		TEST_ASSERT(!q.pinned);
		TEST_ASSERT(rows["2@0"].is_static);
		TEST_ASSERT(rows["2@0"].pinned); // a static zone is pinned in the placement table
		// nothing new: nothing written
		out = Recompute(hosts, rows, 510);
		TEST_ASSERT(!out.changed);
		// the backup is kept while it is good: another machine host joining with less load does not move it
		hosts.push_back(Host("4", "m71"));
		out = Recompute(hosts, rows, 520);
		TEST_ASSERT_EQUALS(rows["1@0"].backup, std::string("3"));
		// it goes when its host goes
		hosts[2].connected = false;
		out = Recompute(hosts, rows, 530);
		TEST_ASSERT_EQUALS(rows["1@0"].backup, std::string("4"));
		// the zones stop: the dynamic row goes, the static one stays (it boots on its primary again)
		hosts[0].zones.clear();
		out = Recompute(hosts, rows, 540);
		TEST_ASSERT_EQUALS(out.remove.size(), 1u);
		TEST_ASSERT_EQUALS(out.remove[0].zone_id, 1u);
		TEST_ASSERT_EQUALS(rows.size(), 1u);
		TEST_ASSERT(rows.count("2@0"));
		// an isolated zone running on an ordinary host keeps the isolation host as primary
		Placement iso;
		iso.zone_id  = 7;
		iso.zone     = "befallen";
		iso.primary  = "9";
		iso.isolated = true;
		rows["7@0"]  = iso;
		hosts[1].zones.push_back(Zone("befallen", 7));
		Recompute(hosts, rows, 550);
		TEST_ASSERT_EQUALS(rows["7@0"].primary, std::string("9"));
		hosts[1].zones.clear();
		Recompute(hosts, rows, 560);
		TEST_ASSERT(rows.count("7@0")); // isolated: kept when stopped
		// on the isolation host: primary is it, and no isolation host is ever a backup
		hosts.push_back(Iso("9", "m72", {Zone("befallen", 7)}));
		Recompute(hosts, rows, 570);
		TEST_ASSERT_EQUALS(rows["7@0"].primary, std::string("9"));
		TEST_ASSERT(rows["7@0"].backup != "9");
		for (const auto& [k, r] : rows) {
			TEST_ASSERT(r.backup != "9");
		}
		// cleared while it runs on the isolation host (a static zone): it names no primary, so it boots by the usual
		// choice next time, never on the isolation host
		rows["7@0"].isolated  = false;
		rows["7@0"].is_static = true;
		Recompute(hosts, rows, 575);
		TEST_ASSERT(rows["7@0"].primary.empty());
		TEST_ASSERT(HintFor(Push{{rows["7@0"]}, {}, {}, 0}, 7, 0).preferred.empty());
		// a zone with no id yet is left alone
		hosts[1].zones.push_back(Zone("unknown", 0));
		const auto before = rows.size();
		Recompute(hosts, rows, 580);
		TEST_ASSERT_EQUALS(rows.size(), before);
		// a zone first seen dynamic (its row made while it booted) that turns static is pinned too (wave 14 live run)
		hosts[1].zones.push_back(Zone("nro", 34));
		Recompute(hosts, rows, 590);
		TEST_ASSERT(!rows["34@0"].pinned);
		hosts[1].zones.back().is_static = true;
		out = Recompute(hosts, rows, 600);
		TEST_ASSERT(out.changed);
		TEST_ASSERT(rows["34@0"].is_static);
		TEST_ASSERT(rows["34@0"].pinned);
		// a row written static and not pinned (an older build) is pinned while its zone runs static
		rows["34@0"].pinned = false;
		out = Recompute(hosts, rows, 610);
		TEST_ASSERT(out.changed);
		TEST_ASSERT(rows["34@0"].pinned);
	}

	void CountedZoneTest()
	{
		using hs::placement::CountedZone;
		const auto rec = [](const std::string& reason) {
			return json{{"zone", "qeynos2"}, {"instance", 0}, {"reason", reason}}.dump();
		};
		TEST_ASSERT_EQUALS(CountedZone(json{{"status", 134}, {"breadcrumb", rec("SIGSEGV")}}), std::string("qeynos2"));
		TEST_ASSERT_EQUALS(CountedZone(json{{"status", 134}, {"breadcrumb", rec("watchdog:db")}}), std::string());
		TEST_ASSERT_EQUALS(CountedZone(json{{"status", 75}, {"breadcrumb", rec("x")}}), std::string());
		TEST_ASSERT_EQUALS(CountedZone(json{{"status", 76}, {"breadcrumb", rec("x")}}), std::string());
		TEST_ASSERT_EQUALS(CountedZone(json{{"reason", "fenced"}, {"breadcrumb", rec("x")}}), std::string());
		TEST_ASSERT_EQUALS(CountedZone(json{{"reason", "stop"}, {"breadcrumb", rec("x")}}), std::string());
		TEST_ASSERT_EQUALS(CountedZone(json{{"status", 134}}), std::string()); // no zone named
		TEST_ASSERT_EQUALS(CountedZone(json{{"status", 134}, {"tick_page", json{{"stuck", json{{"zone", "mirb"}, {"instance", 3}}}}}}),
		                   std::string("mirb@3"));
	}

	void PushTest()
	{
		using namespace hs::placement;
		Push p;
		p.at = 77;
		Placement a;
		a.zone_id  = 1;
		a.zone     = "qeynos";
		a.primary  = "9";
		a.isolated = true;
		Placement b;
		b.zone_id   = 2;
		b.zone      = "qeynos2";
		b.primary   = "1";
		b.is_static = true;
		Placement c;
		c.zone_id = 3;
		c.primary = "2";
		Placement d;
		d.zone_id     = 4;
		d.instance_id = 5;
		d.primary     = "2";
		d.pinned      = true;
		p.zones           = {a, b, c, d};
		p.isolation_hosts = {"9"};
		p.draining        = {"2"};
		const auto j = PushJson(p);
		TEST_ASSERT_EQUALS(j["op"].get<std::string>(), std::string("placement"));
		Push back;
		std::string error;
		TEST_ASSERT(ParsePush(j, back, error));
		TEST_ASSERT_EQUALS(back.zones.size(), 4u);
		TEST_ASSERT(back.zones[0] == a);
		TEST_ASSERT((back.isolation_hosts) == std::vector<std::string>{"9"});
		TEST_ASSERT((back.draining) == std::vector<std::string>{"2"});
		TEST_ASSERT_EQUALS(back.at, 77);
		// hints: isolated only there; static or pinned preferred; else world's own choice
		auto h = HintFor(back, 1, 0);
		TEST_ASSERT_EQUALS(h.preferred, std::string("9"));
		TEST_ASSERT(h.only);
		h = HintFor(back, 2, 0);
		TEST_ASSERT_EQUALS(h.preferred, std::string("1"));
		TEST_ASSERT(!h.only);
		TEST_ASSERT(HintFor(back, 3, 0).preferred.empty());
		TEST_ASSERT_EQUALS(HintFor(back, 4, 5).preferred, std::string("2"));
		TEST_ASSERT(HintFor(back, 4, 0).preferred.empty());
		TEST_ASSERT(HintFor(back, 99, 0).preferred.empty());
		// refusals
		TEST_ASSERT(!ParsePush(json::array(), back, error));
		TEST_ASSERT(!ParsePush(json{{"zones", json::array({json{{"zone_id", 0}}})}}, back, error));
		TEST_ASSERT(!ParsePush(json{{"isolation_hosts", json::array({1})}}, back, error));
		TEST_ASSERT(!ParsePush(json{{"draining", "x"}}, back, error));
		TEST_ASSERT(ParsePush(json::object(), back, error));
		TEST_ASSERT(back.zones.empty());
	}

	void DrainStepTest()
	{
		using namespace hs::placement;
		uint32_t warned = 0;
		bool     done   = false;
		uint32_t left   = 0;
		// no deadline: nothing
		TEST_ASSERT(NextDrainStep(0, 1000, warned, done, left) == DrainStep::None);
		const uint64_t deadline = 900'000;
		TEST_ASSERT(NextDrainStep(deadline, 0, warned, done, left) == DrainStep::None);
		TEST_ASSERT_EQUALS(left, 900u);
		TEST_ASSERT(NextDrainStep(deadline, 600'000, warned, done, left) == DrainStep::Warn); // 300 s left
		TEST_ASSERT_EQUALS(left, 300u);
		TEST_ASSERT(NextDrainStep(deadline, 601'000, warned, done, left) == DrainStep::None);
		TEST_ASSERT(NextDrainStep(deadline, 840'500, warned, done, left) == DrainStep::Warn); // 59.5 s left
		TEST_ASSERT_EQUALS(left, 60u);
		TEST_ASSERT(NextDrainStep(deadline, 899'999, warned, done, left) == DrainStep::None);
		TEST_ASSERT(NextDrainStep(deadline, 900'000, warned, done, left) == DrainStep::Deadline);
		TEST_ASSERT(done);
		TEST_ASSERT(NextDrainStep(deadline, 990'000, warned, done, left) == DrainStep::None); // once
		// a short drain: both points crossed at once, one warning
		warned = 0;
		done   = false;
		TEST_ASSERT(NextDrainStep(30'000, 0, warned, done, left) == DrainStep::Warn);
		TEST_ASSERT(NextDrainStep(30'000, 1'000, warned, done, left) == DrainStep::None);
		// the text
		TEST_ASSERT(DrainWarning(300).find("5 minutes") != std::string::npos);
		TEST_ASSERT(DrainWarning(60).find("1 minute") != std::string::npos);
		TEST_ASSERT(DrainWarning(30).find("30 seconds") != std::string::npos);
		TEST_ASSERT(DrainWarning(900).find("15 minutes") != std::string::npos);
	}

	void SqlTest()
	{
		using namespace hs::placement;
		HostRow r = HostRowFromHello(json{{"host", "2"}, {"machine", "hst"}, {"address", "1.2.3.4"}, {"ports", json{{"low", 7025}, {"high", 7049}}},
		                                  {"resume_port", 7025}, {"build", "b1"}, {"pid", 42}, {"max_zones", 20},
		                                  {"max_busy_zones", 2}, {"accepting", false}, {"drain_left_s", 100},
		                                  {"isolation", false}, {"node", "hst"}, {"process", "zonehost-2"}},
		                             1000);
		TEST_ASSERT_EQUALS(r.name, std::string("2"));
		TEST_ASSERT_EQUALS(r.port_low, 7025u);
		TEST_ASSERT_EQUALS(r.state, std::string("draining"));
		TEST_ASSERT_EQUALS(r.drain_deadline, 1100);
		TEST_ASSERT_EQUALS(r.process, std::string("zonehost-2"));
		TEST_ASSERT_EQUALS(r.started_at, 1000); // a bare hello: now
		TEST_ASSERT_EQUALS(HostRowFromHello(json{{"host", "2"}, {"since", 400}}, 1000).started_at, 400); // the link's hello time
		TEST_ASSERT_EQUALS(HostRowFromHello(json{{"host", "2"}, {"since", 400}}, 1000).last_seen, 1000);
		const auto up = UpsertHostSql(r, Escape);
		TEST_ASSERT(up.rfind("INSERT INTO `hs_zone_hosts` (", 0) == 0);
		TEST_ASSERT(up.find("FROM_UNIXTIME(1100)") != std::string::npos);
		TEST_ASSERT(up.find("'zonehost-2'") != std::string::npos);
		TEST_ASSERT(up.find("ON DUPLICATE KEY UPDATE") != std::string::npos);
		r.name = "o'brien";
		TEST_ASSERT(UpsertHostSql(r, Escape).find("'o\\'brien'") != std::string::npos);
		const auto st = HostStateSql("2", state::kDown, 1234, 1000, Escape);
		TEST_ASSERT(st.find("`drain_deadline` = NULL") != std::string::npos);
		TEST_ASSERT(HostStateSql("2", state::kDraining, 1234, 1000, Escape).find("FROM_UNIXTIME(1234)") != std::string::npos);

		Placement p;
		p.zone_id     = 2;
		p.instance_id = 0;
		p.zone        = "qeynos2";
		p.primary     = "1";
		p.backup      = "2";
		p.is_static   = true;
		p.pinned      = true;
		p.weight      = 1.25;
		p.updated_at  = 1000;
		const auto ins = UpsertPlacementSql(p, Escape);
		TEST_ASSERT(ins.rfind("INSERT INTO `hs_zone_placement` (", 0) == 0);
		TEST_ASSERT(ins.find("1.250") != std::string::npos);
		TEST_ASSERT(ins.find("'qeynos2'") != std::string::npos);
		TEST_ASSERT_EQUALS(DeletePlacementSql(2, 5), std::string("DELETE FROM `hs_zone_placement` WHERE `zone_id` = 2 AND `instance_id` = 5"));
		// a row read back (the SELECT's column order)
		const auto back = PlacementFromRow({"2", "0", "qeynos2", "1", "2", "1", "1", "1.25", "0", "0", "1000"});
		TEST_ASSERT(back == p);
		TEST_ASSERT_EQUALS(back.updated_at, 1000);
		TEST_ASSERT_EQUALS(PlacementFromRow({"x"}).zone_id, 0u); // junk reads as nothing

		// a split server: every statement goes to the runtime schema
		hs::db::Configure("peq_runtime", "peq_logs");
		std::string out;
		TEST_ASSERT(hs::db::QualifyTables(ins, out));
		TEST_ASSERT(out.rfind("INSERT INTO `peq_runtime`.`hs_zone_placement` (", 0) == 0);
		TEST_ASSERT(hs::db::QualifyTables(up, out));
		TEST_ASSERT(out.rfind("INSERT INTO `peq_runtime`.`hs_zone_hosts` (", 0) == 0);
		TEST_ASSERT(hs::db::QualifyTables(kSelectPlacementSql, out));
		TEST_ASSERT(out.find("FROM `peq_runtime`.`hs_zone_placement`") != std::string::npos);
		TEST_ASSERT(hs::db::QualifyTables(DeletePlacementSql(1, 0), out));
		TEST_ASSERT(out.find("`peq_runtime`.`hs_zone_placement`") != std::string::npos);
		hs::db::Configure("", "");
	}

	void MigrationTest()
	{
		TEST_ASSERT(hs::db::TableRole("hs_zone_hosts") == hs::db::Role::Runtime);
		TEST_ASSERT(hs::db::TableRole("hs_zone_placement") == hs::db::Role::Runtime);
		const ManifestEntry* hosts = nullptr;
		const ManifestEntry* place = nullptr;
		int                  top   = 0;
		for (const auto& e : manifest_entries_custom) {
			top = std::max(top, e.version);
			if (e.description.find("hs_zone_hosts") != std::string::npos) {
				hosts = &e;
			}
			if (e.description.find("hs_zone_placement") != std::string::npos) {
				place = &e;
			}
		}
		TEST_ASSERT(hosts != nullptr && place != nullptr);
		if (!hosts || !place) {
			return;
		}
		TEST_ASSERT_EQUALS(top, CUSTOM_BINARY_DATABASE_VERSION);
		TEST_ASSERT_EQUALS(place->version, hosts->version + 1);
		for (const auto* e : {hosts, place}) {
			TEST_ASSERT(e->phase == MigrationPhase::Expand);
			TEST_ASSERT(!e->content_schema_update);
			TEST_ASSERT_EQUALS(e->condition, std::string("empty"));
		}
		for (const char* col : {"`name`", "`machine`", "`max_zones`", "`max_busy_zones`", "`state`", "`isolation`",
		                        "`drain_deadline`", "`resume_port`"}) {
			TEST_ASSERT(hosts->sql.find(col) != std::string::npos);
		}
		for (const char* col : {"`zone_id`", "`instance_id`", "`primary_host`", "`backup_host`", "`pinned`", "`static`",
		                        "`weight`", "`moved_at`", "`isolated`"}) {
			TEST_ASSERT(place->sql.find(col) != std::string::npos);
		}
		hs::db::Configure("peq_runtime", "peq_logs");
		std::string out;
		TEST_ASSERT(hs::db::QualifyTables(hosts->check, out));
		TEST_ASSERT_EQUALS(out, std::string("SHOW CREATE TABLE `peq_runtime`.`hs_zone_hosts`"));
		TEST_ASSERT(hs::db::QualifyTables(hosts->sql, out));
		TEST_ASSERT(out.find("CREATE TABLE IF NOT EXISTS `peq_runtime`.`hs_zone_hosts`") != std::string::npos);
		TEST_ASSERT(hs::db::QualifyTables(place->check, out));
		TEST_ASSERT_EQUALS(out, std::string("SHOW CREATE TABLE `peq_runtime`.`hs_zone_placement`"));
		TEST_ASSERT(hs::db::QualifyTables(place->sql, out));
		TEST_ASSERT(out.find("CREATE TABLE IF NOT EXISTS `peq_runtime`.`hs_zone_placement`") != std::string::npos);
		hs::db::Configure("", "");
	}

	void IsolationEntriesTest()
	{
		using hs::control::Cluster;
		const auto e = Cluster::IsolationEntries(R"({"zone_host": {"hosts": {
			"1": {"machine": "hst"}, "3": {"machine": "hst", "isolation": true}, "4": {"isolation": "yes"}}}})");
		TEST_ASSERT_EQUALS(e.size(), 1u);
		TEST_ASSERT_EQUALS(e[0].host, std::string("3"));
		TEST_ASSERT_EQUALS(e[0].process, std::string("zonehost-3"));
		TEST_ASSERT_EQUALS(e[0].machine, std::string("hst"));
		TEST_ASSERT(Cluster::IsolationEntries("not json").empty());
		TEST_ASSERT(Cluster::IsolationEntries("{}").empty());
	}

	// --- hs-control's Cluster with stand-in I/O ---

	struct HostCall {
		std::string            host;
		std::string            op;
		json                   body;
		hs::control::Cluster::Done done;
	};

	struct Rig {
		json                                   hosts = json::array();
		json                                   world_zones = json::array();
		std::vector<HostCall>                  calls;
		std::vector<json>                      pushes;
		std::vector<std::string>               sql;
		std::vector<json>                      published;
		std::vector<std::string>               started;
		std::vector<std::string>               stopped;
		std::vector<std::string>               logs;
		std::vector<hs::placement::Placement>  stored;
		hs::control::Cluster                   cluster;

		explicit Rig(std::vector<hs::control::Cluster::IsolationEntry> iso = {})
			: cluster(Io(), std::move(iso))
		{
		}

		hs::control::Cluster::Io Io()
		{
			hs::control::Cluster::Io io;
			io.host = [this](const std::string& h, const std::string& op, json body, hs::control::Cluster::Done done, uint64_t) {
				calls.push_back(HostCall{h, op, std::move(body), std::move(done)});
			};
			io.hosts       = [this] { return hosts; };
			io.world_zones = [this] { return world_zones; };
			io.world       = [this](json body, hs::control::Cluster::Done) { pushes.push_back(std::move(body)); };
			io.db          = [this](std::vector<hs::control::Cluster::Sql> s) {
				for (const auto& f : s) {
					sql.push_back(f([](const std::string& x) { return x; }));
				}
			};
			io.load = [this](std::function<void(std::vector<hs::placement::Placement>, bool)> done) { done(stored, true); };
			io.publish       = [this](const json& e) { published.push_back(e); };
			io.start_process = [this](const std::string& p, std::function<void(bool, const std::string&)> done) {
				started.push_back(p);
				done(true, "");
			};
			io.stop_host = [this](const std::string& h, std::function<void(bool, const std::string&)> done) {
				stopped.push_back(h);
				done(true, "");
			};
			io.log = [this](bool, const std::string& l) { logs.push_back(l); };
			return io;
		}

		void AddHost(const std::string& name, const std::string& machine, json zones = json::array(), bool isolation = false)
		{
			hosts.push_back(json{{"host", name}, {"machine", machine}, {"connected", true}, {"accepting", true},
			                     {"isolation", isolation}, {"max_zones", isolation ? 1 : 20}, {"max_busy_zones", 2},
			                     {"process", "zonehost-" + name}, {"zones", std::move(zones)}});
		}

		static json Z(const std::string& zone, uint32_t id, bool is_static = false)
		{
			json z{{"zone", zone}, {"zone_id", id}, {"instance_id", 0}, {"state", "running"}};
			if (is_static) {
				z["static"] = true;
			}
			return z;
		}

		bool SqlHas(const std::string& part) const
		{
			for (const auto& s : sql) {
				if (s.find(part) != std::string::npos) {
					return true;
				}
			}
			return false;
		}

		static hs::control::Cluster::Result Ok()
		{
			hs::control::Cluster::Result r;
			r.answered = true;
			r.status   = hs::control::protocol::Status::Ok;
			r.body     = json::object();
			return r;
		}
	};

	void ClusterRecomputeTest()
	{
		Rig r;
		hs::placement::Placement old; // a static zone's row from the last run: kept even though it is not running
		old.zone_id   = 2;
		old.zone      = "qeynos2";
		old.primary   = "1";
		old.is_static = true;
		old.pinned    = true;
		hs::placement::Placement gone; // a dynamic one: removed
		gone.zone_id = 9;
		gone.primary = "1";
		r.stored     = {old, gone};
		r.AddHost("1", "hst", json::array({Rig::Z("qeynos", 1)}));
		r.AddHost("2", "hst");
		r.cluster.Load(1000);
		TEST_ASSERT(r.cluster.Loaded());
		TEST_ASSERT_EQUALS(r.cluster.Rows().size(), 2u);
		TEST_ASSERT(r.cluster.Rows().count("2@0"));
		TEST_ASSERT(r.cluster.Rows().count("1@0"));
		TEST_ASSERT_EQUALS(r.cluster.Rows().at("1@0").backup, std::string("2"));
		TEST_ASSERT(r.SqlHas("DELETE FROM `hs_zone_placement` WHERE `zone_id` = 9"));
		TEST_ASSERT(!r.pushes.empty());
		hs::placement::Push p;
		std::string         error;
		TEST_ASSERT(hs::placement::ParsePush(r.pushes.back(), p, error));
		TEST_ASSERT_EQUALS(p.zones.size(), 2u);

		// the first tick writes the host rows and pushes; world's hello gets one at once
		const auto pushes = r.pushes.size();
		r.hosts[0]["since"] = 900; // the hello's time on the link: started_at keeps it through the 60 s rewrite
		r.cluster.Tick(1005);
		TEST_ASSERT(r.SqlHas("INSERT INTO `hs_zone_hosts`"));
		TEST_ASSERT(r.SqlHas("FROM_UNIXTIME(900)"));
		TEST_ASSERT(r.pushes.size() > pushes);
		const auto again = r.pushes.size();
		r.cluster.OnWorldHello();
		TEST_ASSERT_EQUALS(r.pushes.size(), again + 1);
		// a lost host: its row down
		r.cluster.OnHostEvent(json{{"op", "host.lost"}, {"host", "2"}}, 1010);
		TEST_ASSERT(r.SqlHas("SET `state` = 'down'"));
		// hs-node's crash-loop stop: failed
		r.cluster.OnProcExit(json{{"crash_loop", true}}, "2", 1020);
		TEST_ASSERT(r.SqlHas("SET `state` = 'failed'"));
		const auto before = r.sql.size();
		r.cluster.OnProcExit(json{{"crash_loop", false}}, "1", 1020); // an ordinary exit: hs-node restarts it
		TEST_ASSERT_EQUALS(r.sql.size(), before);

		// GET cluster's body
		const auto j = r.cluster.Json(1030);
		TEST_ASSERT(j["loaded"].get<bool>());
		TEST_ASSERT_EQUALS(j["hosts"].size(), 2u);
		TEST_ASSERT_EQUALS(j["placement"].size(), 2u);
		TEST_ASSERT(j.contains("rebalance"));
		TEST_ASSERT(j.contains("rules"));
		// a resolve by process name
		TEST_ASSERT_EQUALS(r.cluster.ResolveHost("zonehost-1"), std::string("1"));
		TEST_ASSERT_EQUALS(r.cluster.ResolveHost("1"), std::string("1"));
		TEST_ASSERT_EQUALS(r.cluster.ResolveHost("nosuch"), std::string());
	}

	void ClusterDrainTest()
	{
		Rig r;
		r.AddHost("1", "hst", json::array({Rig::Z("qeynos", 1)}));
		r.AddHost("2", "hst");
		r.cluster.Load(1000);
		hs::control::Cluster::Answer got;
		bool                         answered = false;
		const auto                   reply    = [&](hs::control::Cluster::Answer a) {
			got      = std::move(a);
			answered = true;
		};
		r.cluster.Drain("nosuch", 0, 1000, reply);
		TEST_ASSERT(answered);
		TEST_ASSERT_EQUALS(got.status, 404);

		// by its process name, with a deadline: host.drain {deadline_s} to that host
		answered = false;
		r.cluster.Drain("zonehost-1", 120, 1000, reply);
		TEST_ASSERT(!answered);
		TEST_ASSERT_EQUALS(r.calls.size(), 1u);
		TEST_ASSERT_EQUALS(r.calls[0].host, std::string("1"));
		TEST_ASSERT_EQUALS(r.calls[0].op, std::string(hs::hosts::op::kHostDrain));
		TEST_ASSERT_EQUALS(r.calls[0].body["deadline_s"].get<int>(), 120);
		r.calls[0].done(Rig::Ok());
		TEST_ASSERT(answered);
		TEST_ASSERT_EQUALS(got.status, 200);
		TEST_ASSERT_EQUALS(got.body["deadline_s"].get<int>(), 120);
		TEST_ASSERT_EQUALS(got.body["deadline_at"].get<int64_t>(), 1120);
		TEST_ASSERT(r.SqlHas("SET `state` = 'draining', `drain_deadline` = FROM_UNIXTIME(1120)"));

		// no deadline: the host's default; the body carries none
		answered = false;
		r.cluster.Drain("2", 0, 2000, reply);
		TEST_ASSERT(!r.calls[1].body.contains("deadline_s"));
		r.calls[1].done(Rig::Ok());
		TEST_ASSERT_EQUALS(got.body["deadline_s"].get<uint32_t>(), hs::placement::kDrainDeadlineS);
		TEST_ASSERT(got.body["default_deadline"].get<bool>());

		// refused and not answered
		answered = false;
		r.cluster.Drain("1", 60, 3000, reply);
		auto refused     = Rig::Ok();
		refused.status   = hs::control::protocol::Status::Refused;
		r.calls[2].done(refused);
		TEST_ASSERT_EQUALS(got.status, 409);
		r.cluster.Drain("1", 60, 3000, reply);
		hs::control::Cluster::Result lost;
		lost.error = "not connected";
		r.calls[3].done(lost);
		TEST_ASSERT_EQUALS(got.status, 503);

		// draining hosts are named in the push
		r.hosts[0]["accepting"] = false;
		const auto push         = r.cluster.PushOf(4000);
		TEST_ASSERT((push.draining) == std::vector<std::string>{"1"});

		// undrain
		answered = false;
		r.cluster.Undrain("1", 5000, reply);
		TEST_ASSERT_EQUALS(r.calls.back().op, std::string(hs::hosts::op::kHostUndrain));
		r.calls.back().done(Rig::Ok());
		TEST_ASSERT(answered);
		TEST_ASSERT_EQUALS(got.status, 200);
		TEST_ASSERT(r.SqlHas("SET `state` = 'up'"));
	}

	void ClusterIsolateTest()
	{
		Rig r;
		r.AddHost("1", "hst", json::array({Rig::Z("qeynos", 1), Rig::Z("qeynos2", 2)}));
		r.AddHost("2", "hst");
		r.AddHost("3", "hst", json::array(), true); // a running isolation host
		hs::control::Cluster::Answer got;
		const auto                   reply = [&](hs::control::Cluster::Answer a) { got = std::move(a); };
		// before the rows are read: not ready
		r.cluster.Isolate("qeynos", 0, false, 1000, reply);
		TEST_ASSERT_EQUALS(got.status, 503);
		r.cluster.Load(1000);
		// the isolation host is nobody's backup
		for (const auto& [k, row] : r.cluster.Rows()) {
			TEST_ASSERT(row.backup != "3");
		}
		// isolate without stop: the row names 3, the zone runs on where it is
		r.cluster.Isolate("qeynos", 0, false, 1000, reply);
		TEST_ASSERT_EQUALS(got.status, 200);
		TEST_ASSERT_EQUALS(got.body["host"].get<std::string>(), std::string("3"));
		TEST_ASSERT_EQUALS(got.body["running_on"].get<std::string>(), std::string("1"));
		TEST_ASSERT(!got.body["stopped"].get<bool>());
		TEST_ASSERT(r.calls.empty());
		const auto& row = r.cluster.Rows().at("1@0");
		TEST_ASSERT(row.isolated);
		TEST_ASSERT_EQUALS(row.primary, std::string("3"));
		auto push = r.cluster.PushOf(1000);
		auto hint = hs::placement::HintFor(push, 1, 0);
		TEST_ASSERT_EQUALS(hint.preferred, std::string("3"));
		TEST_ASSERT(hint.only);
		TEST_ASSERT((push.isolation_hosts) == std::vector<std::string>{"3"});
		// the recompute keeps the isolation host as primary while it runs on 1
		r.cluster.Tick(1005);
		TEST_ASSERT_EQUALS(r.cluster.Rows().at("1@0").primary, std::string("3"));
		// the tick also told each running zone's host its backup (S5-19, zone.backup): not part of this test
		for (const auto& c : r.calls) {
			TEST_ASSERT_EQUALS(c.op, std::string(hs::zone_copy::op::kZoneBackup));
		}
		r.calls.clear();

		// a second zone: the only isolation host is taken
		r.cluster.Isolate("qeynos2", 0, true, 1010, reply);
		TEST_ASSERT_EQUALS(got.status, 409);
		TEST_ASSERT_EQUALS(got.code, std::string("no_isolation_host"));
		TEST_ASSERT(!r.cluster.Rows().at("2@0").isolated);

		// isolate again with stop: zone.stop {shutdown} to the host it runs on
		r.cluster.Isolate("1", 0, true, 1020, reply);
		TEST_ASSERT_EQUALS(r.calls.size(), 1u);
		TEST_ASSERT_EQUALS(r.calls[0].host, std::string("1"));
		TEST_ASSERT_EQUALS(r.calls[0].op, std::string(hs::hosts::op::kZoneStop));
		TEST_ASSERT_EQUALS(r.calls[0].body["kind"].get<std::string>(), std::string("shutdown"));
		r.calls[0].done(Rig::Ok());
		TEST_ASSERT(got.body["stopped"].get<bool>());

		// it stops on 1 and boots on 3: primary 3, still isolated
		r.hosts[0]["zones"] = json::array({Rig::Z("qeynos2", 2)});
		r.hosts[2]["zones"] = json::array({Rig::Z("qeynos", 1)});
		r.cluster.Tick(1030);
		TEST_ASSERT_EQUALS(r.cluster.Rows().at("1@0").primary, std::string("3"));
		TEST_ASSERT(r.cluster.Rows().at("1@0").isolated);
		TEST_ASSERT(r.cluster.Rows().at("1@0").backup != "3");

		// clear: isolation off; it runs on 3 until it stops, then the row goes (dynamic)
		r.cluster.Clear("qeynos", 0, 1040, reply);
		TEST_ASSERT_EQUALS(got.status, 200);
		TEST_ASSERT_EQUALS(got.body["was_on"].get<std::string>(), std::string("3"));
		TEST_ASSERT(!r.cluster.Rows().count("1@0")); // dynamic, and its only host is the isolation host: no row
		r.cluster.Tick(1045);
		TEST_ASSERT(r.cluster.Rows().count("1@0")); // still running there: a row that names no primary
		TEST_ASSERT(!r.cluster.Rows().at("1@0").isolated);
		TEST_ASSERT(r.cluster.Rows().at("1@0").primary.empty());
		TEST_ASSERT(hs::placement::HintFor(r.cluster.PushOf(1045), 1, 0).preferred.empty());
		r.hosts[2]["zones"] = json::array();
		r.cluster.Tick(1050);
		TEST_ASSERT(!r.cluster.Rows().count("1@0"));
		TEST_ASSERT(hs::placement::HintFor(r.cluster.PushOf(1050), 1, 0).preferred.empty());
		// clear of a zone that is not isolated
		r.cluster.Clear("qeynos2", 0, 1060, reply);
		TEST_ASSERT_EQUALS(got.status, 404);
		// an unknown name with no row
		r.cluster.Isolate("nosuchzone", 0, false, 1070, reply);
		TEST_ASSERT_EQUALS(got.status, 404);

		// zone stop goes to the host that runs it
		r.cluster.StopZone("qeynos2", 0, "shutdown", reply);
		TEST_ASSERT_EQUALS(r.calls.back().host, std::string("1"));
		TEST_ASSERT_EQUALS(r.calls.back().op, std::string(hs::hosts::op::kZoneStop));
	}

	void ClusterStartIsolationTest()
	{
		// no isolation host running, one configured: hs-node starts it; a zone by id with no row works too
		Rig r({hs::control::Cluster::IsolationEntry{"3", "zonehost-3", "hst"}});
		r.AddHost("1", "hst", json::array({Rig::Z("qeynos", 1)}));
		r.AddHost("2", "hst");
		r.cluster.Load(1000);
		hs::control::Cluster::Answer got;
		const auto                   reply = [&](hs::control::Cluster::Answer a) { got = std::move(a); };
		r.cluster.Isolate("29", 0, false, 1000, reply);
		TEST_ASSERT_EQUALS(got.status, 200);
		TEST_ASSERT(got.body["starting"].get<bool>());
		TEST_ASSERT_EQUALS(got.body["host"].get<std::string>(), std::string("3"));
		TEST_ASSERT((r.started) == std::vector<std::string>{"zonehost-3"});
		TEST_ASSERT(r.SqlHas("'starting'"));
		TEST_ASSERT(r.cluster.Rows().at("29@0").isolated);
		// the configured host is an isolation host in the push even before it connects
		TEST_ASSERT((r.cluster.PushOf(1000).isolation_hosts) == std::vector<std::string>{"3"});
		// the stopped isolated zone keeps its row
		r.cluster.Tick(1005);
		TEST_ASSERT(r.cluster.Rows().count("29@0"));
		// no isolation host configured at all: refused with the how-to
		Rig none;
		none.AddHost("1", "hst", json::array({Rig::Z("qeynos", 1)}));
		none.cluster.Load(1000);
		none.cluster.Isolate("qeynos", 0, false, 1000, reply);
		TEST_ASSERT_EQUALS(got.status, 409);
		TEST_ASSERT(got.message.find("isolation") != std::string::npos);
		TEST_ASSERT(!none.cluster.Rows().at("1@0").isolated);
		// a zone by id with no row and nothing configured: no row left behind
		none.cluster.Isolate("55", 0, false, 1000, reply);
		TEST_ASSERT(!none.cluster.Rows().count("55@0"));
	}

	void ClusterIdleIsolationTest()
	{
		Rig r({hs::control::Cluster::IsolationEntry{"3", "zonehost-3", "hst"}});
		r.AddHost("1", "hst");
		r.AddHost("3", "hst", json::array(), true);
		r.cluster.Load(1000);
		r.cluster.Tick(1000); // idle from now
		TEST_ASSERT(r.stopped.empty());
		r.cluster.Tick(1060);
		TEST_ASSERT(r.stopped.empty());
		r.cluster.Tick(1120); // 120 s idle, no isolated zone named on it
		TEST_ASSERT((r.stopped) == std::vector<std::string>{"3"});
		r.cluster.Tick(1180);
		TEST_ASSERT_EQUALS(r.stopped.size(), 1u); // asked once

		// one with an isolated zone named on it is never stopped
		Rig k({hs::control::Cluster::IsolationEntry{"3", "zonehost-3", "hst"}});
		k.AddHost("1", "hst", json::array({Rig::Z("qeynos", 1)}));
		k.AddHost("3", "hst", json::array(), true);
		k.cluster.Load(1000);
		hs::control::Cluster::Answer got;
		k.cluster.Isolate("qeynos", 0, false, 1000, [&](hs::control::Cluster::Answer a) { got = std::move(a); });
		TEST_ASSERT_EQUALS(got.status, 200);
		for (int64_t t = 1000; t <= 1400; t += 60) {
			k.cluster.Tick(t);
		}
		TEST_ASSERT(k.stopped.empty());
	}

	static bool HasStop(const Rig& r, const std::string& host)
	{
		return std::any_of(r.calls.begin(), r.calls.end(), [&](const HostCall& c) {
			return c.host == host && c.op == hs::hosts::op::kZoneStop;
		});
	}

	void ClusterPendingStopTest()
	{
		// isolate --stop while the isolation host is only configured: hs-node starts it, and the stop waits for its
		// hello (world boots an isolated zone only there: an early stop gives the players "zone unavailable")
		Rig r({hs::control::Cluster::IsolationEntry{"3", "zonehost-3", "hst"}});
		r.AddHost("1", "hst", json::array({Rig::Z("qeynos", 1), Rig::Z("qeynos2", 2)}));
		r.AddHost("2", "hst");
		r.cluster.Load(1000);
		hs::control::Cluster::Answer got;
		const auto                   reply = [&](hs::control::Cluster::Answer a) { got = std::move(a); };
		r.cluster.Isolate("qeynos", 0, true, 1000, reply);
		TEST_ASSERT_EQUALS(got.status, 200);
		TEST_ASSERT(got.body["starting"].get<bool>());
		TEST_ASSERT(got.body["stop_pending"].get<bool>());
		TEST_ASSERT(!got.body["stopped"].get<bool>());
		TEST_ASSERT((r.started) == std::vector<std::string>{"zonehost-3"});
		TEST_ASSERT(!HasStop(r, "1"));
		TEST_ASSERT_EQUALS(r.cluster.PendingStops(), 1u);
		TEST_ASSERT_EQUALS(r.cluster.Json(1000)["pending_stops"].size(), 1u);
		r.cluster.Tick(1005);
		TEST_ASSERT(!HasStop(r, "1"));
		// another host's hello does not run it
		r.cluster.OnHostEvent(json{{"op", "host.hello"}, {"host", "2"}}, 1010);
		TEST_ASSERT(!HasStop(r, "1"));
		// host 3 says hello: the zone stops on 1 (shutdown)
		r.AddHost("3", "hst", json::array(), true);
		r.cluster.OnHostEvent(json{{"op", "host.hello"}, {"host", "3"}}, 1020);
		TEST_ASSERT(HasStop(r, "1"));
		TEST_ASSERT_EQUALS(r.calls.back().body["kind"].get<std::string>(), std::string("shutdown"));
		TEST_ASSERT_EQUALS(r.cluster.PendingStops(), 0u);
		r.calls.back().done(Rig::Ok());

		// given up when the host never says hello
		Rig g({hs::control::Cluster::IsolationEntry{"3", "zonehost-3", "hst"}});
		g.AddHost("1", "hst", json::array({Rig::Z("qeynos", 1)}));
		g.cluster.Load(1000);
		g.cluster.Isolate("qeynos", 0, true, 1000, reply);
		TEST_ASSERT_EQUALS(g.cluster.PendingStops(), 1u);
		g.cluster.Tick(1000 + hs::control::Cluster::kPendingStopS - 5);
		TEST_ASSERT_EQUALS(g.cluster.PendingStops(), 1u);
		g.cluster.Tick(1000 + hs::control::Cluster::kPendingStopS);
		TEST_ASSERT_EQUALS(g.cluster.PendingStops(), 0u);
		g.AddHost("3", "hst", json::array(), true);
		g.cluster.OnHostEvent(json{{"op", "host.hello"}, {"host", "3"}}, 1300);
		TEST_ASSERT(!HasStop(g, "1"));

		// clear drops it
		Rig c({hs::control::Cluster::IsolationEntry{"3", "zonehost-3", "hst"}});
		c.AddHost("1", "hst", json::array({Rig::Z("qeynos", 1)}));
		c.cluster.Load(1000);
		c.cluster.Isolate("qeynos", 0, true, 1000, reply);
		c.cluster.Clear("qeynos", 0, 1010, reply);
		TEST_ASSERT_EQUALS(got.status, 200);
		TEST_ASSERT_EQUALS(c.cluster.PendingStops(), 0u);
		c.AddHost("3", "hst", json::array(), true);
		c.cluster.OnHostEvent(json{{"op", "host.hello"}, {"host", "3"}}, 1020);
		TEST_ASSERT(!HasStop(c, "1"));
	}

	void ClusterKeepIsolationUpTest()
	{
		// an isolated row from the last run names host 3, which hs-node did not start (autostart false): started
		Rig r({hs::control::Cluster::IsolationEntry{"3", "zonehost-3", "hst"}});
		hs::placement::Placement iso;
		iso.zone_id  = 2;
		iso.zone     = "qeynos2";
		iso.primary  = "3";
		iso.isolated = true;
		r.stored     = {iso};
		r.AddHost("1", "hst");
		r.cluster.Load(1000);
		TEST_ASSERT(r.cluster.Rows().count("2@0"));
		r.cluster.Tick(1000);
		TEST_ASSERT((r.started) == std::vector<std::string>{"zonehost-3"});
		r.cluster.Tick(1030); // asked within the gap: not again
		TEST_ASSERT_EQUALS(r.started.size(), 1u);
		r.cluster.Tick(1000 + hs::control::Cluster::kIsolationStartGapS);
		TEST_ASSERT_EQUALS(r.started.size(), 2u);
		// up: nothing more
		r.AddHost("3", "hst", json::array(), true);
		r.cluster.OnHostEvent(json{{"op", "host.hello"}, {"host", "3"}}, 1100);
		r.cluster.Tick(1200);
		TEST_ASSERT_EQUALS(r.started.size(), 2u);
		// it goes down (a crash, an idle stop): started again
		r.hosts[1]["connected"] = false;
		r.cluster.OnHostEvent(json{{"op", "host.lost"}, {"host", "3"}}, 1300);
		r.cluster.Tick(1305);
		TEST_ASSERT_EQUALS(r.started.size(), 3u);
		// a cleared row: not started
		hs::control::Cluster::Answer got;
		r.cluster.Clear("qeynos2", 0, 1310, [&](hs::control::Cluster::Answer a) { got = std::move(a); });
		TEST_ASSERT_EQUALS(got.status, 200);
		r.cluster.Tick(1400);
		TEST_ASSERT_EQUALS(r.started.size(), 3u);
	}

	void ClusterStoppingIsolationTest()
	{
		// an isolate that arrives while the idle isolation host is being stopped: not chosen as running; the stop of
		// the zone waits; the host is started again once it is gone, and the zone stops at its new hello
		Rig r({hs::control::Cluster::IsolationEntry{"3", "zonehost-3", "hst"}});
		r.AddHost("1", "hst", json::array({Rig::Z("qeynos", 1)}));
		r.AddHost("3", "hst", json::array(), true);
		r.cluster.Load(1000);
		r.cluster.Tick(1000);
		r.cluster.Tick(1000 + hs::control::Cluster::kIdleIsolationStopS);
		TEST_ASSERT((r.stopped) == std::vector<std::string>{"3"});
		hs::control::Cluster::Answer got;
		r.cluster.Isolate("qeynos", 0, true, 1130, [&](hs::control::Cluster::Answer a) { got = std::move(a); });
		TEST_ASSERT_EQUALS(got.status, 200);
		TEST_ASSERT_EQUALS(got.body["host"].get<std::string>(), std::string("3"));
		TEST_ASSERT(got.body["starting"].get<bool>());
		TEST_ASSERT(got.body["stop_pending"].get<bool>());
		TEST_ASSERT(r.started.empty()); // still shutting down: not asked yet
		TEST_ASSERT(!HasStop(r, "1"));
		r.hosts[1]["connected"] = false;
		r.cluster.OnHostEvent(json{{"op", "host.lost"}, {"host", "3"}}, 1140);
		r.cluster.Tick(1145);
		TEST_ASSERT((r.started) == std::vector<std::string>{"zonehost-3"});
		r.hosts[1]["connected"] = true;
		r.cluster.OnHostEvent(json{{"op", "host.hello"}, {"host", "3"}}, 1160);
		TEST_ASSERT(HasStop(r, "1"));
		TEST_ASSERT_EQUALS(r.stopped.size(), 1u); // named by the isolated row: not stopped as idle again
		for (int64_t t = 1160; t <= 1500; t += 60) {
			r.cluster.Tick(t);
		}
		TEST_ASSERT_EQUALS(r.stopped.size(), 1u);
	}

	void SerialLaneTest()
	{
		// jobs run one pool job at a time, in the order given, even when given while the lane runs
		std::vector<hs::control::SerialLane::Job> pool;
		hs::control::SerialLane lane([&](hs::control::SerialLane::Job j) { pool.push_back(std::move(j)); });
		std::vector<int> order;
		lane.Run([&](hs::control::WorkerContext&) { order.push_back(1); });
		lane.Run([&](hs::control::WorkerContext&) {
			order.push_back(2);
			lane.Run([&](hs::control::WorkerContext&) { order.push_back(4); }); // given while running
		});
		lane.Run([&](hs::control::WorkerContext&) { order.push_back(3); });
		TEST_ASSERT_EQUALS(pool.size(), 1u); // one pool job for all of them
		hs::control::WorkerContext ctx;
		auto job = std::move(pool[0]);
		pool.clear();
		job(ctx);
		TEST_ASSERT((order == std::vector<int>{1, 2, 3, 4}));
		TEST_ASSERT(pool.empty());
		// idle again: the next job is a new pool job
		lane.Run([&](hs::control::WorkerContext&) { order.push_back(5); });
		TEST_ASSERT_EQUALS(pool.size(), 1u);
		pool[0](ctx);
		TEST_ASSERT_EQUALS(order.back(), 5);
	}
};
