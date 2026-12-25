#pragma once

// The hs-control <-> world link (docs/server/management.md "Talking to world", slice M3): the THSC envelope
// (encode and decode, wrong size, magic and format, JSON that is not an object or has no op, the 1 MiB limit), the
// request table (ids, late replies, timeouts, a dropped link), the field checks world makes, and the audit row
// world's sink writes for an applied version (common/content_audit). Slice M4a: content.published, its fields and
// the merge of several pending publishes into one request.

#include "common/content_audit.h"
#include "common/hs_control_protocol.h"
#include "common/server_reload_types.h"
#include "cppunit/cpptest.h"

#include <set>
#include <string>
#include <vector>

class HsControlProtocolTest : public Test::Suite {
public:
	HsControlProtocolTest()
	{
		TEST_ADD(HsControlProtocolTest::RoundTripTest);
		TEST_ADD(HsControlProtocolTest::HeaderBytesTest);
		TEST_ADD(HsControlProtocolTest::WrongSizeTest);
		TEST_ADD(HsControlProtocolTest::MagicFormatTest);
		TEST_ADD(HsControlProtocolTest::NotObjectTest);
		TEST_ADD(HsControlProtocolTest::LimitTest);
		TEST_ADD(HsControlProtocolTest::QuestReloadTest);
		TEST_ADD(HsControlProtocolTest::ZoneStartRequestTest);
		TEST_ADD(HsControlProtocolTest::ActorTest);
		TEST_ADD(HsControlProtocolTest::PendingTest);
		TEST_ADD(HsControlProtocolTest::PendingExpireTest);
		TEST_ADD(HsControlProtocolTest::ContentAuditTest);
		TEST_ADD(HsControlProtocolTest::PublishedParseTest);
		TEST_ADD(HsControlProtocolTest::PublishedRefusedTest);
		TEST_ADD(HsControlProtocolTest::PublishedMergeTest);
		TEST_ADD(HsControlProtocolTest::PublishedSummaryTest);
	}

private:
	using json = nlohmann::json;
	static std::string Packet(const std::string& body, uint16_t status = 0, uint32_t id = 7)
	{
		hs::control::protocol::Envelope e;
		e.status     = status;
		e.request_id = id;
		e.json       = body;
		std::string out;
		hs::control::protocol::Encode(e, out);
		return out;
	}

	static bool DecodeOk(const std::string& bytes, std::string* error_out = nullptr)
	{
		hs::control::protocol::Envelope e;
		json                            body;
		std::string                     op, error;
		const bool ok = hs::control::protocol::Decode(bytes.data(), bytes.size(), e, body, op, error);
		if (error_out) {
			*error_out = error;
		}
		return ok;
	}

	void RoundTripTest()
	{
		const auto bytes = Packet("{\"op\":\"content.status\",\"x\":[1,2]}", 2, 0xdeadbeef);
		TEST_ASSERT_EQUALS(bytes.size(), static_cast<size_t>(16 + 33));
		hs::control::protocol::Envelope e;
		json                            body;
		std::string                     op, error;
		TEST_ASSERT(hs::control::protocol::Decode(bytes.data(), bytes.size(), e, body, op, error));
		TEST_ASSERT_EQUALS(op, std::string("content.status"));
		TEST_ASSERT_EQUALS(e.status, 2);
		TEST_ASSERT_EQUALS(e.request_id, 0xdeadbeefu);
		TEST_ASSERT(body["x"] == json::array({1, 2}));
		// an empty-ish event: op only
		TEST_ASSERT(DecodeOk(Packet("{\"op\":\"hello\"}", 0, 0)));
	}

	void HeaderBytesTest()
	{
		const auto b = Packet("{\"op\":\"a\"}", 0x0102, 0x03040506);
		// little-endian: "THSC", format 1, status, request id, length
		TEST_ASSERT_EQUALS(b.substr(0, 4), std::string("THSC"));
		TEST_ASSERT_EQUALS(static_cast<int>(b[4]), 1);
		TEST_ASSERT_EQUALS(static_cast<int>(b[5]), 0);
		TEST_ASSERT_EQUALS(static_cast<int>(b[6]), 2);
		TEST_ASSERT_EQUALS(static_cast<int>(b[7]), 1);
		TEST_ASSERT_EQUALS(static_cast<int>(b[8]), 6);
		TEST_ASSERT_EQUALS(static_cast<int>(b[11]), 3);
		TEST_ASSERT_EQUALS(static_cast<int>(b[12]), 10);
		TEST_ASSERT_EQUALS(static_cast<int>(b[13]), 0);
		TEST_ASSERT_EQUALS(hs::control::protocol::kMagic, 0x43534854u);
	}

