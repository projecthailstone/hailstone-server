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

// Slice H5-6 (zone-hosts.md 6.4, 7.2; hot-patch-ops.md 6.3): hs_process_events rows from hs-node's proc.exit and
// proc.started events (kinds start, restart, exit, crash, give_up; the zone from the crash record or the tick page),
// the INSERT, the migration (custom 34, a logs table: qualified on a split server); hs-control's zone host links (the
// hello, zones kept by metrics and events, proc.ready asked once per pid, the JSON) and GET processes with the hosts
// merged in; the host's control address setting.

#include "common/database/database_update.h"
#include "common/database/db_roles.h"
#include "common/hs_host_protocol.h"
#include "common/hs_process_events.h"
#include "common/json/json.hpp"
#include "common/version.h"
#include "cppunit/cpptest.h"
#include "hs-control/api/api.h"
#include "hs-control/host_links.h"
#include "zone/zone_host.h"

#include <functional>
#include <string>
#include <vector>

// Defined in common/database/database_update.cpp (database_update_manifest_custom.h defines it, so it is included in
// one place only).
extern std::vector<ManifestEntry> manifest_entries_custom;

class HsProcessEventsTest : public Test::Suite {
public:
	HsProcessEventsTest()
	{
		TEST_ADD(HsProcessEventsTest::ExitKindsTest);
		TEST_ADD(HsProcessEventsTest::ZoneTest);
		TEST_ADD(HsProcessEventsTest::StartedTest);
		TEST_ADD(HsProcessEventsTest::InsertTest);
		TEST_ADD(HsProcessEventsTest::MigrationTest);
		TEST_ADD(HsProcessEventsTest::HostLinksTest);
		TEST_ADD(HsProcessEventsTest::MergeHostsTest);
		TEST_ADD(HsProcessEventsTest::HostStopDecisionTest);
		TEST_ADD(HsProcessEventsTest::LinkedHostStopTest);
		TEST_ADD(HsProcessEventsTest::LinkedHostFallbackTest);
		TEST_ADD(HsProcessEventsTest::ControlAddressTest);
	}
	~HsProcessEventsTest() override { hs::db::Configure("", ""); }

private:
	using json = nlohmann::json;
	using Row  = hs::process_events::Row;

	static json Exit(json fields)
	{
		json e{{"op", "proc.exit"}, {"node", "n1"}, {"name", "zonehost-1"}, {"pid", 4711}, {"status", nullptr},
		       {"signal", 0}, {"reason", "exit"}, {"counted", false}, {"crash_loop", false}, {"at", 1765900000},
		       {"port_pool", json{{"free", 2}}}};
		for (auto& [k, v] : fields.items()) {
			e[k] = v;
		}
		return e;
	}

	void ExitKindsTest()
	{
		using hs::process_events::FromExit;
		// exit 0 (a host after host.shutdown, before hs-node knew of the stop): exit
		auto r = FromExit(Exit({{"status", 0}}));
		TEST_ASSERT_EQUALS(r.kind, std::string("exit"));
		TEST_ASSERT(r.exit_code && *r.exit_code == 0);
		TEST_ASSERT_EQUALS(r.node, std::string("n1"));
		TEST_ASSERT_EQUALS(r.process, std::string("zonehost-1"));
		TEST_ASSERT_EQUALS(r.pid, 4711);
		TEST_ASSERT_EQUALS(r.at, int64_t(1765900000));
		// a stop that was asked for, and fenced (76): exit, never counted by hs-node
		TEST_ASSERT_EQUALS(FromExit(Exit({{"reason", "stop"}, {"status", 0}})).kind, std::string("exit"));
		r = FromExit(Exit({{"reason", "fenced"}, {"status", 76}}));
		TEST_ASSERT_EQUALS(r.kind, std::string("exit"));
		TEST_ASSERT(r.exit_code && *r.exit_code == 76);
		// kill -9: crash with the signal, no exit code
		r = FromExit(Exit({{"reason", "crash"}, {"signal", 9}, {"counted", true}}));
		TEST_ASSERT_EQUALS(r.kind, std::string("crash"));
		TEST_ASSERT_EQUALS(r.signal, 9);
		TEST_ASSERT(!r.exit_code);
		// the hang watchdog; a non-zero status; a start that failed (no status)
		TEST_ASSERT_EQUALS(FromExit(Exit({{"reason", "hang"}, {"signal", 6}})).kind, std::string("crash"));
		TEST_ASSERT_EQUALS(FromExit(Exit({{"status", 3}})).kind, std::string("crash"));
		TEST_ASSERT_EQUALS(FromExit(Exit({{"error", "no binary"}})).kind, std::string("crash"));
		// the third abnormal exit in 300 s: give_up (plan 4.37)
		const std::string report_id(32, 'a');
		r = FromExit(Exit({{"reason", "crash"}, {"signal", 9}, {"counted", true}, {"crash_loop", true},
		                   {"in_window", 3}, {"crash_id", report_id}}));
		TEST_ASSERT_EQUALS(r.kind, std::string("give_up"));
		// the detail is the event without the port pool and the op
		const auto d = json::parse(r.detail);
		TEST_ASSERT(!d.contains("port_pool") && !d.contains("op"));
		TEST_ASSERT_EQUALS(d.value("in_window", 0), 3);
		TEST_ASSERT_EQUALS(d.value("crash_id", std::string()), report_id);
	}

