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

// The deploy through the canary (slice D5-6b, hot-patch-ops.md 7.2 phases 3-6 and 7.6): hs-control's deploy Run with
// a stand-in cluster, node and content database. The forward path (expand one-shot with its GTIDs, the publish hold,
// T's segments, the T host on the spare block, the canary's move, the watch, the wait at the roll), an hs-control
// restart at every phase up to the canary resumed from the recorded steps (nothing started twice, the hold kept), the
// automatic rollback when T crashes or expand fails, the manual rollback that retires T's layout, a failed rollback
// that pauses, a busy hold, abort; the RunSpec; the publish hold's SQL, message and migration 38; which publishes the
// hold stops (MakesRegistryVersion).

#include "common/content_apply.h"
#include "common/content_feed.h"
#include "common/database/database_update.h"
#include "common/hs_content_hold.h"
#include "common/json/json.hpp"
#include "common/version.h"
#include "cppunit/cpptest.h"
#include "hs-control/deploy_plan.h"
#include "hs-control/deploy_run.h"
#include "hs-control/host_roll.h"

#include "fmt/format.h"

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

extern std::vector<ManifestEntry> manifest_entries_custom;

class DeployResumeTest : public Test::Suite {
public:
	DeployResumeTest()
	{
		TEST_ADD(DeployResumeTest::SpecTest);
		TEST_ADD(DeployResumeTest::CommitTest);
		TEST_ADD(DeployResumeTest::ForwardTest);
		TEST_ADD(DeployResumeTest::RestartEveryPhaseTest);
		TEST_ADD(DeployResumeTest::LostExitAdoptedTest);
		TEST_ADD(DeployResumeTest::CanaryCrashTest);
		TEST_ADD(DeployResumeTest::MissingCanaryTest);
		TEST_ADD(DeployResumeTest::ExpandFailsTest);
		TEST_ADD(DeployResumeTest::ManualRollbackTest);
		TEST_ADD(DeployResumeTest::RollbackFailsTest);
		TEST_ADD(DeployResumeTest::RestartInRollbackTest);
		TEST_ADD(DeployResumeTest::FailedBeforeRollbackTest);
		TEST_ADD(DeployResumeTest::HoldBusyTest);
		TEST_ADD(DeployResumeTest::HoldNotNeededTest);
		TEST_ADD(DeployResumeTest::PauseTest);
		TEST_ADD(DeployResumeTest::AbortTest);
		TEST_ADD(DeployResumeTest::EngineTest);
		TEST_ADD(DeployResumeTest::HoldSqlTest);
		TEST_ADD(DeployResumeTest::RegistryVersionTest);
	}

private:
	using json = nlohmann::json;
	using Run  = hs::control::deploy::Run;

	static constexpr const char* kRelR = "1111111111111111111111111111111111111111";
	static constexpr const char* kRelT = "abc1234def5678901234567890123456789abcde";
	static constexpr int64_t     kT0   = 1800000000000;

	// A cluster of one node and one R host (zh1, the canary qeynos on it), a content database's hold, the deploy's
	// rows. Io calls act at once (as the real side would); their answers wait for Pump (a restart drops them).
	struct Sim {
		json hosts = json::array();
		json nodes = json::array();
		std::deque<std::function<void()>> answers;
		std::vector<json>                 starts;
		std::vector<std::string>          stops;
		std::vector<std::string>          moves;
		std::vector<std::map<std::string, uint32_t>> reserves;
		std::vector<std::string>          hold_calls; // "take 1", "release 1"
		std::vector<std::string>          audits;
		std::vector<std::string>          logs;
		std::vector<std::string>          running_shots;
		std::map<std::string, int>        shot_status; // "expand" -> exit status (0 when missing)
		uint64_t                          hold_owner = 0;
		int                               hold_busy  = 0;
		int                               move_fail  = 0;
		int                               gtid_n     = 0;
		int64_t                           next_pid   = 100;
		bool                              shots_finish = true;
		json                              row = json{{"state", "running"}, {"active", true}};
		std::map<int, hs::control::deploy::StepRecord> steps;
		hs::control::deploy::RunSpec      spec;

		Sim(bool layouts_differ = false, bool hold = true)
		{
			hosts.push_back(json{{"host", "zh1"}, {"process", "zonehost-zh1"}, {"node", "hst"}, {"connected", true},
				{"accepting", true}, {"isolation", false}, {"release", kRelR},
				{"zones", json::array({json{{"zone", "qeynos"}, {"zone_id", 1}, {"instance_id", 0}, {"players", 0},
					{"state", "running"}}})}});
			nodes.push_back(json{{"node", "hst"}, {"connected", true}, {"releases", json::array({kRelR, kRelT})},
				{"port_pool", json{{"free", 1}, {"spare", 1}, {"blocks", 4}}},
				{"processes", json::array({json{{"name", "zonehost-zh1"}, {"state", "running"}, {"pid", 50},
					{"release", kRelR}}})},
				{"exits", json::array()}});
			spec.id              = 1;
			spec.from            = kRelR;
			spec.to              = kRelT;
			spec.canary_zone     = "qeynos";
			spec.canary_instance = 0;
			spec.canary_process  = "zonehost-zh1";
			spec.hold            = hold;
			spec.layouts_differ  = layouts_differ;
			spec.canary_minutes  = 1;
			spec.mode            = "shadow";
			spec.by              = "Tester";
			spec.source          = "web";
			steps[1] = hs::control::deploy::StepRecord{"plan", "", "done", kT0, kT0, json{{"run", spec.Json()}}};
			steps[2] = hs::control::deploy::StepRecord{"stage", "hst", "done", kT0, kT0, json{{"message", "staged"}}};
		}

