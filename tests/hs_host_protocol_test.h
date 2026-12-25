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

// common/hs_host_protocol (docs/server/zone-hosts.md 6.1; slice H5-5c): H's ops on the HsCluster link, each through
// the HSCL envelope (common/hs_cluster.h) and back: hello, zone.start, the replies (ok, refused, failed), zone.stop and
// the freeze ops, host.*, metrics, the zone events; the field checks (a missing or wrong field is an error, an unknown
// one ignored); the host's start check and the order of its refusals.

#include "common/hs_cluster.h"
#include "common/hs_host_protocol.h"
#include "common/servertalk.h"
#include "cppunit/cpptest.h"

#include <string>

class HsHostProtocolTest : public Test::Suite {
public:
	HsHostProtocolTest()
	{
		TEST_ADD(HsHostProtocolTest::EnvelopeTest);
		TEST_ADD(HsHostProtocolTest::HelloTest);
		TEST_ADD(HsHostProtocolTest::HelloErrorsTest);
		TEST_ADD(HsHostProtocolTest::ZoneStartTest);
		TEST_ADD(HsHostProtocolTest::ReplyTest);
		TEST_ADD(HsHostProtocolTest::ZoneCommandTest);
		TEST_ADD(HsHostProtocolTest::HostCommandTest);
		TEST_ADD(HsHostProtocolTest::MetricsTest);
		TEST_ADD(HsHostProtocolTest::EventTest);
		TEST_ADD(HsHostProtocolTest::DecideStartTest);
		TEST_ADD(HsHostProtocolTest::NamesTest);
		TEST_ADD(HsHostProtocolTest::PlacementFieldsTest);
	}

private:
	using json = nlohmann::json;

	// through the envelope, as the link carries it
	static json Wire(const json& body, uint32_t request_id = 0, uint16_t status = 0)
	{
		hs::cluster::Envelope e;
		e.request_id = request_id;
		e.status     = status;
		e.json       = body.dump();
		std::string bytes, error;
		if (!hs::cluster::Encode(e, bytes, &error)) {
			return json();
		}
		hs::cluster::Envelope out;
		json                  parsed;
		std::string           op;
		if (!hs::cluster::Decode(bytes.data(), bytes.size(), out, parsed, op, error)) {
			return json();
		}
		if (out.request_id != request_id || out.status != status || op != body.value("op", std::string())) {
			return json();
		}
		return parsed;
	}

	void EnvelopeTest()
	{
		TEST_ASSERT_EQUALS(ServerOP_HsCluster, 0x47C8);
		TEST_ASSERT_EQUALS(std::string(hs::hosts::kIdentity), std::string("ZoneHost"));
		// a reply keeps its request id and status through the envelope
		hs::hosts::Reply r;
		r.op     = hs::hosts::op::kZoneStart;
		r.status = hs::hosts::Status::Refused;
		r.reason = hs::hosts::kRefusalFull;
		const json w = Wire(hs::hosts::ReplyJson(r), 42, static_cast<uint16_t>(hs::hosts::Status::Refused));
		TEST_ASSERT(w.is_object());
		TEST_ASSERT_EQUALS(w.value("result", std::string()), std::string("refused"));
	}

