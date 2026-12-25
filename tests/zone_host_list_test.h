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

// World's host list and boot paths (docs/server/zone-hosts.md 6.2; slice H5-5c; hs::hosts::HostList, the logic
// world/zone_host_link.cpp runs): the host choice (accepting, a free slot and port, the lowest load, hs-control's
// preferred host, the current build), boots in progress (two players zoning in at once start it once; kept 30 s),
// boot ids that are never a ZoneServer id, a refusal or boot_failed ending the boot (world's fast "zone unavailable"),
// `exists` taken as ok, a host link that goes failing the boots it had not answered, the zone's registration ending the
// boot; a zone-to-zone into a zone booting on a host (the egress gets response 1, no packet to a null ingress); and

#include "common/hs_host_protocol.h"
#include "cppunit/cpptest.h"

#include <map>
#include <string>

class ZoneHostListTest : public Test::Suite {
public:
	ZoneHostListTest()
	{
		TEST_ADD(ZoneHostListTest::ChoiceTest);
		TEST_ADD(ZoneHostListTest::ChoicePreferredAndBuildTest);
		TEST_ADD(ZoneHostListTest::SlotsAndPortsTest);
		TEST_ADD(ZoneHostListTest::BootInProgressTest);
		TEST_ADD(ZoneHostListTest::RefusalEndsBootTest);
		TEST_ADD(ZoneHostListTest::ExistsIsOkTest);
		TEST_ADD(ZoneHostListTest::ExistsThenStoppedRetriesTest);
		TEST_ADD(ZoneHostListTest::HostGoneTest);
		TEST_ADD(ZoneHostListTest::BootFailedEventTest);
		TEST_ADD(ZoneHostListTest::EventsAndMetricsTest);
		TEST_ADD(ZoneHostListTest::HelloReplacesTest);
		TEST_ADD(ZoneHostListTest::ZoneToZoneTest);
		TEST_ADD(ZoneHostListTest::GmBootRouteTest);
		TEST_ADD(ZoneHostListTest::IsolationTest);
	}

private:
	using HostList = hs::hosts::HostList;

	static hs::hosts::HostHello Host(const std::string& name, uint32_t max_zones = 20, uint16_t low = 7050,
	                                 uint16_t high = 7074)
	{
		hs::hosts::HostHello h;
		h.host      = name;
		h.port_low  = low;
		h.port_high = high;
		h.max_zones = max_zones;
		h.build     = "b1";
		return h;
	}

	static hs::hosts::ZoneStart Start(const std::string& zone, uint32_t zone_id, uint32_t instance_id = 0)
	{
		hs::hosts::ZoneStart s;
		s.zone        = zone;
		s.zone_id     = zone_id;
		s.instance_id = instance_id;
		return s;
	}

	static hs::hosts::Reply Answer(hs::hosts::Status status, const std::string& reason = "")
	{
		hs::hosts::Reply r;
		r.op     = hs::hosts::op::kZoneStart;
		r.status = status;
		r.reason = reason;
		return r;
	}

	static hs::hosts::ZoneEvent Ev(const char* op, const std::string& zone, uint32_t zone_id, uint16_t port = 0)
	{
		hs::hosts::ZoneEvent e;
		e.op      = op;
		e.zone    = zone;
		e.zone_id = zone_id;
		e.port    = port;
		return e;
	}