	void ZoneTest()
	{
		using hs::process_events::ZoneOf;
		// the crash record's zone, with its instance
		const std::string rec =
			R"({"host":"zonehost-1","pid":4711,"signal":11,"thread_kind":"zone","zone":"qeynos2","instance":0,"reason":"signal","time":1})";
		TEST_ASSERT_EQUALS(ZoneOf(Exit({{"breadcrumb", rec}})), std::string("qeynos2"));
		const std::string inst =
			R"({"host":"zonehost-1","pid":4711,"signal":6,"thread_kind":"zone","zone":"mirb","instance":12,"reason":"watchdog:game","time":1})";
		TEST_ASSERT_EQUALS(ZoneOf(Exit({{"breadcrumb", inst}})), std::string("mirb@12"));
		// a host-thread crash names no zone; the tick page's stuck slot after a SIGKILL does
		const std::string host_thread =
			R"({"host":"zonehost-1","pid":4711,"signal":11,"thread_kind":"host","zone":null,"instance":0,"reason":"signal","time":1})";
		TEST_ASSERT_EQUALS(ZoneOf(Exit({{"breadcrumb", host_thread}})), std::string());
		const json page{{"host", "zonehost-1"}, {"slots", json::array()},
		                {"stuck", json{{"zone", "freporte"}, {"zone_id", 10}, {"instance", 0}, {"phase", "game"}}}};
		TEST_ASSERT_EQUALS(ZoneOf(Exit({{"signal", 9}, {"tick_page", page}})), std::string("freporte"));
		TEST_ASSERT_EQUALS(ZoneOf(Exit({{"breadcrumb", nullptr}, {"tick_page", nullptr}})), std::string());
		TEST_ASSERT_EQUALS(ZoneOf(Exit({{"breadcrumb", "not json"}})), std::string());
		TEST_ASSERT_EQUALS(hs::process_events::FromExit(Exit({{"breadcrumb", rec}})).zone, std::string("qeynos2"));
	}

	void StartedTest()
	{
		using hs::process_events::FromStarted;
		const json e{{"op", "proc.started"}, {"node", "n1"}, {"name", "zonehost-1"}, {"pid", 5000}, {"restart", false},
		             {"restarts", 0}, {"kind", "zonehost"}, {"at", 1765900001}};
		auto r = FromStarted(e);
		TEST_ASSERT_EQUALS(r.kind, std::string("start"));
		TEST_ASSERT_EQUALS(r.pid, 5000);
		TEST_ASSERT(!r.exit_code);
		auto again       = e;
		again["restart"] = true;
		TEST_ASSERT_EQUALS(FromStarted(again).kind, std::string("restart"));
	}