	void HelloTest()
	{
		hs::hosts::HostHello h;
		h.host           = "t1";
		h.machine        = "m73";
		h.build          = "abcdef123456";
		h.pid            = 4242;
		h.address        = "192.0.2.10";
		h.local_address  = "127.0.0.1";
		h.port_low       = 7050;
		h.port_high      = 7074;
		h.resume_port    = 7050;
		h.max_zones      = 20;
		h.max_busy_zones = 2;
		h.accepting      = false;
		hs::hosts::HostZone z;
		z.zone        = "qeynos2";
		z.zone_id     = 2;
		z.instance_id = 0;
		z.port        = 7051;
		z.state       = "running";
		h.zones.push_back(z);
		z.zone        = "qcat";
		z.zone_id     = 0; // started by the local driver: world looks the id up
		z.instance_id = 7;
		z.port        = 7052;
		z.state       = "starting";
		h.zones.push_back(z);

		const json w = Wire(hs::hosts::HelloJson(h));
		TEST_ASSERT_EQUALS(w.value("op", std::string()), std::string("hello"));
		hs::hosts::HostHello back;
		std::string          error;
		TEST_ASSERT(hs::hosts::ParseHello(w, back, error));
		TEST_ASSERT_EQUALS(back.host, std::string("t1"));
		TEST_ASSERT_EQUALS(back.machine, std::string("m73"));
		TEST_ASSERT_EQUALS(back.build, std::string("abcdef123456"));
		TEST_ASSERT_EQUALS(back.pid, 4242u);
		TEST_ASSERT_EQUALS(back.address, std::string("192.0.2.10"));
		TEST_ASSERT_EQUALS(back.port_low, 7050);
		TEST_ASSERT_EQUALS(back.port_high, 7074);
		TEST_ASSERT_EQUALS(back.resume_port, 7050);
		TEST_ASSERT_EQUALS(back.max_zones, 20u);
		TEST_ASSERT_EQUALS(back.max_busy_zones, 2u);
		TEST_ASSERT(!back.accepting);
		TEST_ASSERT_EQUALS(back.zones.size(), 2u);
		TEST_ASSERT_EQUALS(back.zones[1].zone, std::string("qcat"));
		TEST_ASSERT_EQUALS(back.zones[1].instance_id, 7u);
		TEST_ASSERT_EQUALS(back.zones[1].state, std::string("starting"));

		// a field a newer host adds is ignored
		json extra = hs::hosts::HelloJson(h);
		extra["something_new"] = {1, 2, 3};
		TEST_ASSERT(hs::hosts::ParseHello(extra, back, error));
	}

	void HelloErrorsTest()
	{
		hs::hosts::HostHello h;
		h.host      = "t1";
		h.port_low  = 7050;
		h.port_high = 7074;
		h.max_zones = 20;
		const json good = hs::hosts::HelloJson(h);
		hs::hosts::HostHello back;
		std::string          error;
		TEST_ASSERT(hs::hosts::ParseHello(good, back, error));

		json j = good;
		j.erase("host");
		TEST_ASSERT(!hs::hosts::ParseHello(j, back, error));
		TEST_ASSERT(error.find("host") != std::string::npos);
		j = good;
		j["host"] = "";
		TEST_ASSERT(!hs::hosts::ParseHello(j, back, error));
		j = good;
		j.erase("max_zones");
		TEST_ASSERT(!hs::hosts::ParseHello(j, back, error));
		j = good;
		j["ports"] = {{"low", 7050}, {"high", 7050}}; // no zone port
		TEST_ASSERT(!hs::hosts::ParseHello(j, back, error));
		j = good;
		j["ports"] = "7050-7074";
		TEST_ASSERT(!hs::hosts::ParseHello(j, back, error));
		j = good;
		j["pid"] = -1;
		TEST_ASSERT(!hs::hosts::ParseHello(j, back, error));
		j = good;
		j["accepting"] = "yes";
		TEST_ASSERT(!hs::hosts::ParseHello(j, back, error));
		j = good;
		j["zones"] = json::array({{{"zone_id", 2}}}); // a zone without its name
		TEST_ASSERT(!hs::hosts::ParseHello(j, back, error));
		j = good;
		j["zones"] = json::array();
		for (size_t i = 0; i <= hs::hosts::kMaxZonesListed; ++i) {
			j["zones"].push_back({{"zone", "qeynos"}});
		}
		TEST_ASSERT(!hs::hosts::ParseHello(j, back, error));
	}

