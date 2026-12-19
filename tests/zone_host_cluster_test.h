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
#include "cppunit/cpptest.h"
#include "tests/zone_host_test.h"
#include "zone/zone_host_cluster.h"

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
		Rig               r;
		std::vector<Sent> control;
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

	// H5-7 (zone-hosts.md 6.3): a drain's deadline is the host's: warnings at 5 and 1 minutes before (through the warn
	// hook, one per zone), then every zone still here stops with Stop{shutdown}; the hello and metrics carry the
	// seconds left; a drain with no deadline takes drain_deadline_seconds; undrain clears it
	void DrainDeadlineTest()
	{
		Rig r;
		std::vector<std::string> warned;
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
