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

// hs-control slice M7 (docs/server/management.md, "WebSocket"): the client messages, who may subscribe to what,
// the job stream (output from a byte offset, pieces, the finished state), the hub's fan-out, closes and permission
// changes, the upgrade through the HTTP server (raw bytes, as a browser sends them), and the ticket gate.

#include "hs-control/api/api.h"
#include "hs-control/auth/crypto.h"
#include "hs-control/auth/password.h"
#include "hs-control/auth/roles.h"
#include "hs-control/auth/service.h"
#include "hs-control/http/server.h"
#include "hs-control/http/static_files.h"
#include "hs-control/jobs.h"
#include "hs-control/workers.h"
#include "hs-control/ws_hub.h"

#include "common/event/event_loop.h"
#include "cppunit/cpptest.h"
#include "uv.h"

#include <memory>
#include <string>
#include <thread>
#include <vector>

class HsControlWsTest : public Test::Suite {
public:
	HsControlWsTest()
	{
		TEST_ADD(HsControlWsTest::MessageTest);
		TEST_ADD(HsControlWsTest::TopicTest);
		TEST_ADD(HsControlWsTest::JobStreamTest);
		TEST_ADD(HsControlWsTest::JobStreamOffsetTest);
		TEST_ADD(HsControlWsTest::JobStreamUtf8Test);
		TEST_ADD(HsControlWsTest::HubTest);
		TEST_ADD(HsControlWsTest::HubJobsTest);
		TEST_ADD(HsControlWsTest::HubCloseTest);
		TEST_ADD(HsControlWsTest::RetireLivePlayTopicTest);
		TEST_ADD(HsControlWsTest::UpgradeTest);
		TEST_ADD(HsControlWsTest::GateTest);
	}

private:
	using json   = nlohmann::json;
	using Caller = hs::control::auth::Caller;
	using Role   = hs::control::auth::Role;

	static Caller CallerOf(uint32_t id, Role role, const std::string& session)
	{
		Caller c;
		c.admin_id     = id;
		c.name         = "admin" + std::to_string(id);
		c.role         = role;
		c.perms        = hs::control::auth::RolePermissions(role);
		c.session_hash = session;
		return c;
	}

	// A socket's side as the hub sees it: what was sent, and whether (and how) it was closed.
	struct Sock {
		std::vector<json> got;
		uint16_t          closed = 0;
		std::string       why;
	};
	static uint64_t Join(hs::control::ws::Hub& hub, Sock& s, const Caller& c)
	{
		return hub.Add(
			c, [&s](const std::string& t) { s.got.push_back(json::parse(t)); },
			[&s](uint16_t code, const std::string& why) {
				s.closed = code;
				s.why    = why;
			}
		);
	}

	void MessageTest()
	{
		namespace ws = hs::control::ws;
		std::string error;
		auto        m = ws::ParseClientMessage(R"({"type":"subscribe","topics":["world","jobs/7"],"from":{"jobs/7":120}})", error);
		TEST_ASSERT(m.has_value());
		TEST_ASSERT_EQUALS(std::string("subscribe"), m->type);
		TEST_ASSERT_EQUALS(size_t(2), m->topics.size());
		TEST_ASSERT_EQUALS(uint64_t(120), m->from.at("jobs/7"));
		TEST_ASSERT(ws::ParseClientMessage(R"({"type":"ping"})", error).has_value());
		TEST_ASSERT(ws::ParseClientMessage(R"({"type":"unsubscribe","topics":["world"]})", error).has_value());
		// refused
		TEST_ASSERT(!ws::ParseClientMessage("not json", error));
		TEST_ASSERT(!ws::ParseClientMessage("[1,2]", error));
		TEST_ASSERT(!ws::ParseClientMessage(R"({"type":"shout"})", error));
		TEST_ASSERT(!ws::ParseClientMessage(R"({"type":"subscribe"})", error));
		TEST_ASSERT(!ws::ParseClientMessage(R"({"type":"subscribe","topics":[1]})", error));
		TEST_ASSERT(!ws::ParseClientMessage(R"({"type":"subscribe","topics":[""]})", error));
		TEST_ASSERT(!ws::ParseClientMessage(R"({"type":"subscribe","topics":["x"],"from":{"world":1}})", error));
		TEST_ASSERT(!ws::ParseClientMessage(R"({"type":"subscribe","topics":["x"],"from":{"jobs/1":-1}})", error));
		json many{{"type", "subscribe"}, {"topics", json::array()}};
		for (int i = 0; i < 65; ++i) {
			many["topics"].push_back("t" + std::to_string(i));
		}
		TEST_ASSERT(!ws::ParseClientMessage(many.dump(), error));
		TEST_ASSERT(!ws::ParseClientMessage(std::string(ws::kMaxMessageBytes + 1, ' '), error));

		TEST_ASSERT_EQUALS(uint64_t(17), *ws::JobTopicId("jobs/17"));
		TEST_ASSERT(!ws::JobTopicId("jobs/"));
		TEST_ASSERT(!ws::JobTopicId("jobs/017"));
		TEST_ASSERT(!ws::JobTopicId("jobs/1x"));
		TEST_ASSERT(!ws::JobTopicId("job/1"));

		const auto e = json::parse(ws::EventText("world", json{{"connected", true}}));
		TEST_ASSERT_EQUALS(std::string("event"), e["type"].get<std::string>());
		TEST_ASSERT_EQUALS(std::string("world"), e["topic"].get<std::string>());
		TEST_ASSERT(e["data"]["connected"].get<bool>());
	}