	void ChoiceTest()
	{
		HostList l;
		TEST_ASSERT(l.Choose() == nullptr); // no host
		TEST_ASSERT(!l.AnyAvailable());

		auto a = Host("a");
		auto b = Host("b");
		hs::hosts::HostZone z;
		z.zone    = "qeynos";
		z.zone_id = 1;
		z.state   = "running";
		a.zones.push_back(z); // a runs one zone
		l.Hello(1, a, 0);
		l.Hello(2, b, 0);
		TEST_ASSERT(l.Choose() != nullptr);
		TEST_ASSERT_EQUALS(l.Choose()->hello.host, std::string("b")); // the lower load

		// players weigh (6.3: 1 + players / 10): b's zone with 30 players is 4, a's empty one 1
		z.zone    = "freporte";
		z.zone_id = 10;
		hs::hosts::HostHello b2 = b;
		b2.zones.push_back(z);
		l.Hello(2, b2, 0);
		l.SetPlayers("b", 10, 0, 30);
		TEST_ASSERT(l.Load(*l.Find("b")) > l.Load(*l.Find("a")));
		TEST_ASSERT_EQUALS(l.Choose()->hello.host, std::string("a"));

		// a draining host is never chosen
		l.SetAccepting(1, false);
		TEST_ASSERT_EQUALS(l.Choose()->hello.host, std::string("b"));
		l.SetAccepting(2, false);
		TEST_ASSERT(l.Choose() == nullptr);
		TEST_ASSERT(!l.AnyAvailable());

		// equal loads: the name decides, so the choice is stable
		HostList m;
		m.Hello(5, Host("zeta"), 0);
		m.Hello(6, Host("alpha"), 0);
		TEST_ASSERT_EQUALS(m.Choose()->hello.host, std::string("alpha"));
	}

	void ChoicePreferredAndBuildTest()
	{
		HostList l;
		auto     a = Host("a");
		auto     b = Host("b");
		b.build    = "b2";
		hs::hosts::HostZone z;
		z.zone = "qeynos";
		z.zone_id = 1;
		b.zones.push_back(z); // b is busier
		l.Hello(1, a, 0);
		l.Hello(2, b, 0);
		// hs-control's primary wins while it is usable (6.2 step 2)
		TEST_ASSERT_EQUALS(l.Choose("b")->hello.host, std::string("b"));
		l.SetAccepting(2, false);
		TEST_ASSERT_EQUALS(l.Choose("b")->hello.host, std::string("a"));
		TEST_ASSERT_EQUALS(l.Choose("nosuch")->hello.host, std::string("a"));
		l.SetAccepting(2, true);
		// the current release first, whatever the load (6.2 step 3)
		TEST_ASSERT_EQUALS(l.Choose("", "b2")->hello.host, std::string("b"));
		TEST_ASSERT_EQUALS(l.Choose("", "b1")->hello.host, std::string("a"));
		TEST_ASSERT_EQUALS(l.Choose("", "b9")->hello.host, std::string("a")); // none of it: the load
	}

	void SlotsAndPortsTest()
	{
		HostList l;
		l.Hello(1, Host("a", 2, 7050, 7074), 0); // max_zones 2
		const auto* a = l.Find("a");
		TEST_ASSERT_EQUALS(l.FreeSlots(*a), 2u);
		TEST_ASSERT_EQUALS(l.FreePorts(*a), 24u); // the first port is the resume endpoint's
		// a boot in progress takes a slot until its zone is listed
		l.StartBoot(*a, Start("qeynos", 1), 0);
		TEST_ASSERT_EQUALS(l.FreeSlots(*l.Find("a")), 1u);
		l.Event(1, Ev(hs::hosts::op::kZoneStarted, "qeynos", 1, 7051), 10);
		TEST_ASSERT_EQUALS(l.FreeSlots(*l.Find("a")), 1u); // listed now, the boot not counted twice
		l.StartBoot(*l.Find("a"), Start("qeynos2", 2), 0);
		TEST_ASSERT_EQUALS(l.FreeSlots(*l.Find("a")), 0u);
		TEST_ASSERT(l.Choose() == nullptr); // full

		// a block with one zone port fills at one zone, whatever max_zones says
		HostList p;
		p.Hello(1, Host("p", 20, 7050, 7051), 0);
		TEST_ASSERT_EQUALS(p.FreePorts(*p.Find("p")), 1u);
		p.StartBoot(*p.Find("p"), Start("qeynos", 1), 0);
		TEST_ASSERT_EQUALS(p.FreePorts(*p.Find("p")), 0u);
		TEST_ASSERT(p.Choose() == nullptr);
	}

