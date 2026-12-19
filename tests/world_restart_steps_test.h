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

// world_restart_steps_test (docs/server/hot-patch-ops.md 8.2 and 15, slice D5-5): the planned world handover's
// steps against a fake Env (a fake clock and timers, scripted hs_holders rows, node and world answers): their order,
// each wait's timeout, the standby start (an entry of hs-node's table, or a release's world-<sha7> with the other
// standbys stopped first), world's refusal, an unanswered handover, the 5 s target, the UCS and login restarts. Also
// the options, the holder id of a second world entry, and the handover mark that keeps the content version (R-W3).

#include "hs-control/world_restart.h"

#include "common/hs_world_handover.h"
#include "common/hs_world_leader.h"

#include "cppunit/cpptest.h"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

class WorldRestartStepsTest : public Test::Suite {
public:
	WorldRestartStepsTest()
	{
		TEST_ADD(WorldRestartStepsTest::ReadyStandbyTest);
		TEST_ADD(WorldRestartStepsTest::StartsStandbyEntryTest);
		TEST_ADD(WorldRestartStepsTest::NothingToStartTest);
		TEST_ADD(WorldRestartStepsTest::NamedStandbyTest);
		TEST_ADD(WorldRestartStepsTest::OtherBuildTest);
		TEST_ADD(WorldRestartStepsTest::StandbyTimeoutTest);
		TEST_ADD(WorldRestartStepsTest::WorldRefusesTest);
		TEST_ADD(WorldRestartStepsTest::LeaderTimeoutTest);
		TEST_ADD(WorldRestartStepsTest::UnansweredHandoverTest);
		TEST_ADD(WorldRestartStepsTest::SlowTakeoverTest);
		TEST_ADD(WorldRestartStepsTest::ServingTimeoutTest);
		TEST_ADD(WorldRestartStepsTest::ReleaseTest);
		TEST_ADD(WorldRestartStepsTest::ReleaseWrongLeaderTest);
		TEST_ADD(WorldRestartStepsTest::RestartsTest);
		TEST_ADD(WorldRestartStepsTest::ReadFailuresTest);
		TEST_ADD(WorldRestartStepsTest::OptionsTest);
		TEST_ADD(WorldRestartStepsTest::HelpersTest);
		TEST_ADD(WorldRestartStepsTest::HolderIdTest);
		TEST_ADD(WorldRestartStepsTest::HandoverMarkTest);
	}

private:
	using json     = nlohmann::json;
	using WorldRow = hs::control::world_restart::WorldRow;
	using Env      = hs::control::world_restart::Env;

	// A cluster on one node "hst": world rows that the handover moves, hs-node's table, hs-control's link to world.
	struct Fake : Env {
		uint64_t now = 100000;
		std::multimap<uint64_t, std::function<void()>> timers;
		std::vector<std::string> calls;

		// the world rows; a process row appears `ready_after` ms after its start
		struct World {
			std::string holder;
			std::string entry;
			int         pid  = 0;
			int         role = 2;
			bool        running = true;
			uint64_t    started = 0;
			uint64_t    ready_after = 0;
			std::string build = "R";
		};
		std::vector<World> worlds;
		json               extra_procs = json::array(); // ucs, login, ...
		bool               read_fails  = false;

		// the handover: world answers after reply_ms (or never), the lock goes to `next` takeover_ms after the send
		std::optional<json> handover_reply = json{{"result", "done"}, {"hosts", 2}};
		bool                handover_ok    = true;
		uint64_t            reply_ms       = 300;
		uint64_t            takeover_ms    = 1200;   // a standby leads this long after the send (0: never)
		std::string         next;                    // the holder that takes the lead ("": the first standby running)
		uint64_t            link_down_ms   = 400;    // hs-control's world link drops, then is up again at link_up_ms
		uint64_t            link_up_ms     = 3000;   // 0: never
		uint64_t            t_handover     = 0;
		bool                connected      = true;
		std::map<std::string, bool> node_ok;          // "<op> <name>" -> answer ok (default true)
		int                 next_pid       = 300;
		// hs-node restarts the old leader's entry this long after the send (0: never), on `restart_build`
		uint64_t            restart_leader_ms = 0;
		std::string         restart_build     = "R";

		uint64_t NowMs() override { return now; }
		void     After(uint64_t ms, std::function<void()> fn) override { timers.emplace(now + ms, std::move(fn)); }
		void     Note(const std::string&) override {}

		World* Find(const std::string& entry)
		{
			for (auto& w : worlds) {
				if (w.entry == entry) {
					return &w;
				}
			}
			return nullptr;
		}

		void ReadWorlds(std::function<void(std::optional<std::vector<WorldRow>>)> done) override
		{
			calls.push_back("read");
			if (read_fails) {
				done(std::nullopt);
				return;
			}
			std::vector<WorldRow> rows;
			for (const auto& w : worlds) {
				if (!w.running || now < w.started + w.ready_after) {
					continue;
				}
				WorldRow r;
				r.holder_id = w.holder;
				r.role      = w.role;
				r.age_ms    = 300;
				r.machine   = "hst";
				r.pid       = static_cast<uint32_t>(w.pid);
				r.build     = w.build;
				r.epoch     = static_cast<uint64_t>(w.pid) + 7000; // a new one with every start, as the holder epoch
				rows.push_back(r);
			}
			done(rows);
		}