	void TopicTest()
	{
		namespace ws = hs::control::ws;
		hs::control::Jobs jobs;
		const auto        owner = CallerOf(1, Role::Owner, "s1");
		const auto        dev   = CallerOf(2, Role::ContentDeveloper, "s2");
		const auto        gm    = CallerOf(3, Role::Gm, "s3");
		const auto        ro    = CallerOf(4, Role::ReadOnly, "s4");
		for (const auto& c : {owner, dev, gm, ro}) {
			TEST_ASSERT_EQUALS(std::string(), ws::TopicRefusal("world", c, &jobs));
			TEST_ASSERT_EQUALS(std::string(), ws::TopicRefusal("content.version", c, &jobs));
			TEST_ASSERT_EQUALS(std::string(), ws::TopicRefusal("changesets", c, &jobs));
		}
		// audit: audit.read (owner, admin, gm)
		TEST_ASSERT_EQUALS(std::string(), ws::TopicRefusal("audit", owner, &jobs));
		TEST_ASSERT_EQUALS(std::string(), ws::TopicRefusal("audit", gm, &jobs));
		TEST_ASSERT(!ws::TopicRefusal("audit", dev, &jobs).empty());
		TEST_ASSERT(!ws::TopicRefusal("audit", ro, &jobs).empty());
		TEST_ASSERT_EQUALS(std::string("unknown topic"), ws::TopicRefusal("logs", owner, &jobs));
		const std::string live = "live/positions/zonehost-a/qeynos/0";
		const auto key = ws::ParseLivePositionsTopic(live);
		const std::set<std::string> allowed_hosts{"zonehost-a"};
		TEST_ASSERT(key.has_value());
		TEST_ASSERT_EQUALS(key->host, std::string("zonehost-a"));
		TEST_ASSERT_EQUALS(key->zone, std::string("qeynos"));
		TEST_ASSERT_EQUALS(key->instance_id, 0u);
		TEST_ASSERT(!ws::ParseLivePositionsTopic("live/positions/zonehost-a/qeynos/00"));
		TEST_ASSERT(!ws::ParseLivePositionsTopic("live/positions/zonehost-a/qeynos/01"));
		TEST_ASSERT(ws::ParseLivePositionsTopic("live/positions/zonehost-a/qeynos/10").has_value());
		TEST_ASSERT_EQUALS(std::string("live-position host is not configured"), ws::TopicRefusal(live, gm, &jobs));
		TEST_ASSERT_EQUALS(std::string(), ws::TopicRefusal(live, gm, &jobs, &allowed_hosts));
		TEST_ASSERT_EQUALS(std::string(), ws::TopicRefusal(live, owner, &jobs, &allowed_hosts));
		TEST_ASSERT_EQUALS(std::string("needs live.positions.read"), ws::TopicRefusal(live, dev, &jobs, &allowed_hosts));
		const std::string play = "live/play/zonehost-a/qeynos/66666666-6666-4666-8666-666666666666";
		const auto play_key = ws::ParseLivePlayTopic(play);
		TEST_ASSERT(play_key.has_value());
		TEST_ASSERT_EQUALS(play_key->zone, std::string("qeynos"));
		TEST_ASSERT_EQUALS(play_key->token, std::string("66666666-6666-4666-8666-666666666666"));
		TEST_ASSERT(ws::HasMatchingLivePositionTopic({live}, *play_key));
		TEST_ASSERT(!ws::HasMatchingLivePositionTopic({"live/positions/zonehost-a/qeynos/3"}, *play_key));
		TEST_ASSERT(!ws::ParseLivePlayTopic("live/play/zonehost-a/qeynos/00000000-0000-0000-0000-000000000000"));
		TEST_ASSERT_EQUALS(std::string(), ws::TopicRefusal(play, owner, &jobs, &allowed_hosts));
		TEST_ASSERT_EQUALS(std::string("needs live.positions.read and cluster.manage"),
		                   ws::TopicRefusal(play, gm, &jobs, &allowed_hosts));
		TEST_ASSERT_EQUALS(std::string("needs live.positions.read and cluster.manage"),
		                   ws::TopicRefusal(play, dev, &jobs, &allowed_hosts));
		std::string message_error;
		TEST_ASSERT(ws::ParseClientMessage(std::string("{\"type\":\"subscribe\",\"topics\":[\"") + play + "\"]}",
		                                   message_error).has_value());
		TEST_ASSERT_EQUALS(std::string("live-position host is not configured"),
		                   ws::TopicRefusal("live/positions/zonehost-a-extra/qeynos/0", gm, &jobs, &allowed_hosts));
		TEST_ASSERT_EQUALS(std::string("live-position host is not configured"),
		                   ws::TopicRefusal("live/positions/Zonehost-a/qeynos/0", gm, &jobs, &allowed_hosts));
		TEST_ASSERT_EQUALS(std::string("unknown topic"), ws::TopicRefusal("live/positions/zonehost-a/qeynos/x", owner, &jobs));
		TEST_ASSERT(ws::HasNewLivePositionsSubscriber({11}, {22})); // A leaves and B joins between polls.
		TEST_ASSERT(!ws::HasNewLivePositionsSubscriber({11}, {11}));
		TEST_ASSERT(ws::HasNewLivePositionsSubscriber({11}, {11, 22}));
		// deploy/<id> (slice D5-6a): deploy.read, which every role has (step5-plan.md 1.10)
		for (const auto& c : {owner, dev, gm, ro}) {
			TEST_ASSERT_EQUALS(std::string(), ws::TopicRefusal("deploy/12", c, &jobs));
		}
		auto no_deploy  = ro;
		no_deploy.perms &= ~static_cast<hs::control::auth::Permissions>(hs::control::auth::kDeployRead);
		TEST_ASSERT_EQUALS(std::string("needs deploy.read"), ws::TopicRefusal("deploy/12", no_deploy, &jobs));
		TEST_ASSERT_EQUALS(std::string("unknown topic"), ws::TopicRefusal("deploy/", owner, &jobs));
		TEST_ASSERT_EQUALS(std::string("unknown topic"), ws::TopicRefusal("deploy/1x", owner, &jobs));
		// cluster (slice H5-7): cluster.read
		TEST_ASSERT_EQUALS(std::string(), ws::TopicRefusal("cluster", owner, &jobs));
		auto no_cluster  = owner;
		no_cluster.perms &= ~static_cast<hs::control::auth::Permissions>(hs::control::auth::kClusterRead);
		TEST_ASSERT_EQUALS(std::string("needs cluster.read"), ws::TopicRefusal("cluster", no_cluster, &jobs));
		// jobs: the owner of the job, or audit.read; someone else's job is not shown
		const auto mine = jobs.Create("quests.test", dev.admin_id, dev.name, json::object());
		const auto t    = "jobs/" + std::to_string(mine);
		TEST_ASSERT_EQUALS(std::string(), ws::TopicRefusal(t, dev, &jobs));
		TEST_ASSERT_EQUALS(std::string(), ws::TopicRefusal(t, gm, &jobs));
		TEST_ASSERT_EQUALS(std::string("no such job"), ws::TopicRefusal(t, ro, &jobs));
		TEST_ASSERT_EQUALS(std::string("no such job"), ws::TopicRefusal("jobs/999", owner, &jobs));
		TEST_ASSERT_EQUALS(std::string("no such job"), ws::TopicRefusal(t, dev, nullptr));
	}