	void ZoneStartTest()
	{
		hs::hosts::ZoneStart s;
		s.zone        = "qeynos";
		s.zone_id     = 1;
		s.instance_id = 0;
		s.is_static   = false;
		s.reason      = hs::hosts::StartReason::GmBoot;
		s.admin       = "Gmname";
		s.boot_token  = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa";
		const json w  = Wire(hs::hosts::ZoneStartJson(s), 9);
		hs::hosts::ZoneStart back;
		std::string          error;
		TEST_ASSERT(hs::hosts::ParseZoneStart(w, back, error));
		TEST_ASSERT_EQUALS(back.zone, std::string("qeynos"));
		TEST_ASSERT_EQUALS(back.zone_id, 1u);
		TEST_ASSERT(!back.is_static);
		TEST_ASSERT(back.reason == hs::hosts::StartReason::GmBoot);
		TEST_ASSERT_EQUALS(back.admin, std::string("Gmname"));
		TEST_ASSERT_EQUALS(back.boot_token, s.boot_token);
		TEST_ASSERT(back.start_from.is_null());

		// start_from is opaque: kept as it is
		s.start_from = {{"state", "abc"}, {"n", 3}};
		TEST_ASSERT(hs::hosts::ParseZoneStart(hs::hosts::ZoneStartJson(s), back, error));
		TEST_ASSERT_EQUALS(back.start_from.value("n", 0), 3);

		// the reason defaults to boot; a bad reason, a bad name, no name
		json j = {{"op", "zone.start"}, {"zone", "freporte"}};
		TEST_ASSERT(hs::hosts::ParseZoneStart(j, back, error));
		TEST_ASSERT(back.reason == hs::hosts::StartReason::Boot);
		j["reason"] = "whim";
		TEST_ASSERT(!hs::hosts::ParseZoneStart(j, back, error));
		j = {{"op", "zone.start"}, {"zone", "freporte"}, {"boot_token", "not-a-token"}};
		TEST_ASSERT(!hs::hosts::ParseZoneStart(j, back, error));
		j = {{"op", "zone.start"}, {"zone", "Qeynos; drop"}};
		TEST_ASSERT(!hs::hosts::ParseZoneStart(j, back, error));
		j = {{"op", "zone.start"}, {"zone_id", 2}};
		TEST_ASSERT(!hs::hosts::ParseZoneStart(j, back, error));
		j = {{"op", "zone.start"}, {"zone", "qeynos"}, {"is_static", 1}};
		TEST_ASSERT(!hs::hosts::ParseZoneStart(j, back, error));
	}

	void ReplyTest()
	{
		hs::hosts::Reply r;
		r.op          = hs::hosts::op::kZoneStart;
		r.status      = hs::hosts::Status::Ok;
		r.zone        = "qeynos2";
		r.zone_id     = 2;
		r.instance_id = 0;
		r.port        = 7051;
		r.data        = json{{"seq", 9}, {"rows", json::array({json::array({1, 0, "Rat"})})}};
		hs::hosts::Reply back;
		std::string      error;
		TEST_ASSERT(hs::hosts::ParseReply(Wire(hs::hosts::ReplyJson(r), 5), back, error));
		TEST_ASSERT(back.status == hs::hosts::Status::Ok);
		TEST_ASSERT_EQUALS(back.port, 7051);
		TEST_ASSERT_EQUALS(back.zone_id, 2u);
		TEST_ASSERT_EQUALS(back.data, r.data);

		// Replies from older peers omit data; null is omitted as well.
		r.data = nullptr;
		const auto legacy = hs::hosts::ReplyJson(r);
		TEST_ASSERT(!legacy.contains("data"));
		TEST_ASSERT(hs::hosts::ParseReply(legacy, back, error));
		TEST_ASSERT(back.data.is_null());

		// every refusal of zone-hosts.md 6.1 and the failure come through
		for (const char* reason : {hs::hosts::kRefusalFull, hs::hosts::kRefusalBusyCap, hs::hosts::kRefusalDraining,
		                           hs::hosts::kRefusalNoPort, hs::hosts::kRefusalExists}) {
			r.status = hs::hosts::Status::Refused;
			r.reason = reason;
			TEST_ASSERT(hs::hosts::ParseReply(hs::hosts::ReplyJson(r), back, error));
			TEST_ASSERT(back.status == hs::hosts::Status::Refused);
			TEST_ASSERT_EQUALS(back.reason, std::string(reason));
		}
		r.status  = hs::hosts::Status::Failed;
		r.reason  = hs::hosts::kFailureBootFailed;
		r.message = "Zone::Bootup of [nosuchzone] failed";
		TEST_ASSERT(hs::hosts::ParseReply(hs::hosts::ReplyJson(r), back, error));
		TEST_ASSERT(back.status == hs::hosts::Status::Failed);
		TEST_ASSERT_EQUALS(back.message, r.message);

		// a refusal must say why; the result must be one of the three
		json j = {{"op", "zone.start"}, {"result", "refused"}};
		TEST_ASSERT(!hs::hosts::ParseReply(j, back, error));
		j = {{"op", "zone.start"}, {"result", "maybe"}, {"reason", "x"}};
		TEST_ASSERT(!hs::hosts::ParseReply(j, back, error));
		j = {{"op", "zone.start"}};
		TEST_ASSERT(!hs::hosts::ParseReply(j, back, error));
	}