	void InsertTest()
	{
		Row r;
		r.at        = 1765900000;
		r.node      = "n1";
		r.process   = "zonehost-1";
		r.kind      = "crash";
		r.pid       = 77;
		r.signal    = 9;
		r.zone      = "qeynos2";
		r.detail    = R"({"why":"it's"})";
		const auto escape = [](const std::string& s) {
			std::string o;
			for (char c : s) {
				if (c == '\'') {
					o += '\\';
				}
				o += c;
			}
			return o;
		};
		const auto sql = hs::process_events::InsertSql(r, escape);
		TEST_ASSERT_EQUALS(sql, std::string(
			"INSERT INTO `hs_process_events` (`at`, `node`, `process`, `kind`, `pid`, `exit_code`, `signal`, `zone`, "
			"`detail`) VALUES (FROM_UNIXTIME(1765900000), 'n1', 'zonehost-1', 'crash', 77, NULL, 9, 'qeynos2', "
			"'{\"why\":\"it\\'s\"}')"));
		r.at        = 0;
		r.exit_code = 0;
		r.detail.clear();
		const auto sql2 = hs::process_events::InsertSql(r, escape);
		TEST_ASSERT(sql2.find("VALUES (NOW(), ") != std::string::npos);
		TEST_ASSERT(sql2.find(", 77, 0, 9, ") != std::string::npos);
		TEST_ASSERT(sql2.rfind(", NULL)") == sql2.size() - 7);

		// on a split server the statement goes to the logs schema
		hs::db::Configure("peq_runtime", "peq_logs");
		std::string out;
		TEST_ASSERT(hs::db::QualifyTables(sql, out));
		TEST_ASSERT(out.rfind("INSERT INTO `peq_logs`.`hs_process_events` (", 0) == 0);
		hs::db::Configure("", "");
	}

	void MigrationTest()
	{
		TEST_ASSERT(hs::db::TableRole("hs_process_events") == hs::db::Role::Logs);
		const ManifestEntry* found = nullptr;
		int                  top   = 0;
		for (const auto& e : manifest_entries_custom) {
			top = std::max(top, e.version);
			if (e.description.find("hs_process_events") != std::string::npos) {
				found = &e;
			}
		}
		TEST_ASSERT(found != nullptr);
		if (!found) {
			return;
		}
		TEST_ASSERT_EQUALS(top, CUSTOM_BINARY_DATABASE_VERSION);
		TEST_ASSERT_EQUALS(found->version, 34);
		TEST_ASSERT(found->phase == MigrationPhase::Expand);
		TEST_ASSERT(!found->content_schema_update);
		TEST_ASSERT_EQUALS(found->condition, std::string("empty"));
		for (const char* col : {"`id`", "`at`", "`node`", "`process`", "`kind`", "`pid`", "`exit_code`", "`signal`",
		                        "`zone`", "`detail`"}) {
			TEST_ASSERT(found->sql.find(col) != std::string::npos);
		}
		TEST_ASSERT(found->sql.find("CREATE TABLE IF NOT EXISTS `hs_process_events`") != std::string::npos);
		// split: the check and the statement are qualified to the logs schema, never the player schema
		hs::db::Configure("peq_runtime", "peq_logs");
		std::string out;
		TEST_ASSERT(hs::db::QualifyTables(found->check, out));
		TEST_ASSERT_EQUALS(out, std::string("SHOW CREATE TABLE `peq_logs`.`hs_process_events`"));
		TEST_ASSERT(hs::db::QualifyTables(found->sql, out));
		TEST_ASSERT(out.find("CREATE TABLE IF NOT EXISTS `peq_logs`.`hs_process_events`") != std::string::npos);
		hs::db::Configure("", "");
	}

	static json Hello(int pid, json zones = json::array())
	{
		hs::hosts::HostHello h;
		h.host      = "1";
		h.machine   = "m1";
		h.build     = "b";
		h.pid       = static_cast<uint32_t>(pid);
		h.port_low  = 7050;
		h.port_high = 7074;
		h.max_zones = 20;
		h.node      = "n1";
		h.process   = "zonehost-1";
		auto j      = hs::hosts::HelloJson(h);
		j["zones"]  = zones;
		return j;
	}