	void JobStreamTest()
	{
		namespace ws = hs::control::ws;
		hs::control::Jobs jobs;
		const auto        id = jobs.Create("quests.test", 1, "boss", json::object());
		ws::JobCursor     c;
		c.job = id;

		auto e = ws::NextJobEvent(jobs, c);
		TEST_ASSERT(e.has_value()); // the first event says the state
		TEST_ASSERT_EQUALS(std::string("queued"), (*e)["state"].get<std::string>());
		TEST_ASSERT(!(*e)["finished"].get<bool>());
		TEST_ASSERT(!ws::NextJobEvent(jobs, c)); // nothing new

		jobs.Start(id);
		jobs.Append(id, "line one\n");
		e = ws::NextJobEvent(jobs, c);
		TEST_ASSERT_EQUALS(std::string("running"), (*e)["state"].get<std::string>());
		TEST_ASSERT_EQUALS(std::string("line one\n"), (*e)["output"].get<std::string>());
		TEST_ASSERT_EQUALS(size_t(0), (*e)["offset"].get<size_t>());
		TEST_ASSERT_EQUALS(size_t(9), (*e)["next"].get<size_t>());
		TEST_ASSERT(!e->contains("result"));

		// output and the end together: the output first, in pieces; finished only once all of it was sent
		jobs.Append(id, "0123456789");
		jobs.Finish(id, hs::control::JobState::Passed, json{{"passed", true}});
		e = ws::NextJobEvent(jobs, c, 4);
		TEST_ASSERT_EQUALS(std::string("0123"), (*e)["output"].get<std::string>());
		TEST_ASSERT_EQUALS(size_t(9), (*e)["offset"].get<size_t>());
		TEST_ASSERT(!(*e)["finished"].get<bool>());
		TEST_ASSERT_EQUALS(std::string("running"), (*e)["state"].get<std::string>());
		e = ws::NextJobEvent(jobs, c, 4);
		TEST_ASSERT_EQUALS(std::string("4567"), (*e)["output"].get<std::string>());
		e = ws::NextJobEvent(jobs, c, 4);
		TEST_ASSERT_EQUALS(std::string("89"), (*e)["output"].get<std::string>());
		TEST_ASSERT((*e)["finished"].get<bool>());
		TEST_ASSERT_EQUALS(std::string("passed"), (*e)["state"].get<std::string>());
		TEST_ASSERT_EQUALS(size_t(19), (*e)["next"].get<size_t>());
		TEST_ASSERT((*e)["result"]["passed"].get<bool>());
		TEST_ASSERT(c.done);
		TEST_ASSERT(!ws::NextJobEvent(jobs, c)); // nothing after the end

		// a job that is gone (pruned, or never there) ends the stream
		ws::JobCursor lost;
		lost.job = 4242;
		e        = ws::NextJobEvent(jobs, lost);
		TEST_ASSERT_EQUALS(std::string("gone"), (*e)["state"].get<std::string>());
		TEST_ASSERT((*e)["finished"].get<bool>());
		TEST_ASSERT(lost.done);
	}