	void ZoneCommandTest()
	{
		hs::hosts::ZoneCommand c;
		c.zone = "qeynos";
		c.kind = "abandon";
		hs::hosts::ZoneCommand back;
		std::string            error;
		TEST_ASSERT(hs::hosts::ParseZoneCommand(Wire(hs::hosts::ZoneCommandJson(hs::hosts::op::kZoneStop, c), 3), back, error));
		TEST_ASSERT_EQUALS(back.kind, std::string("abandon"));
		// kind defaults to shutdown; every stop kind; a bad one
		json j = {{"op", "zone.stop"}, {"zone", "qeynos"}};
		TEST_ASSERT(hs::hosts::ParseZoneCommand(j, back, error));
		TEST_ASSERT_EQUALS(back.kind, std::string("shutdown"));
		for (const char* k : {"shutdown", "idle", "moved_out", "abandon"}) {
			j["kind"] = k;
			TEST_ASSERT(hs::hosts::ParseZoneCommand(j, back, error));
		}
		j["kind"] = "explode";
		TEST_ASSERT(!hs::hosts::ParseZoneCommand(j, back, error));
		// by zone id alone; neither is an error
		j = {{"op", "zone.pause"}, {"zone_id", 2}, {"deadline_ms", 750}};
		TEST_ASSERT(hs::hosts::ParseZoneCommand(j, back, error));
		TEST_ASSERT_EQUALS(back.zone_id, 2u);
		TEST_ASSERT_EQUALS(back.deadline_ms, 750u);
		j = {{"op", "zone.pause"}, {"instance_id", 2}};
		TEST_ASSERT(!hs::hosts::ParseZoneCommand(j, back, error));
		// the freeze ops carry their own fields
		c.epoch = 77;
		TEST_ASSERT(hs::hosts::ZoneCommandJson(hs::hosts::op::kZoneHold, c).value("epoch", 0) == 77);
		TEST_ASSERT(hs::hosts::ZoneCommandJson(hs::hosts::op::kZoneAbort, c).value("epoch", 0) == 77);
		TEST_ASSERT(!hs::hosts::ZoneCommandJson(hs::hosts::op::kZoneResume, c).contains("epoch"));
	}

	void HostCommandTest()
	{
		hs::hosts::HostCommand c, back;
		std::string            error;
		c.kind = "abandon";
		TEST_ASSERT(hs::hosts::ParseHostCommand(
			hs::hosts::op::kHostShutdown, Wire(hs::hosts::HostCommandJson(hs::hosts::op::kHostShutdown, c)), back, error
		));
		TEST_ASSERT_EQUALS(back.kind, std::string("abandon"));
		TEST_ASSERT(hs::hosts::ParseHostCommand(hs::hosts::op::kHostShutdown, {{"op", "host.shutdown"}}, back, error));
		TEST_ASSERT_EQUALS(back.kind, std::string("shutdown"));
		TEST_ASSERT(!hs::hosts::ParseHostCommand(hs::hosts::op::kHostShutdown, {{"kind", "now"}}, back, error));

		c.deadline_s = 900;
		TEST_ASSERT(hs::hosts::ParseHostCommand(
			hs::hosts::op::kHostDrain, hs::hosts::HostCommandJson(hs::hosts::op::kHostDrain, c), back, error
		));
		TEST_ASSERT_EQUALS(back.deadline_s, 900u);
		TEST_ASSERT(hs::hosts::ParseHostCommand(hs::hosts::op::kHostUndrain, {{"op", "host.undrain"}}, back, error));

		// log level by name or number, 0-3
		TEST_ASSERT(hs::hosts::ParseHostCommand(hs::hosts::op::kHostLogLevel, {{"category", "Zoning"}, {"level", 3}}, back, error));
		TEST_ASSERT_EQUALS(back.category, std::string("Zoning"));
		TEST_ASSERT(hs::hosts::ParseHostCommand(hs::hosts::op::kHostLogLevel, {{"category", 12}, {"level", 0}}, back, error));
		TEST_ASSERT_EQUALS(back.category, std::string("12"));
		TEST_ASSERT(!hs::hosts::ParseHostCommand(hs::hosts::op::kHostLogLevel, {{"category", "Zoning"}, {"level", 4}}, back, error));
		TEST_ASSERT(!hs::hosts::ParseHostCommand(hs::hosts::op::kHostLogLevel, {{"level", 1}}, back, error));
		TEST_ASSERT(!hs::hosts::ParseHostCommand("host.reboot", json::object(), back, error));
	}