	void HostLinksTest()
	{
		using Links = hs::control::HostLinks;
		Links::Host h;
		std::string error;
		// a body that is not a hello is refused (no host, no ports)
		TEST_ASSERT(!Links::ApplyHello(h, json{{"op", "hello"}}, 1, error));
		TEST_ASSERT(!error.empty());

		TEST_ASSERT(Links::ApplyHello(h, Hello(100, json::array({json{{"zone", "qeynos"}, {"zone_id", 1}, {"instance_id", 0}, {"port", 7051}, {"state", "running"}}})), 10, error));
		TEST_ASSERT_EQUALS(h.name, std::string("1"));
		TEST_ASSERT(h.connected);
		TEST_ASSERT_EQUALS(h.zones.size(), 1u);
		TEST_ASSERT(Links::NeedsReady(h)); // node, process and pid named, not asked yet
		h.ready     = "ok";
		h.ready_pid = 100;
		TEST_ASSERT(!Links::NeedsReady(h));
		// the same run says hello again (a reconnect): not asked again; a new run (another pid): asked again
		TEST_ASSERT(Links::ApplyHello(h, Hello(100), 11, error));
		TEST_ASSERT(!Links::NeedsReady(h));
		TEST_ASSERT(Links::ApplyHello(h, Hello(200), 12, error));
		TEST_ASSERT(Links::NeedsReady(h));
		// a host started by hand names no node: never asked
		Links::Host hand;
		auto        j = Hello(300);
		j["node"]     = "";
		TEST_ASSERT(Links::ApplyHello(hand, j, 1, error));
		TEST_ASSERT(!Links::NeedsReady(hand));

		// zones kept by the events between metrics
		const auto ev = [](const char* op, const char* zone, uint32_t instance) {
			return json{{"op", op}, {"zone", zone}, {"zone_id", 2}, {"instance_id", instance}, {"port", 7052}};
		};
		Links::ApplyZoneEvent(h, ev("zone.started", "qeynos2", 0), 20);
		Links::ApplyZoneEvent(h, ev("zone.started", "freporte", 0), 21);
		Links::ApplyZoneEvent(h, ev("zone.started", "qeynos2", 3), 22);
		TEST_ASSERT_EQUALS(h.zones.size(), 3u);
		Links::ApplyZoneEvent(h, ev("zone.started", "qeynos2", 0), 23); // replaced, not added
		TEST_ASSERT_EQUALS(h.zones.size(), 3u);
		Links::ApplyZoneEvent(h, ev("zone.stopped", "qeynos2", 0), 24);
		TEST_ASSERT_EQUALS(h.zones.size(), 2u);
		Links::ApplyZoneEvent(h, ev("zone.boot_failed", "freporte", 0), 25);
		TEST_ASSERT_EQUALS(h.zones.size(), 1u);
		TEST_ASSERT_EQUALS(h.zones[0].value("instance_id", 0), 3);
		Links::ApplyZoneEvent(h, ev("zone.stuck", "qeynos2", 3), 26); // kept as an event, the zone stays
		TEST_ASSERT_EQUALS(h.zones.size(), 1u);
		TEST_ASSERT_EQUALS(h.events.size(), 7u);
		TEST_ASSERT_EQUALS(h.events.front().value("op", std::string()), std::string("zone.stuck"));
		for (int i = 0; i < 80; ++i) {
			Links::ApplyZoneEvent(h, ev("zone.unpaused", "qeynos2", 3), 30 + i);
		}
		TEST_ASSERT_EQUALS(h.events.size(), Links::kEventsKept);

		// metrics replace the zones and carry the host's numbers
		Links::ApplyMetrics(h, json{{"op", "metrics"}, {"host", "1"}, {"accepting", false}, {"rss_kb", 4096}, {"threads", 12},
		                            {"zones", json::array({json{{"zone", "qcat"}, {"instance_id", 0}}, json{{"zone", "qrg"}, {"instance_id", 0}}})}}, 40);
		TEST_ASSERT_EQUALS(h.zones.size(), 2u);
		const auto out = Links::HostJson(h);
		TEST_ASSERT_EQUALS(out.value("host", std::string()), std::string("1"));
		TEST_ASSERT_EQUALS(out.value("process", std::string()), std::string("zonehost-1"));
		TEST_ASSERT_EQUALS(out.value("node", std::string()), std::string("n1"));
		TEST_ASSERT_EQUALS(out.value("rss_kb", 0), 4096);
		TEST_ASSERT_EQUALS(out.value("threads", 0), 12);
		TEST_ASSERT(!out.value("accepting", true));
		TEST_ASSERT_EQUALS(out.value("metrics_at", 0), 40);
		TEST_ASSERT_EQUALS(out["zones"].size(), 2u);
		TEST_ASSERT_EQUALS(out["ports"].value("low", 0), 7050);
	}