	void BootInProgressTest()
	{
		HostList l;
		l.Hello(1, Host("a"), 0);
		const auto& b = l.StartBoot(*l.Find("a"), Start("qeynos", 1), 1000);
		const uint32_t id = b.id;
		TEST_ASSERT(hs::hosts::IsBootId(id));     // the high bit: never a ZoneServer id
		TEST_ASSERT(!hs::hosts::IsBootId(12345)); // a ZoneServer id
		TEST_ASSERT(b.request_id != 0);
		TEST_ASSERT_EQUALS(b.host, std::string("a"));
		// a second player zoning in: the same boot
		TEST_ASSERT(l.Booting(1, 0, 2000) != nullptr);
		TEST_ASSERT_EQUALS(l.Booting(1, 0, 2000)->id, id);
		TEST_ASSERT(l.Booting(1, 5, 2000) == nullptr); // another instance is another zone
		TEST_ASSERT(l.Booting(2, 0, 2000) == nullptr);
		TEST_ASSERT(l.FindBoot(id) != nullptr);
		// kept 30 s
		TEST_ASSERT(l.Booting(1, 0, 1000 + hs::hosts::kBootKeepMs - 1) != nullptr);
		TEST_ASSERT(l.Booting(1, 0, 1000 + hs::hosts::kBootKeepMs) == nullptr);
		TEST_ASSERT(l.Expire(1000 + hs::hosts::kBootKeepMs - 1).empty());
		const auto expired = l.Expire(1000 + hs::hosts::kBootKeepMs);
		TEST_ASSERT_EQUALS(expired.size(), 1u);
		TEST_ASSERT_EQUALS(expired[0].id, id);
		TEST_ASSERT_EQUALS(l.BootCount(), 0u);

		// the zone registering with world ends the boot
		const auto& b2 = l.StartBoot(*l.Find("a"), Start("qeynos", 1), 5000);
		const uint32_t id2 = b2.id;
		TEST_ASSERT(id2 != id);
		TEST_ASSERT(!l.Answer(1, b2.request_id, Answer(hs::hosts::Status::Ok)).has_value()); // ok: kept, answered
		TEST_ASSERT(l.FindBoot(id2)->answered);
		const auto up = l.ZoneUp(1, 0);
		TEST_ASSERT(up.has_value());
		TEST_ASSERT_EQUALS(up->id, id2);
		TEST_ASSERT(l.Booting(1, 0, 5001) == nullptr);
		TEST_ASSERT(!l.ZoneUp(1, 0).has_value());
	}

	void RefusalEndsBootTest()
	{
		for (const char* reason : {hs::hosts::kRefusalFull, hs::hosts::kRefusalDraining, hs::hosts::kRefusalNoPort,
		                           hs::hosts::kRefusalBusyCap}) {
			HostList l;
			l.Hello(1, Host("a"), 0);
			const auto& b   = l.StartBoot(*l.Find("a"), Start("qeynos", 1), 0);
			const auto  id  = b.id;
			const auto  req = b.request_id;
			// an answer on another connection or for another request is not this boot's
			TEST_ASSERT(!l.Answer(2, req, Answer(hs::hosts::Status::Refused, reason)).has_value());
			TEST_ASSERT(!l.Answer(1, req + 1, Answer(hs::hosts::Status::Refused, reason)).has_value());
			const auto failed = l.Answer(1, req, Answer(hs::hosts::Status::Refused, reason));
			TEST_ASSERT(failed.has_value()); // world tells the waiting players at once
			TEST_ASSERT_EQUALS(failed->id, id);
			TEST_ASSERT(l.Booting(1, 0, 1) == nullptr);
		}
		HostList l;
		l.Hello(1, Host("a"), 0);
		const auto& b      = l.StartBoot(*l.Find("a"), Start("nosuchzone", 999), 0);
		const auto  failed = l.Answer(1, b.request_id, Answer(hs::hosts::Status::Failed, hs::hosts::kFailureBootFailed));
		TEST_ASSERT(failed.has_value());
		TEST_ASSERT_EQUALS(l.BootCount(), 0u);
	}