	void MetricsTest()
	{
		hs::hosts::HostMetrics m;
		m.host       = "t1";
		m.accepting  = true;
		m.max_zones  = 20;
		m.rss_kb     = 300000;
		m.private_kb = 250000;
		m.threads    = 9;
		hs::hosts::HostZone z;
		z.zone  = "qeynos2";
		z.port  = 7051;
		z.state = "running";
		m.zones.push_back(z);
		hs::hosts::HostMetrics back;
		std::string            error;
		TEST_ASSERT(hs::hosts::ParseMetrics(Wire(hs::hosts::MetricsJson(m)), back, error));
		TEST_ASSERT_EQUALS(back.rss_kb, 300000u);
		TEST_ASSERT_EQUALS(back.private_kb, 250000u);
		TEST_ASSERT_EQUALS(back.threads, 9u);
		TEST_ASSERT_EQUALS(back.zones.size(), 1u);
		TEST_ASSERT_EQUALS(back.zones[0].port, 7051);
		json j = hs::hosts::MetricsJson(m);
		j["rss_kb"] = "a lot";
		TEST_ASSERT(!hs::hosts::ParseMetrics(j, back, error));
	}

	void EventTest()
	{
		for (const char* op : {hs::hosts::op::kZoneStarted, hs::hosts::op::kZoneStopped, hs::hosts::op::kZoneBootFailed,
		                       hs::hosts::op::kZoneHeld, hs::hosts::op::kZoneUnpaused, hs::hosts::op::kZoneStuck,
		                       hs::hosts::op::kZoneDbStall, hs::hosts::op::kZoneResumeHint}) {
			TEST_ASSERT(hs::hosts::IsZoneEvent(op));
			hs::hosts::ZoneEvent e;
			e.op     = op;
			e.zone   = "qeynos";
			e.port   = 7052;
			e.kind   = "shutdown";
			e.reason = "why";
			e.code   = -3;
			e.epoch  = 9;
			hs::hosts::ZoneEvent back;
			std::string          error;
			TEST_ASSERT(hs::hosts::ParseZoneEvent(Wire(hs::hosts::ZoneEventJson(e)), back, error));
			TEST_ASSERT_EQUALS(back.op, std::string(op));
			TEST_ASSERT_EQUALS(back.port, 7052);
			TEST_ASSERT_EQUALS(back.code, -3);
			TEST_ASSERT_EQUALS(back.epoch, 9u);
		}
		TEST_ASSERT(!hs::hosts::IsZoneEvent("hello"));
		TEST_ASSERT(!hs::hosts::IsZoneEvent("zone.start"));
		hs::hosts::ZoneEvent back;
		std::string          error;
		TEST_ASSERT(!hs::hosts::ParseZoneEvent({{"op", "zone.start"}, {"zone", "qeynos"}}, back, error));
		TEST_ASSERT(!hs::hosts::ParseZoneEvent({{"op", "zone.started"}}, back, error));
	}

