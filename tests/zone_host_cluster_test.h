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

// The zone host's side of H's HsCluster ops (docs/server/zone-hosts.md 6.1; slice H5-5c; zone/zone_host_cluster.h)
// with a Driver of stand-in zones (tests/zone_host_test.h): nothing is taken before an accepted world.hello, a world
// of a lower epoch is refused; hello names the block, the resume port and the zones; zone.start answered at the zone
// thread's started report with its port, or refused (exists, full, draining, a start_from) or failed (boot_failed);
// zone.stop answered when the thread has ended; the freeze ops answered with the done report; zone.exec refused;
// host.drain and undrain; host.log_level; host.shutdown stops every zone; metrics every 5 s; a lost link forgets the
// requests in flight and sends nothing. H5-6: the second peer, hs-control (ControlPeerTest).

#include "common/hs_cluster.h"
#include "common/hs_host_protocol.h"
#include "common/hs_live_ops.h"
#include "cppunit/cpptest.h"
#include "tests/zone_host_test.h"
#include "zone/host_log_level.h"
#include "zone/zone_thread.h"
#include "zone/zone_host_cluster.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <vector>

class ZoneHostClusterTest : public Test::Suite {
public:
	ZoneHostClusterTest()
	{
		TEST_ADD(ZoneHostClusterTest::WorldHelloTest);
		TEST_ADD(ZoneHostClusterTest::StartStopTest);
		TEST_ADD(ZoneHostClusterTest::RefusalsTest);
		TEST_ADD(ZoneHostClusterTest::StartDuringStopTest);
		TEST_ADD(ZoneHostClusterTest::BootFailedTest);
		TEST_ADD(ZoneHostClusterTest::FreezeTest);
		TEST_ADD(ZoneHostClusterTest::HostCommandsTest);
		TEST_ADD(ZoneHostClusterTest::ShutdownTest);
		TEST_ADD(ZoneHostClusterTest::MetricsAndLinkTest);
		TEST_ADD(ZoneHostClusterTest::LivePositionsTest);
		TEST_ADD(ZoneHostClusterTest::ZoneControlStatusTest);
		TEST_ADD(ZoneHostClusterTest::ZoneControlStatusLifecycleTest);
		TEST_ADD(ZoneHostClusterTest::ZoneControlKeepStoppedTest);
		TEST_ADD(ZoneHostClusterTest::ZoneControlKeepTest);
		TEST_ADD(ZoneHostClusterTest::ZoneControlStaticKeepTest);
		TEST_ADD(ZoneHostClusterTest::ZoneControlStopTest);
		TEST_ADD(ZoneHostClusterTest::ZoneControlStopTimeoutTest);
		TEST_ADD(ZoneHostClusterTest::ZoneControlStopDisconnectTest);
		TEST_ADD(ZoneHostClusterTest::ControlPeerTest);
		TEST_ADD(ZoneHostClusterTest::DrainDeadlineTest);
	}

private:
	using json = nlohmann::json;

	struct Sent {
		json              body;
		uint32_t          request_id = 0;
		hs::hosts::Status status     = hs::hosts::Status::Ok;
	};

	struct Rig {
		zone_host_test::Seen                seen;
		hs::watchdog::Watchdog              watchdog{{}, nullptr, [](const hs::watchdog::Event &) {}};
		hs::zonehost::Driver                driver;
		hs::cluster::EpochRecord            epochs;
		std::vector<Sent>                   sent;
		hs::zonehost::ClusterOps            ops;

		explicit Rig(uint32_t max_zones = 3)
			: driver(
				  "t1", hs::zonehost::PortPool(7050, 7074), max_zones,
				  [this](const hs::zonehost::ZoneSpec &s, uint16_t p, hs::watchdog::ZoneWatch *w) {
					  return zone_host_test::StandInZone(seen, s, p, w);
				  },
				  &watchdog
			  ),
			  ops(driver, Identity(), [this](const json &b, uint32_t id, hs::hosts::Status st) {
				  sent.push_back(Sent{b, id, st});
			  }, epochs)
		{
			driver.SetOnReport([this](const hs::zonehost::ZoneReport &r) { ops.OnReport(r); });
		}

		~Rig()
		{
			driver.RefuseStarts();
			for (const auto &z : driver.Zones()) {
				driver.Stop(z.spec, hs::zone_thread::StopKind::Shutdown);
			}
			zone_host_test::PumpUntil(driver, [this] { return driver.Count() == 0; });
		}

		static hs::zonehost::ClusterIdentity Identity()
		{
			hs::zonehost::ClusterIdentity id;
			id.host    = "t1";
			id.machine = "m73";
			id.build   = "b1";
			id.pid     = 99;
			id.address = "192.0.2.10";
			id.node    = "node-a";
			id.process = "zonehost-t1";
			return id;
		}

		void Hello(uint64_t epoch)
		{
			hs::cluster::WorldHello h;
			h.world_epoch = epoch;
			h.holder_id   = "world-a";
			ops.OnMessage(hs::cluster::op::kWorldHello, hs::cluster::HelloJson(h), 0, 0);
		}

		void Request(const std::string &op, json body, uint32_t request_id)
		{
			body["op"] = op;
			ops.OnMessage(op, body, request_id, 0);
		}

		// the last message with this op (and request id, when given)
		const Sent *Last(const std::string &op, uint32_t request_id = 0) const
		{
			for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
				if (it->body.value("op", std::string()) == op && (request_id == 0 || it->request_id == request_id)) {
					return &*it;
				}
			}
			return nullptr;
		}

