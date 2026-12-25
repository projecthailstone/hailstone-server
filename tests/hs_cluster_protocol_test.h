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

// common/hs_cluster (docs/server/world-ha.md 2.1, 3.5, 3.6, 4.4; slice W5-3): the HSCL envelope and its size
// checks; world.hello; the host's epoch record (a lower epoch is refused, a restarted host seeds from hs_counters);
// the handover hold (order kept, the size cap, the 10 s deadline); zone.resync and world.resync_done; world's resync
// wait and clock vote; the guild online re-mark; the handover's decision and the order of its steps.

#include "common/hs_cluster.h"
#include "common/server_reload_types.h"
#include "common/servertalk.h"
#include "cppunit/cpptest.h"

#include <functional>
#include <string>
#include <thread>
#include <vector>

class HsClusterProtocolTest : public Test::Suite {
public:
	HsClusterProtocolTest()
	{
		TEST_ADD(HsClusterProtocolTest::EnvelopeTest);
		TEST_ADD(HsClusterProtocolTest::EnvelopeSizeTest);
		TEST_ADD(HsClusterProtocolTest::HelloTest);
		TEST_ADD(HsClusterProtocolTest::ReloadResultTest);
		TEST_ADD(HsClusterProtocolTest::ReloadBookTest);
		TEST_ADD(HsClusterProtocolTest::EpochRecordTest);
		TEST_ADD(HsClusterProtocolTest::EpochRecordThreadsTest);
		TEST_ADD(HsClusterProtocolTest::HoldTest);
		TEST_ADD(HsClusterProtocolTest::HoldFullAndExpireTest);
		TEST_ADD(HsClusterProtocolTest::ResyncTest);
		TEST_ADD(HsClusterProtocolTest::ResyncLimitsTest);
		TEST_ADD(HsClusterProtocolTest::ResyncDoneTest);
		TEST_ADD(HsClusterProtocolTest::WaitTest);
		TEST_ADD(HsClusterProtocolTest::ClockVoteTest);
		TEST_ADD(HsClusterProtocolTest::GuildOnlineTest);
		TEST_ADD(HsClusterProtocolTest::HandoverDecisionTest);
		TEST_ADD(HsClusterProtocolTest::HandoverOrderTest);
		TEST_ADD(HsClusterProtocolTest::SqlTest);
	}

private:
	using json = nlohmann::json;

	static bool RoundTrip(const json& body, json& out, std::string& op, std::string& error)
	{
		std::string bytes;
		if (!hs::cluster::EncodeBody(body, bytes, &error)) {
			return false;
		}
		hs::cluster::Envelope e;
		return hs::cluster::Decode(bytes.data(), bytes.size(), e, out, op, error);
	}

	void EnvelopeTest()
	{
		TEST_ASSERT_EQUALS(ServerOP_HsCluster, 0x47C8);
		hs::cluster::Envelope e;
		e.status     = 0;
		e.request_id = 7;
		e.json       = R"({"op":"zone.resync","zone_id":2})";
		std::string bytes;
		TEST_ASSERT(hs::cluster::Encode(e, bytes));
		TEST_ASSERT_EQUALS(bytes.size(), hs::cluster::kHeaderSize + e.json.size());
		// "HSCL" little-endian, format 1
		TEST_ASSERT_EQUALS(bytes.substr(0, 4), std::string("HSCL"));
		TEST_ASSERT_EQUALS(static_cast<int>(bytes[4]), 1);
		TEST_ASSERT_EQUALS(static_cast<int>(bytes[5]), 0);

		hs::cluster::Envelope out;
		json                  body;
		std::string           op, error;
		TEST_ASSERT(hs::cluster::Decode(bytes.data(), bytes.size(), out, body, op, error));
		TEST_ASSERT_EQUALS(op, std::string("zone.resync"));
		TEST_ASSERT_EQUALS(out.request_id, 7u);
		TEST_ASSERT_EQUALS(body["zone_id"].get<int>(), 2);

		// the THSC magic is not HSCL
		std::string other = bytes;
		other[0]          = 'T';
		TEST_ASSERT(!hs::cluster::Decode(other.data(), other.size(), out, body, op, error));
		TEST_ASSERT(error.find("magic") != std::string::npos);
		// another format
		other    = bytes;
		other[4] = 2;
		TEST_ASSERT(!hs::cluster::Decode(other.data(), other.size(), out, body, op, error));
		TEST_ASSERT(error.find("format") != std::string::npos);
		// not an object, no op
		TEST_ASSERT(!RoundTrip(json::array(), body, op, error));
		TEST_ASSERT(!RoundTrip(json{{"zone_id", 1}}, body, op, error));
		TEST_ASSERT(error.find("op") != std::string::npos);
	}