		json Nodes() override
		{
			json procs = json::array();
			for (const auto& w : worlds) {
				procs.push_back(json{
					{"name", w.entry}, {"bin", "/server/bin/world"}, {"state", w.running ? "running" : "stopped"},
					{"pid", w.running ? w.pid : 0}, {"uptime_s", w.running ? (now - w.started) / 1000 : 0},
				});
			}
			for (const auto& p : extra_procs) {
				procs.push_back(p);
			}
			return json{{"nodes", json::array({json{
				{"node", "hst"}, {"machine", "hst"}, {"connected", true}, {"compatible", true}, {"processes", procs},
			}})}};
		}

		void NodeRequest(const std::string& node, const std::string& op, json fields, std::function<void(Answer)> done,
			uint64_t) override
		{
			const auto name = fields.value("name", std::string());
			calls.push_back(node + " " + op + " " + name);
			Answer a;
			a.answered = true;
			const auto it = node_ok.find(op + " " + name);
			a.ok = it == node_ok.end() || it->second;
			if (!a.ok) {
				a.body = json{{"message", "no"}};
				After(10, [done, a] { done(a); });
				return;
			}
			if (op == "proc.restart" && fields.contains("service_release")) {
				calls.push_back(name + " on " + fields.at("service_release").get<std::string>());
				a.body["release"] = fields.at("service_release");
			}
			if (op == "proc.start") {
				auto* w = Find(name);
				if (!w) {
					worlds.push_back(World{});
					w        = &worlds.back();
					w->entry = name;
					w->holder = "world-hst-" + name;
					w->build  = fields.value("release", std::string("R")).substr(0, 1);
					w->ready_after = 2000;
				}
				w->running = true;
				w->role    = 2;
				w->pid     = next_pid++;
				w->started = now;
				a.body     = json{{"name", name}, {"pid", w->pid}};
			}
			else if (op == "proc.stop") {
				if (auto* w = Find(name)) {
					w->running = false;
				}
			}
			After(10, [done, a] { done(a); });
		}

		void Handover(json body, std::function<void(Answer)> done, uint64_t timeout_ms) override
		{
			calls.push_back(std::string("handover") + (body.value("force", false) ? " force" : ""));
			t_handover = now;
			if (handover_ok) {
				if (link_down_ms) {
					After(link_down_ms, [this] { connected = false; });
				}
				if (link_up_ms) {
					After(link_up_ms, [this] { connected = true; });
				}
				std::string old;
				for (const auto& w : worlds) {
					if (w.role == 1) {
						old = w.entry;
					}
				}
				After(reply_ms + 100, [this] {
					for (auto& w : worlds) {
						if (w.role == 1) {
							w.role = 0;
						}
					}
				});
				if (restart_leader_ms) {
					After(restart_leader_ms, [this, old] {
						if (auto* w = Find(old)) {
							w->role    = 2;
							w->pid     = next_pid++;
							w->started = now;
							w->build   = restart_build;
						}
					});
				}
				if (takeover_ms) {
					After(takeover_ms, [this] {
						for (auto& w : worlds) {
							if (w.running && w.role == 2 && (next.empty() || w.holder == next)) {
								w.role = 1;
								return;
							}
						}
					});
				}
			}
			Answer a;
			if (handover_reply) {
				a.answered = true;
				a.ok       = handover_ok;
				a.body     = handover_ok ? *handover_reply : json{{"result", "refused"}, {"message", "no standby"}};
				After(reply_ms, [done, a] { done(a); });
			}
			else {
				a.error = "timed out";
				After(timeout_ms, [done, a] { done(a); });
			}
		}

		bool WorldConnected() override { return connected; }

		// runs timers until `stop` or `limit` ms of fake time
		void RunUntil(const bool& stop, uint64_t limit = 600000)
		{
			const auto end = now + limit;
			while (!stop && !timers.empty() && timers.begin()->first <= end) {
				auto it = timers.begin();
				now     = std::max(now, it->first);
				auto fn = std::move(it->second);
				timers.erase(it);
				fn();
			}
		}

		size_t Index(const std::string& call) const
		{
			for (size_t i = 0; i < calls.size(); ++i) {
				if (calls[i] == call) {
					return i;
				}
			}
			return calls.size();
		}
		bool Has(const std::string& call) const { return Index(call) < calls.size(); }
	};

	static Fake TwoWorlds()
	{
		Fake f;
		f.worlds.push_back({"world-hst", "world", 100, 1, true, 0, 0, "R"});
		f.worlds.push_back({"world-hst-world-b", "world-b", 101, 2, true, 0, 0, "R"});
		return f;
	}

	static hs::control::world_restart::Result Run(Fake& f, hs::control::world_restart::Options o = {})
	{
		bool                                 finished = false;
		hs::control::world_restart::Result   out;
		int                                  calls = 0;
		hs::control::world_restart::Run(f, o, [&](hs::control::world_restart::Result r) {
			out      = std::move(r);
			finished = true;
			++calls;
		});
		f.RunUntil(finished);
		if (!finished || calls != 1) {
			out.result = !finished ? "never finished" : "finished more than once"; // fails every result check
		}
		return out;
	}