		json& Node() { return nodes[0]; }
		json* Proc(const std::string& name)
		{
			for (auto& p : Node()["processes"]) {
				if (p.value("name", std::string()) == name) {
					return &p;
				}
			}
			return nullptr;
		}
		json* Host(const std::string& name)
		{
			for (auto& h : hosts) {
				if (h.value("host", std::string()) == name) {
					return &h;
				}
			}
			return nullptr;
		}
		std::string ZoneOn(const std::string& zone)
		{
			for (const auto& h : hosts) {
				for (const auto& z : h["zones"]) {
					if (z.value("zone", std::string()) == zone && h.value("connected", false)) {
						return h.value("host", std::string());
					}
				}
			}
			return "";
		}
		int Starts(const std::string& name) const
		{
			int n = 0;
			for (const auto& s : starts) {
				n += s.value("name", std::string()) == name ? 1 : 0;
			}
			return n;
		}
		bool HoldCall(const std::string& c) const
		{
			return std::find(hold_calls.begin(), hold_calls.end(), c) != hold_calls.end();
		}

		void Ended(const std::string& name, json status, const std::string& signal, const std::string& reason,
		           const std::string& state)
		{
			auto* p = Proc(name);
			if (!p) {
				return;
			}
			const auto pid = (*p)["pid"].get<int64_t>();
			if (pid == 0) {
				return;
			}
			json exit{{"name", name}, {"pid", pid}, {"status", status}, {"signal_name", signal}, {"reason", reason}};
			(*p)["state"]     = state;
			(*p)["pid"]       = 0;
			(*p)["last_exit"] = exit;
			Node()["exits"].push_back(exit);
			for (auto& h : hosts) {
				if (h.value("process", std::string()) == name) {
					h["connected"] = false;
				}
			}
		}

		void Pump()
		{
			while (!answers.empty()) {
				auto a = std::move(answers.front());
				answers.pop_front();
				a();
			}
			if (shots_finish) {
				FinishShots();
			}
		}
		void FinishShots()
		{
			for (const auto& name : running_shots) {
				const auto what = name.substr(name.rfind('-') + 1);
				const auto key  = name.find("data-warmup") != std::string::npos ? std::string("data-warmup") : what;
				const auto it   = shot_status.find(key);
				Ended(name, it == shot_status.end() ? 0 : it->second, "", "exit", "exited");
			}
			running_shots.clear();
		}

		Run::Io Io()
		{
			Run::Io io;
			io.hosts = [this] { return hosts; };
			io.nodes = [this] { return nodes; };
			io.start = [this](const std::string&, json spec, std::function<void(bool, const std::string&, const json&)> done) {
				starts.push_back(spec);
				const auto name = spec.value("name", std::string());
				const auto pid  = next_pid++;
				json       proc{{"name", name}, {"state", "running"}, {"pid", pid}, {"release", spec.value("release", std::string())}};
				if (auto* p = Proc(name)) {
					proc["last_exit"] = p->contains("last_exit") ? (*p)["last_exit"] : json(nullptr);
					*p                = proc;
				}
				else {
					Node()["processes"].push_back(proc);
				}
				if (spec.value("kind", std::string()) == "deploy") {
					running_shots.push_back(name);
				}
				else {
					const auto host = spec["args"][1].get<std::string>();
					if (auto* h = Host(host)) {
						(*h)["connected"] = true;
					}
					else {
						hosts.push_back(json{{"host", host}, {"process", name}, {"node", "hst"}, {"connected", true},
							{"accepting", true}, {"isolation", false}, {"release", spec.value("release", std::string())},
							{"zones", json::array()}});
					}
				}
				answers.push_back([done, pid] { done(true, "started", json{{"pid", pid}}); });
			};
			auto stop = [this](const std::string& name) {
				Ended(name, nullptr, "SIGTERM", "stop", "stopped");
				if (auto* p = Proc(name)) {
					(*p)["state"] = "stopped"; // hs-node does not restart what proc.stop stopped
				}
				for (size_t i = 0; i < hosts.size(); ++i) {
					if (hosts[i].value("process", std::string()) == name) {
						hosts.erase(i);
						break;
					}
				}
				running_shots.erase(std::remove(running_shots.begin(), running_shots.end(), name), running_shots.end());
			};
			io.stop_process = [this, stop](const std::string&, const std::string& name, Run::Done done) {
				stops.push_back(name);
				stop(name);
				answers.push_back([done] { done(true, "stopped"); });
			};
			io.stop_host = [this, stop](const std::string& host, Run::Done done) {
				stops.push_back(host);
				if (auto* h = Host(host)) {
					stop((*h)["process"].get<std::string>());
				}
				answers.push_back([done] { done(true, "stopped"); });
			};
			io.move = [this](const std::string& zone, uint32_t inst, const std::string& target, const std::string&,
			                 std::function<void(hs::control::HostRoll::MoveResult)> done) {
				moves.push_back(fmt::format("{}@{}->{}", zone, inst, target));
				if (move_fail > 0) {
					--move_fail;
					answers.push_back([done] { done(hs::control::HostRoll::MoveResult{false, true, "the source refused", json()}); });
					return;
				}
				json moved;
				for (auto& h : hosts) {
					auto& zones = h["zones"];
					for (size_t i = 0; i < zones.size(); ++i) {
						if (zones[i].value("zone", std::string()) == zone) {
							moved = zones[i];
							zones.erase(i);
							break;
						}
					}
				}
				if (auto* t = Host(target); t && moved.is_object()) {
					(*t)["zones"].push_back(moved);
				}
				answers.push_back([done] { done(hs::control::HostRoll::MoveResult{true, true, "", json{{"freeze_ms", 120}}}); });
			};
			io.reserve      = [this](const std::map<std::string, uint32_t>& r) { reserves.push_back(r); };
			io.content_hold = [this](bool take, uint64_t id, const std::string&,
			                         std::function<void(Run::HoldResult, const std::string&)> done) {
				hold_calls.push_back(fmt::format("{} {}", take ? "take" : "release", id));
				if (take && hold_busy > 0) {
					--hold_busy;
					answers.push_back([done] { done(Run::HoldResult::Busy, "a publish runs"); });
					return;
				}
				if (take && hold_owner && hold_owner != id) {
					answers.push_back([done] { done(Run::HoldResult::Failed, "held by another deploy"); });
					return;
				}
				if (take) {
					hold_owner = id;
				}
				else if (hold_owner == id) {
					hold_owner = 0;
				}
				answers.push_back([done] { done(Run::HoldResult::Ok, ""); });
			};
			io.gtid = [this](std::function<void(const std::string&)> done) {
				const auto g = fmt::format("0-1-{}", ++gtid_n);
				answers.push_back([done, g] { done(g); });
			};
			io.save_row  = [this](uint64_t, const json& r) { row.update(r); };
			io.save_step = [this](uint64_t, int seq, const hs::control::deploy::StepRecord& s) { steps[seq] = s; };
			io.log       = [this](bool, const std::string& l) { logs.push_back(l); };
			io.audit     = [this](const std::string& a, const std::string& r, const std::string&) {
				audits.push_back(a + " " + r);
			};
			return io;
		}