	void WrongSizeTest()
	{
		const auto good = Packet("{\"op\":\"a\"}");
		std::string error;
		TEST_ASSERT(!DecodeOk(good.substr(0, good.size() - 1), &error)); // one byte short
		TEST_ASSERT(error.find("header says") != std::string::npos);
		TEST_ASSERT(!DecodeOk(good + "x")); // one byte long
		TEST_ASSERT(!DecodeOk(good.substr(0, 15), &error)); // shorter than the header
		TEST_ASSERT(error.find("header") != std::string::npos);
		TEST_ASSERT(!DecodeOk(std::string()));
		hs::control::protocol::Envelope e;
		json                            body;
		std::string                     op;
		TEST_ASSERT(!hs::control::protocol::Decode(nullptr, 20, e, body, op, error));
	}

	void MagicFormatTest()
	{
		auto bad = Packet("{\"op\":\"a\"}");
		bad[0]   = 'X';
		std::string error;
		TEST_ASSERT(!DecodeOk(bad, &error));
		TEST_ASSERT(error.find("magic") != std::string::npos);
		auto fmt2 = Packet("{\"op\":\"a\"}");
		fmt2[4]   = 2;
		TEST_ASSERT(!DecodeOk(fmt2, &error));
		TEST_ASSERT(error.find("format 2") != std::string::npos);
	}

	void NotObjectTest()
	{
		std::string error;
		TEST_ASSERT(!DecodeOk(Packet("[1,2]"), &error));
		TEST_ASSERT(error.find("not an object") != std::string::npos);
		TEST_ASSERT(!DecodeOk(Packet("\"op\""), &error));
		TEST_ASSERT(!DecodeOk(Packet("{\"op\":"), &error));
		TEST_ASSERT(error.find("does not parse") != std::string::npos);
		TEST_ASSERT(!DecodeOk(Packet("{}"), &error));
		TEST_ASSERT(error.find("op") != std::string::npos);
		TEST_ASSERT(!DecodeOk(Packet("{\"op\":5}")));
		TEST_ASSERT(!DecodeOk(Packet("{\"op\":\"\"}")));
		TEST_ASSERT(!DecodeOk(Packet("")));
	}

	void LimitTest()
	{
		using hs::control::protocol::kMaxJson;
		// exactly 1 MiB passes both ways
		std::string body = "{\"op\":\"a\",\"p\":\"";
		body += std::string(kMaxJson - body.size() - 2, 'x');
		body += "\"}";
		TEST_ASSERT_EQUALS(body.size(), kMaxJson);
		const auto bytes = Packet(body);
		TEST_ASSERT_EQUALS(bytes.size(), kMaxJson + 16);
		TEST_ASSERT(DecodeOk(bytes));
		// one more byte: Encode refuses it
		hs::control::protocol::Envelope e;
		e.json = body + " ";
		std::string out, error;
		TEST_ASSERT(!hs::control::protocol::Encode(e, out, &error));
		TEST_ASSERT(out.empty());
		// a header claiming more than 1 MiB is refused before the size check
		auto big = Packet("{\"op\":\"a\"}");
		big[12] = 1, big[13] = 0, big[14] = 0x10, big[15] = 0; // 0x00100001
		TEST_ASSERT(!DecodeOk(big, &error));
		TEST_ASSERT(error.find("limit") != std::string::npos);
	}