	void ExistsIsOkTest()
	{
		HostList l;
		l.Hello(1, Host("a"), 0);
		const auto& b = l.StartBoot(*l.Find("a"), Start("qeynos", 1), 0);
		const auto  id = b.id;
		TEST_ASSERT(!l.Answer(1, b.request_id, Answer(hs::hosts::Status::Refused, hs::hosts::kRefusalExists)).has_value());
		TEST_ASSERT(l.Booting(1, 0, 1) != nullptr); // the zone is there or on its way: the players keep waiting
		TEST_ASSERT(l.FindBoot(id)->answered);
		TEST_ASSERT(l.FindBoot(id)->exists);
		// it registers: done
		TEST_ASSERT(l.ZoneUp(1, 0).has_value());
		TEST_ASSERT_EQUALS(l.BootCount(), 0u);
	}

	// H5-5c review: the host answers `exists` for a zone that is ending (its empty timer, a stop); world sends the
	// start again when that zone's zone.stopped comes, under the same boot id, so its waiting players get the zone
	void ExistsThenStoppedRetriesTest()
	{
		HostList l;
		l.Hello(1, Host("a"), 0);
		hs::hosts::ZoneStart s = Start("qeynos", 1);
		s.is_static = true;
		s.admin     = "gm";
		s.reason    = hs::hosts::StartReason::GmBoot;
		s.boot_token = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa";
		const auto& b   = l.StartBoot(*l.Find("a"), s, 1000);
		const auto  id  = b.id;
		const auto  req = b.request_id;
		bool retry = true;
		// a stop before any answer: left alone (the host answers the start after the stop)
		TEST_ASSERT(!l.ZoneEnded(1, 1, 0, "qeynos", 1100, retry).has_value());
		TEST_ASSERT(!retry);
		TEST_ASSERT(!l.Answer(1, req, Answer(hs::hosts::Status::Refused, hs::hosts::kRefusalExists)).has_value());
		// another connection's or another zone's stop is not this boot's
		TEST_ASSERT(!l.ZoneEnded(2, 1, 0, "qeynos", 1200, retry).has_value());
		TEST_ASSERT(!l.ZoneEnded(1, 2, 0, "qeynos2", 1200, retry).has_value());
		TEST_ASSERT(!l.ZoneEnded(1, 1, 5, "", 1200, retry).has_value());
		// the zone ended: start again, same boot id, a new request id, the start's fields
		auto again = l.ZoneEnded(1, 0, 0, "qeynos", 20000, retry);
		TEST_ASSERT(again.has_value());
		TEST_ASSERT(retry);
		TEST_ASSERT_EQUALS(again->id, id);
		TEST_ASSERT(again->request_id != req);
		TEST_ASSERT_EQUALS(again->retries, 1u);
		TEST_ASSERT(!again->answered);
		const auto start = hs::hosts::StartOf(*again);
		TEST_ASSERT_EQUALS(start.zone, std::string("qeynos"));
		TEST_ASSERT_EQUALS(start.zone_id, 1u);
		TEST_ASSERT(start.is_static);
		TEST_ASSERT_EQUALS(start.admin, std::string("gm"));
		TEST_ASSERT(start.reason == hs::hosts::StartReason::GmBoot);
		TEST_ASSERT_EQUALS(start.boot_token, s.boot_token);
		// its keep time starts again; zone-ins still find the same boot
		TEST_ASSERT(l.Booting(1, 0, 20000 + hs::hosts::kBootKeepMs - 1) != nullptr);
		TEST_ASSERT_EQUALS(l.Booting(1, 0, 20001)->id, id);
		// the old request's late answer is not this boot's any more
		TEST_ASSERT(!l.Answer(1, req, Answer(hs::hosts::Status::Refused, hs::hosts::kRefusalFull)).has_value());
		TEST_ASSERT(l.FindBoot(id) != nullptr);
		// the host takes the new start; the zone registers
		TEST_ASSERT(!l.Answer(1, again->request_id, Answer(hs::hosts::Status::Ok)).has_value());
		TEST_ASSERT(!l.FindBoot(id)->exists);
		TEST_ASSERT(l.ZoneUp(1, 0).has_value());
		TEST_ASSERT_EQUALS(l.BootCount(), 0u);

		// after kBootRetries the boot fails
		const auto& c = l.StartBoot(*l.Find("a"), Start("qcat", 45), 0);
		const auto  cid = c.id;
		uint32_t    creq = c.request_id;
		for (uint32_t i = 0; i < hs::hosts::kBootRetries; ++i) {
			l.Answer(1, creq, Answer(hs::hosts::Status::Refused, hs::hosts::kRefusalExists));
			auto r = l.ZoneEnded(1, 45, 0, "qcat", 1, retry);
			TEST_ASSERT(r.has_value() && retry);
			creq = r->request_id;
		}
		l.Answer(1, creq, Answer(hs::hosts::Status::Refused, hs::hosts::kRefusalExists));
		auto last = l.ZoneEnded(1, 45, 0, "qcat", 2, retry);
		TEST_ASSERT(last.has_value());
		TEST_ASSERT(!retry); // failed: its players are told
		TEST_ASSERT_EQUALS(last->id, cid);
		TEST_ASSERT_EQUALS(l.BootCount(), 0u);

		// a boot the host took (ok) whose zone ends before it registers failed
		const auto& d = l.StartBoot(*l.Find("a"), Start("freporte", 10), 0);
		l.Answer(1, d.request_id, Answer(hs::hosts::Status::Ok));
		auto ended = l.ZoneEnded(1, 10, 0, "freporte", 3, retry);
		TEST_ASSERT(ended.has_value());
		TEST_ASSERT(!retry);
		TEST_ASSERT_EQUALS(l.BootCount(), 0u);
	}