	void JobStreamOffsetTest()
	{
		namespace ws = hs::control::ws;
		hs::control::Jobs jobs;
		const auto        id = jobs.Create("quests.test", 1, "boss", json::object());
		jobs.Start(id);
		jobs.Append(id, "abcdefghij");
		// a client that reconnects after reading 6 bytes asks for the rest only
		ws::JobCursor c;
		c.job    = id;
		c.offset = 6;
		auto e   = ws::NextJobEvent(jobs, c);
		TEST_ASSERT_EQUALS(std::string("ghij"), (*e)["output"].get<std::string>());
		TEST_ASSERT_EQUALS(size_t(6), (*e)["offset"].get<size_t>());
		TEST_ASSERT_EQUALS(size_t(10), (*e)["next"].get<size_t>());
		// an offset past the end starts at the end
		ws::JobCursor past;
		past.job    = id;
		past.offset = 500;
		e           = ws::NextJobEvent(jobs, past);
		TEST_ASSERT_EQUALS(std::string(""), (*e)["output"].get<std::string>());
		TEST_ASSERT_EQUALS(size_t(10), (*e)["offset"].get<size_t>());
		TEST_ASSERT_EQUALS(size_t(10), past.offset);
		// a finished job read from the end: one finished event with the result
		jobs.Finish(id, hs::control::JobState::Failed, json{{"passed", false}});
		ws::JobCursor late;
		late.job    = id;
		late.offset = 10;
		e           = ws::NextJobEvent(jobs, late);
		TEST_ASSERT((*e)["finished"].get<bool>());
		TEST_ASSERT_EQUALS(std::string("failed"), (*e)["state"].get<std::string>());
		TEST_ASSERT(!(*e)["result"]["passed"].get<bool>());
	}

	// Offsets are bytes; a piece is never cut through a character, nor is a character still being written sent.
	void JobStreamUtf8Test()
	{
		namespace ws = hs::control::ws;
		using hs::control::Utf8Cut;
		const std::string cafe = "Caf\xC3\xA9";       // 5 bytes, 4 characters
		const std::string euro = "\xE2\x82\xAC";      // 3 bytes
		const std::string clef = "\xF0\x9D\x84\x9E"; // 4 bytes
		TEST_ASSERT_EQUALS(size_t(5), Utf8Cut(cafe, 5));
		TEST_ASSERT_EQUALS(size_t(3), Utf8Cut(cafe, 4)); // inside the e-acute
		TEST_ASSERT_EQUALS(size_t(0), Utf8Cut(euro, 1));
		TEST_ASSERT_EQUALS(size_t(0), Utf8Cut(euro, 2));
		TEST_ASSERT_EQUALS(size_t(3), Utf8Cut(euro, 3));
		TEST_ASSERT_EQUALS(size_t(0), Utf8Cut(clef, 3));
		TEST_ASSERT_EQUALS(size_t(4), Utf8Cut(clef, 4));
		TEST_ASSERT_EQUALS(size_t(2), Utf8Cut("ab", 9));
		TEST_ASSERT_EQUALS(size_t(2), Utf8Cut("\x80\x80", 2)); // not UTF-8: left alone

		hs::control::Jobs jobs;
		const auto        id = jobs.Create("quests.test", 1, "boss", json::object());
		jobs.Start(id);
		jobs.Append(id, cafe + "\n" + euro + euro);
		// pieces of 5 bytes: "Caf" + e-acute (5), "\n" + euro (4: the next euro would be cut), euro (3), then done
		ws::JobCursor c;
		c.job = id;
		std::string got;
		std::vector<size_t> sizes;
		for (int i = 0; i < 6; ++i) {
			auto e = ws::NextJobEvent(jobs, c, 5);
			if (!e) {
				break;
			}
			TEST_ASSERT_EQUALS(got.size(), (*e)["offset"].get<size_t>());
			got += (*e)["output"].get<std::string>();
			sizes.push_back((*e)["output"].get<std::string>().size());
			TEST_ASSERT_EQUALS(got.size(), (*e)["next"].get<size_t>());
			// every piece is whole UTF-8: it goes through JSON unchanged
			TEST_ASSERT_EQUALS(std::string::npos, ws::EventText("jobs/1", *e).find("\xEF\xBF\xBD"));
		}
		TEST_ASSERT_EQUALS(cafe + "\n" + euro + euro, got);
		TEST_ASSERT_EQUALS(size_t(3), sizes.size());
		TEST_ASSERT_EQUALS(size_t(5), sizes[0]);
		TEST_ASSERT_EQUALS(size_t(4), sizes[1]);
		TEST_ASSERT_EQUALS(size_t(3), sizes[2]);

		// a character split across two Appends is held back until it is whole
		jobs.Append(id, "\xE2\x82");
		TEST_ASSERT_EQUALS(size_t(12), jobs.Get(id)->next);
		TEST_ASSERT(!ws::NextJobEvent(jobs, c, 5));
		jobs.Append(id, "\xAC");
		TEST_ASSERT_EQUALS(size_t(15), jobs.Get(id)->next);
		auto e = ws::NextJobEvent(jobs, c, 5);
		TEST_ASSERT_EQUALS(euro, (*e)["output"].get<std::string>());
		TEST_ASSERT_EQUALS(size_t(12), (*e)["offset"].get<size_t>());

		// the output limit keeps whole characters only
		hs::control::Jobs small(4);
		const auto        s = small.Create("quests.test", 1, "boss", json::object());
		small.Start(s);
		small.Append(s, "a" + clef);
		const auto v = small.Get(s);
		TEST_ASSERT(v->truncated);
		TEST_ASSERT_EQUALS(std::string("a"), v->output);
	}