		bool PumpUntil(const std::function<bool()> &done)
		{
			return zone_host_test::PumpUntil(driver, done);
		}
	};

	void WorldHelloTest()
	{
		Rig r;
		r.ops.Connected();
		// nothing before world.hello: refused world_refused
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}}, 1);
		TEST_ASSERT(r.Last("zone.start", 1) != nullptr);
		TEST_ASSERT(r.Last("zone.start", 1)->status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(r.Last("zone.start", 1)->body.value("reason", std::string()), std::string("world_refused"));
		TEST_ASSERT_EQUALS(r.driver.Count(), 0u);

		// accepted: the host says hello with its block and caps
		r.epochs.Seed(5);
		r.Hello(5);
		TEST_ASSERT(r.ops.WorldAccepted());
		const auto *hello = r.Last("hello");
		TEST_ASSERT(hello != nullptr);
		hs::hosts::HostHello h;
		std::string          error;
		TEST_ASSERT(hs::hosts::ParseHello(hello->body, h, error));
		TEST_ASSERT_EQUALS(h.host, std::string("t1"));
		TEST_ASSERT_EQUALS(h.port_low, 7050);
		TEST_ASSERT_EQUALS(h.port_high, 7074);
		TEST_ASSERT_EQUALS(h.resume_port, 7050);
		TEST_ASSERT_EQUALS(h.max_zones, 3u);
		TEST_ASSERT_EQUALS(h.pid, 99u);
		TEST_ASSERT(h.accepting);
		TEST_ASSERT(h.zones.empty());

		// a world of a lower epoch is refused, and the link takes nothing until a newer one
		r.Hello(4);
		TEST_ASSERT(!r.ops.WorldAccepted());
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}}, 2);
		TEST_ASSERT_EQUALS(r.Last("zone.start", 2)->body.value("reason", std::string()), std::string("world_refused"));
		r.Hello(6);
		TEST_ASSERT(r.ops.WorldAccepted());
		TEST_ASSERT_EQUALS(r.ops.WorldEpoch(), 6u);
	}

	void StartStopTest()
	{
		Rig r;
		r.ops.Connected();
		r.Hello(1);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}, {"is_static", false}}, 10);
		TEST_ASSERT(r.Last("zone.start", 10) == nullptr); // answered at the started report
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 10) != nullptr; }));
		const auto *ok = r.Last("zone.start", 10);
		TEST_ASSERT(ok->status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(ok->body.value("port", 0), 7051);
		TEST_ASSERT_EQUALS(ok->body.value("zone_id", 0), 1);
		const auto *started = r.Last("zone.started");
		TEST_ASSERT(started != nullptr);
		TEST_ASSERT_EQUALS(started->body.value("zone", std::string()), std::string("qeynos"));
		TEST_ASSERT_EQUALS(started->body.value("zone_id", 0), 1);
		TEST_ASSERT_EQUALS(started->body.value("port", 0), 7051);
		// the dynamic flag reached the zone's spec
		TEST_ASSERT_EQUALS(r.driver.Zones().size(), 1u);
		TEST_ASSERT(!r.driver.Zones()[0].spec.is_static);

		// the hello after a reconnect lists the zone, with the id world gave
		r.ops.Disconnected();
		r.ops.Connected();
		r.Hello(1);
		hs::hosts::HostHello h;
		std::string          error;
		TEST_ASSERT(hs::hosts::ParseHello(r.Last("hello")->body, h, error));
		TEST_ASSERT_EQUALS(h.zones.size(), 1u);
		TEST_ASSERT_EQUALS(h.zones[0].zone_id, 1u);
		TEST_ASSERT_EQUALS(h.zones[0].port, 7051);

		// zone.stop by zone id: answered once the thread has ended
		r.Request(hs::hosts::op::kZoneStop, {{"zone_id", 1}, {"kind", "idle"}}, 11);
		TEST_ASSERT(r.Last("zone.stop", 11) == nullptr);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.stop", 11) != nullptr; }));
		TEST_ASSERT(r.Last("zone.stop", 11)->status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(r.driver.Count(), 0u);
		const auto *stopped = r.Last("zone.stopped");
		TEST_ASSERT(stopped != nullptr);
		TEST_ASSERT_EQUALS(stopped->body.value("kind", std::string()), std::string("idle"));
		TEST_ASSERT_EQUALS(r.ops.Pending(), 0u);

		// a zone the host does not run
		r.Request(hs::hosts::op::kZoneStop, {{"zone", "qcat"}}, 12);
		TEST_ASSERT_EQUALS(r.Last("zone.stop", 12)->body.value("reason", std::string()), std::string("unknown_zone"));
	}

	void RefusalsTest()
	{
		Rig r(2);
		r.ops.Connected();
		r.Hello(1);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}}, 1);
		// the same zone while it starts: exists
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}}, 2);
		TEST_ASSERT_EQUALS(r.Last("zone.start", 2)->body.value("reason", std::string()), std::string("exists"));
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos2"}}, 3);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 1) && r.Last("zone.start", 3); }));
		// max_zones 2: full
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "freporte"}}, 4);
		TEST_ASSERT(r.Last("zone.start", 4)->status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(r.Last("zone.start", 4)->body.value("reason", std::string()), std::string("full"));
		// another instance of a running zone is another zone, but the host is full
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"instance_id", 5}}, 5);
		TEST_ASSERT_EQUALS(r.Last("zone.start", 5)->body.value("reason", std::string()), std::string("full"));
		// a bad request
		r.Request(hs::hosts::op::kZoneStart, {{"zone_id", 4}}, 6);
		TEST_ASSERT_EQUALS(r.Last("zone.start", 6)->body.value("reason", std::string()), std::string("bad_request"));
		// loading from state is not H5-5c's
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qcat"}, {"reason", "move_in"}, {"start_from", {{"ref", "x"}}}}, 7);
		TEST_ASSERT_EQUALS(r.Last("zone.start", 7)->body.value("reason", std::string()), std::string("unsupported"));
		// zone.exec has no JSON form
		r.Request(hs::hosts::op::kZoneExec, {{"zone", "qeynos"}}, 8);
		TEST_ASSERT_EQUALS(r.Last("zone.exec", 8)->body.value("reason", std::string()), std::string("unsupported"));
		// draining: refused, then undrained
		r.Request(hs::hosts::op::kZoneStop, {{"zone", "qeynos2"}}, 9);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.stop", 9) != nullptr; }));
		r.Request(hs::hosts::op::kHostDrain, {{"deadline_s", 60}}, 10);
		TEST_ASSERT(r.Last("host.drain", 10)->status == hs::hosts::Status::Ok);
		TEST_ASSERT(!r.ops.Accepting());
		TEST_ASSERT_EQUALS(r.ops.DrainDeadlineS(), 60u);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "freporte"}}, 11);
		TEST_ASSERT_EQUALS(r.Last("zone.start", 11)->body.value("reason", std::string()), std::string("draining"));
		TEST_ASSERT_EQUALS(r.driver.Count(), 1u); // the zones run on
		r.Request(hs::hosts::op::kHostUndrain, json::object(), 12);
		TEST_ASSERT(r.ops.Accepting());
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "freporte"}}, 13);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 13) != nullptr; }));
		TEST_ASSERT(r.Last("zone.start", 13)->status == hs::hosts::Status::Ok);
	}

	// H5-5c review: a start for a zone that is stopping is refused `exists`, and that zone's zone.stopped goes out
	// after the refusal (world sends the start again on it, HostList::ZoneEnded); by then the slot is free
	void StartDuringStopTest()
	{
		Rig r;
		r.ops.Connected();
		r.Hello(1);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}}, 1);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 1) != nullptr; }));
		r.Request(hs::hosts::op::kZoneStop, {{"zone_id", 1}, {"kind", "idle"}}, 2);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}}, 3);
		const auto *exists = r.Last("zone.start", 3);
		TEST_ASSERT(exists != nullptr);
		TEST_ASSERT(exists->status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(exists->body.value("reason", std::string()), std::string("exists"));
		const size_t exists_at = static_cast<size_t>(exists - r.sent.data());
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.stop", 2) != nullptr; }));
		TEST_ASSERT_EQUALS(r.driver.Count(), 0u);
		size_t stopped_at = r.sent.size();
		for (size_t i = 0; i < r.sent.size(); ++i) {
			if (r.sent[i].body.value("op", std::string()) == "zone.stopped") {
				stopped_at = i;
			}
		}
		TEST_ASSERT(stopped_at < r.sent.size());
		TEST_ASSERT(stopped_at > exists_at);
		// world's second start: taken
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}}, 4);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 4) != nullptr; }));
		TEST_ASSERT(r.Last("zone.start", 4)->status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(r.driver.Count(), 1u);
	}

	void BootFailedTest()
	{
		Rig r;
		r.ops.Connected();
		r.Hello(1);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "bad"}, {"zone_id", 77}}, 1); // the stand-in fails "bad"
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 1) != nullptr; }));
		TEST_ASSERT(r.Last("zone.start", 1)->status == hs::hosts::Status::Failed);
		TEST_ASSERT_EQUALS(r.Last("zone.start", 1)->body.value("reason", std::string()), std::string("boot_failed"));
		const auto *e = r.Last("zone.boot_failed");
		TEST_ASSERT(e != nullptr);
		TEST_ASSERT_EQUALS(e->body.value("zone_id", 0), 77);
		TEST_ASSERT(r.PumpUntil([&] { return r.driver.Count() == 0; })); // its port and slot are free
		TEST_ASSERT_EQUALS(r.ops.Pending(), 0u);
	}

	void FreezeTest()
	{
		Rig r;
		r.ops.Connected();
		r.Hello(1);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}}, 1);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 1) != nullptr; }));
		r.Request(hs::hosts::op::kZonePause, {{"zone", "qeynos"}, {"deadline_ms", 60000}}, 2);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.pause", 2) != nullptr; }));
		TEST_ASSERT(r.Last("zone.pause", 2)->status == hs::hosts::Status::Ok);
		r.Request(hs::hosts::op::kZoneResume, {{"zone", "qeynos"}}, 3);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.resume", 3) && r.Last("zone.unpaused"); }));
		TEST_ASSERT(r.Last("zone.resume", 3)->status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(r.Last("zone.unpaused")->body.value("kind", std::string()), std::string("command"));
		// a hold, then a stop the hold refuses (shutdown would save players the new owner has), then abort
		r.Request(hs::hosts::op::kZoneHold, {{"zone", "qeynos"}, {"epoch", 7}}, 4);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.hold", 4) && r.Last("zone.held"); }));
		TEST_ASSERT_EQUALS(r.Last("zone.held")->body.value("epoch", 0), 7);
		r.Request(hs::hosts::op::kZoneStop, {{"zone", "qeynos"}, {"kind", "shutdown"}}, 5);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.stop", 5) != nullptr; }));
		TEST_ASSERT(r.Last("zone.stop", 5)->status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(r.Last("zone.stop", 5)->body.value("reason", std::string()), std::string("zone_refused"));
		TEST_ASSERT_EQUALS(r.driver.Count(), 1u);
		r.Request(hs::hosts::op::kZoneAbort, {{"zone", "qeynos"}, {"epoch", 7}}, 6);
		TEST_ASSERT(r.PumpUntil([&] { return r.driver.Count() == 0; })); // an aborted hold ends abandon
		TEST_ASSERT(r.Last("zone.abort", 6) != nullptr);
		TEST_ASSERT_EQUALS(r.Last("zone.stopped")->body.value("kind", std::string()), std::string("abandon"));
		// a freeze op for a zone the host does not run
		r.Request(hs::hosts::op::kZonePause, {{"zone", "qeynos"}}, 7);
		TEST_ASSERT_EQUALS(r.Last("zone.pause", 7)->body.value("reason", std::string()), std::string("unknown_zone"));
	}

	void HostCommandsTest()
	{
		EQEmuLogSys::LogSettings outputs{};
		hs::zonehost::SetConsoleLevel(outputs, 2);
		TEST_ASSERT(outputs.is_category_enabled && outputs.log_to_console == 2);
		outputs.log_to_file = 1;
		hs::zonehost::SetConsoleLevel(outputs, 0);
		TEST_ASSERT(outputs.is_category_enabled && outputs.log_to_console == 0);
		outputs.log_to_file = 0;
		outputs.log_to_gmsay = 1;
		hs::zonehost::SetConsoleLevel(outputs, 0);
		TEST_ASSERT(outputs.is_category_enabled);
		outputs.log_to_gmsay = 0;
		outputs.log_to_discord = 1;
		hs::zonehost::SetConsoleLevel(outputs, 0);
		TEST_ASSERT(!outputs.is_category_enabled);
		outputs.discord_webhook_id = 1;
		hs::zonehost::SetConsoleLevel(outputs, 0);
		TEST_ASSERT(outputs.is_category_enabled);

		Rig r;
		r.ops.Connected();
		r.Hello(1);
		// no log level hook: refused
		r.Request(hs::hosts::op::kHostLogLevel, {{"category", "Zoning"}, {"level", 3}}, 1);
		TEST_ASSERT(r.Last("host.log_level", 1)->status == hs::hosts::Status::Refused);
		std::string got;
		r.ops.SetLogLevel([&got](const std::string &c, int level, std::string &why) {
			if (c == "nosuch") {
				why = "no log category [nosuch]";
				return false;
			}
			got = c + "=" + std::to_string(level);
			return true;
		});
		r.Request(hs::hosts::op::kHostLogLevel, {{"category", "Zoning"}, {"level", 3}}, 2);
		TEST_ASSERT(r.Last("host.log_level", 2)->status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(got, std::string("Zoning=3"));
		r.Request(hs::hosts::op::kHostLogLevel, {{"category", "nosuch"}, {"level", 1}}, 3);
		TEST_ASSERT(r.Last("host.log_level", 3)->status == hs::hosts::Status::Refused);
		r.Request(hs::hosts::op::kHostLogLevel, {{"category", "Zoning"}, {"level", 9}}, 4);
		TEST_ASSERT_EQUALS(r.Last("host.log_level", 4)->body.value("reason", std::string()), std::string("bad_request"));
		// an op that is not the host link's is dropped, not answered
		const size_t before = r.sent.size();
		r.Request("zone.resync", json::object(), 5);
		TEST_ASSERT_EQUALS(r.sent.size(), before);
	}

	void ShutdownTest()
	{
		Rig r;
		r.ops.Connected();
		r.Hello(1);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}}, 1);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos2"}}, 2);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 1) && r.Last("zone.start", 2); }));
		r.Request(hs::hosts::op::kHostShutdown, {{"kind", "abandon"}}, 3);
		TEST_ASSERT(r.Last("host.shutdown", 3)->status == hs::hosts::Status::Ok);
		TEST_ASSERT(r.ops.ShutdownAsked());
		TEST_ASSERT(r.driver.RefusesStarts());
		TEST_ASSERT(r.PumpUntil([&] { return r.driver.Count() == 0; }));
		size_t stopped = 0;
		for (const auto &s : r.sent) {
			if (s.body.value("op", std::string()) == "zone.stopped") {
				TEST_ASSERT_EQUALS(s.body.value("kind", std::string()), std::string("abandon"));
				++stopped;
			}
		}
		TEST_ASSERT_EQUALS(stopped, 2u);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}}, 4);
		TEST_ASSERT_EQUALS(r.Last("zone.start", 4)->body.value("reason", std::string()), std::string("draining"));

		// a shutdown hook takes the shutdown's place (the host's: the signal path for kind shutdown)
		Rig h;
		hs::zone_thread::StopKind asked = hs::zone_thread::StopKind::None;
		h.ops.SetShutdown([&asked](hs::zone_thread::StopKind k) { asked = k; });
		h.ops.Connected();
		h.Hello(1);
		h.Request(hs::hosts::op::kHostShutdown, json::object(), 1);
		TEST_ASSERT(asked == hs::zone_thread::StopKind::Shutdown);
		TEST_ASSERT(!h.driver.RefusesStarts());
	}

	void MetricsAndLinkTest()
	{
		Rig r;
		r.ops.SetStats([](hs::hosts::HostMetrics &m) {
			m.rss_kb  = 1000;
			m.threads = 7;
		});
		// not connected: nothing is sent
		r.Hello(1);
		TEST_ASSERT(r.sent.empty());
		r.ops.Tick(1000000);
		TEST_ASSERT(r.sent.empty());

		r.ops.Connected();
		r.ops.Tick(0);
		TEST_ASSERT(r.Last("metrics") == nullptr); // before world's hello
		r.Hello(1);                                // at now 0: the first metrics 5 s later
		r.ops.Tick(hs::zonehost::kMetricsEveryMs - 1);
		TEST_ASSERT(r.Last("metrics") == nullptr);
		r.ops.Tick(hs::zonehost::kMetricsEveryMs);
		const auto *m = r.Last("metrics");
		TEST_ASSERT(m != nullptr);
		hs::hosts::HostMetrics back;
		std::string            error;
		TEST_ASSERT(hs::hosts::ParseMetrics(m->body, back, error));
		TEST_ASSERT_EQUALS(back.rss_kb, 1000u);
		TEST_ASSERT_EQUALS(back.threads, 7u);
		TEST_ASSERT_EQUALS(back.max_zones, 3u);
		const size_t n = r.sent.size();
		r.ops.Tick(hs::zonehost::kMetricsEveryMs + 10);
		TEST_ASSERT_EQUALS(r.sent.size(), n); // every 5 s, not every tick

		// a start in flight when the link goes: forgotten, its report goes nowhere
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}}, 1);
		r.ops.Disconnected();
		TEST_ASSERT_EQUALS(r.ops.Pending(), 0u);
		const size_t at = r.sent.size();
		TEST_ASSERT(r.PumpUntil([&] { return r.driver.Count() == 1 && r.driver.StartedCount() == 1; }));
		TEST_ASSERT_EQUALS(r.sent.size(), at);
	}

	// H5-6: hs-control's link (zone-hosts.md 6.1): hello at once with the host's hs-node names (no epoch); its requests
	// answered on its own link; the zone events and metrics go to both peers that took the host; a lost link forgets
	// only its own requests; world.hello is world's alone; a drain from hs-control is the host's
	void ControlPeerTest()
	{
		std::vector<Sent> control;
		Rig               r;
		r.ops.SetControlSend([&control](const json &b, uint32_t id, hs::hosts::Status st) {
			control.push_back(Sent{b, id, st});
		});
		const auto last = [&control](const std::string &op, uint32_t request_id = 0) -> const Sent * {
			for (auto it = control.rbegin(); it != control.rend(); ++it) {
				if (it->body.value("op", std::string()) == op && (request_id == 0 || it->request_id == request_id)) {
					return &*it;
				}
			}
			return nullptr;
		};

		// nothing before the link is up; at Connected the hello goes at once
		r.ops.Tick(0);
		TEST_ASSERT(control.empty());
		r.ops.Connected(hs::zonehost::Peer::Control);
		TEST_ASSERT(r.ops.ControlAccepted());
		TEST_ASSERT(!r.ops.WorldAccepted());
		const auto *hello = last("hello");
		TEST_ASSERT(hello != nullptr);
		hs::hosts::HostHello h;
		std::string          error;
		TEST_ASSERT(hs::hosts::ParseHello(hello->body, h, error));
		TEST_ASSERT_EQUALS(h.host, std::string("t1"));
		TEST_ASSERT_EQUALS(h.node, std::string("node-a"));
		TEST_ASSERT_EQUALS(h.process, std::string("zonehost-t1"));
		TEST_ASSERT(r.sent.empty()); // nothing to world: its link is down

		// a start from hs-control: answered on hs-control's link; zone.started to hs-control only (world not up)
		r.ops.OnMessage(hs::hosts::op::kZoneStart, json{{"op", "zone.start"}, {"zone", "qeynos"}, {"zone_id", 1}}, 7, 0,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last("zone.start", 7) != nullptr; }));
		TEST_ASSERT(last("zone.start", 7)->status == hs::hosts::Status::Ok);
		TEST_ASSERT(last("zone.started") != nullptr);
		TEST_ASSERT(r.sent.empty());

		// world comes up: hello after its world.hello; a world start is answered to world, its event goes to both
		r.ops.Connected();
		r.Hello(1);
		TEST_ASSERT(r.Last("hello") != nullptr);
		const size_t control_before = control.size();
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qcat"}, {"zone_id", 45}}, 8);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 8) != nullptr; }));
		TEST_ASSERT(r.Last("zone.start", 8)->status == hs::hosts::Status::Ok);
		TEST_ASSERT(last("zone.start", 8) == nullptr); // not answered on hs-control's link
		TEST_ASSERT(r.Last("zone.started") != nullptr);
		bool control_saw_qcat = false;
		for (size_t i = control_before; i < control.size(); ++i) {
			control_saw_qcat |= control[i].body.value("op", std::string()) == "zone.started" &&
			                    control[i].body.value("zone", std::string()) == "qcat";
		}
		TEST_ASSERT(control_saw_qcat);

		// metrics to both, each on its own 5 s
		r.ops.Tick(1);
		TEST_ASSERT(last("metrics") != nullptr); // hs-control's first at its next Tick
		TEST_ASSERT(r.Last("metrics") == nullptr); // world's 5 s after its hello (at 0)
		r.ops.Tick(hs::zonehost::kMetricsEveryMs);
		TEST_ASSERT(r.Last("metrics") != nullptr);

		// world.hello on hs-control's link is dropped (the epoch is world's)
		const auto epoch = r.ops.WorldEpoch();
		hs::cluster::WorldHello wh;
		wh.world_epoch = epoch + 5;
		wh.holder_id   = "intruder";
		r.ops.OnMessage(hs::cluster::op::kWorldHello, hs::cluster::HelloJson(wh), 0, 0, hs::zonehost::Peer::Control);
		TEST_ASSERT_EQUALS(r.ops.WorldEpoch(), epoch);

		// a stop from hs-control in flight when its link goes: forgotten; a world stop in flight is still answered
		r.ops.OnMessage(hs::hosts::op::kZoneStop, json{{"op", "zone.stop"}, {"zone", "qeynos"}}, 9, 0,
		                hs::zonehost::Peer::Control);
		r.Request(hs::hosts::op::kZoneStop, {{"zone", "qcat"}}, 10);
		r.ops.Disconnected(hs::zonehost::Peer::Control);
		TEST_ASSERT(!r.ops.ControlAccepted());
		const size_t control_at = control.size();
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.stop", 10) != nullptr && r.driver.Count() == 0; }));
		TEST_ASSERT(r.Last("zone.stop", 10)->status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(control.size(), control_at); // nothing to a link that is down
		TEST_ASSERT_EQUALS(r.ops.Pending(), 0u);

		// a drain from hs-control is the host's: world's start is refused draining
		r.ops.Connected(hs::zonehost::Peer::Control);
		r.ops.OnMessage(hs::hosts::op::kHostDrain, json{{"op", "host.drain"}, {"deadline_s", 60}}, 11, 0,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(last("host.drain", 11) != nullptr && last("host.drain", 11)->status == hs::hosts::Status::Ok);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}}, 12);
		TEST_ASSERT_EQUALS(r.Last("zone.start", 12)->body.value("reason", std::string()), std::string("draining"));
	}

	void LivePositionsTest()
	{
		std::vector<Sent> control;
		std::atomic_bool ran_on_zone_thread = false;
		std::atomic_bool got_combat = false;
		std::atomic_bool got_health = false;
		std::atomic_bool got_since = false;
		std::atomic<uint32_t> since_value = 0;
		std::atomic_bool geometry_thread = false;
		std::atomic_bool geometry_range = false;
		Rig r;
		r.ops.SetControlSend([&control](const json &b, uint32_t id, hs::hosts::Status st) {
			control.push_back(Sent{b, id, st});
		});
		const auto last = [&control](const std::string &op, uint32_t request_id) -> const Sent * {
			for (auto it = control.rbegin(); it != control.rend(); ++it) {
				if (it->body.value("op", std::string()) == op && it->request_id == request_id) {
					return &*it;
				}
			}
			return nullptr;
		};

		r.ops.SetLivePositions([&](bool include_combat, bool include_health, std::optional<uint32_t> since) {
			ran_on_zone_thread.store(hs::zone_thread::IsZoneThread(), std::memory_order_release);
			got_combat.store(include_combat, std::memory_order_release);
			got_health.store(include_health, std::memory_order_release);
			got_since.store(since.has_value(), std::memory_order_release);
			if (since) since_value.store(*since, std::memory_order_release);
			json row = json::array({5, 1, 1.0, 2.0, 3.0, 4.0, "Rat", 55, 66, 36, 2, 0, 4.0, 0.0, 9, 0, 0});
			if (include_combat) {
				row.push_back(1);
			}
			return json{{"status", "ok"}, {"rows", json::array({row})}}.dump();
		});

		r.ops.Connected(hs::zonehost::Peer::Control);
		r.ops.OnMessage(hs::hosts::op::kZoneStart,
		                json{{"op", "zone.start"}, {"zone", "qeynos"}, {"zone_id", 1}}, 41, 0,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last("zone.start", 41) != nullptr; }));

		r.ops.OnMessage(hs::hosts::op::kZoneLivePositions,
		                json{{"op", "zone.live_positions"}, {"zone", "qeynos"}, {"combat", true}, {"health", true}}, 42, 10,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last("zone.live_positions", 42) != nullptr; }));
		const auto *reply = last("zone.live_positions", 42);
		TEST_ASSERT(reply != nullptr);
		TEST_ASSERT(reply->status == hs::hosts::Status::Ok);
		TEST_ASSERT(reply->body.contains("data"));
		TEST_ASSERT_EQUALS(reply->body["data"]["status"], "ok");
		TEST_ASSERT_EQUALS(reply->body["data"]["rows"][0][17], 1);
		TEST_ASSERT(ran_on_zone_thread.load(std::memory_order_acquire));
		TEST_ASSERT(got_combat.load(std::memory_order_acquire));
		TEST_ASSERT(got_health.load(std::memory_order_acquire));
		TEST_ASSERT(!got_since.load(std::memory_order_acquire));

		r.ops.SetLiveMapGeometry([&](uint32_t offset, uint32_t count) {
			geometry_thread.store(hs::zone_thread::IsZoneThread(), std::memory_order_release);
			geometry_range.store(offset == 3 && count == 1, std::memory_order_release);
			return json{{"status", "ok"}, {"offset", offset}, {"total", 4}, {"vertices", json::array({1, 2, 3, 4, 5, 6, 7, 8, 9})}}.dump();
		});
		r.ops.OnMessage(hs::hosts::op::kZoneLiveMapGeometry,
		                json{{"op", hs::hosts::op::kZoneLiveMapGeometry}, {"zone", "qeynos"}, {"offset", 3}, {"count", 1}},
		                46, 21, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(hs::hosts::op::kZoneLiveMapGeometry, 46) != nullptr; }));
		TEST_ASSERT(geometry_thread.load(std::memory_order_acquire));
		TEST_ASSERT(geometry_range.load(std::memory_order_acquire));
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveMapGeometry, 46)->status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(last(hs::hosts::op::kZoneLiveMapGeometry, 46)->body["data"]["vertices"].size(), 9u);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveMapGeometry,
		                json{{"op", hs::hosts::op::kZoneLiveMapGeometry}, {"zone", "qeynos"}, {"offset", 0}, {"count", 0}},
		                47, 22, hs::zonehost::Peer::Control);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveMapGeometry, 47) != nullptr);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveMapGeometry, 47)->status == hs::hosts::Status::Refused);

		std::atomic_bool pick_thread = false;
		std::atomic_bool pick_ray = false;
		r.ops.SetLiveMapPick([&](const glm::vec3 &from, const glm::vec3 &to) {
			pick_thread.store(hs::zone_thread::IsZoneThread(), std::memory_order_release);
			pick_ray.store(from.x == 1.0f && from.y == 2.0f && from.z == 3.0f &&
			               to.x == 4.0f && to.y == 5.0f && to.z == 6.0f, std::memory_order_release);
			return json{{"status", "ok"}, {"position", json::array({2.0, 3.0, 0.0})}}.dump();
		});
		r.ops.OnMessage(hs::hosts::op::kZoneLiveMapPick,
		                json{{"op", hs::hosts::op::kZoneLiveMapPick}, {"zone", "qeynos"},
		                     {"from", json::array({1.0, 2.0, 3.0})}, {"to", json::array({4.0, 5.0, 6.0})}},
		                48, 23, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(hs::hosts::op::kZoneLiveMapPick, 48) != nullptr; }));
		TEST_ASSERT(pick_thread.load(std::memory_order_acquire));
		TEST_ASSERT(pick_ray.load(std::memory_order_acquire));
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveMapPick, 48)->status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(last(hs::hosts::op::kZoneLiveMapPick, 48)->body["data"]["position"][2], 0.0);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveMapPick,
		                json{{"op", hs::hosts::op::kZoneLiveMapPick}, {"zone", "qeynos"},
		                     {"from", json::array({1.0, 2.0, 3.0})}, {"to", json::array({1.0, 2.0, 3.0})}},
		                49, 24, hs::zonehost::Peer::Control);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveMapPick, 49) != nullptr);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveMapPick, 49)->status == hs::hosts::Status::Refused);

		r.ops.OnMessage(hs::hosts::op::kZoneLivePositions,
		                json{{"op", "zone.live_positions"}, {"zone", "qeynos"}, {"combat", true}, {"since", 9}}, 44, 15,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last("zone.live_positions", 44) != nullptr; }));
		TEST_ASSERT(got_since.load(std::memory_order_acquire));
		TEST_ASSERT_EQUALS(since_value.load(std::memory_order_acquire), 9u);

		r.ops.OnMessage(hs::hosts::op::kZoneLivePositions,
		                json{{"op", "zone.live_positions"}, {"zone", "qeynos"}, {"since", -1}}, 45, 16,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(last("zone.live_positions", 45) != nullptr);
		TEST_ASSERT(last("zone.live_positions", 45)->status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(last("zone.live_positions", 45)->body.value("reason", std::string()),
		                   std::string(hs::hosts::kRefusalBadRequest));

		r.ops.OnMessage(hs::hosts::op::kZoneLivePositions,
		                json{{"op", "zone.live_positions"}, {"zone", "qeynos"}, {"combat", "yes"}}, 43, 20,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(last("zone.live_positions", 43) != nullptr);
		TEST_ASSERT(last("zone.live_positions", 43)->status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(last("zone.live_positions", 43)->body.value("reason", std::string()),
		                   std::string(hs::hosts::kRefusalBadRequest));

		std::atomic_bool inspect_on_zone_thread = false;
		std::atomic_bool inspect_identity_matches = false;
		r.ops.SetLiveInspect([&](uint32_t id, uint8_t kind, uint32_t token, const std::string &name) {
			inspect_on_zone_thread.store(hs::zone_thread::IsZoneThread(), std::memory_order_release);
			inspect_identity_matches.store(id == 5 && kind == 3 && token == 77 && name == "Rat corpse",
			                              std::memory_order_release);
			return json{{"status", "ok"}, {"kind", kind}, {"editable", false},
			            {"revision", "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"},
			            {"coin", {{"platinum", 0}, {"gold", 0}, {"silver", 0}, {"copper", 0}}},
			            {"items", json::array()}}.dump();
		});
		r.ops.OnMessage(hs::hosts::op::kZoneLiveInspect,
		                json{{"op", hs::hosts::op::kZoneLiveInspect}, {"zone", "qeynos"}, {"instance_id", 0}, {"id", 5}, {"actor_kind", 3},
		                     {"token", 77}, {"name", "Rat corpse"}},
		                46, 21, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(hs::hosts::op::kZoneLiveInspect, 46) != nullptr; }));
		TEST_ASSERT(inspect_on_zone_thread.load(std::memory_order_acquire));
		TEST_ASSERT(inspect_identity_matches.load(std::memory_order_acquire));
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveInspect, 46)->status == hs::hosts::Status::Ok);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveInspect,
		                json{{"op", hs::hosts::op::kZoneLiveInspect}, {"zone", "qeynos"}, {"id", 5}, {"actor_kind", 4}, {"token", 77}, {"name", "Rat"}},
		                47, 22, hs::zonehost::Peer::Control);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveInspect, 47) != nullptr);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveInspect, 47)->status == hs::hosts::Status::Refused);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveInspect,
		                json{{"zone", "qeynos"}, {"id", 5}, {"actor_kind", 3}, {"token", 77}, {"name", "Rat"}},
		                48, 23, hs::zonehost::Peer::Control);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveInspect, 48) != nullptr);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveInspect, 48)->status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(last(hs::hosts::op::kZoneLiveInspect, 48)->body.value("reason", std::string()),
		                   std::string(hs::hosts::kRefusalBadRequest));
		r.ops.OnMessage(hs::hosts::op::kZoneLiveInspect,
		                json{{"op", "zone.live_positions"}, {"zone", "qeynos"}, {"id", 5},
		                     {"actor_kind", 3}, {"token", 77}, {"name", "Rat"}},
		                49, 24, hs::zonehost::Peer::Control);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveInspect, 49) != nullptr);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveInspect, 49)->status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(last(hs::hosts::op::kZoneLiveInspect, 49)->body.value("reason", std::string()),
		                   std::string(hs::hosts::kRefusalBadRequest));
		r.ops.OnMessage(hs::hosts::op::kZoneLiveInspect,
		                json{{"op", hs::hosts::op::kZoneLiveInspect}, {"zone", "qeynos"}, {"zone_id", 2},
		                     {"instance_id", 0}, {"id", 5}, {"actor_kind", 3}, {"token", 77}, {"name", "Rat"}},
		                55, 30, hs::zonehost::Peer::Control);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveInspect, 55) != nullptr);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveInspect, 55)->status == hs::hosts::Status::Refused);

		std::atomic_bool action_on_zone_thread = false;
		std::atomic_bool action_identity_matches = false;
		std::atomic_bool forwarded_pet_heal = false;
		std::atomic_bool forwarded_kill = false;
		std::atomic_bool forwarded_depop = false;
		std::atomic_bool forwarded_move = false;
		std::atomic_bool forwarded_corpse_move = false;
		std::atomic_bool forwarded_corpse_remove = false;
		std::atomic_bool move_position_matches = false;
		std::atomic_bool action_refuse = false;
		std::atomic_bool action_unsafe_position = false;
		r.ops.SetLiveAction([&](uint32_t id, uint8_t kind, uint32_t token, const std::string &name, const std::string &action, const glm::vec3 &position) {
			action_on_zone_thread.store(hs::zone_thread::IsZoneThread(), std::memory_order_release);
			action_identity_matches.store(hs::live::ValidLiveNpcAction(id, kind, token, name, action), std::memory_order_release);
			forwarded_kill.store(action == "kill", std::memory_order_release);
			forwarded_pet_heal.store(kind == 2 && action == "heal", std::memory_order_release);
			forwarded_depop.store(action == "depop", std::memory_order_release);
			forwarded_move.store(action == "move", std::memory_order_release);
			forwarded_corpse_move.store(kind == 3 && action == "move", std::memory_order_release);
			forwarded_corpse_remove.store(kind == 3 && action == "remove", std::memory_order_release);
			move_position_matches.store(position == glm::vec3(10.0f, 20.0f, 30.0f), std::memory_order_release);
			return action == "move" && action_unsafe_position.load(std::memory_order_acquire) ? json{{"status", "unsafe_position"}}.dump() :
			       action == "move" ? json{{"status", "ok"}, {"position", {10.0, 20.0, 30.0}}}.dump() :
			       json{{"status", action_refuse.load(std::memory_order_acquire) ? "refused" : "ok"}}.dump();
		});
		r.ops.OnMessage(hs::hosts::op::kZoneLiveAction,
		                json{{"op", hs::hosts::op::kZoneLiveAction}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"id", 5}, {"actor_kind", 1}, {"token", 77}, {"name", "Rat"}, {"action", "heal"}},
		                50, 25, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(hs::hosts::op::kZoneLiveAction, 50) != nullptr; }));
		TEST_ASSERT(action_on_zone_thread.load(std::memory_order_acquire));
		TEST_ASSERT(action_identity_matches.load(std::memory_order_acquire));
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 50)->status == hs::hosts::Status::Ok);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveAction,
		                json{{"op", hs::hosts::op::kZoneLiveAction}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"id", 5}, {"actor_kind", 2}, {"token", 77}, {"name", "Rat pet"}, {"action", "heal"}},
		                62, 25, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(hs::hosts::op::kZoneLiveAction, 62) != nullptr; }));
		TEST_ASSERT(action_identity_matches.load(std::memory_order_acquire));
		TEST_ASSERT(forwarded_pet_heal.load(std::memory_order_acquire));
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 62)->status == hs::hosts::Status::Ok);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveAction,
		                json{{"op", hs::hosts::op::kZoneLiveAction}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"id", 5}, {"actor_kind", 1}, {"token", 77}, {"name", "Rat"}, {"action", "kill"}},
		                51, 26, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(hs::hosts::op::kZoneLiveAction, 51) != nullptr; }));
		TEST_ASSERT(forwarded_kill.load(std::memory_order_acquire));
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 51)->status == hs::hosts::Status::Ok);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveAction,
		                json{{"op", hs::hosts::op::kZoneLiveAction}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"id", 5}, {"actor_kind", 1}, {"token", 77}, {"name", "Rat"}, {"action", "depop"}},
		                56, 26, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(hs::hosts::op::kZoneLiveAction, 56) != nullptr; }));
		TEST_ASSERT(forwarded_depop.load(std::memory_order_acquire));
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 56)->status == hs::hosts::Status::Ok);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveAction,
		                json{{"op", hs::hosts::op::kZoneLiveAction}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"id", 5}, {"actor_kind", 1}, {"token", 77}, {"name", "Rat"}, {"action", "move"},
		                     {"position", {{"x", 10}, {"y", 20}, {"z", 30}}}},
		                57, 26, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(hs::hosts::op::kZoneLiveAction, 57) != nullptr; }));
		TEST_ASSERT(forwarded_move.load(std::memory_order_acquire));
		TEST_ASSERT(move_position_matches.load(std::memory_order_acquire));
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 57)->status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(last(hs::hosts::op::kZoneLiveAction, 57)->body.value("data", json{}).value("position", json{}),
		                   json::array({10.0, 20.0, 30.0}));
		r.ops.OnMessage(hs::hosts::op::kZoneLiveAction,
		                json{{"op", hs::hosts::op::kZoneLiveAction}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"id", 6}, {"actor_kind", 3}, {"token", 78}, {"name", "Rat corpse"}, {"action", "move"},
		                     {"position", {{"x", 10}, {"y", 20}, {"z", 30}}}},
		                60, 26, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(hs::hosts::op::kZoneLiveAction, 60) != nullptr; }));
		TEST_ASSERT(forwarded_corpse_move.load(std::memory_order_acquire));
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 60)->status == hs::hosts::Status::Ok);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveAction,
		                json{{"op", hs::hosts::op::kZoneLiveAction}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"id", 6}, {"actor_kind", 3}, {"token", 78}, {"name", "Rat corpse"}, {"action", "remove"}},
		                58, 26, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(hs::hosts::op::kZoneLiveAction, 58) != nullptr; }));
		TEST_ASSERT(forwarded_corpse_remove.load(std::memory_order_acquire));
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 58)->status == hs::hosts::Status::Ok);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveAction,
		                json{{"op", hs::hosts::op::kZoneLiveAction}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"id", 6}, {"actor_kind", 3}, {"token", 78}, {"name", "Rat corpse"}, {"action", "heal"}},
		                59, 26, hs::zonehost::Peer::Control);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 59) != nullptr);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 59)->status == hs::hosts::Status::Refused);
		action_unsafe_position.store(true, std::memory_order_release);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveAction,
		                json{{"op", hs::hosts::op::kZoneLiveAction}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"id", 5}, {"actor_kind", 1}, {"token", 77}, {"name", "Rat"}, {"action", "move"},
		                     {"position", {{"x", 10}, {"y", 20}, {"z", 30}}}},
		                61, 26, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(hs::hosts::op::kZoneLiveAction, 61) != nullptr; }));
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 61)->status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(last(hs::hosts::op::kZoneLiveAction, 61)->body.value("data", json{}).value("status", std::string()),
		                   std::string("unsafe_position"));
		action_unsafe_position.store(false, std::memory_order_release);
		action_refuse.store(true, std::memory_order_release);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveAction,
		                json{{"op", hs::hosts::op::kZoneLiveAction}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"id", 5}, {"actor_kind", 1}, {"token", 77}, {"name", "Rat"}, {"action", "kill"}},
		                52, 27, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(hs::hosts::op::kZoneLiveAction, 52) != nullptr; }));
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 52)->status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(last(hs::hosts::op::kZoneLiveAction, 52)->body.value("data", json{}).value("status", std::string()),
		                   std::string("refused"));
		r.ops.OnMessage(hs::hosts::op::kZoneLiveAction,
		                json{{"op", hs::hosts::op::kZoneLiveAction}, {"zone", "qeynos"}, {"id", 5},
		                     {"actor_kind", 2}, {"token", 77}, {"name", "Rat"}, {"action", "kill"}},
		                53, 28, hs::zonehost::Peer::Control);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 53) != nullptr);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 53)->status == hs::hosts::Status::Refused);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveAction,
		                json{{"op", hs::hosts::op::kZoneLiveAction}, {"zone", "qeynos"}, {"zone_id", 2},
		                     {"instance_id", 0}, {"id", 5}, {"actor_kind", 1}, {"token", 77}, {"name", "Rat"}, {"action", "kill"}},
		                54, 29, hs::zonehost::Peer::Control);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 54) != nullptr);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveAction, 54)->status == hs::hosts::Status::Refused);

		std::atomic_bool loot_edit_on_zone_thread = false;
		std::atomic_bool loot_edit_identity_matches = false;
		std::atomic_bool loot_edit_payload_matches = false;
		r.ops.SetLiveLootEdit([&](uint32_t id, uint8_t kind, uint32_t token, const std::string &name, const std::string &edit) {
			loot_edit_on_zone_thread.store(hs::zone_thread::IsZoneThread(), std::memory_order_release);
			loot_edit_identity_matches.store(id == 5 && kind == 3 && token == 77 && name == "Rat corpse", std::memory_order_release);
			const auto payload = json::parse(edit, nullptr, false);
			loot_edit_payload_matches.store(payload.is_object() && payload.value("op", std::string()) == "remove" &&
				payload.value("revision", std::string()) == "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef" &&
				payload.value("index", UINT32_MAX) == 0 && payload.value("item_id", UINT32_MAX) == 1001,
				std::memory_order_release);
			return json{{"status", "ok"}, {"revision", "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210"}}.dump();
		});
		r.ops.OnMessage(hs::hosts::op::kZoneLiveLootEdit,
		                json{{"op", hs::hosts::op::kZoneLiveLootEdit}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"id", 5}, {"actor_kind", 3}, {"token", 77}, {"name", "Rat corpse"},
		                     {"edit", json{{"op", "remove"}, {"revision", "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}, {"index", 0}, {"item_id", 1001}}}},
		                80, 31, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(hs::hosts::op::kZoneLiveLootEdit, 80) != nullptr; }));
		TEST_ASSERT(loot_edit_on_zone_thread.load(std::memory_order_acquire));
		TEST_ASSERT(loot_edit_identity_matches.load(std::memory_order_acquire));
		TEST_ASSERT(loot_edit_payload_matches.load(std::memory_order_acquire));
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveLootEdit, 80)->status == hs::hosts::Status::Ok);
		r.ops.OnMessage(hs::hosts::op::kZoneLiveLootEdit,
		                json{{"op", hs::hosts::op::kZoneLiveLootEdit}, {"zone", "qeynos"}, {"id", 5},
		                     {"actor_kind", 2}, {"token", 77}, {"name", "Pet"}, {"edit", json::object()}},
		                81, 32, hs::zonehost::Peer::Control);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveLootEdit, 81) != nullptr);
		TEST_ASSERT(last(hs::hosts::op::kZoneLiveLootEdit, 81)->status == hs::hosts::Status::Refused);
	}

	void ZoneControlStatusTest()
	{
		std::vector<Sent> control;
		std::atomic_bool ran_on_zone_thread = false;
		std::atomic_bool occupied = false;
		Rig r;
		r.ops.SetControlSend([&control](const json &body, uint32_t id, hs::hosts::Status status) {
			control.push_back(Sent{body, id, status});
		});
		const auto last = [&control](uint32_t id) -> const Sent * {
			for (auto it = control.rbegin(); it != control.rend(); ++it) {
				if (it->body.value("op", std::string()) == hs::hosts::op::kZoneControlStatus && it->request_id == id) {
					return &*it;
				}
			}
			return nullptr;
		};

		r.ops.SetZoneOccupied([&]() {
			ran_on_zone_thread.store(hs::zone_thread::IsZoneThread(), std::memory_order_release);
			return occupied.load(std::memory_order_acquire);
		});
		r.ops.Connected();
		r.Hello(1);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}, {"boot_token", "11111111-1111-4111-8111-111111111111"}}, 70);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 70) != nullptr; }));
		r.ops.Connected(hs::zonehost::Peer::Control);

		r.ops.OnMessage(hs::hosts::op::kZoneControlStatus,
		                json{{"op", hs::hosts::op::kZoneControlStatus}, {"zone", "qeynos"}, {"instance_id", 0}}, 71, 10,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(71) != nullptr; }));
		TEST_ASSERT(last(71)->status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(last(71)->body["data"]["status"], "active");
		TEST_ASSERT(!last(71)->body["data"]["occupied"].get<bool>());
		TEST_ASSERT(!last(71)->body["data"]["static"].get<bool>());
		TEST_ASSERT_EQUALS(last(71)->body["data"]["token"], "11111111-1111-4111-8111-111111111111");
		TEST_ASSERT(ran_on_zone_thread.load(std::memory_order_acquire));

		occupied.store(true, std::memory_order_release);
		r.ops.OnMessage(hs::hosts::op::kZoneControlStatus,
		                json{{"op", hs::hosts::op::kZoneControlStatus}, {"zone", "qeynos"}, {"instance_id", 0}}, 72, 20,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(72) != nullptr; }));
		TEST_ASSERT(last(72)->body["data"]["occupied"].get<bool>());

		r.ops.Connected();
		r.Hello(1);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "freporte"}, {"zone_id", 2}, {"is_static", true}, {"boot_token", "22222222-2222-4222-8222-222222222222"}}, 73);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 73) != nullptr; }));
		r.ops.Connected(hs::zonehost::Peer::Control);
		r.ops.OnMessage(hs::hosts::op::kZoneControlStatus,
		                json{{"op", hs::hosts::op::kZoneControlStatus}, {"zone", "freporte"}, {"instance_id", 0}}, 74, 40,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(74) != nullptr; }));
		TEST_ASSERT(last(74)->body["data"]["static"].get<bool>());
		TEST_ASSERT_EQUALS(last(74)->body["data"]["token"], "22222222-2222-4222-8222-222222222222");

		// An absent base zone is explicitly inactive. Dynamic instances and extra fields are rejected.
		r.ops.OnMessage(hs::hosts::op::kZoneControlStatus,
		                json{{"op", hs::hosts::op::kZoneControlStatus}, {"zone", "qcat"}, {"instance_id", 0}}, 75, 50,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT_EQUALS(last(75)->body["data"]["status"], "inactive");
		TEST_ASSERT(r.driver.Stop(hs::zonehost::ZoneSpec{"qeynos", 0, false}, hs::zone_thread::StopKind::Shutdown));
		r.ops.OnMessage(hs::hosts::op::kZoneControlStatus,
		                json{{"op", hs::hosts::op::kZoneControlStatus}, {"zone", "qeynos"}, {"instance_id", 0}}, 79, 55,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(last(79) != nullptr);
		TEST_ASSERT_EQUALS(last(79)->body["data"]["status"], "stopping");
		r.ops.OnMessage(hs::hosts::op::kZoneControlStatus,
		                json{{"op", hs::hosts::op::kZoneControlStatus}, {"zone", "qeynos"}, {"instance_id", 1}}, 76, 60,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(last(76)->status == hs::hosts::Status::Refused);
		r.ops.OnMessage(hs::hosts::op::kZoneControlStatus,
		                json{{"op", hs::hosts::op::kZoneControlStatus}, {"zone", "qeynos"}, {"instance_id", 0}, {"extra", true}},
		                77, 70, hs::zonehost::Peer::Control);
		TEST_ASSERT(last(77)->status == hs::hosts::Status::Refused);

		// World cannot use this Control-only status RPC.
		r.ops.Connected(hs::zonehost::Peer::World);
		r.Hello(1);
		r.Request(hs::hosts::op::kZoneControlStatus,
		          {{"zone", "qeynos"}, {"instance_id", 0}}, 78);
		TEST_ASSERT(r.Last(hs::hosts::op::kZoneControlStatus, 78)->status == hs::hosts::Status::Refused);
	}

	void ZoneControlStatusLifecycleTest()
	{
		std::vector<Sent> control;
		std::mutex mutex;
		std::condition_variable cv;
		bool entered = false;
		bool release = false;
		std::atomic<uint32_t> keep_calls{0};
		std::atomic_bool drained{false};
		Rig r;
		struct ReleaseOnExit {
			std::mutex &mutex;
			std::condition_variable &cv;
			bool &release;
			~ReleaseOnExit()
			{
				{
					std::lock_guard lock(mutex);
					release = true;
				}
				cv.notify_all();
			}
		} release_on_exit{mutex, cv, release};
		r.ops.SetControlSend([&control](const json &body, uint32_t id, hs::hosts::Status status) {
			control.push_back(Sent{body, id, status});
		});
		const auto last = [&control](uint32_t id) -> const Sent * {
			for (auto it = control.rbegin(); it != control.rend(); ++it) {
				if (it->body.value("op", std::string()) == hs::hosts::op::kZoneControlStatus && it->request_id == id) {
					return &*it;
				}
			}
			return nullptr;
		};
		const auto last_keep = [&control](uint32_t id) -> const Sent * {
			for (auto it = control.rbegin(); it != control.rend(); ++it) {
				if (it->body.value("op", std::string()) == hs::hosts::op::kZoneControlKeep && it->request_id == id) return &*it;
			}
			return nullptr;
		};
		r.ops.SetZoneOccupied([&]() {
			std::unique_lock lock(mutex);
			entered = true;
			cv.notify_all();
			cv.wait(lock, [&] { return release; });
			return false;
		});
		r.ops.SetZoneRetentionKeep([&](uint32_t) {
			keep_calls.fetch_add(1, std::memory_order_release);
			return true;
		});
		r.ops.SetZoneRetentionRemaining([] { return 20'000u; });
		r.ops.Connected();
		r.Hello(1);
		const std::string token = "99999999-9999-4999-8999-999999999999";
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}, {"boot_token", token}}, 80);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 80) != nullptr; }));
		r.ops.Connected(hs::zonehost::Peer::Control);
		r.ops.OnMessage(hs::hosts::op::kZoneControlStatus,
		                json{{"op", hs::hosts::op::kZoneControlStatus}, {"zone", "qeynos"}, {"instance_id", 0}}, 81, 10,
		                hs::zonehost::Peer::Control);
		{
			std::unique_lock lock(mutex);
			TEST_ASSERT(cv.wait_for(lock, std::chrono::seconds(2), [&] { return entered; }));
		}
		// A keep mutation may queue while a read-only status callback is pending.
		r.ops.OnMessage(hs::hosts::op::kZoneControlKeep,
		                json{{"op", hs::hosts::op::kZoneControlKeep}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"token", token}}, 83, 20, hs::zonehost::Peer::Control);
		// A second request to this zone is refused until the first callback completes.
		r.ops.OnMessage(hs::hosts::op::kZoneControlStatus,
		                json{{"op", hs::hosts::op::kZoneControlStatus}, {"zone", "qeynos"}, {"instance_id", 0}}, 82, 20,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(last(82) != nullptr && last(82)->status == hs::hosts::Status::Refused);
		r.ops.Tick(8020);
		TEST_ASSERT(last(81) != nullptr && last(81)->status == hs::hosts::Status::Failed);
		TEST_ASSERT_EQUALS(last(81)->body.value("reason", std::string()), std::string("timeout"));
		TEST_ASSERT(last_keep(83) != nullptr && last_keep(83)->status == hs::hosts::Status::Failed);
		TEST_ASSERT_EQUALS(last_keep(83)->body.value("reason", std::string()), std::string("outcome_unknown"));
		{
			std::lock_guard lock(mutex);
			release = true;
		}
		cv.notify_all();
		auto *runner = r.driver.Find(hs::zonehost::ZoneSpec{"qeynos", 0, false});
		TEST_ASSERT(runner != nullptr);
		TEST_ASSERT(runner->Exec([&drained] {
			drained.store(true, std::memory_order_release);
			return std::string();
		}) != 0);
		TEST_ASSERT(r.PumpUntil([&] { return drained.load(std::memory_order_acquire); }));
		TEST_ASSERT_EQUALS(keep_calls.load(std::memory_order_acquire), 0u);
		TEST_ASSERT_EQUALS(std::count_if(control.begin(), control.end(), [](const Sent &s) {
			return s.request_id == 81 && s.body.value("op", std::string()) == hs::hosts::op::kZoneControlStatus;
		}), 1);
	}

	void ZoneControlKeepStoppedTest()
	{
		std::vector<Sent> control;
		std::mutex mutex;
		std::condition_variable cv;
		bool entered = false;
		bool release = false;
		std::atomic<uint32_t> keep_calls{0};
		std::atomic_bool drained{false};
		Rig r;
		struct ReleaseOnExit {
			std::mutex &mutex;
			std::condition_variable &cv;
			bool &release;
			~ReleaseOnExit()
			{
				{
					std::lock_guard lock(mutex);
					release = true;
				}
				cv.notify_all();
			}
		} release_on_exit{mutex, cv, release};
		r.ops.SetControlSend([&control](const json &body, uint32_t id, hs::hosts::Status status) {
			control.push_back(Sent{body, id, status});
		});
		const auto last = [&control](uint32_t id) -> const Sent * {
			for (auto it = control.rbegin(); it != control.rend(); ++it) {
				if (it->request_id == id && it->body.value("op", std::string()) == hs::hosts::op::kZoneControlKeep) return &*it;
			}
			return nullptr;
		};
		r.ops.SetZoneOccupied([&]() {
			std::unique_lock lock(mutex);
			entered = true;
			cv.notify_all();
			cv.wait(lock, [&] { return release; });
			return false;
		});
		r.ops.SetZoneRetentionKeep([&](uint32_t) {
			keep_calls.fetch_add(1, std::memory_order_release);
			return true;
		});
		r.ops.SetZoneRetentionRemaining([] { return 20'000u; });
		r.ops.Connected();
		r.Hello(1);
		const std::string token = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa";
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}, {"boot_token", token}}, 110);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 110) != nullptr; }));
		r.ops.Connected(hs::zonehost::Peer::Control);
		r.ops.OnMessage(hs::hosts::op::kZoneControlStatus,
		                json{{"op", hs::hosts::op::kZoneControlStatus}, {"zone", "qeynos"}, {"instance_id", 0}}, 111, 10,
		                hs::zonehost::Peer::Control);
		{
			std::unique_lock lock(mutex);
			TEST_ASSERT(cv.wait_for(lock, std::chrono::seconds(2), [&] { return entered; }));
		}
		r.ops.OnMessage(hs::hosts::op::kZoneControlKeep,
		                json{{"op", hs::hosts::op::kZoneControlKeep}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"token", token}}, 112, 20, hs::zonehost::Peer::Control);
		TEST_ASSERT(last(112) == nullptr);
		hs::zonehost::ZoneReport stopped_report;
		stopped_report.spec = hs::zonehost::ZoneSpec{"qeynos", 0, false};
		stopped_report.report.kind = hs::zone_thread::ReportKind::Stopped;
		stopped_report.report.stop = hs::zone_thread::StopKind::Shutdown;
		r.ops.OnReport(stopped_report);
		const auto *stopped = last(112);
		TEST_ASSERT(stopped != nullptr);
		TEST_ASSERT(stopped->status == hs::hosts::Status::Failed);
		TEST_ASSERT_EQUALS(stopped->body.value("reason", std::string()), std::string("zone_stopped"));
		{
			std::lock_guard lock(mutex);
			release = true;
		}
		cv.notify_all();
		auto *runner = r.driver.Find(hs::zonehost::ZoneSpec{"qeynos", 0, false});
		TEST_ASSERT(runner != nullptr);
		TEST_ASSERT(runner->Exec([&drained] {
			drained.store(true, std::memory_order_release);
			return std::string();
		}) != 0);
		TEST_ASSERT(r.PumpUntil([&] { return drained.load(std::memory_order_acquire); }));
		TEST_ASSERT_EQUALS(keep_calls.load(std::memory_order_acquire), 0u);
		std::string why;
		TEST_ASSERT(r.driver.Stop(hs::zonehost::ZoneSpec{"qeynos", 0, false}, hs::zone_thread::StopKind::Shutdown, &why));
		TEST_ASSERT(r.PumpUntil([&] { return r.driver.Find(hs::zonehost::ZoneSpec{"qeynos", 0, false}) == nullptr; }));
		TEST_ASSERT_EQUALS(std::count_if(control.begin(), control.end(), [](const Sent &s) {
			return s.request_id == 112 && s.body.value("op", std::string()) == hs::hosts::op::kZoneControlKeep;
		}), 1);
	}

	void ZoneControlStopTest()
	{
		std::vector<Sent> control;
		std::atomic_bool occupied = true;
		Rig r;
		r.ops.SetControlSend([&control](const json &body, uint32_t id, hs::hosts::Status status) {
			control.push_back(Sent{body, id, status});
		});
		const auto last = [&control](uint32_t id) -> const Sent * {
			for (auto it = control.rbegin(); it != control.rend(); ++it) {
				if (it->body.value("op", std::string()) == hs::hosts::op::kZoneControlStop && it->request_id == id) return &*it;
			}
			return nullptr;
		};
		r.ops.SetZoneOccupied([&]() { return occupied.load(std::memory_order_acquire); });
		r.ops.Connected();
		r.Hello(1);
		const std::string token = "33333333-3333-4333-8333-333333333333";
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}, {"boot_token", token}}, 90);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 90) != nullptr; }));
		r.ops.Connected(hs::zonehost::Peer::Control);
		auto send = [&](uint32_t id, const std::string &value) {
			r.ops.OnMessage(hs::hosts::op::kZoneControlStop,
			                json{{"op", hs::hosts::op::kZoneControlStop}, {"zone", "qeynos"}, {"instance_id", 0},
			                     {"token", value}, {"confirm", true}}, id, id, hs::zonehost::Peer::Control);
		};
		send(91, "44444444-4444-4444-8444-444444444444");
		TEST_ASSERT(last(91) && last(91)->status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(last(91)->body.value("reason", std::string()), std::string("stale"));
		send(92, token);
		TEST_ASSERT(r.PumpUntil([&] { return last(92) != nullptr; }));
		TEST_ASSERT(last(92)->status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(last(92)->body.value("reason", std::string()), std::string("occupied"));
		TEST_ASSERT(r.driver.Find(hs::zonehost::ZoneSpec{"qeynos", 0, false}) != nullptr);
		occupied.store(false, std::memory_order_release);
		send(93, token);
		TEST_ASSERT(r.PumpUntil([&] { return last(93) != nullptr; }));
		TEST_ASSERT(last(93)->status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(last(93)->body["data"]["status"], "stopped");
		TEST_ASSERT(r.driver.Find(hs::zonehost::ZoneSpec{"qeynos", 0, false}) == nullptr);
	}

	void ZoneControlKeepTest()
	{
		std::vector<Sent> control;
		Rig r;
		r.ops.SetControlSend([&control](const json &body, uint32_t id, hs::hosts::Status status) {
			control.push_back(Sent{body, id, status});
		});
		const auto last = [&control](uint32_t id) -> const Sent * {
			for (auto it = control.rbegin(); it != control.rend(); ++it) {
				if (it->body.value("op", std::string()) == hs::hosts::op::kZoneControlKeep && it->request_id == id) return &*it;
			}
			return nullptr;
		};
		std::atomic<uint32_t> duration{0};
		std::atomic<uint32_t> renewals{0};
		std::atomic_bool allow_keep{true};
		r.ops.SetZoneOccupied([] { return false; });
		r.ops.SetZoneRetentionKeep([&](uint32_t ms) {
			renewals.fetch_add(1, std::memory_order_release);
			if (!allow_keep.load(std::memory_order_acquire)) return false;
			duration.store(ms, std::memory_order_release);
			return true;
		});
		r.ops.SetZoneRetentionRemaining([&]() { return duration.load(std::memory_order_acquire); });
		r.ops.Connected();
		r.Hello(1);
		const std::string token = "66666666-6666-4666-8666-666666666666";
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}, {"boot_token", token}}, 96);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 96) != nullptr; }));
		r.ops.Connected(hs::zonehost::Peer::Control);
		r.ops.OnMessage(hs::hosts::op::kZoneControlKeep,
		                json{{"op", hs::hosts::op::kZoneControlKeep}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"token", "77777777-7777-4777-8777-777777777777"}}, 97, 100, hs::zonehost::Peer::Control);
		TEST_ASSERT(last(97) && last(97)->status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(last(97)->body.value("reason", std::string()), std::string("stale"));
		r.ops.OnMessage(hs::hosts::op::kZoneControlKeep,
		                json{{"op", hs::hosts::op::kZoneControlKeep}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"token", token}}, 98, 110, hs::zonehost::Peer::World);
		TEST_ASSERT(r.Last(hs::hosts::op::kZoneControlKeep, 98) != nullptr);
		TEST_ASSERT(r.Last(hs::hosts::op::kZoneControlKeep, 98)->status == hs::hosts::Status::Refused);
		allow_keep.store(false, std::memory_order_release);
		r.ops.OnMessage(hs::hosts::op::kZoneControlKeep,
		                json{{"op", hs::hosts::op::kZoneControlKeep}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"token", token}}, 105, 119, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(105) != nullptr; }));
		TEST_ASSERT(last(105)->status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(last(105)->body.value("reason", std::string()), std::string("unavailable"));
		allow_keep.store(true, std::memory_order_release);
		r.ops.OnMessage(hs::hosts::op::kZoneControlKeep,
		                json{{"op", hs::hosts::op::kZoneControlKeep}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"token", token}}, 99, 120, hs::zonehost::Peer::Control);
		r.ops.OnMessage(hs::hosts::op::kZoneControlKeep,
		                json{{"op", hs::hosts::op::kZoneControlKeep}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"token", token}}, 102, 121, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] { return last(99) != nullptr && last(102) != nullptr; }));
		TEST_ASSERT(last(99)->status == hs::hosts::Status::Ok);
		TEST_ASSERT(last(102)->status == hs::hosts::Status::Ok);
		TEST_ASSERT(last(99)->body["data"]["retained"].get<bool>());
		TEST_ASSERT_EQUALS(last(99)->body["data"]["remaining_ms"].get<uint32_t>(), 20'000u);
		TEST_ASSERT_EQUALS(renewals.load(std::memory_order_acquire), 3u);
		TEST_ASSERT_EQUALS(duration.load(std::memory_order_acquire), 20'000u);
		r.ops.OnMessage(hs::hosts::op::kZoneControlPlay,
		                json{{"op", hs::hosts::op::kZoneControlPlay}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"token", "77777777-7777-4777-8777-777777777777"}}, 104, 122,
		                hs::zonehost::Peer::Control);
		TEST_ASSERT(!control.empty());
		TEST_ASSERT(control.back().status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(control.back().body.value("reason", std::string()), std::string("stale"));
		r.ops.OnMessage(hs::hosts::op::kZoneControlPlay,
		                json{{"op", hs::hosts::op::kZoneControlPlay}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"token", token}}, 103, 122, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] {
			for (const auto& sent : control)
				if (sent.body.value("op", std::string()) == hs::hosts::op::kZoneControlPlay && sent.request_id == 103) return true;
			return false;
		}));
		TEST_ASSERT_EQUALS(renewals.load(std::memory_order_acquire), 4u);
		TEST_ASSERT_EQUALS(duration.load(std::memory_order_acquire), 13'000u);
		TEST_ASSERT_EQUALS(renewals.load(std::memory_order_acquire), 4u);
	}

	void ZoneControlStaticKeepTest()
	{
		std::vector<Sent> control;
		Rig r;
		r.ops.SetControlSend([&control](const json &body, uint32_t id, hs::hosts::Status status) {
			control.push_back(Sent{body, id, status});
		});
		r.ops.SetZoneRetentionKeep([](uint32_t) { return true; });
		r.ops.SetZoneRetentionRemaining([] { return 20'000u; });
		r.ops.Connected();
		r.Hello(1);
		const std::string token = "88888888-8888-4888-8888-888888888888";
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "freporte"}, {"zone_id", 2}, {"is_static", true}, {"boot_token", token}}, 100);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 100) != nullptr; }));
		r.ops.Connected(hs::zonehost::Peer::Control);
		r.ops.OnMessage(hs::hosts::op::kZoneControlKeep,
		                json{{"op", hs::hosts::op::kZoneControlKeep}, {"zone", "freporte"}, {"instance_id", 0}, {"token", token}},
		                101, 130, hs::zonehost::Peer::Control);
		TEST_ASSERT(!control.empty());
		TEST_ASSERT(control.back().status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(control.back().body.value("reason", std::string()), std::string("static"));
	}

	void ZoneControlStopTimeoutTest()
	{
		std::vector<Sent> control;
		std::mutex mutex;
		std::condition_variable cv;
		bool entered = false;
		bool release = false;
		Rig r;
		struct ReleaseOnExit {
			std::mutex &mutex;
			std::condition_variable &cv;
			bool &release;
			~ReleaseOnExit()
			{
				{
					std::lock_guard lock(mutex);
					release = true;
				}
				cv.notify_all();
			}
		} release_on_exit{mutex, cv, release};
		r.ops.SetControlSend([&control](const json &body, uint32_t id, hs::hosts::Status status) {
			control.push_back(Sent{body, id, status});
		});
		const auto last = [&control](uint32_t id) -> const Sent * {
			for (auto it = control.rbegin(); it != control.rend(); ++it) {
				if (it->body.value("op", std::string()) == hs::hosts::op::kZoneControlStop && it->request_id == id) return &*it;
			}
			return nullptr;
		};
		const auto last_keep = [&control](uint32_t id) -> const Sent * {
			for (auto it = control.rbegin(); it != control.rend(); ++it) {
				if (it->body.value("op", std::string()) == hs::hosts::op::kZoneControlKeep && it->request_id == id) return &*it;
			}
			return nullptr;
		};
		r.ops.SetZoneOccupied([&]() {
			std::unique_lock lock(mutex);
			entered = true;
			cv.notify_all();
			cv.wait(lock, [&] { return release; });
			return false;
		});
		r.ops.SetZoneRetentionKeep([](uint32_t) { return true; });
		r.ops.SetZoneRetentionRemaining([] { return 20'000u; });
		r.ops.Connected();
		r.Hello(1);
		const std::string token = "55555555-5555-4555-8555-555555555555";
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}, {"boot_token", token}}, 94);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 94) != nullptr; }));
		r.ops.Connected(hs::zonehost::Peer::Control);
		r.ops.OnMessage(hs::hosts::op::kZoneControlStop,
		                json{{"op", hs::hosts::op::kZoneControlStop}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"token", token}, {"confirm", true}}, 95, 100, hs::zonehost::Peer::Control);
		{
			std::unique_lock lock(mutex);
			TEST_ASSERT(cv.wait_for(lock, std::chrono::seconds(2), [&] { return entered; }));
		}
		r.ops.Tick(10'101);
		TEST_ASSERT(last(95) != nullptr);
		TEST_ASSERT(last(95)->status == hs::hosts::Status::Failed);
		TEST_ASSERT_EQUALS(last(95)->body.value("reason", std::string()), std::string("timeout"));
		r.ops.OnMessage(hs::hosts::op::kZoneControlKeep,
		                json{{"op", hs::hosts::op::kZoneControlKeep}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"token", token}}, 96, 10'102, hs::zonehost::Peer::Control);
		TEST_ASSERT(last_keep(96) && last_keep(96)->status == hs::hosts::Status::Refused);
		TEST_ASSERT_EQUALS(last_keep(96)->body.value("reason", std::string()), std::string("busy"));
		{
			std::lock_guard lock(mutex);
			release = true;
		}
		cv.notify_all();
		TEST_ASSERT(r.PumpUntil([&] {
			return r.driver.Find(hs::zonehost::ZoneSpec{"qeynos", 0, false}) == nullptr;
		}));
		TEST_ASSERT_EQUALS(std::count_if(control.begin(), control.end(), [](const Sent &s) {
			return s.request_id == 95 && s.body.value("op", std::string()) == hs::hosts::op::kZoneControlStop;
		}), 1);
	}


	void ZoneControlStopDisconnectTest()
	{
		std::vector<Sent> control;
		std::mutex mutex;
		std::condition_variable cv;
		bool entered = false;
		bool release = false;
		Rig r;
		struct ReleaseOnExit {
			std::mutex &mutex;
			std::condition_variable &cv;
			bool &release;
			~ReleaseOnExit()
			{
				{
					std::lock_guard lock(mutex);
					release = true;
				}
				cv.notify_all();
			}
		} release_on_exit{mutex, cv, release};
		r.ops.SetControlSend([&control](const json &body, uint32_t id, hs::hosts::Status status) {
			control.push_back(Sent{body, id, status});
		});
		r.ops.SetZoneOccupied([&]() {
			std::unique_lock lock(mutex);
			entered = true;
			cv.notify_all();
			cv.wait(lock, [&] { return release; });
			return false;
		});
		r.ops.SetZoneRetentionKeep([](uint32_t) { return true; });
		r.ops.SetZoneRetentionRemaining([] { return 20'000u; });
		r.ops.Connected();
		r.Hello(1);
		const std::string token = "bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb";
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}, {"boot_token", token}}, 120);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 120) != nullptr; }));
		r.ops.Connected(hs::zonehost::Peer::Control);
		r.ops.OnMessage(hs::hosts::op::kZoneControlStop,
		                json{{"op", hs::hosts::op::kZoneControlStop}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"token", token}, {"confirm", true}}, 121, 10, hs::zonehost::Peer::Control);
		{
			std::unique_lock lock(mutex);
			TEST_ASSERT(cv.wait_for(lock, std::chrono::seconds(2), [&] { return entered; }));
		}
		r.ops.Disconnected(hs::zonehost::Peer::Control);
		r.ops.Connected(hs::zonehost::Peer::Control);
		{
			std::lock_guard lock(mutex);
			release = true;
		}
		cv.notify_all();
		TEST_ASSERT(r.PumpUntil([&] {
			return r.driver.Find(hs::zonehost::ZoneSpec{"qeynos", 0, false}) == nullptr;
		}));
		TEST_ASSERT_EQUALS(std::count_if(control.begin(), control.end(), [](const Sent &s) {
			return s.request_id == 121 && s.body.value("op", std::string()) == hs::hosts::op::kZoneControlStop;
		}), 0);
		const std::string next_token = "cccccccc-cccc-4ccc-8ccc-cccccccccccc";
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}, {"boot_token", next_token}}, 122);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 122) != nullptr; }));
		r.ops.OnMessage(hs::hosts::op::kZoneControlKeep,
		                json{{"op", hs::hosts::op::kZoneControlKeep}, {"zone", "qeynos"}, {"instance_id", 0},
		                     {"token", next_token}}, 123, 20, hs::zonehost::Peer::Control);
		TEST_ASSERT(r.PumpUntil([&] {
			return std::any_of(control.begin(), control.end(), [](const Sent &s) {
				return s.request_id == 123 && s.body.value("op", std::string()) == hs::hosts::op::kZoneControlKeep;
			});
		}));
		const auto reply = std::find_if(control.begin(), control.end(), [](const Sent &s) {
			return s.request_id == 123 && s.body.value("op", std::string()) == hs::hosts::op::kZoneControlKeep;
		});
		TEST_ASSERT(reply->status == hs::hosts::Status::Ok);
	}

	// H5-7 (zone-hosts.md 6.3): a drain's deadline is the host's: warnings at 5 and 1 minutes before (through the warn
	// hook, one per zone), then every zone still here stops with Stop{shutdown}; the hello and metrics carry the
	// seconds left; a drain with no deadline takes drain_deadline_seconds; undrain clears it
	void DrainDeadlineTest()
	{
		std::vector<std::string> warned;
		Rig r;
		r.ops.SetWarn([&warned](const hs::zonehost::ZoneSpec &z, const std::string &text) {
			warned.push_back(z.Text() + ": " + text);
		});
		r.ops.Connected();
		r.Hello(1);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}}, 1);
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos2"}, {"zone_id", 2}, {"is_static", true}}, 2);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 1) && r.Last("zone.start", 2); }));
		TEST_ASSERT_EQUALS(r.ops.DrainLeftS(0), 0u);
		// the static flag goes in the hello
		bool static_seen = false;
		for (const auto &z : r.ops.Hello().zones) {
			if (z.zone == "qeynos2") {
				static_seen = z.is_static;
			}
		}
		TEST_ASSERT(static_seen);

		// a 600 s drain at t=1000 ms: nothing at once, the 5-minute warning at 300 s left, the 1-minute one at 60 s
		r.ops.OnMessage(hs::hosts::op::kHostDrain, json{{"op", "host.drain"}, {"deadline_s", 600}}, 3, 1000);
		TEST_ASSERT(r.Last("host.drain", 3)->status == hs::hosts::Status::Ok);
		TEST_ASSERT(!r.ops.Accepting());
		TEST_ASSERT_EQUALS(r.ops.DrainLeftS(1000), 600u);
		TEST_ASSERT_EQUALS(r.ops.Hello().drain_left_s, 600u);
		TEST_ASSERT(warned.empty());
		r.ops.Tick(1000 + 299'000);
		TEST_ASSERT(warned.empty());
		r.ops.Tick(1000 + 300'000);
		TEST_ASSERT_EQUALS(warned.size(), 2u); // one per zone
		TEST_ASSERT(warned[0].find("5 minutes") != std::string::npos);
		TEST_ASSERT_EQUALS(r.ops.Metrics().drain_left_s, 300u);
		r.ops.Tick(1000 + 400'000);
		TEST_ASSERT_EQUALS(warned.size(), 2u);
		r.ops.Tick(1000 + 540'000);
		TEST_ASSERT_EQUALS(warned.size(), 4u);
		TEST_ASSERT(warned[3].find("1 minute") != std::string::npos);
		TEST_ASSERT(!r.ops.DrainDeadlinePassed());
		// the deadline: every zone stops (shutdown), once
		r.ops.Tick(1000 + 600'000);
		TEST_ASSERT(r.ops.DrainDeadlinePassed());
		TEST_ASSERT_EQUALS(r.ops.DrainLeftS(1000 + 600'000), 0u);
		TEST_ASSERT(r.PumpUntil([&] { return r.driver.Count() == 0; }));
		size_t stopped = 0;
		for (const auto &s : r.sent) {
			if (s.body.value("op", std::string()) == "zone.stopped") {
				TEST_ASSERT_EQUALS(s.body.value("kind", std::string()), std::string("shutdown"));
				++stopped;
			}
		}
		TEST_ASSERT_EQUALS(stopped, 2u);
		r.ops.Tick(1000 + 700'000);
		TEST_ASSERT_EQUALS(warned.size(), 4u);
		// still draining: a start is refused
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}}, 4);
		TEST_ASSERT_EQUALS(r.Last("zone.start", 4)->body.value("reason", std::string()), std::string("draining"));

		// undrain clears it; a drain with no deadline takes the host's default (900 s); a drain shorter than a warning
		// point warns at once
		r.Request(hs::hosts::op::kHostUndrain, json::object(), 5);
		TEST_ASSERT(r.ops.Accepting());
		TEST_ASSERT(!r.ops.DrainDeadlinePassed());
		r.Request(hs::hosts::op::kZoneStart, {{"zone", "qeynos"}, {"zone_id", 1}}, 6);
		TEST_ASSERT(r.PumpUntil([&] { return r.Last("zone.start", 6) != nullptr; }));
		TEST_ASSERT(r.Last("zone.start", 6)->status == hs::hosts::Status::Ok);
		r.ops.OnMessage(hs::hosts::op::kHostDrain, json{{"op", "host.drain"}}, 7, 2'000'000);
		TEST_ASSERT_EQUALS(r.ops.DrainDeadlineS(), 900u);
		TEST_ASSERT_EQUALS(r.ops.DrainLeftS(2'000'000), 900u);
		r.Request(hs::hosts::op::kHostUndrain, json::object(), 8);
		TEST_ASSERT_EQUALS(r.ops.DrainLeftS(2'000'000), 0u);
		warned.clear();
		r.ops.OnMessage(hs::hosts::op::kHostDrain, json{{"op", "host.drain"}, {"deadline_s", 30}}, 9, 3'000'000);
		TEST_ASSERT_EQUALS(warned.size(), 1u); // both points crossed at once: one warning
		TEST_ASSERT(warned[0].find("30 seconds") != std::string::npos);
		r.ops.Tick(3'000'000 + 30'000);
		TEST_ASSERT(r.ops.DrainDeadlinePassed());
		TEST_ASSERT(r.PumpUntil([&] { return r.driver.Count() == 0; }));
	}
};