	void EnvelopeSizeTest()
	{
		hs::cluster::Envelope out;
		json                  body;
		std::string           op, error, bytes;
		TEST_ASSERT(!hs::cluster::Decode(bytes.data(), 0, out, body, op, error));
		TEST_ASSERT(!hs::cluster::Decode(nullptr, 20, out, body, op, error));

		TEST_ASSERT(hs::cluster::EncodeBody(json{{"op", "world.hello"}}, bytes));
		// one byte short and one too many
		TEST_ASSERT(!hs::cluster::Decode(bytes.data(), bytes.size() - 1, out, body, op, error));
		std::string longer = bytes + "x";
		TEST_ASSERT(!hs::cluster::Decode(longer.data(), longer.size(), out, body, op, error));
		TEST_ASSERT(error.find("header says") != std::string::npos);

		// a header claiming 1 MiB + 1 (0x00100001, little-endian)
		std::string big = bytes;
		big[12] = 0x01;
		big[13] = 0x00;
		big[14] = 0x10;
		big[15] = 0x00;
		TEST_ASSERT(!hs::cluster::Decode(big.data(), big.size(), out, body, op, error));
		TEST_ASSERT(error.find("limit") != std::string::npos);

		// encode refuses JSON over the limit, writes nothing
		hs::cluster::Envelope e;
		e.json = std::string(hs::cluster::kMaxJson + 1, ' ');
		std::string none = "unchanged";
		TEST_ASSERT(!hs::cluster::Encode(e, none, &error));
		TEST_ASSERT_EQUALS(none, std::string("unchanged"));
		e.json = "{\"op\":\"x\"}" + std::string(hs::cluster::kMaxJson - 10, ' ');
		TEST_ASSERT(hs::cluster::Encode(e, none, &error));
		TEST_ASSERT_EQUALS(none.size(), hs::cluster::kHeaderSize + hs::cluster::kMaxJson);
	}

	void HelloTest()
	{
		hs::cluster::WorldHello h;
		h.world_epoch    = 42;
		h.holder_id      = "world-a";
		h.build          = "0123456789ab";
		h.zone_server_id = 9;
		h.logs_reload_receipts = true;
		json        body;
		std::string op, error;
		TEST_ASSERT(RoundTrip(hs::cluster::HelloJson(h), body, op, error));
		TEST_ASSERT_EQUALS(op, std::string(hs::cluster::op::kWorldHello));
		hs::cluster::WorldHello out;
		TEST_ASSERT(hs::cluster::ParseHello(body, out, error));
		TEST_ASSERT_EQUALS(out.world_epoch, uint64_t{42});
		TEST_ASSERT_EQUALS(out.holder_id, std::string("world-a"));
		TEST_ASSERT_EQUALS(out.build, std::string("0123456789ab"));
		TEST_ASSERT_EQUALS(out.zone_server_id, 9u);
		TEST_ASSERT(!out.warm);
		TEST_ASSERT(out.logs_reload_receipts);

		TEST_ASSERT(!hs::cluster::ParseHello(json{{"op", "world.hello"}}, out, error)); // no epoch
		TEST_ASSERT(!hs::cluster::ParseHello(json{{"op", "world.hello"}, {"world_epoch", -1}}, out, error));
		TEST_ASSERT(!hs::cluster::ParseHello(json{{"op", "world.hello"}, {"world_epoch", "7"}}, out, error));
		TEST_ASSERT(!hs::cluster::ParseHello(
			json{{"op", "world.hello"}, {"world_epoch", 1}, {"zone_server_id", 5000000000ull}}, out, error));
		TEST_ASSERT(!hs::cluster::ParseHello(
			json{{"op", "world.hello"}, {"world_epoch", 1}, {"logs_reload_receipts", "true"}}, out, error));
		TEST_ASSERT(hs::cluster::ParseHello(json{{"op", "world.hello"}, {"world_epoch", 1}}, out, error));
		TEST_ASSERT_EQUALS(out.zone_server_id, 0u);
		TEST_ASSERT(!out.logs_reload_receipts); // older World omits this capability
	}

	void ReloadResultTest()
	{
		hs::cluster::ReloadResult result;
		result.world_epoch = 42;
		result.zone_server_id = 9;
		result.type = static_cast<uint32_t>(ServerReload::Type::Rules);
		result.succeeded = false;
		result.generations = {101, 104};
		const auto body = hs::cluster::ReloadResultJson(result);
		hs::cluster::ReloadResult parsed;
		std::string error;
		TEST_ASSERT(hs::cluster::ParseReloadResult(body, 42, 9, parsed, error));
		TEST_ASSERT(!parsed.succeeded);
		TEST_ASSERT(parsed.generations == std::vector<uint64_t>({101, 104}));
		TEST_ASSERT(!hs::cluster::ParseReloadResult(body, 43, 9, parsed, error));
		TEST_ASSERT(!hs::cluster::ParseReloadResult(body, 42, 10, parsed, error));
		auto duplicate = body;
		duplicate["generations"] = json::array({uint64_t{101}, uint64_t{101}});
		TEST_ASSERT(!hs::cluster::ParseReloadResult(duplicate, 42, 9, parsed, error));
		auto descending = body;
		descending["generations"] = json::array({uint64_t{104}, uint64_t{101}});
		TEST_ASSERT(!hs::cluster::ParseReloadResult(descending, 42, 9, parsed, error));
		auto missing = body;
		missing.erase("succeeded");
		TEST_ASSERT(!hs::cluster::ParseReloadResult(missing, 42, 9, parsed, error));
	}