	void HubTest()
	{
		namespace ws = hs::control::ws;
		hs::control::Jobs jobs;
		ws::Hub           hub(&jobs);
		hub.SetLivePositionHosts({"zonehost-a"});
		Sock              a, b;
		const auto        ida = Join(hub, a, CallerOf(1, Role::Owner, "s1"));
		const auto        idb = Join(hub, b, CallerOf(2, Role::ContentDeveloper, "s2"));
		TEST_ASSERT(ida != 0 && idb != 0 && ida != idb);
		TEST_ASSERT_EQUALS(size_t(2), hub.Count());

		hub.OnText(ida, R"({"type":"subscribe","topics":["world","audit"]})");
		TEST_ASSERT_EQUALS(std::string("subscribed"), a.got.back()["type"].get<std::string>());
		TEST_ASSERT_EQUALS(size_t(2), a.got.back()["topics"].size());
		hub.OnText(idb, R"({"type":"subscribe","topics":["changesets","audit","nonsense"]})");
		TEST_ASSERT_EQUALS(size_t(1), b.got.back()["topics"].size());
		TEST_ASSERT_EQUALS(size_t(2), b.got.back()["refused"].size());
		TEST_ASSERT(hub.HasSubscribers("audit"));
		TEST_ASSERT(!hub.HasSubscribers("content.version"));
		hub.OnText(ida, R"({"type":"subscribe","topics":["live/positions/zonehost-a/qeynos/0","live/positions/zonehost-b/qeynos/0"]})");
		TEST_ASSERT(hub.HasSubscribers("live/positions/zonehost-a/qeynos/0"));
		TEST_ASSERT(!hub.HasSubscribers("live/positions/zonehost-b/qeynos/0"));
		TEST_ASSERT_EQUALS(size_t(1), a.got.back()["topics"].size());
		TEST_ASSERT_EQUALS(std::string("live-position host is not configured"), a.got.back()["refused"][0]["why"]);
		const std::string play = "live/play/zonehost-a/qeynos/66666666-6666-4666-8666-666666666666";
		hub.OnText(ida, std::string("{\"type\":\"subscribe\",\"topics\":[\"") + play + "\"]}");
		TEST_ASSERT(hub.HasSubscribers(play));
		auto no_manage = CallerOf(1, Role::Owner, "s1");
		no_manage.perms &= ~static_cast<hs::control::auth::Permissions>(hs::control::auth::kClusterManage);
		hub.UpdateCaller(ida, no_manage);
		TEST_ASSERT(!hub.HasSubscribers(play));
		hub.UpdateCaller(ida, CallerOf(1, Role::Owner, "s1"));
		hub.OnText(ida, std::string("{\"type\":\"subscribe\",\"topics\":[\"") + play + "\"]}");
		hub.DropLivePlayTopics(ida);
		TEST_ASSERT(!hub.HasSubscribers(play));
		TEST_ASSERT(hub.HasSubscribers("live/positions/zonehost-a/qeynos/0"));

		a.got.clear();
		b.got.clear();
		hub.Publish("world", json{{"connected", false}});
		hub.Publish("changesets", json{{"id", 4}, {"action", "submit"}});
		TEST_ASSERT_EQUALS(size_t(1), a.got.size());
		TEST_ASSERT_EQUALS(std::string("world"), a.got[0]["topic"].get<std::string>());
		TEST_ASSERT_EQUALS(size_t(1), b.got.size());
		TEST_ASSERT_EQUALS(4, b.got[0]["data"]["id"].get<int>());

		// ping, errors, unsubscribe
		hub.OnText(ida, R"({"type":"ping"})");
		TEST_ASSERT_EQUALS(std::string("pong"), a.got.back()["type"].get<std::string>());
		hub.OnText(ida, "garbage");
		TEST_ASSERT_EQUALS(std::string("error"), a.got.back()["type"].get<std::string>());
		hub.OnText(ida, R"({"type":"unsubscribe","topics":["world"]})");
		a.got.clear();
		hub.Publish("world", json{{"connected", true}});
		TEST_ASSERT(a.got.empty());
		TEST_ASSERT_EQUALS(size_t(2), hub.TopicsOf(ida).size());

		// a message over the limit closes the socket
		hub.OnText(idb, std::string(ws::kMaxMessageBytes + 1, 'x'));
		TEST_ASSERT_EQUALS(ws::kClosePolicy, b.closed);
		TEST_ASSERT_EQUALS(size_t(1), hub.Count());
		hub.Remove(ida);
		TEST_ASSERT_EQUALS(size_t(0), hub.Count());
		hub.OnText(ida, R"({"type":"ping"})"); // gone: ignored
	}