	void DecideStartTest()
	{
		hs::hosts::StartCheck c;
		c.zones      = 3;
		c.max_zones  = 20;
		c.free_ports = 21;
		TEST_ASSERT_EQUALS(hs::hosts::DecideStart(c), std::string());
		// the order: draining (and shutting down) first, then exists, full, no_port
		c.draining = true;
		c.exists   = true;
		c.zones    = 20;
		TEST_ASSERT_EQUALS(hs::hosts::DecideStart(c), std::string("draining"));
		c.draining      = false;
		c.shutting_down = true;
		TEST_ASSERT_EQUALS(hs::hosts::DecideStart(c), std::string("draining"));
		c.shutting_down = false;
		TEST_ASSERT_EQUALS(hs::hosts::DecideStart(c), std::string("exists"));
		c.exists = false;
		TEST_ASSERT_EQUALS(hs::hosts::DecideStart(c), std::string("full"));
		c.zones      = 19;
		c.free_ports = 0;
		TEST_ASSERT_EQUALS(hs::hosts::DecideStart(c), std::string("no_port"));
		c.free_ports = 1;
		TEST_ASSERT_EQUALS(hs::hosts::DecideStart(c), std::string());
	}

	void NamesTest()
	{
		hs::hosts::StartReason r;
		for (const char* n : {"boot", "gm_boot", "move_in", "takeover"}) {
			TEST_ASSERT(hs::hosts::ParseStartReason(n, r));
			TEST_ASSERT_EQUALS(std::string(hs::hosts::StartReasonName(r)), std::string(n));
		}
		hs::hosts::Status s;
		for (const char* n : {"ok", "refused", "failed"}) {
			TEST_ASSERT(hs::hosts::ParseStatus(n, s));
			TEST_ASSERT_EQUALS(std::string(hs::hosts::StatusName(s)), std::string(n));
		}
		TEST_ASSERT(!hs::hosts::ParseStatus("later", s));
	}

	// H5-7: hello's isolation and drain_left_s, metrics' drain_left_s, a zone's static flag (sent only when true)
	void PlacementFieldsTest()
	{
		hs::hosts::HostHello h;
		h.host         = "3";
		h.port_low     = 7075;
		h.port_high    = 7099;
		h.max_zones    = 1;
		h.isolation    = true;
		h.drain_left_s = 120;
		hs::hosts::HostZone z;
		z.zone      = "qeynos2";
		z.zone_id   = 2;
		z.is_static = true;
		h.zones.push_back(z);
		z.zone      = "qeynos";
		z.zone_id   = 1;
		z.is_static = false;
		h.zones.push_back(z);
		const auto j = hs::hosts::HelloJson(h);
		TEST_ASSERT(j["isolation"].get<bool>());
		TEST_ASSERT_EQUALS(j["drain_left_s"].get<int>(), 120);
		TEST_ASSERT(j["zones"][0]["static"].get<bool>());
		TEST_ASSERT(!j["zones"][1].contains("static"));
		hs::hosts::HostHello back;
		std::string          error;
		TEST_ASSERT(hs::hosts::ParseHello(j, back, error));
		TEST_ASSERT(back.isolation);
		TEST_ASSERT_EQUALS(back.drain_left_s, 120u);
		TEST_ASSERT(back.zones[0].is_static);
		TEST_ASSERT(!back.zones[1].is_static);
		// an older host's hello (no fields) parses as not isolation, no drain
		auto old = j;
		old.erase("isolation");
		old.erase("drain_left_s");
		TEST_ASSERT(hs::hosts::ParseHello(old, back, error));
		TEST_ASSERT(!back.isolation);
		TEST_ASSERT_EQUALS(back.drain_left_s, 0u);
		// wrong types are refused
		auto bad = j;
		bad["isolation"] = "yes";
		TEST_ASSERT(!hs::hosts::ParseHello(bad, back, error));
		bad = j;
		bad["zones"][0]["static"] = 1;
		TEST_ASSERT(!hs::hosts::ParseHello(bad, back, error));

		hs::hosts::HostMetrics m;
		m.host         = "3";
		m.drain_left_s = 61;
		hs::hosts::HostMetrics mb;
		TEST_ASSERT(hs::hosts::ParseMetrics(hs::hosts::MetricsJson(m), mb, error));
		TEST_ASSERT_EQUALS(mb.drain_left_s, 61u);
	}
};