	void ReloadBookTest()
	{
		hs::cluster::ReloadBook book;
		using S = hs::cluster::ReloadState;
		TEST_ASSERT(book.Begin(42, 101, static_cast<uint32_t>(ServerReload::Type::Rules), true, {7, 8}, {9}, 1000));
		TEST_ASSERT(!book.Report(43, 7, static_cast<uint32_t>(ServerReload::Type::Rules), 101, true));
		TEST_ASSERT(!book.Report(42, 7, static_cast<uint32_t>(ServerReload::Type::Loot), 101, true));
		TEST_ASSERT(book.Report(42, 7, static_cast<uint32_t>(ServerReload::Type::Rules), 101, true));
		TEST_ASSERT(!book.Report(42, 7, static_cast<uint32_t>(ServerReload::Type::Rules), 101, false));
		book.Gone(8);
		auto status = book.Status(101, 2000);
		TEST_ASSERT(status.has_value());
		TEST_ASSERT(status->zones.at(7).state == S::Succeeded);
		TEST_ASSERT(status->zones.at(8).state == S::Unknown);
		TEST_ASSERT(status->zones.at(9).state == S::Unknown);
		auto json = book.StatusJson(101, 2000);
		TEST_ASSERT(json["found"] == true && json["outcome"] == "unknown" && json["settled"] == true);
		TEST_ASSERT(!book.Begin(42, 101, static_cast<uint32_t>(ServerReload::Type::Rules), true, {10}, {}, 3000));
		TEST_ASSERT(book.Begin(42, 103, static_cast<uint32_t>(ServerReload::Type::Rules), false, {10}, {}, 3000));
		status = book.Status(103, 35001);
		TEST_ASSERT(status.has_value());
		TEST_ASSERT(!status->world_succeeded);
		TEST_ASSERT(status->zones.at(10).state == S::Unknown);
		TEST_ASSERT(book.Report(42, 10, static_cast<uint32_t>(ServerReload::Type::Rules), 103, true));
		json = book.StatusJson(103, 35001);
		TEST_ASSERT(json["world_outcome"] == "failed" && json["outcome"] == "failed");
		TEST_ASSERT(!book.StatusJson(999, 40000)["found"]);
		TEST_ASSERT(book.Begin(42, 104, static_cast<uint32_t>(ServerReload::Type::Rules), true, {11, 12}, {}, 50000));
		TEST_ASSERT(book.StatusJson(104, 51000)["outcome"] == "pending");
		TEST_ASSERT(!book.StatusJson(104, 51000)["settled"]);
		TEST_ASSERT(book.Report(42, 11, static_cast<uint32_t>(ServerReload::Type::Rules), 104, true));
		TEST_ASSERT(book.Report(42, 12, static_cast<uint32_t>(ServerReload::Type::Rules), 104, true));
		TEST_ASSERT(book.StatusJson(104, 52000)["outcome"] == "succeeded" && book.StatusJson(104, 52000)["settled"]);

		// Logs receipts settle only Logs generations. Completion does not prove that void loaders succeeded.
		const uint32_t logs = static_cast<uint32_t>(ServerReload::Type::Logs);
		const uint32_t rules = static_cast<uint32_t>(ServerReload::Type::Rules);
		TEST_ASSERT(book.Begin(42, 105, logs, true, {13}, {}, 60000));
		TEST_ASSERT(!book.Report(42, 13, rules, 105, true));
		auto logs_pending = book.StatusJson(105, 61000);
		TEST_ASSERT(logs_pending["outcome"] == "pending" && !logs_pending["settled"]);
		// the caveat is stated while the generation is still pending, not only once it has settled
		TEST_ASSERT(logs_pending["verification"] == "handler_returned");
		TEST_ASSERT(book.Report(42, 13, logs, 105, true));
		auto logs_json = book.StatusJson(105, 62000);
		TEST_ASSERT(logs_json["type"] == logs && logs_json["outcome"] == "succeeded" && logs_json["settled"]);
		// and it stays: a succeeded Logs generation still only proves the handler returned
		TEST_ASSERT(logs_json["verification"] == "handler_returned");
	}