	// a standby is ready: read, handover at once, the new leader within the target, the link back
	void ReadyStandbyTest()
	{
		auto       f = TwoWorlds();
		const auto t0 = f.now;
		const auto r = Run(f);
		TEST_ASSERT_EQUALS(r.result, std::string("done"));
		TEST_ASSERT_EQUALS(r.stage, std::string("done"));
		TEST_ASSERT_EQUALS(r.old_leader, std::string("world-hst"));
		TEST_ASSERT_EQUALS(r.new_leader, std::string("world-hst-world-b"));
		TEST_ASSERT_EQUALS(r.standby_ready_ms, int64_t(0));
		TEST_ASSERT(r.standby_started.empty());
		TEST_ASSERT_EQUALS(r.handover_reply_ms, int64_t(300));
		TEST_ASSERT_EQUALS(r.hosts, int64_t(2));
		// polled every 200 ms: seen at the first poll at or after 1.2 s
		TEST_ASSERT(r.leader_ms >= 1200 && r.leader_ms < 1200 + 200 + 1);
		TEST_ASSERT(r.ToJson()["within_target"].get<bool>());
		TEST_ASSERT(r.serving_ms >= 3000 && r.serving_ms <= 3200);
		TEST_ASSERT(r.errors.empty());
		// order: one read, the handover, then reads only; no node command
		TEST_ASSERT_EQUALS(f.calls.front(), std::string("read"));
		TEST_ASSERT_EQUALS(f.Index("handover"), size_t(1));
		for (const auto& c : f.calls) {
			TEST_ASSERT(c == "read" || c == "handover");
		}
		TEST_ASSERT_EQUALS(f.t_handover, t0);
		TEST_ASSERT(!r.steps.empty());
	}

	// no standby: the stopped world entry is started, its row waited for, then the handover
	void StartsStandbyEntryTest()
	{
		auto f = TwoWorlds();
		f.worlds[1].running     = false;
		f.worlds[1].ready_after = 2000;
		const auto r = Run(f);
		TEST_ASSERT_EQUALS(r.result, std::string("done"));
		TEST_ASSERT_EQUALS(r.standby_started, std::string("hst/world-b"));
		TEST_ASSERT(f.Index("hst proc.start world-b") < f.Index("handover"));
		TEST_ASSERT(f.Has("handover"));
		TEST_ASSERT(r.standby_ready_ms >= 2000 && r.standby_ready_ms <= 2200);
		TEST_ASSERT_EQUALS(r.new_leader, std::string("world-hst-world-b"));
	}

	// no standby and no entry to start: refused before anything is sent
	void NothingToStartTest()
	{
		Fake f;
		f.worlds.push_back({"world-hst", "world", 100, 1, true, 0, 0, "R"});
		f.now += 3600 * 1000; // the leader runs for an hour
		const auto r = Run(f);
		TEST_ASSERT_EQUALS(r.result, std::string("refused"));
		TEST_ASSERT_EQUALS(r.stage, std::string("standby"));
		TEST_ASSERT(r.message.find("world-b") != std::string::npos);
		TEST_ASSERT(!f.Has("handover"));
		TEST_ASSERT_EQUALS(f.calls.size(), size_t(1));

		// forced: world hands over with no standby (its supervisor restarts it)
		Fake g;
		g.worlds.push_back({"world-hst", "world", 100, 1, true, 0, 0, "R"});
		g.takeover_ms = 0;
		hs::control::world_restart::Options o;
		o.force          = true;
		o.leader_wait_ms = 2000;
		const auto r2 = Run(g, o);
		TEST_ASSERT(g.Has("handover force"));
		TEST_ASSERT_EQUALS(r2.result, std::string("failed")); // the entry never comes back
		TEST_ASSERT_EQUALS(r2.stage, std::string("leader"));

		// forced, and hs-node restarts the entry: it leads again under the same holder id, in a new process: done
		Fake h;
		h.worlds.push_back({"world-hst", "world", 100, 1, true, 0, 0, "R"});
		h.restart_leader_ms = 800;
		hs::control::world_restart::Options o3;
		o3.force = true;
		const auto r3 = Run(h, o3);
		TEST_ASSERT_EQUALS(r3.result, std::string("done"));
		TEST_ASSERT_EQUALS(r3.old_leader, std::string("world-hst"));
		TEST_ASSERT_EQUALS(r3.new_leader, std::string("world-hst"));
		TEST_ASSERT(r3.leader_ms >= 1200 && r3.leader_ms <= 1400);
		TEST_ASSERT(r3.errors.empty());
		// the old process's row (still role 1 until it goes) is never taken for the new leader
		Fake k;
		k.worlds.push_back({"world-hst", "world", 100, 1, true, 0, 0, "R"});
		k.reply_ms          = 3000; // the old row stays role 1 for 3.1 s
		k.restart_leader_ms = 0;
		k.takeover_ms       = 0;
		o3.leader_wait_ms   = 2000;
		const auto r4 = Run(k, o3);
		TEST_ASSERT_EQUALS(r4.result, std::string("failed"));
		TEST_ASSERT_EQUALS(r4.stage, std::string("leader"));

		// the restarted entry runs another build: done, with a warning
		Fake m;
		m.worlds.push_back({"world-hst", "world", 100, 1, true, 0, 0, "R"});
		m.restart_leader_ms = 800;
		m.restart_build     = "T";
		hs::control::world_restart::Options o5;
		o5.force = true;
		const auto r5 = Run(m, o5);
		TEST_ASSERT_EQUALS(r5.result, std::string("done"));
		TEST_ASSERT_EQUALS(r5.new_build, std::string("T"));
		TEST_ASSERT_EQUALS(r5.errors.size(), size_t(1));
		TEST_ASSERT(r5.errors[0].find("build T") != std::string::npos);
	}