	void QuestReloadTest()
	{
		using hs::control::protocol::ParseQuestReload;
		hs::control::protocol::QuestReload r;
		std::string                        error;
		TEST_ASSERT(ParseQuestReload(json{{"zones", "*"}}, r, error));
		TEST_ASSERT(r.all && r.zones.empty() && !r.reset_timers);
		TEST_ASSERT(ParseQuestReload(json{{"zones", {"qeynos2", "qcat", "qeynos2"}}, {"reset_timers", true}}, r, error));
		TEST_ASSERT(!r.all && r.reset_timers);
		TEST_ASSERT_EQUALS(r.zones.size(), static_cast<size_t>(2)); // the repeat is dropped, order kept
		TEST_ASSERT_EQUALS(r.zones[1], std::string("qcat"));
		TEST_ASSERT(!ParseQuestReload(json::object(), r, error));
		TEST_ASSERT(!ParseQuestReload(json{{"zones", "all"}}, r, error));
		TEST_ASSERT(!ParseQuestReload(json{{"zones", json::array()}}, r, error));
		TEST_ASSERT(!ParseQuestReload(json{{"zones", {"QEYNOS"}}}, r, error));
		TEST_ASSERT(!ParseQuestReload(json{{"zones", {"a;drop"}}}, r, error));
		TEST_ASSERT(!ParseQuestReload(json{{"zones", {std::string(33, 'a')}}}, r, error));
		TEST_ASSERT(!ParseQuestReload(json{{"zones", {1}}}, r, error));
		TEST_ASSERT(!ParseQuestReload(json{{"zones", "*"}, {"reset_timers", "yes"}}, r, error));
		json many{{"zones", json::array()}};
		for (int i = 0; i < 513; ++i) {
			many["zones"].push_back("z" + std::to_string(i));
		}
		TEST_ASSERT(!ParseQuestReload(many, r, error));
		TEST_ASSERT(hs::control::protocol::ValidShortName("tutorialb_2"));
		TEST_ASSERT(!hs::control::protocol::ValidShortName(""));
	}

	void ZoneStartRequestTest()
	{
		using hs::control::protocol::ParseZoneStartRequest;
		hs::control::protocol::ZoneStartRequest request;
		std::string error;
		TEST_ASSERT(ParseZoneStartRequest(
			json{{"op", hs::control::protocol::op::kZoneStart}, {"zone", "qcat"}, {"instance", 0}, {"confirm", true}},
			request, error));
		TEST_ASSERT_EQUALS(request.zone, std::string("qcat"));
		TEST_ASSERT(ParseZoneStartRequest(
			json{{"op", hs::control::protocol::op::kZoneStart}, {"zone", "qcat"},
			     {"instance", uint32_t{0}}, {"confirm", true}}, request, error));
		hs::control::protocol::Actor actor;
		actor.name = "parity-owner";
		actor.role = "owner";
		actor.source = "web";
		actor.request_id = "0123456789abcdef";
		auto attributed = json{{"op", hs::control::protocol::op::kZoneStart}, {"zone", "qcat"},
			{"instance", 0}, {"confirm", true}};
		attributed.update(hs::control::protocol::ActorJson(actor));
		TEST_ASSERT(ParseZoneStartRequest(attributed, request, error));
		TEST_ASSERT_EQUALS(request.actor.name, std::string("parity-owner"));
		auto bad_actor = attributed;
		bad_actor["source"] = "unknown";
		TEST_ASSERT(!ParseZoneStartRequest(bad_actor, request, error));
		bad_actor = attributed;
		bad_actor["role"] = "";
		TEST_ASSERT(!ParseZoneStartRequest(bad_actor, request, error));
		TEST_ASSERT(!ParseZoneStartRequest(json{{"zone", "qcat"}, {"instance", 0}, {"confirm", true}}, request, error));
		TEST_ASSERT(!ParseZoneStartRequest(
			json{{"op", "zones.list"}, {"zone", "qcat"}, {"instance", 0}, {"confirm", true}}, request, error));
		TEST_ASSERT(!ParseZoneStartRequest(
			json{{"op", hs::control::protocol::op::kZoneStart}, {"zone", "qcat"}, {"instance", -1}, {"confirm", true}},
			request, error));
		TEST_ASSERT(!ParseZoneStartRequest(
			json{{"op", hs::control::protocol::op::kZoneStart}, {"zone", "qcat"}, {"instance", 1}, {"confirm", true}},
			request, error));
		TEST_ASSERT(!ParseZoneStartRequest(
			json{{"op", hs::control::protocol::op::kZoneStart}, {"zone", "qcat"}, {"instance", 0.0}, {"confirm", true}},
			request, error));
		TEST_ASSERT(!ParseZoneStartRequest(
			json{{"op", hs::control::protocol::op::kZoneStart}, {"zone", "qcat"}, {"instance", "0"}, {"confirm", true}},
			request, error));
		TEST_ASSERT(!ParseZoneStartRequest(
			json{{"op", hs::control::protocol::op::kZoneStart}, {"zone", "qcat"}, {"instance", false}, {"confirm", true}},
			request, error));
		TEST_ASSERT(!ParseZoneStartRequest(
			json{{"op", hs::control::protocol::op::kZoneStart}, {"zone", "Qcat"}, {"instance", 0}, {"confirm", true}},
			request, error));
		TEST_ASSERT(!ParseZoneStartRequest(
			json{{"op", hs::control::protocol::op::kZoneStart}, {"zone", "qcat"}, {"instance", 0}, {"confirm", false}},
			request, error));
		TEST_ASSERT(!ParseZoneStartRequest(
			json{{"op", hs::control::protocol::op::kZoneStart}, {"zone", "qcat"}, {"instance", 0}, {"confirm", 1}},
			request, error));
		TEST_ASSERT(!ParseZoneStartRequest(
			json{{"op", hs::control::protocol::op::kZoneStart}, {"zone", "qcat"}, {"instance", 0}, {"confirm", true},
			     {"extra", true}}, request, error));
		TEST_ASSERT(request.zone.empty());
	}