	void EpochRecordTest()
	{
		hs::cluster::EpochRecord rec;
		// an empty record takes anything, epoch 0 included (a first boot before hs_counters exists)
		TEST_ASSERT(rec.Offer(0).accept);
		auto v = rec.Offer(5);
		TEST_ASSERT(v.accept && v.raised);
		TEST_ASSERT_EQUALS(rec.Highest(), uint64_t{5});
		// the same world reconnecting
		v = rec.Offer(5);
		TEST_ASSERT(v.accept && !v.raised);
		// a lower epoch is refused, the record unchanged
		v = rec.Offer(4);
		TEST_ASSERT(!v.accept);
		TEST_ASSERT(v.reason.find("lower") != std::string::npos);
		TEST_ASSERT_EQUALS(rec.Highest(), uint64_t{5});
		// epoch 0 once the record is above 0
		TEST_ASSERT(!rec.Offer(0).accept);
		// a newer world
		TEST_ASSERT(rec.Offer(9).accept);
		TEST_ASSERT(!rec.Offer(5).accept);

		// a restarted host seeds from hs_counters.world_epoch: the lower world is refused from the first hello
		hs::cluster::EpochRecord restarted;
		restarted.Seed(9);
		TEST_ASSERT(!restarted.Offer(8).accept);
		TEST_ASSERT(restarted.Offer(9).accept);
		TEST_ASSERT(restarted.Offer(10).accept);
		// a seed never lowers it
		restarted.Seed(3);
		TEST_ASSERT_EQUALS(restarted.Highest(), uint64_t{10});

		// the process record is one object
		TEST_ASSERT(&hs::cluster::ProcessEpochRecord() == &hs::cluster::ProcessEpochRecord());
	}

	void EpochRecordThreadsTest()
	{
		// several zone threads of one host offer epochs at once: the record ends at the highest, never lower
		hs::cluster::EpochRecord rec;
		std::vector<std::thread> threads;
		for (int t = 0; t < 4; ++t) {
			threads.emplace_back([&rec, t] {
				for (uint64_t e = 1; e <= 2000; ++e) {
					rec.Offer(e * 4 + t);
				}
			});
		}
		for (auto& t : threads) {
			t.join();
		}
		TEST_ASSERT_EQUALS(rec.Highest(), uint64_t{2000 * 4 + 3});
	}

	void HoldTest()
	{
		hs::cluster::HandoverHold hold;
		const char                a[] = "abc";
		TEST_ASSERT(hold.Hold(1, a, 3) == hs::cluster::HandoverHold::Add::NotHolding);
		TEST_ASSERT(!hold.Holding());

		hold.Begin(1000, 10000);
		TEST_ASSERT(hold.Holding());
		TEST_ASSERT(hold.Hold(0x0001, a, 3) == hs::cluster::HandoverHold::Add::Held);
		TEST_ASSERT(hold.Hold(0x0002, nullptr, 0) == hs::cluster::HandoverHold::Add::Held);
		TEST_ASSERT(hold.Hold(0x0003, "de", 2) == hs::cluster::HandoverHold::Add::Held);
		TEST_ASSERT_EQUALS(hold.Count(), size_t{3});
		TEST_ASSERT_EQUALS(hold.Bytes(), size_t{5});
		// before the deadline nothing expires
		TEST_ASSERT_EQUALS(hold.Expire(10999), size_t{0});
		TEST_ASSERT(hold.Holding());

		// the next accepted hello: in the order they came, and the hold ends
		auto held = hold.Release();
		TEST_ASSERT_EQUALS(held.size(), size_t{3});
		TEST_ASSERT_EQUALS(held[0].opcode, uint16_t{1});
		TEST_ASSERT_EQUALS(held[0].data, std::string("abc"));
		TEST_ASSERT_EQUALS(held[1].opcode, uint16_t{2});
		TEST_ASSERT(held[1].data.empty());
		TEST_ASSERT_EQUALS(held[2].data, std::string("de"));
		TEST_ASSERT(!hold.Holding());
		TEST_ASSERT_EQUALS(hold.Count(), size_t{0});
		TEST_ASSERT(hold.Hold(4, a, 3) == hs::cluster::HandoverHold::Add::NotHolding);

		// a second handover during a hold keeps what is held and moves the deadline
		hold.Begin(0, 1000);
		hold.Hold(5, a, 3);
		hold.Begin(900, 1000);
		TEST_ASSERT_EQUALS(hold.Count(), size_t{1});
		TEST_ASSERT_EQUALS(hold.Expire(1500), size_t{0});
		TEST_ASSERT_EQUALS(hold.Expire(1900), size_t{1});

		// hold_ms is capped at 10 s, and 0 means the cap
		hold.Begin(0, 60000);
		TEST_ASSERT_EQUALS(hold.Expire(hs::cluster::kHandoverHoldMs - 1), size_t{0});
		TEST_ASSERT(hold.Holding());
		hold.Expire(hs::cluster::kHandoverHoldMs);
		TEST_ASSERT(!hold.Holding());
		hold.Begin(0, 0);
		hold.Expire(hs::cluster::kHandoverHoldMs - 1);
		TEST_ASSERT(hold.Holding());

		TEST_ASSERT_EQUALS(hs::cluster::HandoverHoldMs(hs::cluster::HandoverJson(3, "w", 2500)), uint64_t{2500});
		TEST_ASSERT_EQUALS(hs::cluster::HandoverHoldMs(json{{"op", "world.handover"}}), hs::cluster::kHandoverHoldMs);
		TEST_ASSERT_EQUALS(hs::cluster::HandoverHoldMs(json{{"hold_ms", 999999}}), hs::cluster::kHandoverHoldMs);
		TEST_ASSERT_EQUALS(hs::cluster::HandoverHoldMs(json{{"hold_ms", "5"}}), hs::cluster::kHandoverHoldMs);
		const auto body = hs::cluster::HandoverJson(3, "world-a", 10000);
		TEST_ASSERT_EQUALS(body["op"].get<std::string>(), std::string("world.handover"));
		TEST_ASSERT_EQUALS(body["world_epoch"].get<uint64_t>(), uint64_t{3});
	}