	// a named standby entry; the leader's own entry is refused as one
	void NamedStandbyTest()
	{
		auto f = TwoWorlds();
		f.worlds[1].running = false;
		f.worlds.push_back({"world-hst-world-c", "world-c", 0, 2, false, 0, 500, "R"});
		hs::control::world_restart::Options o;
		o.standby = "world-c";
		const auto r = Run(f, o);
		TEST_ASSERT(f.Has("hst proc.start world-c"));
		TEST_ASSERT(!f.Has("hst proc.start world-b"));
		TEST_ASSERT_EQUALS(r.result, std::string("done"));
		TEST_ASSERT_EQUALS(r.new_leader, std::string("world-hst-world-c"));

		// refused whether or not a standby is ready: the leader's own entry, an unknown entry
		auto g = TwoWorlds();
		hs::control::world_restart::Options o2;
		o2.standby = "world";
		const auto r2 = Run(g, o2);
		TEST_ASSERT_EQUALS(r2.result, std::string("refused"));
		TEST_ASSERT(r2.message.find("leading") != std::string::npos);
		TEST_ASSERT(!g.Has("handover"));
		auto h = TwoWorlds();
		o2.standby = "no-such-world";
		const auto r3 = Run(h, o2);
		TEST_ASSERT_EQUALS(r3.result, std::string("refused"));
		TEST_ASSERT_EQUALS(r3.stage, std::string("standby"));
		TEST_ASSERT(!h.Has("handover"));
		// named and ready: no start, handed over
		auto k = TwoWorlds();
		o2.standby = "world-b";
		const auto r4 = Run(k, o2);
		TEST_ASSERT_EQUALS(r4.result, std::string("done"));
		TEST_ASSERT(!k.Has("hst proc.start world-b"));

		// named while another standby is ready: the named one is started, the other stopped before the handover, and
		// the named one leads (before, the ready world-b was handed to at once)
		auto m = TwoWorlds();
		m.worlds.push_back({"world-hst-world-c", "world-c", 0, 2, false, 0, 500, "R"});
		hs::control::world_restart::Options o5;
		o5.standby = "world-c";
		const auto r5 = Run(m, o5);
		TEST_ASSERT_EQUALS(r5.result, std::string("done"));
		const auto start = m.Index("hst proc.start world-c");
		const auto stop  = m.Index("hst proc.stop world-b");
		const auto ho    = m.Index("handover");
		TEST_ASSERT(start < stop && stop < ho && ho < m.calls.size());
		TEST_ASSERT_EQUALS(r5.standbys_stopped.size(), size_t(1));
		TEST_ASSERT_EQUALS(r5.new_leader, std::string("world-hst-world-c"));

		// ... and the other cannot be stopped: failed, nothing handed over
		auto n = TwoWorlds();
		n.worlds.push_back({"world-hst-world-c", "world-c", 0, 2, false, 0, 500, "R"});
		n.node_ok["proc.stop world-b"] = false;
		const auto r6 = Run(n, o5);
		TEST_ASSERT_EQUALS(r6.result, std::string("failed"));
		TEST_ASSERT_EQUALS(r6.stage, std::string("standby"));
		TEST_ASSERT(!n.Has("handover"));

		// ... and the other takes the lead anyway: failed at leader
		auto q = TwoWorlds();
		q.worlds.push_back({"world-hst-world-c", "world-c", 0, 2, false, 0, 500, "R"});
		q.next = "world-hst-world-b";
		bool finished = false;
		hs::control::world_restart::Result out;
		hs::control::world_restart::Run(q, o5, [&](hs::control::world_restart::Result r7) { out = r7; finished = true; });
		while (!finished && !q.timers.empty()) {
			if (q.t_handover && q.Find("world-b")) {
				q.Find("world-b")->running = true;
			}
			auto it = q.timers.begin();
			q.now   = std::max(q.now, it->first);
			auto fn = std::move(it->second);
			q.timers.erase(it);
			fn();
		}
		TEST_ASSERT(finished);
		TEST_ASSERT_EQUALS(out.result, std::string("failed"));
		TEST_ASSERT_EQUALS(out.stage, std::string("leader"));
		TEST_ASSERT(out.message.find("named standby world-hst-world-c") != std::string::npos);
	}