	void ActorTest()
	{
		using hs::control::protocol::Actor;
		Actor a;
		a.source     = "cli";
		a.admin_id   = 4;
		a.name       = "boss";
		a.role       = "owner";
		a.request_id = "0123456789abcdef";
		const auto j = hs::control::protocol::ActorJson(a);
		Actor       b;
		std::string error;
		TEST_ASSERT(hs::control::protocol::ParseActor(j, b, error));
		TEST_ASSERT(b.admin_id && *b.admin_id == 4u);
		TEST_ASSERT_EQUALS(b.name, std::string("boss"));
		TEST_ASSERT_EQUALS(b.request_id, std::string("0123456789abcdef"));
		// cut to the columns
		auto long_one = j;
		long_one["admin"]      = std::string(100, 'n');
		long_one["request_id"] = std::string(40, 'r');
		TEST_ASSERT(hs::control::protocol::ParseActor(long_one, b, error));
		TEST_ASSERT_EQUALS(b.name.size(), static_cast<size_t>(64));
		TEST_ASSERT_EQUALS(b.request_id.size(), static_cast<size_t>(16));
		// refused: no admin, a source world would not take from hs-control, a wrong type
		auto bad = j;
		bad.erase("admin");
		TEST_ASSERT(!hs::control::protocol::ParseActor(bad, b, error));
		bad           = j;
		bad["source"] = "system";
		TEST_ASSERT(!hs::control::protocol::ParseActor(bad, b, error));
		bad             = j;
		bad["admin_id"] = "4";
		TEST_ASSERT(!hs::control::protocol::ParseActor(bad, b, error));
		bad             = j;
		bad["admin_id"] = -1;
		TEST_ASSERT(!hs::control::protocol::ParseActor(bad, b, error));
	}