	void HoldFullAndExpireTest()
	{
		hs::cluster::HandoverHold hold;
		hold.Begin(0, 10000);
		std::string chunk(1024 * 1024, 'x');
		for (int i = 0; i < 4; ++i) {
			TEST_ASSERT(hold.Hold(10, chunk.data(), chunk.size()) == hs::cluster::HandoverHold::Add::Held);
		}
		TEST_ASSERT_EQUALS(hold.Bytes(), hs::cluster::kHoldMaxBytes);
		TEST_ASSERT(hold.Hold(11, "y", 1) == hs::cluster::HandoverHold::Add::Full);
		TEST_ASSERT_EQUALS(hold.Dropped(), size_t{1});
		TEST_ASSERT_EQUALS(hold.Count(), size_t{4});
		// no new world within the hold: everything is dropped and the hold ends
		TEST_ASSERT_EQUALS(hold.Expire(10000), size_t{4});
		TEST_ASSERT(!hold.Holding());
		TEST_ASSERT_EQUALS(hold.Bytes(), size_t{0});
		// a new hold starts empty
		hold.Begin(20000, 10000);
		TEST_ASSERT_EQUALS(hold.Dropped(), size_t{0});
		TEST_ASSERT(hold.Hold(12, "z", 1) == hs::cluster::HandoverHold::Add::Held);
	}

	static hs::cluster::ZoneResync SampleResync()
	{
		hs::cluster::ZoneResync r;
		r.zone_id        = 2;
		r.instance_id    = 0;
		r.holder_id      = "zone-host-1-123-abcd";
		r.holder_epoch   = 17;
		r.world_epoch    = 8;
		r.zone_server_id = 4;
		hs::cluster::EqClock c;
		c.hour       = 13;
		c.minute     = 5;
		c.day        = 2;
		c.month      = 7;
		c.year       = 3100;
		c.realtime   = 1765000000;
		r.eq_clock   = c;
		hs::cluster::ResyncPlayer p;
		p.char_id    = 100;
		p.account_id = 10;
		p.lsid       = 1000;
		p.group_id   = 5001;
		p.guild_id   = 3;
		p.trader     = true;
		p.afk        = 1;
		r.players.push_back(p);
		p            = {};
		p.char_id    = 101;
		p.lfp        = true;
		r.players.push_back(p);
		hs::cluster::ResyncParty g;
		g.id             = 5001;
		g.leader_char_id = 100;
		g.leader_name    = "Leader";
		g.members        = {100};
		r.groups.push_back(g);
		hs::cluster::ResyncParty raid;
		raid.id          = 7;
		raid.leader_name = "Elsewhere";
		raid.members     = {101};
		r.raids.push_back(raid);
		r.group_id_next = 5002;
		r.group_id_last = 6000;
		return r;
	}