	void HostGoneTest()
	{
		HostList l;
		l.Hello(1, Host("a"), 0);
		l.Hello(2, Host("b"), 0);
		const auto& b1 = l.StartBoot(*l.Find("a"), Start("qeynos", 1), 0);
		const auto  answered_id = b1.id;
		l.Answer(1, b1.request_id, Answer(hs::hosts::Status::Ok));
		const auto& b2 = l.StartBoot(*l.Find("a"), Start("qeynos2", 2), 0);
		const auto  unanswered_id = b2.id;
		l.StartBoot(*l.Find("b"), Start("freporte", 10), 0);

		// H5-5c review: the answered boot goes too (its zone never registered; the host most likely died with it)
		const auto failed = l.Gone(1);
		TEST_ASSERT_EQUALS(failed.size(), 2u);
		TEST_ASSERT((failed[0].id == answered_id && failed[1].id == unanswered_id) ||
		            (failed[1].id == answered_id && failed[0].id == unanswered_id));
		TEST_ASSERT(l.Find("a") == nullptr);
		TEST_ASSERT(l.FindBoot(answered_id) == nullptr);
		TEST_ASSERT(l.Booting(1, 0, 1) == nullptr);      // a zone-in boots it again (another host, or a restarted one)
		TEST_ASSERT(l.Booting(10, 0, 1) != nullptr);     // the other host's boot is untouched
		TEST_ASSERT_EQUALS(l.Choose()->hello.host, std::string("b"));
		// the restarted host says hello again: a new boot goes to whichever is chosen
		l.Hello(3, Host("a"), 0);
		const auto& again = l.StartBoot(*l.Choose(), Start("qeynos", 1), 2);
		TEST_ASSERT(again.id != answered_id);
	}