	void PendingTest()
	{
		using P = hs::control::protocol::PendingRequests;
		P                       table;
		std::vector<P::Result> got;
		const auto              a = table.Add(0, 1000, [&](P::Result r) { got.push_back(std::move(r)); });
		const auto              b = table.Add(0, 1000, [&](P::Result r) { got.push_back(std::move(r)); });
		TEST_ASSERT(a != 0 && b != 0 && a != b);
		TEST_ASSERT_EQUALS(table.Size(), static_cast<size_t>(2));
		TEST_ASSERT(table.Resolve(b, hs::control::protocol::Status::Refused, json{{"op", "x"}, {"message", "busy"}}));
		TEST_ASSERT_EQUALS(got.size(), static_cast<size_t>(1));
		TEST_ASSERT(got[0].answered);
		TEST_ASSERT(got[0].status == hs::control::protocol::Status::Refused);
		TEST_ASSERT_EQUALS(got[0].body["message"].get<std::string>(), std::string("busy"));
		// a late or unknown reply finds nothing
		TEST_ASSERT(!table.Resolve(b, hs::control::protocol::Status::Ok, json::object()));
		TEST_ASSERT(!table.Resolve(0, hs::control::protocol::Status::Ok, json::object()));
		// a callback may send another request
		uint32_t inner = 0;
		const auto c   = table.Add(0, 1000, [&](P::Result) { inner = table.Add(0, 1000, nullptr); });
		TEST_ASSERT(table.Resolve(c, hs::control::protocol::Status::Ok, json::object()));
		TEST_ASSERT(inner != 0 && inner != a && inner != c);
		// the link drops: everything waiting fails, unanswered
		got.clear();
		TEST_ASSERT_EQUALS(table.FailAll("dropped"), static_cast<size_t>(2)); // a and inner
		TEST_ASSERT_EQUALS(got.size(), static_cast<size_t>(1));
		TEST_ASSERT(!got[0].answered);
		TEST_ASSERT_EQUALS(got[0].error, std::string("dropped"));
		TEST_ASSERT_EQUALS(table.Size(), static_cast<size_t>(0));
		// Forget drops one without its callback
		bool called = false;
		const auto d = table.Add(0, 1000, [&](P::Result) { called = true; });
		table.Forget(d);
		TEST_ASSERT_EQUALS(table.FailAll("x"), static_cast<size_t>(0));
		TEST_ASSERT(!called);
	}