	// without release, a standby of another build than the leader's does not take the lead unless any_build is set
	void OtherBuildTest()
	{
		// a ready standby of build T: refused before anything is sent
		auto f = TwoWorlds();
		f.worlds[1].build = "T";
		const auto r = Run(f);
		TEST_ASSERT_EQUALS(r.result, std::string("refused"));
		TEST_ASSERT_EQUALS(r.stage, std::string("standby"));
		TEST_ASSERT(r.message.find("world-hst-world-b (build T)") != std::string::npos);
		TEST_ASSERT(!f.Has("handover"));

		// any_build: handed over, no warning
		auto g = TwoWorlds();
		g.worlds[1].build = "T";
		hs::control::world_restart::Options o;
		o.any_build = true;
		const auto r2 = Run(g, o);
		TEST_ASSERT_EQUALS(r2.result, std::string("done"));
		TEST_ASSERT_EQUALS(r2.new_build, std::string("T"));
		TEST_ASSERT(r2.errors.empty());

		// a started standby turns out to run build T: refused after its row, no handover
		auto h = TwoWorlds();
		h.worlds[1].running     = false;
		h.worlds[1].ready_after = 1000;
		h.worlds[1].build       = "T";
		const auto r3 = Run(h);
		TEST_ASSERT_EQUALS(r3.result, std::string("refused"));
		TEST_ASSERT_EQUALS(r3.stage, std::string("standby"));
		TEST_ASSERT(h.Has("hst proc.start world-b"));
		TEST_ASSERT(!h.Has("handover"));

		// a named standby of build T: refused too
		auto k = TwoWorlds();
		k.worlds[1].build = "T";
		hs::control::world_restart::Options o2;
		o2.standby = "world-b";
		const auto r4 = Run(k, o2);
		TEST_ASSERT_EQUALS(r4.result, std::string("refused"));
		TEST_ASSERT(!k.Has("handover"));

		// an unknown build (an empty column) is not compared
		auto m = TwoWorlds();
		m.worlds[1].build = "";
		TEST_ASSERT_EQUALS(Run(m).result, std::string("done"));
	}

	// the standby's row never comes: failed at standby_wait, no handover
	void StandbyTimeoutTest()
	{
		auto f = TwoWorlds();
		f.worlds[1].running     = false;
		f.worlds[1].ready_after = 3600 * 1000;
		hs::control::world_restart::Options o;
		o.standby_wait_ms = 5000;
		const auto t0 = f.now;
		const auto r  = Run(f, o);
		TEST_ASSERT_EQUALS(r.result, std::string("failed"));
		TEST_ASSERT_EQUALS(r.stage, std::string("standby"));
		TEST_ASSERT(!f.Has("handover"));
		TEST_ASSERT(f.now - t0 >= 5000 && f.now - t0 <= 5000 + 300);

		// the start itself refused by hs-node
		auto g = TwoWorlds();
		g.worlds[1].running = false;
		g.node_ok["proc.start world-b"] = false;
		const auto r2 = Run(g);
		TEST_ASSERT_EQUALS(r2.result, std::string("failed"));
		TEST_ASSERT_EQUALS(r2.stage, std::string("standby"));
		TEST_ASSERT(!g.Has("handover"));
	}

	void WorldRefusesTest()
	{
		auto f = TwoWorlds();
		f.handover_ok = false;
		const auto r  = Run(f);
		TEST_ASSERT_EQUALS(r.result, std::string("refused"));
		TEST_ASSERT_EQUALS(r.stage, std::string("handover"));
		TEST_ASSERT(r.message.find("no standby") != std::string::npos);
		TEST_ASSERT_EQUALS(f.calls.back(), std::string("handover")); // nothing polled after
		TEST_ASSERT(r.new_leader.empty());
	}

	// done, but nobody else leads: failed at leader_wait after the send
	void LeaderTimeoutTest()
	{
		auto f = TwoWorlds();
		f.takeover_ms = 0;
		hs::control::world_restart::Options o;
		o.leader_wait_ms = 7000;
		const auto r = Run(f, o);
		TEST_ASSERT_EQUALS(r.result, std::string("failed"));
		TEST_ASSERT_EQUALS(r.stage, std::string("leader"));
		TEST_ASSERT(f.now - f.t_handover >= 7000 && f.now - f.t_handover <= 7000 + 300);
		TEST_ASSERT_EQUALS(r.leader_ms, int64_t(-1));
	}

	// world's reply is lost (it exits right after): the rows decide, with a warning
	void UnansweredHandoverTest()
	{
		auto f = TwoWorlds();
		f.handover_reply.reset();
		hs::control::world_restart::Options o;
		o.handover_wait_ms = 1000;
		const auto r = Run(f, o);
		TEST_ASSERT_EQUALS(r.result, std::string("done"));
		TEST_ASSERT_EQUALS(r.handover_reply_ms, int64_t(1000));
		TEST_ASSERT_EQUALS(r.errors.size(), size_t(1));
		TEST_ASSERT(r.errors[0].find("unanswered") != std::string::npos);
		TEST_ASSERT_EQUALS(r.new_leader, std::string("world-hst-world-b"));
	}

	// over the target: still done, within_target false
	void SlowTakeoverTest()
	{
		auto f = TwoWorlds();
		f.takeover_ms = 6500;
		f.link_up_ms  = 9000;
		const auto r  = Run(f);
		TEST_ASSERT_EQUALS(r.result, std::string("done"));
		TEST_ASSERT(r.leader_ms >= 6500);
		TEST_ASSERT(!r.ToJson()["within_target"].get<bool>());
	}