		// GetDeploy's JSON of what was recorded
		json Deploy() const
		{
			json steps_j = json::array();
			for (const auto& [seq, s] : steps) {
				steps_j.push_back(json{{"seq", seq}, {"phase", s.phase}, {"target", s.target}, {"state", s.state},
					{"started_at", s.started_ms ? json(s.started_ms / 1000.0) : json(nullptr)},
					{"ended_at", s.ended_ms ? json(s.ended_ms / 1000.0) : json(nullptr)}, {"detail", s.detail}});
			}
			return json{{"id", 1}, {"from", kRelR}, {"to", kRelT}, {"state", row["state"]}, {"started_at", kT0 / 1000.0},
				{"steps", steps_j}};
		}
	};

	static std::string THost() { return hs::control::HostRoll::THostName("zh1", kRelT); }

	static std::string At(Run& run, int64_t now)
	{
		const auto j = run.Json(now);
		if (!j["current"].is_object()) {
			return "";
		}
		return j["current"]["phase"].get<std::string>() + "/" + j["current"]["target"].get<std::string>();
	}

	// Ticks once a second until `until` holds (true) or `max` ticks passed (false).
	static bool Drive(Sim& sim, Run& run, int64_t& now, const std::function<bool()>& until, int max = 400)
	{
		for (int i = 0; i < max; ++i) {
			if (until()) {
				return true;
			}
			sim.Pump();
			run.Tick(now);
			now += 1000;
		}
		return until();
	}

	static bool Waiting(Run& run) { return run.Active() && run.Waiting(); }

	void CommitTest()
	{
		Sim sim;
		sim.spec.full_roll = true;
		sim.steps[1].detail["run"] = sim.spec.Json();
		auto io = sim.Io();
		hs::control::HostRoll::Io h;
		h.hosts = io.hosts;
		h.nodes = io.nodes;
		h.drain = [](const auto&, uint32_t, auto done) { done(true, ""); };
		h.undrain = [](const auto&, auto done) { done(true, ""); };
		h.move = io.move;
		h.stop = io.stop_host;
		hs::control::HostRoll roll(std::move(h));
		io.roll = &roll;
		int handovers = 0, commits = 0;
		io.handover = [&](const auto& release, const auto&, Run::Done done) {
			++handovers;
			done(release == kRelT, "switched");
		};
		io.commit = [&](const auto& from, const auto& to) {
			++commits;
			return std::string(from == kRelR && to == kRelT ? "" : "wrong direction");
		};
		int64_t now = kT0;
		Run run(io, sim.spec, 3, now);
		for (int i = 0; i < 400 && At(run, now) != "observe/"; ++i) {
			sim.Pump();
			roll.Tick(now);
			run.Tick(now);
			now += 1000;
		}
		TEST_ASSERT_EQUALS(At(run, now), std::string("observe/"));
		TEST_ASSERT_EQUALS(handovers, 1);
		TEST_ASSERT_EQUALS(commits, 0);
		std::string error;
		auto resumed = Run::Resume(io, sim.Deploy(), now, error);
		TEST_ASSERT(resumed != nullptr);
		if (!resumed) {
			return;
		}
		int status = 0;
		TEST_ASSERT(resumed->Commit(now, status, error));
		TEST_ASSERT(Drive(sim, *resumed, now, [&] { return !resumed->Active(); }));
		TEST_ASSERT_EQUALS(resumed->State(), std::string("committed"));
		TEST_ASSERT_EQUALS(commits, 1);
		TEST_ASSERT_EQUALS(handovers, 1);
		TEST_ASSERT(!resumed->Rollback("Tester", "", now, status, error));
	}

	void SpecTest()
	{
		namespace dp = hs::control::deploy;
		dp::Plan plan;
		plan.from           = kRelR;
		plan.to             = kRelT;
		plan.canary         = dp::Zone{};
		plan.canary->short_name = "qeynos";
		plan.canary->instance   = 2;
		plan.canary_host    = "zonehost-zh1";
		plan.publishes_held = true;
		plan.rows.push_back(dp::Row{"content_layout", dp::Result::Held, "", json{{"r", "aaa"}, {"t", "bbb"}}});
		plan.migrations     = json{{"expand", json::array()}, {"data", json::array({"2026_x"})}};
		dp::Settings settings;
		settings.canary_minutes = 7;
		auto s = dp::SpecOf(5, plan, json::object(), settings, "Tester", "web");
		TEST_ASSERT_EQUALS(s.id, static_cast<uint64_t>(5));
		TEST_ASSERT_EQUALS(s.canary_zone, std::string("qeynos"));
		TEST_ASSERT_EQUALS(s.canary_instance, static_cast<uint32_t>(2));
		TEST_ASSERT_EQUALS(s.canary_process, std::string("zonehost-zh1"));
		TEST_ASSERT(s.hold);
		TEST_ASSERT(s.layouts_differ);
		TEST_ASSERT(s.data_entries);
		TEST_ASSERT_EQUALS(s.canary_minutes, 7);
		TEST_ASSERT_EQUALS(s.mode, std::string("shadow"));

		// the hold asked for with equal layouts: held, nothing built; the canary's minutes and mode from the options
		plan.publishes_held         = false;
		plan.options.hold_publishes = true;
		plan.options.canary_minutes = 0;
		plan.options.mode           = "bytes";
		plan.rows[0].data           = json{{"r", "aaa"}, {"t", "aaa"}};
		plan.migrations             = json::object();
		s = dp::SpecOf(5, plan, json::object(), settings, "Tester", "web");
		TEST_ASSERT(s.hold);
		TEST_ASSERT(!s.layouts_differ);
		TEST_ASSERT(!s.data_entries);
		TEST_ASSERT_EQUALS(s.canary_minutes, 0);
		TEST_ASSERT_EQUALS(s.mode, std::string("bytes"));

		dp::RunSpec back;
		std::string error;
		TEST_ASSERT(dp::RunSpec::Parse(s.Json(), back, error));
		TEST_ASSERT(back.Json() == s.Json());
		TEST_ASSERT(!dp::RunSpec::Parse(json::object(), back, error));
		TEST_ASSERT(!error.empty());

		// the options' JSON carries them (hs_deploys.options)
		const auto o = plan.options.Json();
		TEST_ASSERT(o.value("hold_publishes", false));
		TEST_ASSERT_EQUALS(o.value("canary_minutes", -1), 0);
		TEST_ASSERT_EQUALS(o.value("mode", std::string()), std::string("bytes"));
		TEST_ASSERT(dp::Options{}.Json()["canary_minutes"].is_null());
	}