	void HubJobsTest()
	{
		namespace ws = hs::control::ws;
		hs::control::Jobs jobs;
		ws::Hub           hub(&jobs);
		Sock              dev, other, gm;
		const auto        id_dev   = Join(hub, dev, CallerOf(2, Role::ContentDeveloper, "s2"));
		const auto        id_other = Join(hub, other, CallerOf(5, Role::ContentDeveloper, "s5"));
		const auto        id_gm    = Join(hub, gm, CallerOf(3, Role::Gm, "s3"));
		const auto        job      = jobs.Create("quests.test", 2, "admin2", json::object());
		const auto        topic    = "jobs/" + std::to_string(job);
		jobs.Start(job);
		jobs.Append(job, "first\n");

		hub.OnText(id_dev, json{{"type", "subscribe"}, {"topics", {topic}}}.dump());
		hub.OnText(id_other, json{{"type", "subscribe"}, {"topics", {topic}}}.dump());
		TEST_ASSERT_EQUALS(std::string("no such job"), other.got.back()["refused"][0]["why"].get<std::string>());
		// the gm reads every job (audit.read) and resumes from byte 3
		hub.OnText(id_gm, json{{"type", "subscribe"}, {"topics", {topic}}, {"from", {{topic, 3}}}}.dump());
		TEST_ASSERT_EQUALS(size_t(1), gm.got.back()["topics"].size());

		dev.got.clear();
		gm.got.clear();
		hub.PumpJobs();
		TEST_ASSERT_EQUALS(size_t(1), dev.got.size());
		TEST_ASSERT_EQUALS(std::string("first\n"), dev.got[0]["data"]["output"].get<std::string>());
		TEST_ASSERT_EQUALS(std::string("st\n"), gm.got[0]["data"]["output"].get<std::string>());
		hub.PumpJobs();
		TEST_ASSERT_EQUALS(size_t(1), dev.got.size()); // nothing new: nothing sent

		jobs.Append(job, "second\n");
		jobs.Finish(job, hs::control::JobState::Passed, json{{"passed", true}});
		hub.PumpJobs();
		TEST_ASSERT_EQUALS(size_t(2), dev.got.size());
		TEST_ASSERT_EQUALS(std::string("second\n"), dev.got[1]["data"]["output"].get<std::string>());
		TEST_ASSERT(dev.got[1]["data"]["finished"].get<bool>());
		// the stream is over: the topic is dropped
		TEST_ASSERT(hub.TopicsOf(id_dev).empty());
		hub.PumpJobs();
		TEST_ASSERT_EQUALS(size_t(2), dev.got.size());
	}

	void HubCloseTest()
	{
		namespace ws = hs::control::ws;
		ws::Hub    hub(nullptr);
		Sock       a1, a2, b;
		const auto owner = CallerOf(1, Role::Owner, "sess-a");
		const auto id1   = Join(hub, a1, owner);
		const auto id2   = Join(hub, a2, owner); // a second tab of the same session
		const auto idb   = Join(hub, b, CallerOf(2, Role::Admin, "sess-b"));
		(void) id1;
		(void) id2;
		// logout closes every socket of that session, and only those
		hub.CloseKey(owner.Key(), ws::kCloseSessionEnded, "logged out");
		TEST_ASSERT_EQUALS(ws::kCloseSessionEnded, a1.closed);
		TEST_ASSERT_EQUALS(ws::kCloseSessionEnded, a2.closed);
		TEST_ASSERT_EQUALS(uint16_t(0), b.closed);
		TEST_ASSERT_EQUALS(size_t(1), hub.Count());

		// the re-check: a demotion drops the topics the caller lost; an ended session closes
		hub.OnText(idb, R"({"type":"subscribe","topics":["audit","world"]})");
		hub.UpdateCaller(idb, CallerOf(2, Role::ContentDeveloper, "sess-b"));
		TEST_ASSERT_EQUALS(std::string("unsubscribed"), b.got.back()["type"].get<std::string>());
		TEST_ASSERT_EQUALS(std::string("audit"), b.got.back()["topics"][0].get<std::string>());
		TEST_ASSERT_EQUALS(size_t(1), hub.TopicsOf(idb).size());
		hub.UpdateCaller(idb, std::nullopt);
		TEST_ASSERT_EQUALS(ws::kCloseSessionEnded, b.closed);
		TEST_ASSERT_EQUALS(size_t(0), hub.Count());
	}