	// the new leader leads but hs-control's link does not come back: done, with a warning, after serving_wait
	void ServingTimeoutTest()
	{
		auto f = TwoWorlds();
		f.link_up_ms = 0;
		hs::control::world_restart::Options o;
		o.serving_wait_ms = 8000;
		const auto r = Run(f, o);
		TEST_ASSERT_EQUALS(r.result, std::string("done"));
		TEST_ASSERT_EQUALS(r.serving_ms, int64_t(-1));
		TEST_ASSERT_EQUALS(r.errors.size(), size_t(1));
		TEST_ASSERT(f.now - f.t_handover >= 8000 && f.now - f.t_handover <= 8000 + 300);
	}

	// a deploy's world phase: world-<sha7> started from the release, the old-build standby stopped, then the handover;
	// T's standby leads
	void ReleaseTest()
	{
		auto f = TwoWorlds();
		hs::control::world_restart::Options o;
		o.release = "2222222222222222222222222222222222222222";
		const auto r = Run(f, o);
		TEST_ASSERT_EQUALS(r.result, std::string("done"));
		TEST_ASSERT_EQUALS(r.standby_started, std::string("hst/world-2222222"));
		const auto start = f.Index("hst proc.start world-2222222");
		const auto stop  = f.Index("hst proc.stop world-b");
		const auto ho    = f.Index("handover");
		TEST_ASSERT(start < stop && stop < ho && ho < f.calls.size());
		TEST_ASSERT_EQUALS(r.standbys_stopped.size(), size_t(1));
		TEST_ASSERT_EQUALS(r.new_leader, std::string("world-hst-world-2222222"));
		TEST_ASSERT_EQUALS(r.new_build, std::string("2"));
		TEST_ASSERT(r.standby_ready_ms >= 2000);

		// the old-build standby cannot be stopped: failed, nothing handed over
		auto g = TwoWorlds();
		g.node_ok["proc.stop world-b"] = false;
		const auto r2 = Run(g, o);
		TEST_ASSERT_EQUALS(r2.result, std::string("failed"));
		TEST_ASSERT_EQUALS(r2.stage, std::string("standby"));
		TEST_ASSERT(!g.Has("handover"));
	}

	// another standby takes the lead instead of the release's: failed at leader
	void ReleaseWrongLeaderTest()
	{
		Fake f;
		f.worlds.push_back({"world-hst", "world", 100, 1, true, 0, 0, "R"});
		// a standby row of a process no node knows (another machine): it cannot be stopped, so refused
		f.worlds.push_back({"world-x", "elsewhere", 0, 2, true, 0, 0, "R"});
		hs::control::world_restart::Options o;
		o.release = "2222222222222222222222222222222222222222";
		// "elsewhere" is listed by the fake node with pid 0, so no process matches the row's pid 0
		const auto r = Run(f, o);
		TEST_ASSERT_EQUALS(r.result, std::string("refused"));
		TEST_ASSERT_EQUALS(r.stage, std::string("standby"));
		TEST_ASSERT(!f.Has("handover"));

		// the stop is answered but the old standby leads anyway (it was not stopped in time)
		auto g = TwoWorlds();
		g.next = "world-hst-world-b";
		g.node_ok["proc.stop world-b"] = true;
		// the fake marks it stopped; bring it back as running so it takes the lead
		hs::control::world_restart::Options o2 = o;
		bool finished = false;
		hs::control::world_restart::Result out;
		hs::control::world_restart::Run(g, o2, [&](hs::control::world_restart::Result r3) { out = r3; finished = true; });
		while (!finished && !g.timers.empty()) {
			if (g.t_handover && g.Find("world-b")) {
				g.Find("world-b")->running = true;
			}
			auto it = g.timers.begin();
			g.now   = std::max(g.now, it->first);
			auto fn = std::move(it->second);
			g.timers.erase(it);
			fn();
		}
		TEST_ASSERT(finished);
		TEST_ASSERT_EQUALS(out.result, std::string("failed"));
		TEST_ASSERT_EQUALS(out.stage, std::string("leader"));
		TEST_ASSERT_EQUALS(out.new_leader, std::string("world-hst-world-b"));
	}

	// UCS and login restarted after the new leader serves
	void RestartsTest()
	{
		auto f = TwoWorlds();
		f.extra_procs.push_back(json{{"name", "ucs"}, {"bin", "/server/bin/ucs"}, {"state", "running"}, {"pid", 50}});
		f.extra_procs.push_back(json{{"name", "login"}, {"bin", "/server/bin/loginserver"}, {"state", "running"}, {"pid", 51}});
		hs::control::world_restart::Options o;
		o.restart_ucs   = true;
		o.restart_login = true;
		const auto r = Run(f, o);
		TEST_ASSERT_EQUALS(r.result, std::string("done"));
		TEST_ASSERT(f.Index("handover") < f.Index("hst proc.restart ucs"));
		TEST_ASSERT(f.Has("hst proc.restart login"));
		TEST_ASSERT_EQUALS(r.restarted.size(), size_t(2));

		auto deploy = TwoWorlds();
		deploy.extra_procs = f.extra_procs;
		auto options = o;
		options.source = "deploy";
		options.release = "2222222222222222222222222222222222222222";
		const auto result = Run(deploy, options);
		TEST_ASSERT(result.result == "done" && result.errors.empty());
		TEST_ASSERT(deploy.Has("ucs on " + options.release));
		TEST_ASSERT(deploy.Has("login on " + options.release));

		// none asked: none restarted
		auto g = TwoWorlds();
		g.extra_procs = f.extra_procs;
		Run(g);
		TEST_ASSERT(!g.Has("hst proc.restart ucs"));

		// a failed restart is a warning, the handover is done
		auto h = TwoWorlds();
		h.extra_procs = f.extra_procs;
		h.node_ok["proc.restart ucs"] = false;
		hs::control::world_restart::Options o3;
		o3.restart_ucs = true;
		const auto r3 = Run(h, o3);
		TEST_ASSERT_EQUALS(r3.result, std::string("done"));
		TEST_ASSERT_EQUALS(r3.errors.size(), size_t(1));
	}