	void ForwardTest()
	{
		Sim     sim;
		int64_t now = kT0;
		Run     run(sim.Io(), sim.spec, 3, now);
		TEST_ASSERT(Drive(sim, run, now, [&] { return Waiting(run); }));

		// expand: a one-shot of T's world, its GTIDs before and after
		TEST_ASSERT_EQUALS(sim.Starts("deploy-1-expand"), 1);
		TEST_ASSERT(sim.starts[0]["args"] == json::array({"database:updates", "--phase", "expand"}));
		TEST_ASSERT_EQUALS(sim.starts[0].value("bin", std::string()), std::string("world"));
		TEST_ASSERT_EQUALS(sim.starts[0].value("release", std::string()), std::string(kRelT));
		TEST_ASSERT_EQUALS(sim.starts[0].value("restart", std::string()), std::string("never"));
		TEST_ASSERT_EQUALS(sim.row.value("gtid_before_expand", std::string()), std::string("0-1-1"));
		TEST_ASSERT_EQUALS(sim.row.value("gtid_after_expand", std::string()), std::string("0-1-2"));
		// the hold taken, kept
		TEST_ASSERT_EQUALS(sim.hold_owner, static_cast<uint64_t>(1));
		TEST_ASSERT(!sim.HoldCall("release 1"));
		// no segments built (same layouts), T host started on the spare block with H5-8's spec
		TEST_ASSERT_EQUALS(sim.Starts("deploy-1-segments"), 0);
		TEST_ASSERT_EQUALS(sim.Starts("zonehost-" + THost()), 1);
		for (const auto& s : sim.starts) {
			if (s.value("name", std::string()) == "zonehost-" + THost()) {
				TEST_ASSERT(s == hs::control::HostRoll::TSpec(THost(), "zh1", kRelT));
			}
		}
		// the slot reserved, then freed; the canary on T
		TEST_ASSERT(!sim.reserves.empty());
		TEST_ASSERT(sim.reserves.front().count(THost()) == 1);
		TEST_ASSERT(sim.reserves.back().empty());
		TEST_ASSERT_EQUALS(sim.moves.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(sim.moves[0], "qeynos@0->" + THost());
		TEST_ASSERT_EQUALS(sim.ZoneOn("qeynos"), THost());
		// waiting at the roll: paused, recorded, audited
		TEST_ASSERT_EQUALS(run.State(), std::string("paused"));
		TEST_ASSERT_EQUALS(sim.row.value("state", std::string()), std::string("paused"));
		TEST_ASSERT(sim.row.value("active", false));
		TEST_ASSERT(std::find(sim.audits.begin(), sim.audits.end(), "deploy.canary ok") != sim.audits.end());
		const auto j = run.Json(now);
		TEST_ASSERT_EQUALS(j["waiting"].get<std::string>(), std::string("roll"));
		TEST_ASSERT_EQUALS(j["t_host"].get<std::string>(), THost());
		// the canary ran at least canary_minutes
		for (const auto& [seq, s] : sim.steps) {
			if (s.phase == "canary" && s.target == "watch") {
				TEST_ASSERT_EQUALS(s.state, std::string("done"));
				TEST_ASSERT(s.ended_ms - s.detail["from_ms"].get<int64_t>() >= 60000);
			}
			if (s.phase == "control") {
				TEST_ASSERT_EQUALS(s.state, std::string("skipped"));
			}
			TEST_ASSERT(seq >= 1);
		}
		// resume refuses (the roll is D5-6c's); pause too (paused already)
		int         status = 0;
		std::string error;
		TEST_ASSERT(!run.Continue("Tester", now, status, error));
		TEST_ASSERT_EQUALS(status, 501);
		TEST_ASSERT(!run.Pause("Tester", now, status, error));
		TEST_ASSERT_EQUALS(status, 409);
		// the record's seqs follow the plan and stage rows
		TEST_ASSERT(sim.steps.count(3) == 1);
		TEST_ASSERT_EQUALS(sim.steps[3].phase, std::string("expand"));
	}

	// An hs-control restart at every phase up to the canary (and while it waits at the roll): the run is rebuilt from
	// the recorded steps and goes on; nothing is started twice and the hold stays.
	void RestartEveryPhaseTest()
	{
		const std::vector<std::string> points{"expand/", "segments/hold", "segments/build", "canary/start", "canary/move",
		                                      "canary/watch", "roll/"};
		for (const auto& point : points) {
			for (int delay = 0; delay < 3; ++delay) {
				Sim     sim(true);
				int64_t now = kT0;
				auto    run = std::make_unique<Run>(sim.Io(), sim.spec, 3, now);
				TEST_ASSERT(Drive(sim, *run, now, [&] { return At(*run, now) == point; }));
				for (int i = 0; i < delay; ++i) {
					sim.Pump();
					run->Tick(now);
					now += 1000;
				}
				// hs-control stops: answers in flight are lost; what the node does goes on
				run.reset();
				sim.answers.clear();
				sim.FinishShots();
				now += 5000;
				std::string error;
				run = Run::Resume(sim.Io(), sim.Deploy(), now, error);
				TEST_ASSERT(run != nullptr);
				if (!run) {
					continue;
				}
				TEST_ASSERT(Drive(sim, *run, now, [&] { return Waiting(*run) || !run->Active(); }));
				const auto where = point + fmt::format(" (+{})", delay);
				if (!Waiting(*run)) {
					std::fprintf(stderr, "restart at %s: %s %s\n", where.c_str(), run->State().c_str(), run->Message().c_str());
				}
				TEST_ASSERT(Waiting(*run));
				TEST_ASSERT_EQUALS(sim.Starts("deploy-1-expand"), 1);
				TEST_ASSERT_EQUALS(sim.Starts("deploy-1-segments"), 1);
				TEST_ASSERT_EQUALS(sim.Starts("zonehost-" + THost()), 1);
				TEST_ASSERT_EQUALS(sim.hold_owner, static_cast<uint64_t>(1));
				TEST_ASSERT(!sim.HoldCall("release 1"));
				TEST_ASSERT_EQUALS(sim.ZoneOn("qeynos"), THost());
				TEST_ASSERT(sim.stops.empty());
				TEST_ASSERT(sim.moves.size() >= 1 && sim.moves.size() <= 2);
				TEST_ASSERT_EQUALS(run->State(), std::string("paused"));
			}
		}
	}

	// proc.start's answer lost and the one-shot ended before the restart: its exit is taken, not a second run
	void LostExitAdoptedTest()
	{
		Sim     sim;
		int64_t now = kT0;
		auto    run = std::make_unique<Run>(sim.Io(), sim.spec, 3, now);
		TEST_ASSERT(Drive(sim, *run, now, [&] { return sim.Starts("deploy-1-expand") == 1; }));
		run.reset();
		sim.answers.clear();
		sim.shot_status["expand"] = 3;
		sim.FinishShots();
		std::string error;
		run = Run::Resume(sim.Io(), sim.Deploy(), now, error);
		TEST_ASSERT(run != nullptr);
		TEST_ASSERT(Drive(sim, *run, now, [&] { return !run->Active(); }));
		TEST_ASSERT_EQUALS(sim.Starts("deploy-1-expand"), 1);
		TEST_ASSERT_EQUALS(run->State(), std::string("rolled_back"));
		TEST_ASSERT(run->Json(now)["rollback_reason"].get<std::string>().find("exit 3") != std::string::npos);
	}

	// T crashes during the canary: the automatic rollback stops it, releases the hold, ends rolled_back
	void CanaryCrashTest()
	{
		Sim     sim;
		int64_t now = kT0;
		Run     run(sim.Io(), sim.spec, 3, now);
		TEST_ASSERT(Drive(sim, run, now, [&] { return At(run, now) == "canary/watch"; }));
		TEST_ASSERT(!Drive(sim, run, now, [&] { return At(run, now) != "canary/watch"; }, 5));
		TEST_ASSERT(run.Active());
		sim.Ended("zonehost-" + THost(), nullptr, "SIGKILL", "crash", "backoff");
		TEST_ASSERT(!Drive(sim, run, now, [&] { return !run.Active(); }, 4));
		TEST_ASSERT_EQUALS(sim.hold_owner, static_cast<uint64_t>(1));
		(*sim.Host("zh1"))["zones"] = (*sim.Host(THost()))["zones"]; // backup takes over
		TEST_ASSERT(Drive(sim, run, now, [&] { return !run.Active(); }, 60));
		TEST_ASSERT_EQUALS(run.State(), std::string("rolled_back"));
		TEST_ASSERT(run.Json(now)["rollback_reason"].get<std::string>().find("the canary failed") != std::string::npos);
		TEST_ASSERT(sim.HoldCall("release 1"));
		TEST_ASSERT_EQUALS(sim.hold_owner, static_cast<uint64_t>(0));
		TEST_ASSERT(std::find(sim.stops.begin(), sim.stops.end(), "zonehost-" + THost()) != sim.stops.end());
		TEST_ASSERT_EQUALS(sim.Proc("zonehost-" + THost())->value("state", std::string()), std::string("stopped"));
		TEST_ASSERT_EQUALS(sim.row.value("state", std::string()), std::string("rolled_back"));
		TEST_ASSERT(!sim.row.value("active", true));
		TEST_ASSERT(sim.row.contains("ended_ms"));
		TEST_ASSERT(std::find(sim.audits.begin(), sim.audits.end(), "deploy.rollback ok") != sim.audits.end());
		TEST_ASSERT(std::find(sim.audits.begin(), sim.audits.end(), "deploy.rolled_back ok") != sim.audits.end());
		TEST_ASSERT_EQUALS(sim.Starts("deploy-1-retire"), 0); // no layout of T's was built
		TEST_ASSERT(sim.reserves.back().empty());
		// a restart under the T host's watch: another pid fails it the same way
		Sim     sim2;
		int64_t now2 = kT0;
		Run     run2(sim2.Io(), sim2.spec, 3, now2);
		TEST_ASSERT(Drive(sim2, run2, now2, [&] { return At(run2, now2) == "canary/watch"; }));
		TEST_ASSERT(!Drive(sim2, run2, now2, [&] { return At(run2, now2) != "canary/watch"; }, 3));
		(*sim2.Proc("zonehost-" + THost()))["pid"] = 999;
		TEST_ASSERT(Drive(sim2, run2, now2, [&] { return !run2.Active(); }, 60));
		TEST_ASSERT_EQUALS(run2.State(), std::string("rolled_back"));
		TEST_ASSERT_EQUALS(sim2.ZoneOn("qeynos"), std::string("zh1")); // moved back before the stop
	}

	void MissingCanaryTest()
	{
		Sim     sim;
		int64_t now = kT0;
		Run     run(sim.Io(), sim.spec, 3, now);
		TEST_ASSERT(Drive(sim, run, now, [&] { return At(run, now) == "canary/watch"; }));
		sim.Ended("zonehost-" + THost(), nullptr, "SIGKILL", "crash", "backoff");
		auto& zones = (*sim.Host("zh1"))["zones"];
		zones = (*sim.Host(THost()))["zones"];
		zones[0]["instance_id"] = 1;
		TEST_ASSERT(Drive(sim, run, now, [&] { return run.Paused(); }, 70));
		TEST_ASSERT(run.Active());
		TEST_ASSERT_EQUALS(sim.hold_owner, static_cast<uint64_t>(1));
		TEST_ASSERT(!sim.HoldCall("release 1"));
		zones[0]["instance_id"] = 0;
		zones[0]["state"] = "starting";
		int status = 0;
		std::string error;
		TEST_ASSERT(run.Rollback("Tester", "", now, status, error));
		TEST_ASSERT(!Drive(sim, run, now, [&] { return !run.Active(); }, 5));
		TEST_ASSERT_EQUALS(sim.hold_owner, static_cast<uint64_t>(1));
		zones[0]["state"] = "running";
		TEST_ASSERT(Drive(sim, run, now, [&] { return !run.Active(); }, 30));
		TEST_ASSERT_EQUALS(run.State(), std::string("rolled_back"));
		TEST_ASSERT(sim.HoldCall("release 1"));
	}

	void ExpandFailsTest()
	{
		Sim sim;
		sim.shot_status["expand"] = 1;
		int64_t now = kT0;
		Run     run(sim.Io(), sim.spec, 3, now);
		TEST_ASSERT(Drive(sim, run, now, [&] { return !run.Active(); }));
		TEST_ASSERT_EQUALS(run.State(), std::string("rolled_back"));
		TEST_ASSERT_EQUALS(sim.starts.size(), static_cast<size_t>(1));
		TEST_ASSERT(sim.hold_calls.empty()); // never taken: nothing to release
		TEST_ASSERT(sim.moves.empty());
		TEST_ASSERT(sim.stops.empty());
		TEST_ASSERT_EQUALS(sim.ZoneOn("qeynos"), std::string("zh1"));
	}

	// POST rollback during the canary: the zone back on R, T stopped, T's layout retired, the hold released
	void ManualRollbackTest()
	{
		Sim     sim(true);
		int64_t now = kT0;
		Run     run(sim.Io(), sim.spec, 3, now);
		TEST_ASSERT(Drive(sim, run, now, [&] { return At(run, now) == "canary/watch"; }));
		TEST_ASSERT_EQUALS(sim.Starts("deploy-1-segments"), 1);
		for (const auto& s : sim.starts) {
			if (s.value("name", std::string()) == "deploy-1-segments") {
				TEST_ASSERT(s["args"] == json::array({"content:build-segments"}));
			}
		}
		int         status = 0;
		std::string error;
		TEST_ASSERT(run.Rollback("Tester", "testing", now, status, error));
		TEST_ASSERT(Drive(sim, run, now, [&] { return !run.Active(); }, 120));
		TEST_ASSERT_EQUALS(run.State(), std::string("rolled_back"));
		TEST_ASSERT_EQUALS(sim.ZoneOn("qeynos"), std::string("zh1"));
		TEST_ASSERT_EQUALS(sim.moves.back(), std::string("qeynos@0->zh1"));
		TEST_ASSERT(std::find(sim.stops.begin(), sim.stops.end(), THost()) != sim.stops.end()); // host.shutdown first
		TEST_ASSERT_EQUALS(sim.Starts("deploy-1-retire"), 1);
		for (const auto& s : sim.starts) {
			if (s.value("name", std::string()) == "deploy-1-retire") {
				TEST_ASSERT(s["args"] == json::array({"content:retire-layout", "own"}));
				TEST_ASSERT_EQUALS(s.value("release", std::string()), std::string(kRelT));
			}
		}
		TEST_ASSERT_EQUALS(sim.hold_owner, static_cast<uint64_t>(0));
		const auto reason = run.Json(now)["rollback_reason"].get<std::string>();
		TEST_ASSERT(reason.find("testing") != std::string::npos && reason.find("Tester") != std::string::npos);
		// ended: nothing more
		TEST_ASSERT(!run.Rollback("Tester", "", now, status, error));
		TEST_ASSERT_EQUALS(status, 409);
	}

	// No R host takes the zone: the rollback stops (paused, still active, the hold kept); POST rollback again finishes
	void RollbackFailsTest()
	{
		Sim     sim;
		int64_t now = kT0;
		Run     run(sim.Io(), sim.spec, 3, now);
		TEST_ASSERT(Drive(sim, run, now, [&] { return Waiting(run); }));
		(*sim.Host("zh1"))["accepting"] = false;
		int         status = 0;
		std::string error;
		TEST_ASSERT(run.Rollback("Tester", "", now, status, error));
		TEST_ASSERT(Drive(sim, run, now, [&] { return run.Paused(); }, 30));
		TEST_ASSERT(run.Active());
		TEST_ASSERT_EQUALS(run.State(), std::string("paused"));
		TEST_ASSERT_EQUALS(sim.hold_owner, static_cast<uint64_t>(1));
		TEST_ASSERT_EQUALS(sim.ZoneOn("qeynos"), THost());
		TEST_ASSERT(std::find(sim.audits.begin(), sim.audits.end(), "deploy.rollback failed") != sim.audits.end());
		TEST_ASSERT(!run.Continue("Tester", now, status, error)); // only POST rollback runs it again
		TEST_ASSERT_EQUALS(status, 409);
		// a restart keeps it stopped
		std::string rerr;
		auto        again = Run::Resume(sim.Io(), sim.Deploy(), now, rerr);
		TEST_ASSERT(again != nullptr);
		TEST_ASSERT(again->Paused());
		TEST_ASSERT(!Drive(sim, *again, now, [&] { return !again->Paused(); }, 5));
		TEST_ASSERT_EQUALS(sim.ZoneOn("qeynos"), THost());
		(*sim.Host("zh1"))["accepting"] = true;
		TEST_ASSERT(again->Rollback("Tester", "", now, status, error));
		TEST_ASSERT(Drive(sim, *again, now, [&] { return !again->Active(); }, 120));
		TEST_ASSERT_EQUALS(again->State(), std::string("rolled_back"));
		TEST_ASSERT_EQUALS(sim.ZoneOn("qeynos"), std::string("zh1"));
		TEST_ASSERT_EQUALS(sim.hold_owner, static_cast<uint64_t>(0));
	}

	void RestartInRollbackTest()
	{
		Sim     sim(true);
		int64_t now = kT0;
		auto    run = std::make_unique<Run>(sim.Io(), sim.spec, 3, now);
		TEST_ASSERT(Drive(sim, *run, now, [&] { return At(*run, now) == "canary/watch"; }));
		int         status = 0;
		std::string error;
		TEST_ASSERT(run->Rollback("Tester", "", now, status, error));
		TEST_ASSERT(Drive(sim, *run, now, [&] { return At(*run, now) == "rollback/stop"; }, 60));
		run.reset();
		sim.answers.clear();
		run = Run::Resume(sim.Io(), sim.Deploy(), now, error);
		TEST_ASSERT(run != nullptr);
		TEST_ASSERT_EQUALS(run->State(), std::string("rolling_back"));
		TEST_ASSERT(Drive(sim, *run, now, [&] { return !run->Active(); }, 120));
		TEST_ASSERT_EQUALS(run->State(), std::string("rolled_back"));
		TEST_ASSERT_EQUALS(sim.Starts("deploy-1-retire"), 1);
		TEST_ASSERT_EQUALS(sim.hold_owner, static_cast<uint64_t>(0));
		TEST_ASSERT_EQUALS(sim.ZoneOn("qeynos"), std::string("zh1"));
	}

	// hs-control stopped after a step failed and before the rollback was recorded: the rollback begins at the resume
	void FailedBeforeRollbackTest()
	{
		Sim     sim;
		int64_t now = kT0;
		{
			Run run(sim.Io(), sim.spec, 3, now);
			TEST_ASSERT(Drive(sim, run, now, [&] { return At(run, now) == "canary/start"; }));
		}
		for (auto& [seq, s] : sim.steps) {
			if (s.phase == "canary" && s.target == "start") {
				s.state             = "failed";
				s.detail["message"] = "made up";
			}
		}
		sim.answers.clear();
		std::string error;
		auto        run = Run::Resume(sim.Io(), sim.Deploy(), now, error);
		TEST_ASSERT(run != nullptr);
		TEST_ASSERT_EQUALS(run->State(), std::string("rolling_back"));
		TEST_ASSERT(Drive(sim, *run, now, [&] { return !run->Active(); }, 120));
		TEST_ASSERT_EQUALS(run->State(), std::string("rolled_back"));
		TEST_ASSERT_EQUALS(sim.hold_owner, static_cast<uint64_t>(0));
	}

	void HoldBusyTest()
	{
		Sim sim;
		sim.hold_busy = 2;
		int64_t now   = kT0;
		Run     run(sim.Io(), sim.spec, 3, now);
		TEST_ASSERT(Drive(sim, run, now, [&] { return Waiting(run); }));
		TEST_ASSERT_EQUALS(sim.hold_owner, static_cast<uint64_t>(1));
		int takes = 0;
		for (const auto& c : sim.hold_calls) {
			takes += c == "take 1" ? 1 : 0;
		}
		TEST_ASSERT_EQUALS(takes, 3);
		for (const auto& [seq, s] : sim.steps) {
			if (s.phase == "segments" && s.target == "hold") {
				TEST_ASSERT_EQUALS(s.detail.value("busy_tries", 0), 2);
				TEST_ASSERT_EQUALS(s.state, std::string("done"));
			}
		}
		// another deploy's hold: this one fails and rolls back
		Sim sim2;
		sim2.hold_owner = 7;
		int64_t now2    = kT0;
		Run     run2(sim2.Io(), sim2.spec, 3, now2);
		TEST_ASSERT(Drive(sim2, run2, now2, [&] { return !run2.Active(); }));
		TEST_ASSERT_EQUALS(run2.State(), std::string("rolled_back"));
		TEST_ASSERT_EQUALS(sim2.hold_owner, static_cast<uint64_t>(7)); // not ours: not released
		TEST_ASSERT_EQUALS(sim2.Starts("zonehost-" + THost()), 0);
	}

	void HoldNotNeededTest()
	{
		Sim     sim(false, false);
		int64_t now = kT0;
		Run     run(sim.Io(), sim.spec, 3, now);
		TEST_ASSERT(Drive(sim, run, now, [&] { return Waiting(run); }));
		TEST_ASSERT(sim.hold_calls.empty());
		int         status = 0;
		std::string error;
		TEST_ASSERT(run.Rollback("Tester", "", now, status, error));
		TEST_ASSERT(Drive(sim, run, now, [&] { return !run.Active(); }, 120));
		TEST_ASSERT(sim.hold_calls.empty());
		TEST_ASSERT_EQUALS(run.State(), std::string("rolled_back"));
	}

	// Paused: no new step starts; the canary's watch still fails it at once
	void PauseTest()
	{
		Sim     sim;
		int64_t now = kT0;
		Run     run(sim.Io(), sim.spec, 3, now);
		TEST_ASSERT(Drive(sim, run, now, [&] { return At(run, now) == "segments/hold"; }));
		int         status = 0;
		std::string error;
		TEST_ASSERT(run.Pause("Tester", now, status, error));
		TEST_ASSERT_EQUALS(sim.row.value("state", std::string()), std::string("paused"));
		TEST_ASSERT(!Drive(sim, run, now, [&] { return !run.Paused(); }, 20));
		TEST_ASSERT_EQUALS(sim.Starts("zonehost-" + THost()), 0);
		TEST_ASSERT(run.Continue("Tester", now, status, error));
		TEST_ASSERT(Drive(sim, run, now, [&] { return At(run, now) == "canary/watch"; }));
		TEST_ASSERT(run.Pause("Tester", now, status, error));
		// the canary's minutes pass while paused: it does not end
		TEST_ASSERT(!Drive(sim, run, now, [&] { return !run.Paused(); }, 90));
		TEST_ASSERT_EQUALS(At(run, now), std::string("canary/watch"));
		sim.Ended("zonehost-" + THost(), nullptr, "SIGSEGV", "crash", "backoff");
		(*sim.Host("zh1"))["zones"] = (*sim.Host(THost()))["zones"];
		TEST_ASSERT(Drive(sim, run, now, [&] { return !run.Active(); }, 60));
		TEST_ASSERT_EQUALS(run.State(), std::string("rolled_back"));
	}

	void AbortTest()
	{
		Sim     sim;
		int64_t now = kT0;
		Run     run(sim.Io(), sim.spec, 3, now);
		TEST_ASSERT(Drive(sim, run, now, [&] { return At(run, now) == "canary/watch"; }));
		int         status = 0;
		std::string error;
		TEST_ASSERT(run.Abort("Tester", now, status, error));
		sim.Pump();
		TEST_ASSERT(!run.Active());
		TEST_ASSERT_EQUALS(run.State(), std::string("failed"));
		TEST_ASSERT_EQUALS(sim.hold_owner, static_cast<uint64_t>(0));
		TEST_ASSERT(sim.stops.empty());
		TEST_ASSERT_EQUALS(sim.ZoneOn("qeynos"), THost()); // left where it is
		TEST_ASSERT(!sim.row.value("active", true));
		TEST_ASSERT(std::find(sim.audits.begin(), sim.audits.end(), "deploy.abort ok") != sim.audits.end());
		TEST_ASSERT(!run.Abort("Tester", now, status, error));
		TEST_ASSERT_EQUALS(status, 409);
	}

	void EngineTest()
	{
		Sim                         sim;
		hs::control::deploy::Engine engine(sim.Io());
		TEST_ASSERT(engine.Current() == nullptr);
		TEST_ASSERT(engine.Last() == nullptr);
		engine.SetStarting(true);
		TEST_ASSERT(engine.Starting());
		engine.Begin(sim.spec, 3, kT0);
		TEST_ASSERT(!engine.Starting());
		TEST_ASSERT(engine.Current() != nullptr);
		TEST_ASSERT_EQUALS(engine.Current()->Id(), static_cast<uint64_t>(1));
		std::string error;
		TEST_ASSERT(!engine.ResumeFrom(json{{"id", 2}, {"steps", json::array()}}, kT0, error));
		TEST_ASSERT(!error.empty());
		TEST_ASSERT(engine.Current() != nullptr); // the running one stays
		int64_t now = kT0;
		for (int i = 0; i < 400 && !(engine.Current() && engine.Current()->Waiting()); ++i) {
			sim.Pump();
			engine.Tick(now);
			now += 1000;
		}
		TEST_ASSERT(engine.Current() && engine.Current()->Waiting());
		int status = 0;
		TEST_ASSERT(engine.Current()->Abort("Tester", now, status, error));
		TEST_ASSERT(engine.Current() == nullptr);
		TEST_ASSERT(engine.Last() != nullptr);
		TEST_ASSERT_EQUALS(engine.Last()->State(), std::string("failed"));
		// an active deploy found at the start goes on
		Sim                         sim2;
		hs::control::deploy::Engine engine2(sim2.Io());
		TEST_ASSERT(engine2.ResumeFrom(sim2.Deploy(), kT0, error));
		TEST_ASSERT(engine2.Current() != nullptr);
		TEST_ASSERT_EQUALS(sim2.Starts("deploy-1-expand") + static_cast<int>(sim2.answers.size()) >= 1, true);
	}

	void HoldSqlTest()
	{
		namespace ch = hs::content_hold;
		TEST_ASSERT_EQUALS(ch::InsertSql(12, "deploy a -> b"),
			std::string("INSERT INTO `hs_content_holds` (`name`, `reason`, `deploy_id`, `since`) VALUES ('deploy', "
			            "'deploy a -> b', 12, NOW(3))"));
		TEST_ASSERT_EQUALS(ch::DeleteSql(12),
			std::string("DELETE FROM `hs_content_holds` WHERE `name` = 'deploy' AND `deploy_id` = 12"));
		ch::Hold h;
		h.name      = ch::kDeployHold;
		h.deploy_id = 12;
		h.reason    = "deploy 111 -> abc";
		TEST_ASSERT_EQUALS(ch::HeldMessage(h), std::string("content publishes are held by deploy 12 (deploy 111 -> abc)"));
		TEST_ASSERT_EQUALS(ch::HeldMessage(std::vector<ch::Hold>{}), std::string());
		TEST_ASSERT(ch::HeldMessage(std::vector<ch::Hold>{h}).find("deploy 12") != std::string::npos);
		TEST_ASSERT(std::string(ch::kCreateSql).find("CREATE TABLE IF NOT EXISTS `hs_content_holds`") != std::string::npos);

		// migration 38: the content database, expand
		const ManifestEntry* e = nullptr;
		for (const auto& m : manifest_entries_custom) {
			if (m.description == "2026_12_17_hs_content_holds") {
				e = &m;
			}
		}
		TEST_ASSERT(e != nullptr);
		if (!e) {
			return;
		}
		TEST_ASSERT_EQUALS(e->version, 38);
		TEST_ASSERT(e->version <= CUSTOM_BINARY_DATABASE_VERSION);
		TEST_ASSERT(e->content_schema_update);
		TEST_ASSERT(e->phase == MigrationPhase::Expand);
		TEST_ASSERT_EQUALS(e->condition, std::string("empty"));
		TEST_ASSERT(e->check == std::string(ch::kMigrationCheck));
		TEST_ASSERT(e->sql == std::string(ch::kCreateSql));
	}

	// The hold stops the publishes that make a registry version (a new set, or a registry domain's row); policy-only
	// publishes reuse the segments and go on (hot-patch-ops.md 4.5, question 10)
	void RegistryVersionTest()
	{
		hs::content::State   journal, next;
		hs::content::Changes changes;
		journal.set_id = next.set_id = 9;
		changes.keys.emplace_back(hs::content::kDomainPolicy, "a");
		changes.keys.emplace_back(hs::content::kDomainZones, "2");
		changes.keys.emplace_back(hs::content::kDomainPolicyServer, "b");
		TEST_ASSERT(!hs::content::MakesRegistryVersion(journal, next, changes));
		changes.keys.emplace_back(hs::content::kDomainSpells, "40");
		TEST_ASSERT(hs::content::MakesRegistryVersion(journal, next, changes));
		changes.keys.clear();
		changes.keys.emplace_back(hs::content::kDomainAaRank, "1");
		TEST_ASSERT(hs::content::MakesRegistryVersion(journal, next, changes));
		changes.keys.clear();
		next.set_id = 10;
		TEST_ASSERT(hs::content::MakesRegistryVersion(journal, next, changes));
	}
};