	void ResyncTest()
	{
		const auto  r = SampleResync();
		json        body;
		std::string op, error;
		TEST_ASSERT(RoundTrip(hs::cluster::ResyncJson(r), body, op, error));
		TEST_ASSERT_EQUALS(op, std::string(hs::cluster::op::kZoneResync));
		hs::cluster::ZoneResync out;
		TEST_ASSERT(hs::cluster::ParseResync(body, out, error));
		TEST_ASSERT_EQUALS(out.zone_id, 2u);
		TEST_ASSERT_EQUALS(out.holder_id, r.holder_id);
		TEST_ASSERT_EQUALS(out.holder_epoch, uint64_t{17});
		TEST_ASSERT_EQUALS(out.world_epoch, uint64_t{8});
		TEST_ASSERT_EQUALS(out.zone_server_id, 4u);
		TEST_ASSERT(out.eq_clock.has_value());
		TEST_ASSERT(*out.eq_clock == *r.eq_clock);
		TEST_ASSERT_EQUALS(out.players.size(), size_t{2});
		TEST_ASSERT_EQUALS(out.players[0].lsid, 1000u);
		TEST_ASSERT(out.players[0].trader && !out.players[0].buyer && !out.players[0].lfp);
		TEST_ASSERT_EQUALS(static_cast<int>(out.players[0].afk), 1);
		TEST_ASSERT(out.players[1].lfp);
		TEST_ASSERT_EQUALS(out.groups.size(), size_t{1});
		TEST_ASSERT_EQUALS(out.groups[0].leader_name, std::string("Leader"));
		TEST_ASSERT(out.groups[0].members == std::vector<uint32_t>{100});
		TEST_ASSERT_EQUALS(out.raids[0].leader_char_id, 0u);
		TEST_ASSERT_EQUALS(out.group_id_next, 5002u);
		TEST_ASSERT_EQUALS(out.group_id_last, 6000u);

		// a zone with no time yet sends no clock
		auto noclock     = r;
		noclock.eq_clock = std::nullopt;
		TEST_ASSERT(hs::cluster::ParseResync(hs::cluster::ResyncJson(noclock), out, error));
		TEST_ASSERT(!out.eq_clock.has_value());

		// 300 players at full size stay well under 1 MiB (4.4: about 36 KB)
		auto big = r;
		big.players.assign(300, r.players[0]);
		std::string bytes;
		TEST_ASSERT(hs::cluster::EncodeBody(hs::cluster::ResyncJson(big), bytes));
		TEST_ASSERT(bytes.size() < 100 * 1024);
	}

	void ResyncLimitsTest()
	{
		const auto              r = SampleResync();
		hs::cluster::ZoneResync out;
		std::string             error;

		auto j       = hs::cluster::ResyncJson(r);
		j["zone_id"] = 0;
		TEST_ASSERT(!hs::cluster::ParseResync(j, out, error));

		j = hs::cluster::ResyncJson(r);
		j["groups"][0]["members"] = json::array({1, 2, 3, 4, 5, 6, 7});
		TEST_ASSERT(!hs::cluster::ParseResync(j, out, error));
		TEST_ASSERT(error.find("members") != std::string::npos);

		j = hs::cluster::ResyncJson(r);
		std::vector<uint32_t> seventy_two(72, 1), seventy_three(73, 1);
		j["raids"][0]["members"] = seventy_two;
		TEST_ASSERT(hs::cluster::ParseResync(j, out, error));
		j["raids"][0]["members"] = seventy_three;
		TEST_ASSERT(!hs::cluster::ParseResync(j, out, error));

		j = hs::cluster::ResyncJson(r);
		j["players"] = json::array();
		for (size_t i = 0; i <= hs::cluster::kMaxResyncPlayers; ++i) {
			j["players"].push_back(json{{"char_id", i + 1}});
		}
		TEST_ASSERT(!hs::cluster::ParseResync(j, out, error));

		j = hs::cluster::ResyncJson(r);
		j["players"][0]["char_id"] = 0;
		TEST_ASSERT(!hs::cluster::ParseResync(j, out, error));

		j = hs::cluster::ResyncJson(r);
		j["players"][0]["trader"] = 1;
		TEST_ASSERT(!hs::cluster::ParseResync(j, out, error));

		j = hs::cluster::ResyncJson(r);
		j["eq_clock"]["hour"] = 300;
		TEST_ASSERT(!hs::cluster::ParseResync(j, out, error));
		j["eq_clock"] = "noon";
		TEST_ASSERT(!hs::cluster::ParseResync(j, out, error));

		j = hs::cluster::ResyncJson(r);
		j["groups"][0]["id"] = 0;
		TEST_ASSERT(!hs::cluster::ParseResync(j, out, error));

		// fields a later build adds are ignored
		j = hs::cluster::ResyncJson(r);
		j["something_new"] = json{{"a", 1}};
		TEST_ASSERT(hs::cluster::ParseResync(j, out, error));
	}

	void ResyncDoneTest()
	{
		hs::cluster::ResyncDone d;
		d.world_epoch    = 8;
		d.zone_server_id = 12;
		d.clock_adopted  = true;
		json        body;
		std::string op, error;
		TEST_ASSERT(RoundTrip(hs::cluster::ResyncDoneJson(d), body, op, error));
		TEST_ASSERT_EQUALS(op, std::string(hs::cluster::op::kResyncDone));
		hs::cluster::ResyncDone out;
		TEST_ASSERT(hs::cluster::ParseResyncDone(body, out, error));
		TEST_ASSERT_EQUALS(out.zone_server_id, 12u);
		TEST_ASSERT(out.clock_adopted);
	}