	void RetireLivePlayTopicTest()
	{
		namespace ws = hs::control::ws;
		ws::Hub hub;
		hub.SetLivePositionHosts({"zonehost-a"});
		Sock first, second;
		auto c = CallerOf(70, Role::Owner, "retire-play");
		const auto topic = std::string("live/play/zonehost-a/qeynos/66666666-6666-4666-8666-666666666666");
		const auto first_id = Join(hub, first, c);
		const auto second_id = Join(hub, second, c);
		hub.OnText(first_id, json{{"type", "subscribe"}, {"topics", json::array({topic, "world"})}}.dump());
		hub.OnText(second_id, json{{"type", "subscribe"}, {"topics", json::array({topic})}}.dump());
		first.got.clear();
		second.got.clear();
		TEST_ASSERT(hub.HasSubscribers(topic));
		hub.RetireLivePlayTopic(topic);
		TEST_ASSERT(!hub.HasSubscribers(topic));
		TEST_ASSERT(hub.TopicsOf(first_id).count("world"));
		TEST_ASSERT(!hub.TopicsOf(first_id).count(topic));
		TEST_ASSERT_EQUALS(size_t(1), first.got.size());
		TEST_ASSERT_EQUALS(size_t(1), second.got.size());
		for (const auto* sock : {&first, &second}) {
			TEST_ASSERT_EQUALS(std::string("event"), sock->got[0]["type"].get<std::string>());
			TEST_ASSERT_EQUALS(topic, sock->got[0]["topic"].get<std::string>());
			TEST_ASSERT_EQUALS(std::string("stale"), sock->got[0]["data"]["status"].get<std::string>());
		}
		first.got.clear();
		hub.RetireLivePlayTopic("live/play/zonehost-a/qeynos/not-a-token");
		TEST_ASSERT(first.got.empty());
		TEST_ASSERT(hub.TopicsOf(first_id).count("world"));
	}

	// --- Through the HTTP server, as a browser does it ---

	struct FakeHandler : hs::control::http::WebSocketHandler {
		Peer                     peer;
		uint64_t                 next = 7;
		bool                     refuse = false;
		std::vector<std::string> texts;
		std::vector<uint64_t>    closed;
		std::string              ticket;
		uint64_t Accept(const hs::control::http::Request& r, Peer p, int& status, std::string& code) override
		{
			ticket = r.QueryParam("ticket").value_or("");
			if (refuse) {
				status = 401;
				code   = "not_logged_in";
				return 0;
			}
			peer = std::move(p);
			return next;
		}
		void OnText(uint64_t, const std::string& t) override { texts.push_back(t); }
		void OnClosed(uint64_t id) override { closed.push_back(id); }
	};

	struct Wire {
		std::string out;
		bool        closed = false;
		std::shared_ptr<hs::control::http::HttpServer::Stream> stream;
	};

	static std::string Upgrade(const std::string& target, const std::string& extra = "")
	{
		return "GET " + target + " HTTP/1.1\r\nHost: localhost:3005\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
		       "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n" + extra + "\r\n";
	}

	// A client's text frame: masked, as RFC 6455 requires of clients.
	static std::string ClientFrame(const std::string& text)
	{
		std::string f;
		f += static_cast<char>(0x81);
		f += static_cast<char>(0x80 | text.size()); // under 126 bytes here
		const unsigned char mask[4] = {0x11, 0x22, 0x33, 0x44};
		for (unsigned char m : mask) {
			f += static_cast<char>(m);
		}
		for (size_t i = 0; i < text.size(); ++i) {
			f += static_cast<char>(text[i] ^ mask[i % 4]);
		}
		return f;
	}