	void MergeHostsTest()
	{
		const json nodes{
			{"listener", json{{"listening", true}}},
			{"nodes", json::array({json{
				{"node", "n1"},
				{"processes", json::array({json{{"name", "world"}, {"state", "running"}},
				                           json{{"name", "zonehost-1"}, {"state", "running"}, {"kind", "zonehost"}}})},
			}})},
		};
		const json hosts = json::array({json{{"host", "1"}, {"node", "n1"}, {"process", "zonehost-1"}, {"connected", true},
		                                     {"zones", json::array({json{{"zone", "qeynos"}}, json{{"zone", "qcat"}}, json{{"zone", "qrg"}}})},
		                                     {"metrics_at", 99}, {"node_ready", "ok"}}});
		const auto out = hs::control::api::MergeHosts(nodes, hosts);
		TEST_ASSERT_EQUALS(out["hosts"].size(), 1u);
		const auto& procs = out["nodes"][0]["processes"];
		TEST_ASSERT(!procs[0].contains("host"));
		TEST_ASSERT(procs[1].contains("host"));
		TEST_ASSERT_EQUALS(procs[1]["host"].value("zones", 0), 3);
		TEST_ASSERT(procs[1]["host"].value("connected", false));
		TEST_ASSERT_EQUALS(procs[1]["host"].value("node_ready", std::string()), std::string("ok"));
		// another node's process of the same name is not that host
		auto other                      = nodes;
		other["nodes"][0]["node"]       = "n2";
		TEST_ASSERT(!hs::control::api::MergeHosts(other, hosts)["nodes"][0]["processes"][1].contains("host"));
		// nothing at all: empty lists
		const auto empty = hs::control::api::ProcessesJson(nullptr, nullptr);
		TEST_ASSERT(empty["hosts"].is_array() && empty["hosts"].empty());
		TEST_ASSERT(empty["nodes"].is_array() && empty["nodes"].empty());
	}

	// The stop or restart of a linked zone host, driven through fake node and host links (StopLinkedHost)
	using PResult = hs::control::protocol::PendingRequests::Result;
	struct Sent {
		std::string                  link; // "node" or "host"
		std::string                  op;
		json                         body;
		std::function<void(PResult)> done;
		uint64_t                     timeout_ms = 0;
	};
	struct FakeLinks {
		std::vector<Sent>                 sent;
		hs::control::api::HostStopIo      io;
		std::vector<std::pair<PResult, std::string>> finished;
		FakeLinks()
		{
			io.node = [this](const std::string& op, json f, std::function<void(PResult)> d, uint64_t t) {
				sent.push_back(Sent{"node", op, std::move(f), std::move(d), t});
			};
			io.host = [this](const std::string& op, json b, std::function<void(PResult)> d, uint64_t t) {
				sent.push_back(Sent{"host", op, std::move(b), std::move(d), t});
			};
		}
		std::function<void(PResult, const std::string&)> Finish()
		{
			return [this](PResult r, const std::string& prefix) { finished.emplace_back(std::move(r), prefix); };
		}
	};
	static PResult Answer(hs::control::protocol::Status status, json body = json::object())
	{
		PResult r;
		r.answered = true;
		r.status   = status;
		r.body     = std::move(body);
		return r;
	}

	void HostStopDecisionTest()
	{
		using hs::control::api::UsesHostShutdown;
		TEST_ASSERT(UsesHostShutdown(false, false, true));
		TEST_ASSERT(!UsesHostShutdown(false, true, true));  // a "signal" in the body: the plain stop
		TEST_ASSERT(!UsesHostShutdown(false, false, false)); // no link: the plain stop
		TEST_ASSERT(!UsesHostShutdown(true, false, true));   // this hs-control
	}