	void ReadFailuresTest()
	{
		Fake f;
		f.read_fails = true;
		auto r = Run(f);
		TEST_ASSERT_EQUALS(r.result, std::string("failed"));
		TEST_ASSERT_EQUALS(r.stage, std::string("read"));

		Fake g; // nobody leads
		g.worlds.push_back({"world-hst-world-b", "world-b", 101, 2, true, 0, 0, "R"});
		r = Run(g);
		TEST_ASSERT_EQUALS(r.result, std::string("refused"));
		TEST_ASSERT_EQUALS(r.stage, std::string("read"));
		TEST_ASSERT(!g.Has("handover"));
	}

	void OptionsTest()
	{
		using hs::control::world_restart::Options;
		using hs::control::world_restart::ParseOptions;
		Options     o;
		std::string err;
		TEST_ASSERT(ParseOptions(json::object(), o, err));
		TEST_ASSERT(!o.force && o.standby.empty() && o.release.empty() && o.standby_wait_ms == 60000);
		TEST_ASSERT(ParseOptions(json{{"force", true}, {"restart_ucs", true}, {"leader_wait_s", 9}}, o, err));
		TEST_ASSERT(o.force && o.restart_ucs && !o.restart_login && o.leader_wait_ms == 9000);
		TEST_ASSERT(ParseOptions(json{{"standby", "world-b"}, {"node", "hst"}}, o, err));
		TEST_ASSERT_EQUALS(o.standby, std::string("world-b"));
		TEST_ASSERT(!ParseOptions(json{{"surprise", 1}}, o, err));
		TEST_ASSERT(!ParseOptions(json{{"force", "yes"}}, o, err));
		TEST_ASSERT(!ParseOptions(json{{"standby", "World B"}}, o, err));
		TEST_ASSERT(!ParseOptions(json{{"release", "../x"}}, o, err));
		TEST_ASSERT(!ParseOptions(json{{"release", "abc"}, {"standby", "world-b"}}, o, err));
		TEST_ASSERT(!ParseOptions(json{{"release", "abc"}, {"force", true}}, o, err));
		TEST_ASSERT(!ParseOptions(json{{"leader_wait_s", 0}}, o, err));
		TEST_ASSERT(!ParseOptions(json{{"leader_wait_s", 601}}, o, err));
		TEST_ASSERT(!ParseOptions(json::array(), o, err));
		TEST_ASSERT(ParseOptions(json{{"any_build", true}}, o, err) && o.any_build);
		TEST_ASSERT(!ParseOptions(json{{"any_build", 1}}, o, err));
	}

	void HelpersTest()
	{
		namespace wr = hs::control::world_restart;
		TEST_ASSERT_EQUALS(wr::ReleaseStandbyName("2222222222222222222222222222222222222222"), std::string("world-2222222"));
		TEST_ASSERT_EQUALS(wr::ReleaseStandbyName("dev-Step5-abc"), std::string("world-dev-step5-abc"));
		TEST_ASSERT(wr::ReleaseStandbyName("../x").empty());
		const auto spec = wr::ReleaseStandbySpec("2222222222222222222222222222222222222222");
		TEST_ASSERT_EQUALS(spec.value("bin", std::string()), std::string("world"));
		TEST_ASSERT_EQUALS(spec.value("restart", std::string()), std::string("always"));
		TEST_ASSERT(!spec.contains("env") && !spec.contains("cwd")); // hs-node refuses those over the link
		TEST_ASSERT(wr::WorldRowsSql().find("`kind` = 1") != std::string::npos);

		auto f = TwoWorlds();
		const auto nodes = f.Nodes();
		WorldRow row;
		row.machine = "hst";
		row.pid     = 101;
		auto p = wr::ProcOfRow(nodes, row);
		TEST_ASSERT(p && p->proc.value("name", std::string()) == "world-b");
		row.machine = "other"; // one machine: the row's own name for it differs from hs-node's (a container host name)
		p = wr::ProcOfRow(nodes, row);
		TEST_ASSERT(p && p->proc.value("name", std::string()) == "world-b");
		row.pid = 999;
		TEST_ASSERT(!wr::ProcOfRow(nodes, row));
		row.pid = 101;
		auto two = nodes; // a second machine: a pid alone names nothing
		two["nodes"].push_back(json{{"node", "n2"}, {"machine", "n2"}, {"connected", true}, {"compatible", true},
			{"processes", json::array({json{{"name", "world"}, {"bin", "/server/bin/world"}, {"state", "running"},
				{"pid", 101}}})}});
		TEST_ASSERT(!wr::ProcOfRow(two, row));
		row.machine = "n2";
		p = wr::ProcOfRow(two, row);
		TEST_ASSERT(p && p->machine == "n2");
		row.machine = "hst";
		row.pid     = 0;
		TEST_ASSERT(!wr::ProcOfRow(nodes, row));
		TEST_ASSERT_EQUALS(wr::WorldProcs(nodes).size(), size_t(2));

		WorldRow alive;
		alive.age_ms = 5000;
		TEST_ASSERT(alive.Alive());
		alive.age_ms = 5001;
		TEST_ASSERT(!alive.Alive());
		alive.age_ms = -1;
		TEST_ASSERT(!alive.Alive());
	}