	void UpgradeTest()
	{
		using namespace hs::control::http;
		Router      router;
		StaticFiles statics;
		HttpServer  server(router, statics);
		server.SetAccessLog(nullptr);
		auto open = [&server](Wire& w) {
			w.stream = server.Open(
				"127.0.0.1", [&w](const char* d, size_t n) { w.out.append(d, n); }, [&w] { w.closed = true; }
			);
		};

		// no handler: refused
		Wire none;
		open(none);
		auto up = Upgrade("/api/v1/ws?ticket=abc");
		none.stream->Feed(up.data(), up.size());
		TEST_ASSERT(none.out.rfind("HTTP/1.1 404", 0) == 0);

		FakeHandler handler;
		server.SetWebSocketHandler(&handler);

		// another origin (Spire on 3004 through the same tunnel) is refused before the handler sees it
		Wire cross;
		open(cross);
		up = Upgrade("/api/v1/ws?ticket=abc", "Origin: http://localhost:3004\r\n");
		cross.stream->Feed(up.data(), up.size());
		TEST_ASSERT(cross.out.rfind("HTTP/1.1 403", 0) == 0);
		TEST_ASSERT(cross.out.find("origin_refused") != std::string::npos);
		TEST_ASSERT(handler.ticket.empty());

		// another path
		Wire other;
		open(other);
		up = Upgrade("/api/v1/health");
		other.stream->Feed(up.data(), up.size());
		TEST_ASSERT(other.out.rfind("HTTP/1.1 404", 0) == 0);

		// the handler refuses (no or a bad ticket)
		handler.refuse = true;
		Wire bad;
		open(bad);
		up = Upgrade("/api/v1/ws?ticket=nope");
		bad.stream->Feed(up.data(), up.size());
		TEST_ASSERT(bad.out.rfind("HTTP/1.1 401", 0) == 0);
		TEST_ASSERT(bad.out.find("not_logged_in") != std::string::npos);
		TEST_ASSERT_EQUALS(std::string("nope"), handler.ticket);
		TEST_ASSERT(handler.closed.empty()); // never accepted: no close reported

		// accepted: 101, messages both ways, the connection stays (no request time limit)
		handler.refuse = false;
		Wire ok;
		open(ok);
		up = Upgrade("/api/v1/ws?ticket=good", "Origin: http://localhost:3005\r\n");
		ok.stream->Feed(up.data(), up.size());
		TEST_ASSERT(ok.out.rfind("HTTP/1.1 101", 0) == 0);
		TEST_ASSERT(!ok.closed);
		TEST_ASSERT(ok.stream->Persistent());
		const auto frame = ClientFrame(R"({"type":"ping"})");
		ok.stream->Feed(frame.data(), frame.size());
		TEST_ASSERT_EQUALS(size_t(1), handler.texts.size());
		TEST_ASSERT_EQUALS(std::string(R"({"type":"ping"})"), handler.texts[0]);
		ok.out.clear();
		handler.peer.send(R"({"type":"pong"})");
		TEST_ASSERT(ok.out.size() >= 2);
		TEST_ASSERT_EQUALS(0x81, static_cast<unsigned char>(ok.out[0]));                // a text frame, final
		TEST_ASSERT_EQUALS(size_t(15), static_cast<size_t>(static_cast<unsigned char>(ok.out[1]))); // unmasked
		TEST_ASSERT_EQUALS(std::string(R"({"type":"pong"})"), ok.out.substr(2));
		// the peer goes away: the handler hears it once
		ok.stream->PeerClosed();
		ok.stream->PeerClosed();
		TEST_ASSERT_EQUALS(size_t(1), handler.closed.size());
		TEST_ASSERT_EQUALS(uint64_t(7), handler.closed[0]);
	}

	void GateTest()
	{
		namespace ctl = hs::control;
		ctl::Workers            workers(0, ctl::DbSettings{});
		ctl::LoopQueue          loop;
		ctl::auth::SecretKey    key{};
		ctl::auth::AuthService  auth(key);
		ctl::auth::PasswordPool passwords(0, 0);
		ctl::api::Services      services{workers, loop, auth, passwords};
		ctl::Jobs               jobs;
		ctl::ws::Hub            hub(&jobs);
		hub.SetLivePositionHosts({"zonehost-a"});
		services.hub = &hub;
		services.hub_alive = std::make_shared<std::atomic_bool>(true);
		ctl::api::WebSocketGate gate(services, hub);
		std::vector<std::string> sent;

		auto try_ticket = [&](const std::string& ticket, int& status, std::string& code) {
			ctl::http::Request r;
			r.query = "ticket=" + ticket;
			ctl::http::WebSocketHandler::Peer peer;
			peer.send = [&](const std::string& text) { sent.push_back(text); };
			return gate.Accept(r, std::move(peer), status, code);
		};
		int         status = 0;
		std::string code;
		TEST_ASSERT_EQUALS(uint64_t(0), try_ticket("made-up", status, code));
		TEST_ASSERT_EQUALS(401, status);

		const auto caller = CallerOf(1, Role::Owner, "sess");
		const auto ticket = auth.IssueWsTicket(caller);
		const auto id     = try_ticket(ticket, status, code);
		TEST_ASSERT(id != 0);
		TEST_ASSERT_EQUALS(size_t(1), hub.Count());
		TEST_ASSERT_EQUALS(caller.Key(), hub.Callers()[0].second.Key());
		// a ticket is used once
		status = 0;
		TEST_ASSERT_EQUALS(uint64_t(0), try_ticket(ticket, status, code));
		TEST_ASSERT_EQUALS(401, status);
		// a session that must change its password first gets no socket
		auto pending                 = CallerOf(2, Role::Admin, "sess2");
		pending.must_change_password = true;
		TEST_ASSERT_EQUALS(uint64_t(0), try_ticket(auth.IssueWsTicket(pending), status, code));
		TEST_ASSERT_EQUALS(403, status);

		gate.OnText(id, R"({"type":"subscribe","topics":["world"]})");
		TEST_ASSERT_EQUALS(size_t(1), hub.TopicsOf(id).size());
		const auto subscribed_events = sent.size();
		std::thread publisher([&] { ctl::api::PublishEvent(services, "world", json{{"connected", true}}); });
		publisher.join();
		TEST_ASSERT_EQUALS(subscribed_events, sent.size()); // publication is queued for the loop, not run on the caller
		uv_run(EQ::EventLoop::Get().Handle(), UV_RUN_NOWAIT);
		TEST_ASSERT_EQUALS(subscribed_events + 1, sent.size());
		TEST_ASSERT(sent.back().find("\"connected\":true") != std::string::npos);
		gate.OnClosed(id);
		TEST_ASSERT_EQUALS(size_t(0), hub.Count());
	}
};