	void WaitTest()
	{
		hs::cluster::ResyncWait w({3000, 10000});
		const std::vector<uint32_t> none;
		TEST_ASSERT(!w.Due(0, none)); // not started
		w.Start(1000);
		w.Start(5000); // only the first start counts
		// no zones at all: the minimum still applies (reconnecting zones get time to show up)
		TEST_ASSERT(!w.Due(3999, none));
		TEST_ASSERT(w.Due(4000, none));

		hs::cluster::ResyncWait v({3000, 10000});
		v.Start(0);
		std::vector<uint32_t> expected{1, 2, 3};
		v.Resynced(1);
		v.Resynced(2);
		TEST_ASSERT(v.Missing(expected) == std::vector<uint32_t>{3});
		TEST_ASSERT(!v.Due(5000, expected));
		TEST_ASSERT(!v.Due(9999, expected));
		TEST_ASSERT(v.Due(10000, expected)); // whoever is missing
		v.Resynced(3);
		TEST_ASSERT(v.Due(3000, expected));
		TEST_ASSERT(!v.Due(2999, expected)); // all in, but before the minimum

		// a zone server that went away is not waited for, and forgets its resync
		v.Gone(2);
		TEST_ASSERT(!v.HasResynced(2));
		expected = {1, 3};
		TEST_ASSERT(v.Due(3000, expected));
		v.Finish();
		TEST_ASSERT(v.Over());
		TEST_ASSERT(!v.Due(20000, expected));
	}

	void ClockVoteTest()
	{
		hs::cluster::ClockVote vote;
		TEST_ASSERT(!vote.Winner().has_value());
		hs::cluster::EqClock a, b, c;
		a.hour     = 6;
		a.realtime = 100;
		b.hour     = 6;
		b.realtime = 200;
		c          = a;
		c.year     = 1;
		using hs::cluster::ClockVote;
		TEST_ASSERT(vote.Add(ClockVote::VoteKey(1, 0), b));
		TEST_ASSERT(vote.Add(ClockVote::VoteKey(2, 0), a));
		TEST_ASSERT(vote.Add(ClockVote::VoteKey(2, 1), a)); // another instance of zone 2 is another zone
		TEST_ASSERT(vote.Add(ClockVote::VoteKey(3, 0), c));
		TEST_ASSERT_EQUALS(vote.Votes(), size_t{4});
		TEST_ASSERT_EQUALS(vote.Distinct(), size_t{3});
		TEST_ASSERT(*vote.Winner() == a);

		// a tie goes to the clock reported first
		ClockVote tie;
		tie.Add(ClockVote::VoteKey(1, 0), b);
		tie.Add(ClockVote::VoteKey(2, 0), a);
		TEST_ASSERT(*tie.Winner() == b);
		TEST_ASSERT_EQUALS(tie.Distinct(), size_t{2});

		// one vote per zone: zone 1 reconnecting under a new zone server id does not break the tie for b
		TEST_ASSERT(!tie.Add(ClockVote::VoteKey(1, 0), b));
		TEST_ASSERT_EQUALS(tie.Votes(), size_t{2});
		TEST_ASSERT(tie.Add(ClockVote::VoteKey(3, 0), a));
		TEST_ASSERT(*tie.Winner() == a);

		// zone and instance do not collide in the key
		TEST_ASSERT(ClockVote::VoteKey(1, 2) != ClockVote::VoteKey(2, 1));
	}

	void GuildOnlineTest()
	{
		auto r1 = SampleResync();
		auto r2 = SampleResync();
		r2.players[0].char_id  = 200;
		r2.players[1].guild_id = 4;
		const auto ids = hs::cluster::GuildOnlineIds({r1, r2});
		// 100 (r1, guild 3), 101 (r2, guild 4), 200 (r2, guild 3); 101 in r1 has no guild
		TEST_ASSERT(ids == (std::vector<uint32_t>{100, 101, 200}));
		TEST_ASSERT_EQUALS(
			hs::cluster::GuildOnlineSql(ids),
			std::string("UPDATE `guild_members` SET `online` = 1 WHERE `online` = 0 AND `char_id` IN (100, 101, 200)"));
		TEST_ASSERT(hs::cluster::GuildOnlineSql({}).empty());
	}