	void LinkedHostStopTest()
	{
		using hs::control::protocol::Status;
		FakeLinks f;
		hs::control::api::StopLinkedHost(f.io, "stop", "1", 4711, json{{"name", "zonehost-1"}}, f.Finish());
		// 1. only the ack stop: nothing goes to the host before hs-node has marked the run stopping
		TEST_ASSERT_EQUALS(f.sent.size(), 1u);
		TEST_ASSERT_EQUALS(f.sent[0].link, std::string("node"));
		TEST_ASSERT_EQUALS(f.sent[0].op, std::string("proc.stop"));
		TEST_ASSERT_EQUALS(f.sent[0].body.value("signal", std::string()), std::string("NONE"));
		TEST_ASSERT(f.sent[0].body.value("ack", false));
		TEST_ASSERT_EQUALS(f.sent[0].body.value("pid", 0), 4711);
		TEST_ASSERT_EQUALS(f.sent[0].body.value("timeout_s", 0), 120);
		f.sent[0].done(Answer(Status::Ok, json{{"name", "zonehost-1"}, {"state", "stopping"}, {"ack", true}}));
		// 2. the waiting stop (NONE, no ack) and host.shutdown
		TEST_ASSERT_EQUALS(f.sent.size(), 3u);
		TEST_ASSERT_EQUALS(f.sent[1].link, std::string("node"));
		TEST_ASSERT_EQUALS(f.sent[1].op, std::string("proc.stop"));
		TEST_ASSERT_EQUALS(f.sent[1].body.value("signal", std::string()), std::string("NONE"));
		TEST_ASSERT(!f.sent[1].body.contains("ack"));
		TEST_ASSERT_EQUALS(f.sent[2].link, std::string("host"));
		TEST_ASSERT_EQUALS(f.sent[2].op, std::string(hs::hosts::op::kHostShutdown));
		TEST_ASSERT(f.finished.empty());
		f.sent[2].done(Answer(Status::Ok));
		TEST_ASSERT_EQUALS(f.sent.size(), 3u); // taken: no TERM
		f.sent[1].done(Answer(Status::Ok, json{{"name", "zonehost-1"}, {"state", "stopped"}}));
		TEST_ASSERT_EQUALS(f.finished.size(), 1u);
		TEST_ASSERT_EQUALS(f.finished[0].second, std::string("host.shutdown first; "));

		// a restart: the waiting request is proc.restart; the asker's timeout_s is kept
		FakeLinks g;
		hs::control::api::StopLinkedHost(g.io, "restart", "1", 4711, json{{"name", "zonehost-1"}, {"timeout_s", 30}}, g.Finish());
		TEST_ASSERT_EQUALS(g.sent[0].op, std::string("proc.stop"));
		TEST_ASSERT_EQUALS(g.sent[0].body.value("timeout_s", 0), 30);
		g.sent[0].done(Answer(Status::Ok));
		TEST_ASSERT_EQUALS(g.sent[1].op, std::string("proc.restart"));
		TEST_ASSERT_EQUALS(g.sent[1].body.value("signal", std::string()), std::string("NONE"));
		TEST_ASSERT_EQUALS(g.sent[1].body.value("timeout_s", 0), 30);
	}