	// a second world entry of the same hailstorm.json gets its own holder id from HS_NODE_NAME
	void HolderIdTest()
	{
		using hs::world_leader::ResolveHolderId;
		using hs::world_leader::ValidHolderId;
		hs::world_leader::Config c;
		std::string err;
		TEST_ASSERT_EQUALS(*ResolveHolderId(c, nullptr, "hst", err, "world"), std::string("world-hst"));
		TEST_ASSERT_EQUALS(*ResolveHolderId(c, nullptr, "hst", err, nullptr), std::string("world-hst"));
		TEST_ASSERT_EQUALS(*ResolveHolderId(c, nullptr, "hst", err, ""), std::string("world-hst"));
		TEST_ASSERT_EQUALS(*ResolveHolderId(c, nullptr, "hst", err, "world-b"), std::string("world-hst-world-b"));
		TEST_ASSERT_EQUALS(*ResolveHolderId(c, "world-x", "hst", err, "world-b"), std::string("world-x")); // env wins
		c.holder_id = "w1";
		TEST_ASSERT_EQUALS(*ResolveHolderId(c, nullptr, "hst", err, "world-2222222"), std::string("w1-world-2222222"));
		c.holder_id.clear();
		const auto long_id = *ResolveHolderId(c, nullptr, std::string(80, 'm'), err, "world b/x");
		TEST_ASSERT(long_id.size() <= 64 && ValidHolderId(long_id));
		TEST_ASSERT(long_id.find("-world_b_x") != std::string::npos);
	}

	// R-W3 (4.5 point 5): a planned handover's take or a warm takeover keeps the content version; a cold boot, and any
	// boot with --cold-start or a pending cold-start request, withdraws
	void HandoverMarkTest()
	{
		namespace wh = hs::world_handover;
		auto withdraw = [](bool mark, bool arg, bool pending, bool flag, std::optional<uint64_t> live) {
			wh::BootFacts f;
			f.took_mark       = mark;
			f.cold_arg        = arg;
			f.cold_pending    = pending;
			f.warm_boot_flag  = flag;
			f.live_zone_hosts = live;
			return wh::DecideWithdraw(f).withdraw;
		};
		TEST_ASSERT(withdraw(false, false, false, false, std::nullopt));      // a first start
		TEST_ASSERT(!withdraw(true, false, false, false, std::nullopt));      // a planned handover
		TEST_ASSERT(!withdraw(true, false, false, true, uint64_t{0}));
		TEST_ASSERT(withdraw(true, true, false, true, uint64_t{3}));          // --cold-start wins
		TEST_ASSERT(withdraw(true, false, true, true, uint64_t{3}));          // a pending cold-start request wins
		TEST_ASSERT(withdraw(false, false, true, true, uint64_t{3}));
		TEST_ASSERT(!withdraw(false, false, false, true, uint64_t{2}));       // a crash takeover with zone hosts live
		TEST_ASSERT(withdraw(false, false, false, false, uint64_t{2}));       // ... but warm boot is off: cold
		TEST_ASSERT(withdraw(false, false, false, true, uint64_t{0}));        // no zone host live: cold
		TEST_ASSERT(withdraw(false, false, false, true, std::nullopt));       // the count failed: withdraw
		TEST_ASSERT(wh::DecideWithdraw(wh::BootFacts{true}).reason.find("planned handover") != std::string::npos);
		TEST_ASSERT(wh::ColdRequestPendingSql(600).find("'cold_start'") != std::string::npos);
		TEST_ASSERT(wh::ColdRequestPendingSql(600).find("INTERVAL 600 SECOND") != std::string::npos);
		TEST_ASSERT(wh::LiveZoneHostsSql(15).find("`kind` = 2") != std::string::npos);
		TEST_ASSERT(wh::LiveZoneHostsSql(15).find("INTERVAL 15 SECOND") != std::string::npos);
		TEST_ASSERT(wh::MarkSql().find("'world_handover', 1, NOW(3)") != std::string::npos);
		TEST_ASSERT(wh::TakeSql().find("INTERVAL 60 SECOND") != std::string::npos);
		TEST_ASSERT(wh::TakeSql(5).find("INTERVAL 5 SECOND") != std::string::npos);
		TEST_ASSERT(wh::ClearSql().find("`value` = 0") != std::string::npos);
	}
};