	void HandoverDecisionTest()
	{
		using hs::cluster::DecideHandover;
		hs::cluster::HandoverRequest req;
		std::string                  error;
		TEST_ASSERT(hs::cluster::ParseHandoverRequest(
			json{{"op", "world.handover"}, {"admin", "Owner"}, {"source", "cli"}}, req, error));
		TEST_ASSERT(!req.force);
		TEST_ASSERT_EQUALS(req.admin, std::string("Owner"));
		TEST_ASSERT(!hs::cluster::ParseHandoverRequest(json{{"force", "yes"}}, req, error));

		std::vector<hs::cluster::StandbyRow> fresh{{"world-b", 900}};
		std::vector<hs::cluster::StandbyRow> stale{{"world-b", 9000}};
		std::vector<hs::cluster::StandbyRow> none;
		hs::cluster::HandoverRequest         plain, forced;
		forced.force = true;

		auto d = DecideHandover(true, false, fresh, plain);
		TEST_ASSERT(d.ok);
		TEST_ASSERT_EQUALS(d.standby, std::string("world-b"));

		d = DecideHandover(true, false, stale, plain);
		TEST_ASSERT(!d.ok);
		TEST_ASSERT(d.reason.find("no standby") != std::string::npos);
		TEST_ASSERT(!DecideHandover(true, false, none, plain).ok);
		TEST_ASSERT(!DecideHandover(true, false, std::nullopt, plain).ok); // the query failed
		TEST_ASSERT(DecideHandover(true, false, std::nullopt, forced).ok);
		d = DecideHandover(true, false, none, forced);
		TEST_ASSERT(d.ok && d.standby.empty());

		TEST_ASSERT(!DecideHandover(false, false, fresh, forced).ok); // not the leader
		d = DecideHandover(true, true, fresh, forced);                // already handing over
		TEST_ASSERT(!d.ok);
		TEST_ASSERT(d.reason.find("already") != std::string::npos);
	}

	struct Recorder : hs::cluster::HandoverSteps {
		std::vector<std::string>           log;
		std::vector<std::function<void()>> pending;
		json                               sent;

		void Refuse(const std::string& reason) override { log.push_back("refuse:" + reason); }
		void StopProcessing() override { log.push_back("stop"); }
		void SaveState() override { log.push_back("save"); }
		size_t SendToHosts(const json& body) override
		{
			log.push_back("hosts");
			sent = body;
			return 3;
		}
		void After(uint64_t ms, std::function<void()> fn) override
		{
			log.push_back("after:" + std::to_string(ms));
			pending.push_back(std::move(fn));
		}
		void ReleaseLock() override { log.push_back("release"); }
		void ReplyDone(size_t hosts) override { log.push_back("done:" + std::to_string(hosts)); }
		void Exit(int code) override { log.push_back("exit:" + std::to_string(code)); }

		void RunPending()
		{
			while (!pending.empty()) {
				auto fn = std::move(pending.front());
				pending.erase(pending.begin());
				fn();
			}
		}
	};

	void HandoverOrderTest()
	{
		// refused: the reply only
		Recorder refused;
		hs::cluster::HandoverDecision no;
		no.reason = "no standby world is ready";
		hs::cluster::RunHandover(refused, no, json{});
		TEST_ASSERT(refused.log == std::vector<std::string>{"refuse:no standby world is ready"});

		// done: the hosts hear of it first, and world keeps taking their messages until they had time to read it (what a
		// zone sends before then is handled, not dropped); then world stops, saves, releases the lock, replies done
		// after the release, and exits 0 last
		Recorder                      r;
		hs::cluster::HandoverDecision ok;
		ok.ok      = true;
		ok.standby = "world-b";
		hs::cluster::RunHandover(r, ok, hs::cluster::HandoverJson(8, "world-a", hs::cluster::kHandoverHoldMs));
		// nothing past the send happens until the sockets had their time: world has not stopped yet
		TEST_ASSERT((r.log == std::vector<std::string>{"hosts", "after:250"}));
		TEST_ASSERT_EQUALS(r.sent["op"].get<std::string>(), std::string("world.handover"));
		TEST_ASSERT_EQUALS(r.sent["world_epoch"].get<uint64_t>(), uint64_t{8});
		r.RunPending();
		TEST_ASSERT((r.log == std::vector<std::string>{
			"hosts", "after:250", "stop", "save", "release", "done:3", "after:100", "exit:0"}));
	}

	void SqlTest()
	{
		TEST_ASSERT_EQUALS(
			hs::cluster::ReadWorldEpochSql(),
			std::string("SELECT `value` FROM `hs_counters` WHERE `name` = 'world_epoch'"));
		TEST_ASSERT_EQUALS(
			hs::cluster::StandbySql("world-a"),
			std::string("SELECT `holder_id`, TIMESTAMPDIFF(MICROSECOND, `heartbeat_at`, NOW(3)) DIV 1000 FROM "
			            "`hs_holders` WHERE `kind` = 1 AND `role` = 2 AND `holder_id` <> 'world-a'"));
		TEST_ASSERT(hs::cluster::StandbySql("a'b").find("'a''b'") != std::string::npos);
	}
};