	void LinkedHostFallbackTest()
	{
		using hs::control::protocol::Status;
		// the host refuses host.shutdown: proc.stop TERM to the same process
		{
			FakeLinks f;
			hs::control::api::StopLinkedHost(f.io, "stop", "1", 4711, json{{"name", "zonehost-1"}}, f.Finish());
			f.sent[0].done(Answer(Status::Ok));
			f.sent[2].done(Answer(Status::Refused, json{{"message", "shutting down"}}));
			TEST_ASSERT_EQUALS(f.sent.size(), 4u);
			TEST_ASSERT_EQUALS(f.sent[3].link, std::string("node"));
			TEST_ASSERT_EQUALS(f.sent[3].op, std::string("proc.stop"));
			TEST_ASSERT_EQUALS(f.sent[3].body.value("name", std::string()), std::string("zonehost-1"));
			TEST_ASSERT_EQUALS(f.sent[3].body.value("signal", std::string()), std::string("TERM"));
		}
		// host.shutdown unanswered (10 s): the same TERM
		{
			FakeLinks f;
			hs::control::api::StopLinkedHost(f.io, "stop", "1", 4711, json{{"name", "zonehost-1"}}, f.Finish());
			f.sent[0].done(Answer(Status::Ok));
			TEST_ASSERT_EQUALS(f.sent[2].timeout_ms, 10000u);
			PResult lost;
			lost.error = "timed out";
			f.sent[2].done(lost);
			TEST_ASSERT_EQUALS(f.sent.size(), 4u);
			TEST_ASSERT_EQUALS(f.sent[3].body.value("signal", std::string()), std::string("TERM"));
		}
		// hs-node refuses the ack (another run than the hello's): no host.shutdown, the plain stop as asked
		{
			FakeLinks f;
			hs::control::api::StopLinkedHost(f.io, "restart", "1", 4711, json{{"name", "zonehost-1"}}, f.Finish());
			f.sent[0].done(Answer(Status::Refused, json{{"message", "zonehost-1 runs pid 4800, not 4711"}}));
			TEST_ASSERT_EQUALS(f.sent.size(), 2u);
			TEST_ASSERT_EQUALS(f.sent[1].link, std::string("node"));
			TEST_ASSERT_EQUALS(f.sent[1].op, std::string("proc.restart"));
			TEST_ASSERT(!f.sent[1].body.contains("signal"));
			f.sent[1].done(Answer(Status::Ok));
			TEST_ASSERT_EQUALS(f.finished.size(), 1u);
			TEST_ASSERT(f.finished[0].second.find("no host.shutdown") == 0);
		}
	}

	void ControlAddressTest()
	{
		std::string host;
		uint16_t    port = 0;
		TEST_ASSERT(hs::zonehost::ParseControlAddress("127.0.0.1:3011", host, port));
		TEST_ASSERT_EQUALS(host, std::string("127.0.0.1"));
		TEST_ASSERT_EQUALS(port, 3011);
		TEST_ASSERT(hs::zonehost::ParseControlAddress("[::1]:3012", host, port));
		TEST_ASSERT_EQUALS(host, std::string("::1"));
		TEST_ASSERT_EQUALS(port, 3012);
		for (const char* bad : {"", "3011", "host:", ":3011", "host:0", "host:70000", "host:x"}) {
			TEST_ASSERT(!hs::zonehost::ParseControlAddress(bad, host, port));
		}

		// zone_host.defaults.control: the default, a value, "" (none), a bad one keeps the default with a problem
		Json::Value none;
		TEST_ASSERT_EQUALS(hs::zonehost::ParseSettings(none, none, "1").control, std::string("127.0.0.1:3011"));
		Json::Value d;
		d["control"] = "10.77.0.11:3011";
		TEST_ASSERT_EQUALS(hs::zonehost::ParseSettings(d, none, "1").control, std::string("10.77.0.11:3011"));
		d["control"] = "";
		TEST_ASSERT_EQUALS(hs::zonehost::ParseSettings(d, none, "1").control, std::string());
		d["control"] = "nonsense";
		std::vector<std::string> problems;
		TEST_ASSERT_EQUALS(hs::zonehost::ParseSettings(d, none, "1", &problems).control, std::string("127.0.0.1:3011"));
		TEST_ASSERT_EQUALS(problems.size(), 1u);
		d["control"] = 3011;
		problems.clear();
		hs::zonehost::ParseSettings(d, none, "1", &problems);
		TEST_ASSERT_EQUALS(problems.size(), 1u);

		// --no-control-link
		const char*  argv[] = {"zonehost", "--host", "1", "--ports", "7050-7074", "--no-control-link"};
		hs::zonehost::Options o;
		TEST_ASSERT(hs::zonehost::ParseOptions(6, const_cast<char**>(argv), o));
		TEST_ASSERT(!o.control_link);
		TEST_ASSERT(o.world_link);
	}
};