	void BootFailedEventTest()
	{
		HostList l;
		l.Hello(1, Host("a"), 0);
		const auto& b = l.StartBoot(*l.Find("a"), Start("qeynos", 1), 0);
		const auto  id = b.id;
		l.Answer(1, b.request_id, Answer(hs::hosts::Status::Ok));
		// a zone.boot_failed by name (a host that did not know the id) ends it too
		TEST_ASSERT(!l.BootFailed(2, 1, 0, "qeynos").has_value()); // another connection
		const auto failed = l.BootFailed(1, 0, 0, "qeynos");
		TEST_ASSERT(failed.has_value());
		TEST_ASSERT_EQUALS(failed->id, id);
	}

	void EventsAndMetricsTest()
	{
		HostList l;
		l.Hello(1, Host("a"), 0);
		l.Event(1, Ev(hs::hosts::op::kZoneStarted, "qeynos", 1, 7051), 10);
		l.Event(1, Ev(hs::hosts::op::kZoneStarted, "qeynos2", 2, 7052), 10);
		TEST_ASSERT_EQUALS(l.Find("a")->zones.size(), 2u);
		l.SetPlayers("a", 2, 0, 12);
		// metrics replace the zone list, keeping world's player counts
		hs::hosts::HostMetrics m;
		m.host      = "a";
		m.accepting = true;
		m.max_zones = 20;
		m.rss_kb    = 1234;
		hs::hosts::HostZone z;
		z.zone    = "qeynos2";
		z.zone_id = 2;
		z.port    = 7052;
		m.zones.push_back(z);
		l.Metrics(1, m, 20);
		TEST_ASSERT_EQUALS(l.Find("a")->zones.size(), 1u);
		TEST_ASSERT_EQUALS(l.Find("a")->zones[0].players, 12u);
		TEST_ASSERT_EQUALS(l.Find("a")->rss_kb, 1234u);
		TEST_ASSERT_EQUALS(l.Find("a")->last_seen_ms, 20u);
		l.Event(1, Ev(hs::hosts::op::kZoneStopped, "qeynos2", 2), 30);
		TEST_ASSERT_EQUALS(l.Find("a")->zones.size(), 0u);
		// a stuck report changes nothing in the list
		l.Event(1, Ev(hs::hosts::op::kZoneStuck, "qeynos", 1), 40);
		TEST_ASSERT_EQUALS(l.Find("a")->zones.size(), 0u);
		// an event from a connection world does not know is dropped
		l.Event(9, Ev(hs::hosts::op::kZoneStarted, "qeynos", 1, 7051), 50);
		TEST_ASSERT(l.FindConn(9) == nullptr);
	}

	void HelloReplacesTest()
	{
		HostList l;
		uint64_t replaced = 0;
		l.Hello(1, Host("a"), 0, &replaced);
		TEST_ASSERT_EQUALS(replaced, 0u);
		l.Hello(2, Host("a"), 5, &replaced); // the host reconnected before world saw the old link go
		TEST_ASSERT_EQUALS(replaced, 1u);
		TEST_ASSERT_EQUALS(l.Hosts().size(), 1u);
		TEST_ASSERT_EQUALS(l.Find("a")->conn, 2u);
		TEST_ASSERT(l.Gone(1).empty()); // the old link going later removes nothing of the new one
		TEST_ASSERT(l.Find("a") != nullptr);
	}