	void PendingExpireTest()
	{
		using P = hs::control::protocol::PendingRequests;
		P           table;
		std::string first, second;
		table.Add(100, 50, [&](P::Result r) { first = r.answered ? "answered" : r.error; });
		const auto late = table.Add(100, 500, [&](P::Result r) { second = r.answered ? "answered" : r.error; });
		TEST_ASSERT_EQUALS(table.Expire(149), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(table.Expire(150), static_cast<size_t>(1));
		TEST_ASSERT(first.find("did not answer") != std::string::npos);
		TEST_ASSERT(second.empty());
		TEST_ASSERT(table.Resolve(late, hs::control::protocol::Status::Ok, json::object()));
		TEST_ASSERT_EQUALS(second, std::string("answered"));
	}

	void ContentAuditTest()
	{
		hs::content::AppliedVersion v;
		v.kind         = hs::content::ApplyKind::Apply;
		v.who          = "hs-control:boss";
		v.note         = "guard fix";
		v.set_id       = 0x00ab;
		v.version      = 118;
		v.from_version = 117;
		v.added        = 1;
		v.changed      = 2;
		v.removed      = 0;
		v.domains      = (1u << 2) | (1u << 5);
		v.keys         = {{2, "3"}, {5, "2"}, {2, "17"}};
		v.actor.source     = "cli";
		v.actor.admin_id   = 4;
		v.actor.name       = "boss";
		v.actor.role       = "owner";
		v.actor.request_id = "0123456789abcdef";

		auto e = hs::content::AuditEntryFor(v);
		TEST_ASSERT_EQUALS(e.action, std::string("content.apply"));
		TEST_ASSERT_EQUALS(e.source, std::string("cli"));
		TEST_ASSERT(e.admin_id && *e.admin_id == 4u);
		TEST_ASSERT_EQUALS(e.admin_name, std::string("boss"));
		TEST_ASSERT_EQUALS(e.role, std::string("owner"));
		TEST_ASSERT_EQUALS(e.request_id, std::string("0123456789abcdef"));
		TEST_ASSERT_EQUALS(e.result, std::string("ok"));
		TEST_ASSERT_EQUALS(e.target_type, std::string("content"));
		TEST_ASSERT_EQUALS(e.target_key, std::string("{\"set\":\"00000000000000ab\"}"));
		TEST_ASSERT(e.content_version && *e.content_version == 118u);
		TEST_ASSERT(!e.before.has_value());
		TEST_ASSERT(e.after.has_value());
		const auto after = json::parse(*e.after);
		TEST_ASSERT_EQUALS(after["version"].get<uint32_t>(), 118u);
		TEST_ASSERT_EQUALS(after["from_version"].get<uint32_t>(), 117u);
		TEST_ASSERT(after["domains"] == json::array({2, 5}));
		TEST_ASSERT(after["keys"][0] == json::array({2, "3"}));
		TEST_ASSERT_EQUALS(after["keys_total"].get<size_t>(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(
			e.message, std::string("Content version 118 (apply) by boss: guard fix; 1 added, 2 changed, 0 removed")
		);

		// a GM: source world as the actor says; the boot: system, named by who
		hs::content::AppliedVersion gm = v;
		gm.actor        = {};
		gm.actor.source = "world";
		gm.actor.name   = "gmacct (Wavea)";
		gm.actor.role   = "status 255";
		gm.note.clear();
		e = hs::content::AuditEntryFor(gm);
		TEST_ASSERT_EQUALS(e.source, std::string("world"));
		TEST_ASSERT_EQUALS(e.admin_name, std::string("gmacct (Wavea)"));
		TEST_ASSERT(e.message.find("by gmacct (Wavea);") != std::string::npos);

		hs::content::AppliedVersion boot = v;
		boot.kind  = hs::content::ApplyKind::Boot;
		boot.actor = {};
		boot.who   = "boot";
		e = hs::content::AuditEntryFor(boot);
		TEST_ASSERT_EQUALS(e.action, std::string("content.boot"));
		TEST_ASSERT_EQUALS(e.source, std::string("system"));
		TEST_ASSERT_EQUALS(e.admin_name, std::string("boot"));
		TEST_ASSERT(!e.admin_id.has_value());

		// a version with more keys than the row keeps
		hs::content::AppliedVersion big = v;
		big.keys.clear();
		for (size_t i = 0; i < hs::content::kAuditKeysMax + 10; ++i) {
			big.keys.push_back({2, std::to_string(i)});
		}
		const auto big_after = json::parse(*hs::content::AuditEntryFor(big).after);
		TEST_ASSERT_EQUALS(big_after["keys"].size(), hs::content::kAuditKeysMax);
		TEST_ASSERT_EQUALS(big_after["keys_total"].get<size_t>(), hs::content::kAuditKeysMax + 10);

		// a GM's #reload quest, local and global
		hs::content::AuditActor gm_actor;
		gm_actor.source   = "world";
		gm_actor.admin_id = 7;
		gm_actor.name     = "gmacct (Wavea)";
		gm_actor.role     = "status 255";
		e = hs::content::QuestReloadAuditEntry(gm_actor, "qeynos2", false);
		TEST_ASSERT_EQUALS(e.action, std::string("quests.reload"));
		TEST_ASSERT_EQUALS(e.source, std::string("world"));
		TEST_ASSERT(e.admin_id && *e.admin_id == 7u);
		TEST_ASSERT_EQUALS(e.target_type, std::string("zones"));
		TEST_ASSERT_EQUALS(e.target_key, std::string("[\"qeynos2\"]"));
		TEST_ASSERT_EQUALS(e.message, std::string("quests reloaded in qeynos2 by gmacct (Wavea)"));
		e = hs::content::QuestReloadAuditEntry(gm_actor, "*", true);
		TEST_ASSERT_EQUALS(e.target_key, std::string("\"*\""));
		TEST_ASSERT_EQUALS(e.message, std::string("quests reloaded (timers reset) in every zone by gmacct (Wavea)"));
		gm_actor.source.clear();
		TEST_ASSERT_EQUALS(hs::content::QuestReloadAuditEntry(gm_actor, "*", false).source, std::string("world"));
	}

	void PublishedParseTest()
	{
		namespace proto = hs::control::protocol;
		const auto body = json::parse(R"({"op":"content.published","changesets":[42,41,42],"version":118,
			"reloads":["Loot","npc spells"],"npc_types":[3003,1001],"spawn_groups":[77],
			"spawn_zones":["qeynos2","qeynos2","freporte"],"spawns":"repop","reset_quest_timers":true,
			"summary":"Guard\nfixes"})");
		proto::Published p;
		std::string      error;
		TEST_ASSERT(proto::ParsePublished(body, p, error));
		TEST_ASSERT((p.changesets == std::set<uint32_t>{41, 42}));
		TEST_ASSERT_EQUALS(p.version, 118u);
		TEST_ASSERT(p.reload_mask == ((1ull << ServerReload::Type::Loot) | (1ull << ServerReload::Type::NPCSpells)));
		TEST_ASSERT((p.npc_types == std::set<uint32_t>{1001, 3003}));
		TEST_ASSERT((p.repop_zones == std::vector<std::string>{"qeynos2", "freporte"}));
		TEST_ASSERT(p.quests && p.reset_quest_timers); // timers reset implies quests
		TEST_ASSERT_EQUALS(p.summary, std::string("Guard fixes")); // one line

		// JSON and back gives the same
		proto::Published again;
		TEST_ASSERT(proto::ParsePublished(proto::PublishedJson(p), again, error));
		TEST_ASSERT(again.changesets == p.changesets && again.version == p.version &&
			again.reload_mask == p.reload_mask && again.npc_types == p.npc_types &&
			again.spawn_groups == p.spawn_groups && again.repop_zones == p.repop_zones &&
			again.quests == p.quests && again.reset_quest_timers == p.reset_quest_timers && again.summary == p.summary);
		TEST_ASSERT_EQUALS(proto::PublishedJson(p)["op"].get<std::string>(), std::string("content.published"));
		TEST_ASSERT(proto::PublishedJson(p)["reloads"] == json::array({"Loot", "NPCSpells"}));

		// next_boot: the zones are not repopped
		TEST_ASSERT(proto::ParsePublished(json::parse(R"({"spawn_zones":["qeynos2"]})"), p, error));
		TEST_ASSERT(p.repop_zones.empty());
		TEST_ASSERT_EQUALS(proto::PublishedJson(p)["spawns"].get<std::string>(), std::string("next_boot"));
		// every field optional
		TEST_ASSERT(proto::ParsePublished(json::object(), p, error));
		TEST_ASSERT(p.version == 0 && p.reload_mask == 0 && !p.quests);
		// a long summary is cut, not refused
		TEST_ASSERT(proto::ParsePublished(json{{"summary", std::string(500, 'x')}}, p, error));
		TEST_ASSERT_EQUALS(p.summary.size(), proto::kMaxSummary);
		TEST_ASSERT_EQUALS(p.summary.substr(p.summary.size() - 3), std::string("..."));
	}

	void PublishedRefusedTest()
	{
		namespace proto = hs::control::protocol;
		proto::Published p;
		std::string      error;
		const auto refused = [&](const char* text) {
			return !proto::ParsePublished(json::parse(text), p, error) && !error.empty();
		};
		TEST_ASSERT(refused(R"({"reloads":["Rules"]})"));
		TEST_ASSERT(error.find("Loot") != std::string::npos); // names the ones it takes
		TEST_ASSERT(refused(R"({"reloads":["Quests"]})"));
		TEST_ASSERT(refused(R"({"reloads":"Loot"})"));
		TEST_ASSERT(refused(R"({"reloads":[14]})"));
		TEST_ASSERT(refused(R"({"version":-1})"));
		TEST_ASSERT(refused(R"({"version":4294967296})"));
		TEST_ASSERT(refused(R"({"version":"5"})"));
		TEST_ASSERT(refused(R"({"npc_types":[1,-2]})"));
		TEST_ASSERT(refused(R"({"npc_types":[1.5]})"));
		TEST_ASSERT(refused(R"({"spawn_groups":7})"));
		TEST_ASSERT(refused(R"({"spawns":"now"})"));
		TEST_ASSERT(refused(R"({"spawn_zones":["Bad;Zone"],"spawns":"repop"})"));
		TEST_ASSERT(refused(R"({"quests":"yes"})"));
		TEST_ASSERT(refused(R"({"summary":5})"));
		TEST_ASSERT(!proto::ParsePublished(json::array(), p, error));

		json many = json::array();
		for (uint32_t i = 0; i <= proto::kMaxPublishIds; ++i) {
			many.push_back(i);
		}
		TEST_ASSERT(!proto::ParsePublished(json{{"npc_types", many}}, p, error));
		TEST_ASSERT(error.find("limit") != std::string::npos);
	}

	void PublishedMergeTest()
	{
		// three change sets still pending when world says hello: one request carries them all
		namespace proto = hs::control::protocol;
		proto::Published a, b, c;
		a.changesets  = {41};
		a.version     = 117;
		a.reload_mask = 1ull << ServerReload::Type::Loot;
		a.npc_types   = {1001};
		a.summary     = "Guard fixes";
		b.changesets  = {42};
		b.version     = 118;
		b.quests      = true;
		b.repop_zones = {"qeynos2"};
		b.summary     = "Quest v2";
		c.changesets         = {43};
		c.version            = 116; // journaled before the others, delivered last
		c.reload_mask        = 1ull << ServerReload::Type::Merchants;
		c.npc_types          = {1001, 2002};
		c.spawn_groups       = {77};
		c.repop_zones        = {"freporte", "qeynos2"};
		c.reset_quest_timers = true;

		proto::Published m;
		TEST_ASSERT(proto::MergePublished(m, a));
		TEST_ASSERT(proto::MergePublished(m, b));
		TEST_ASSERT(proto::MergePublished(m, c));
		TEST_ASSERT((m.changesets == std::set<uint32_t>{41, 42, 43}));
		TEST_ASSERT_EQUALS(m.version, 118u);
		TEST_ASSERT(m.reload_mask == ((1ull << ServerReload::Type::Loot) | (1ull << ServerReload::Type::Merchants)));
		TEST_ASSERT((m.npc_types == std::set<uint32_t>{1001, 2002}));
		TEST_ASSERT((m.spawn_groups == std::set<uint32_t>{77}));
		TEST_ASSERT((m.repop_zones == std::vector<std::string>{"qeynos2", "freporte"}));
		TEST_ASSERT(m.quests && m.reset_quest_timers);
		TEST_ASSERT_EQUALS(m.summary, std::string("Guard fixes; Quest v2"));

		// merged twice (a re-send): the same
		auto again = m;
		TEST_ASSERT(proto::MergePublished(again, b));
		TEST_ASSERT(again.changesets == m.changesets && again.summary == m.summary && again.version == m.version);

		// and it travels: world parses the merged request back
		proto::Published parsed;
		std::string      error;
		TEST_ASSERT(proto::ParsePublished(proto::PublishedJson(m), parsed, error));
		TEST_ASSERT(parsed.changesets == m.changesets && parsed.repop_zones == m.repop_zones);

		// a union over a limit is refused and leaves the request as it was
		proto::Published big;
		for (uint32_t i = 0; i < proto::kMaxPublishIds; ++i) {
			big.npc_types.insert(10000 + i);
		}
		proto::Published before = m;
		TEST_ASSERT(!proto::MergePublished(m, big));
		TEST_ASSERT(m.npc_types == before.npc_types && m.changesets == before.changesets);

		// within every id limit but over one envelope: two lists of 60,000 ten-digit ids are about 1.3 MB of JSON
		proto::Published npcs, groups;
		for (uint32_t i = 0; i < 60000; ++i) {
			npcs.npc_types.insert(1000000000u + i);
			groups.spawn_groups.insert(2000000000u + i);
		}
		TEST_ASSERT(proto::PublishedFits(npcs) && proto::PublishedFits(groups));
		proto::Published merged = npcs;
		TEST_ASSERT(!proto::MergePublished(merged, groups));
		TEST_ASSERT(merged.spawn_groups.empty() && merged.npc_types == npcs.npc_types);
		std::string encoded;
		proto::Envelope env;
		env.json = proto::Dump(proto::PublishedJson(npcs));
		TEST_ASSERT(proto::Encode(env, encoded)); // what fits travels
	}

	void PublishedSummaryTest()
	{
		namespace proto = hs::control::protocol;
		proto::Published p;
		p.changesets  = {42};
		p.version     = 118;
		p.reload_mask = 1ull << ServerReload::Type::Loot;
		p.npc_types   = {1, 2, 3};
		p.quests      = true;
		TEST_ASSERT_EQUALS(
			proto::PublishedSummary(p, 118),
			std::string("Content version 118 live: change set #42 (Loot, 3 NPC types, quests)")
		);
		proto::Published none;
		TEST_ASSERT_EQUALS(proto::PublishedSummary(none, 7), std::string("Content version 7 live"));
		for (uint32_t i = 1; i <= 12; ++i) {
			none.changesets.insert(i);
		}
		TEST_ASSERT_EQUALS(
			proto::PublishedSummary(none, 7),
			std::string("Content version 7 live: change sets #1, #2, #3, #4, #5, #6, #7, #8 and 4 more")
		);
	}
};