	void ZoneToZoneTest()
	{
		// the zone servers world has: id 3 runs a zone
		std::map<uint32_t, int> servers{{3, 33}};
		int                     finds = 0;
		const auto find = [&](uint32_t id) -> int* {
			++finds;
			auto it = servers.find(id);
			return it == servers.end() ? nullptr : &it->second;
		};
		// a legacy boot: response 1, the ingress server gets the packet
		auto legacy = hs::hosts::ZoneToZoneBoot(3, find);
		TEST_ASSERT_EQUALS(legacy.first, 1);
		TEST_ASSERT(legacy.second != nullptr);
		TEST_ASSERT_EQUALS(*legacy.second, 33);
		// a host boot: response 1 for the egress, no ingress (null: nothing is sent, no crash)
		HostList l;
		l.Hello(1, Host("a"), 0);
		const auto id   = l.StartBoot(*l.Find("a"), Start("qeynos", 1), 0).id;
		finds           = 0;
		auto host_boot  = hs::hosts::ZoneToZoneBoot(id, find);
		TEST_ASSERT_EQUALS(host_boot.first, 1);
		TEST_ASSERT(host_boot.second == nullptr);
		TEST_ASSERT_EQUALS(finds, 0);
		// no server at all: response 0
		auto none = hs::hosts::ZoneToZoneBoot(0, find);
		TEST_ASSERT_EQUALS(none.first, 0);
		TEST_ASSERT(none.second == nullptr);
	}

	void GmBootRouteTest()
	{
		HostList hosts;
		TEST_ASSERT(!hosts.Choose());
		hosts.Hello(1, Host("one", 1, 7050, 7074), 0);
		auto request = Start("qeynos", 1);
		request.reason = hs::hosts::StartReason::GmBoot;
		request.is_static = true;
		auto host = hosts.Choose();
		TEST_ASSERT(host);
		const auto boot = hs::hosts::StartOf(hosts.StartBoot(*host, request, 1));
		TEST_ASSERT(boot.reason == hs::hosts::StartReason::GmBoot && boot.is_static);
		TEST_ASSERT(!hosts.Choose());
	}

	// H5-7: an isolation host (its hello, or hs-control's placement) is never world's own choice, and only the preferred
	// host with only_preferred (an isolated zone); with only_preferred nothing else is taken
	void IsolationTest()
	{
		HostList l;
		auto     iso = Host("3", 1, 7075, 7099);
		iso.isolation = true;
		auto a        = Host("a");
		hs::hosts::HostZone z;
		z.zone    = "qeynos";
		z.zone_id = 1;
		z.state   = "running";
		a.zones.push_back(z);
		l.Hello(1, a, 0);
		l.Hello(2, iso, 0);
		TEST_ASSERT(l.IsIsolation(*l.Find("3")));
		TEST_ASSERT_EQUALS(l.Choose()->hello.host, std::string("a")); // a is busier, but 3 is an isolation host
		// preferred but not isolated there (a static zone's row after a clear): not the isolation host
		TEST_ASSERT_EQUALS(l.Choose("3")->hello.host, std::string("a"));
		TEST_ASSERT_EQUALS(l.Choose("3", "", true)->hello.host, std::string("3"));
		// the isolation host cannot take it: only_preferred gives none, else world's choice
		l.SetAccepting(2, false);
		TEST_ASSERT(l.Choose("3", "", true) == nullptr);
		TEST_ASSERT_EQUALS(l.Choose("3")->hello.host, std::string("a"));
		l.SetAccepting(1, false);
		TEST_ASSERT(l.Choose() == nullptr);
		TEST_ASSERT(!l.AnyAvailable());

		// named by the placement (an older host that does not say so)
		HostList m;
		m.Hello(1, Host("a"), 0);
		m.Hello(2, Host("b"), 0);
		TEST_ASSERT_EQUALS(m.Choose()->hello.host, std::string("a"));
		m.SetIsolationHosts({"a"});
		TEST_ASSERT(m.IsIsolation(*m.Find("a")));
		TEST_ASSERT_EQUALS(m.Choose()->hello.host, std::string("b"));
		m.SetIsolationHosts({});
		TEST_ASSERT_EQUALS(m.Choose()->hello.host, std::string("a"));
	}
};
