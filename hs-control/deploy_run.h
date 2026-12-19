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

// A running deploy through its canary (docs/server/hot-patch-ops.md 7.2 phases 3-6 and 7.6, slice D5-6b). The plan
// and the stage (phases 1-2) are D5-6a's (deploy_plan.h, api/deploys.cpp); POST deploys without dry_run records them
// with the deploy row (active) and hands the run to this class. Its steps, in order, each one row of hs_deploy_steps
// (phase, target), written when it starts and when it ends:
//
//   expand   ""          T's `world database:updates --phase expand` (with T's EnsureDdl statements), a one-shot
//                        process hs-node starts from T's release folder; the GTID before and after it in hs_deploys
//   control  ""          skipped: T's control_api and node_protocol are this hs-control's (POST deploys refuses a plan
//                        that needs hs-control on T first: hs-node cannot start hs-control from another release yet)
//   segments "hold"      the publish hold (hs_content_holds, common/hs_content_hold.h) when the content layouts differ
//                        or the deploy asked for it (hold_publishes); else skipped
//   segments "build"     T's `world content:build-segments` when the content build hashes differ; else skipped
//   canary   "start"     a T host (H5-8's HostRoll::TSpec and name: <base>-<t7>) on the canary's R host's node, on the
//                        spare block; adopted when it is connected on T already; done once it said hello and accepts
//   canary   "move"      S5-17's planned move of the canary zone to it (one slot reserved there meanwhile), tried twice
//   canary   "watch"     deploy.canary_minutes (or the deploy's canary_minutes); T's data entries' first pass
//                        (`--phase data --data-warmup`) runs meanwhile when T brings any. The canary fails when the T
//                        host exits or is restarted (its pid changes), or its link is down for kLinkLostS
//   roll     ""          the canary passed: the deploy waits, paused (the roll, world, observe and commit are D5-6c)
//
// Any failure of these, and POST deploys/{id}/rollback, roll back (7.6, before commit):
//
//   rollback "move-back" every zone on the T host moves back to the canary's R host (else another R host that
//                        accepts), each tried twice; a T host that is gone has nothing to move
//   rollback "stop"      the T host stops (host.shutdown, then hs-node's stop: not restarted)
//   rollback "retire"    when the build step ran: T's `world content:retire-layout own` (hot-patch-ops.md 4.5.1), once
//                        no process of this deploy runs
//   rollback "hold"      the publish hold deleted (when it was taken or asked for)
//
// and the deploy ends rolled_back (inactive). A rollback step that fails pauses the deploy (still active, the hold
// kept): POST rollback again runs it again. T's data entries have nothing to mark stale before commit: the warm-up
// records nothing (5.1 rule 2; D5-6c's full pass is the first that does).
//
// Resume: every step is safe to run twice, and what a step needs to go on (a one-shot's node, process and pid; the T
// host; the watch's start and the T host's pid) is in its detail. After an hs-control restart, Engine::ResumeFrom
// rebuilds the run from hs_deploys and hs_deploy_steps (the plan step's detail holds the RunSpec) and goes on at the
// step it was in. The publish hold, being a row, holds throughout.
//
// No sockets, clocks or SQL here: everything goes through Io (hs-control/main.cpp; stand-ins in
// tests/deploy_resume_test.h). Everything runs on the event loop's thread.

#include "hs-control/deploys.h"
#include "hs-control/host_roll.h"

#include "common/json/json.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace hs::control::deploy {

// What the run takes from its plan and options; saved in the plan step's detail ("run") for a resume.
struct RunSpec {
	uint64_t    id = 0;
	std::string from, to;              // R and T, release folder names
	std::string canary_zone;           // short name; "" no canary (no zone on an R host)
	uint32_t    canary_instance = 0;
	std::string canary_process;        // the canary's R host as hs-node names it (the plan's canary_host)
	bool        hold           = false; // take the publish hold
	bool        layouts_differ = false; // build T's segments, and retire T's layout on a rollback
	bool        data_entries   = false; // T brings data entries: their warm-up during the canary
	int         canary_minutes = 10;
	bool        full_roll = false; // old persisted D5-6b runs stop after the canary
	bool        zones_only = false;
	bool        cold_ok = false;
	int         rollback_minutes = 30;
	int         parallel_moves = 2;
	std::string mode           = "shadow"; // S5-17's move mode
	std::string by;
	std::string source;

	nlohmann::json Json() const;
	static bool    Parse(const nlohmann::json& j, RunSpec& out, std::string& error);
};

// The spec of a plan: canary, hold (layout differs, or options.hold_publishes), build, data entries, minutes, mode.
RunSpec SpecOf(uint64_t id, const Plan& plan, const json& t_manifest, const Settings& settings, const std::string& by,
               const std::string& source);

class Run {
public:
	using json = nlohmann::json;
	using Done = std::function<void(bool ok, const std::string& message)>;

	static constexpr int64_t  kStartTimeoutS     = 180;  // the T host's start and hello
	static constexpr int64_t  kExpandTimeoutS    = 1800; // the expand runner waits up to 600 s for hs_migrations
	static constexpr int64_t  kSegmentsTimeoutS  = 900;
	static constexpr int64_t  kRetireTimeoutS    = 300;
	static constexpr int64_t  kWarmupTimeoutS    = 3600;
	static constexpr int64_t  kRetryS            = 10;   // a move's second try, a refused move, a busy hold
	static constexpr int64_t  kHoldRetryS        = 2;
	static constexpr int64_t  kLinkLostS         = 15;   // the T host's link down this long fails the canary
	static constexpr int64_t  kStopTimeoutS      = 180;
	static constexpr uint32_t kMoveTries         = HostRoll::kMoveTries;
	static constexpr uint32_t kMaxRefusals       = 30;   // moves refused before they reached the source host
	static constexpr int      kMaxBackLoops      = 3;    // stop found zones on T again: back to move-back

	enum class HoldResult { Ok, Busy, Failed };
	struct Io {
		HostRoll* roll = nullptr;
		std::function<void(const std::string&, const std::string&, Done)> handover;
		std::function<std::string(const std::string&, const std::string&)> commit;
		// GET cluster's hosts (Cluster::Json()["hosts"]): host, process, node, connected, accepting, release, zones
		std::function<json()> hosts;
		// GET processes' nodes (NodeLinks::Json()["nodes"]): node, connected, releases, processes, exits, port_pool
		std::function<json()> nodes;
		// proc.start {spec} on that node: ok, message, the process (ProcJson: pid)
		std::function<void(const std::string& node, json spec,
		                   std::function<void(bool ok, const std::string& message, const json& proc)> done)> start;
		// proc.stop of a process (hs-node does not restart it)
		std::function<void(const std::string& node, const std::string& process, Done done)> stop_process;
		// a zone host stopped as hsctl proc stop does (host.shutdown first; not restarted)
		std::function<void(const std::string& host, Done done)> stop_host;
		// S5-17's planned move of a running zone to `target`
		std::function<void(const std::string& zone, uint32_t instance_id, const std::string& target,
		                   const std::string& mode, std::function<void(HostRoll::MoveResult)> done)> move;
		// Cluster::SetRollHold: slots kept free on a host for the moves still to come; {} none
		std::function<void(const std::map<std::string, uint32_t>& reserve)> reserve;
		// the publish hold: take or release it for deploy `id` (common/hs_content_hold.h), on a worker
		std::function<void(bool take, uint64_t id, const std::string& reason,
		                   std::function<void(HoldResult, const std::string& message)> done)> content_hold;
		// @@GLOBAL.gtid_current_pos ("" without a binary log), on a worker
		std::function<void(std::function<void(const std::string& gtid)> done)> gtid;
		// hs_deploys' row: {state, active, ended_ms?, gtid_before_expand?, gtid_after_expand?}; in order
		std::function<void(uint64_t id, const json& row)> save_row;
		// hs_deploy_steps' row (insert or update by seq); in order
		std::function<void(uint64_t id, int seq, const StepRecord& step)> save_step;
		// the WebSocket topic deploy/<id>; may be null
		std::function<void(uint64_t id, const json& event)> publish;
		// a log line (warning true: LogWarning); may be null
		std::function<void(bool warning, const std::string& line)> log;
		// an audit row (action, result "ok"|"failed", message) under the deploy's admin; may be null
		std::function<void(const std::string& action, const std::string& result, const std::string& message)> audit;
	};

	// A new run: the plan and stage rows are written (seq 1 to next_seq - 1).
	Run(Io io, RunSpec spec, int next_seq, int64_t now_ms);
	// A run of a recorded deploy (GetDeploy's JSON: the row and its steps); nullptr with `error` when it cannot go on.
	static std::unique_ptr<Run> Resume(Io io, const json& deploy, int64_t now_ms, std::string& error);

	void Tick(int64_t now_ms);

	// POST deploys/{id}/pause, resume, rollback, abort. False with the reason (and an HTTP status) when refused.
	bool Pause(const std::string& by, int64_t now_ms, int& status, std::string& error);
	bool Continue(const std::string& by, int64_t now_ms, int& status, std::string& error);
	bool Rollback(const std::string& by, const std::string& why, int64_t now_ms, int& status, std::string& error);
	bool Abort(const std::string& by, int64_t now_ms, int& status, std::string& error);

	uint64_t           Id() const { return m_spec.id; }
	const RunSpec&     Spec() const { return m_spec; }
	const std::string& State() const { return m_state; }  // running paused rolling_back rolled_back failed
	bool Commit(int64_t now_ms, int& status, std::string& error);
	bool               Active() const { return m_state != "committed" && m_state != "rolled_back" && m_state != "failed"; }
	bool               Waiting() const { return m_waiting; } // the canary passed: waiting for D5-6c's roll
	bool               Paused() const { return m_paused; }
	const std::string& Message() const { return m_message; }
	json               Json(int64_t now_ms) const;

private:
	struct Task {
		std::string phase, target;
		std::string state = "pending"; // pending running done failed skipped
		int         seq   = 0;
		int64_t     started_ms = 0;
		int64_t     ended_ms   = 0;
		json        detail     = json::object();
		bool        asked      = false; // a request of this step is out (not kept across a restart)
		int64_t     next_ms    = 0;     // no new request before
	};
	enum class Shot { Pending, Ok, Failed };

	Run(Io io, RunSpec spec);
	void   BuildTasks();
	Task*  Find(const std::string& phase, const std::string& target);
	Task*  Current();
	void   Begin(Task& t, int64_t now_ms);
	void   End(Task& t, const std::string& state, int64_t now_ms, const std::string& message = "");
	void   Write(Task& t);
	void   SaveRow(int64_t now_ms, const json& extra = json::object());
	void   Note(bool warning, const std::string& line) const;
	void   Publish(int64_t now_ms) const;
	void   Audit(const std::string& action, const std::string& result, const std::string& message) const;
	void   Fail(Task& t, const std::string& why, int64_t now_ms);
	void   StartRollback(const std::string& why, bool automatic, int64_t now_ms);
	void   Finish(const std::string& state, int64_t now_ms);

	void   StepExpand(Task& t, int64_t now_ms);
	void   StepHold(Task& t, bool take, int64_t now_ms);
	void   StepShotTask(Task& t, const std::string& what, const std::vector<std::string>& args, int64_t timeout_s,
	                    int64_t now_ms);
	void   StepStartT(Task& t, int64_t now_ms);
	void   StepMove(Task& t, int64_t now_ms);
	void   StepWatch(Task& t, int64_t now_ms);
	void   StepRoll(Task& t, int64_t now_ms);
	void   StepWorld(Task& t, int64_t now_ms);
	void   StepObserve(Task& t, int64_t now_ms);
	void   StepWait(Task& t, int64_t now_ms);
	void   StepMoveBack(Task& t, int64_t now_ms);
	void   StepStop(Task& t, int64_t now_ms);
	void   StepRetire(Task& t, int64_t now_ms);

	// A one-shot process of T's world (`d` holds its node, process, pid, started_ms): Pending while it runs.
	Shot   OneShot(Task& t, json& d, const std::string& what, const std::vector<std::string>& args, int64_t timeout_s,
	               int64_t now_ms, std::string& message);
	std::string NodeWithT() const;
	json   HostOf(const json& hosts, const std::string& name) const;
	json   ProcOf(const std::string& node, const std::string& process) const;
	json   ExitOf(const std::string& node, const std::string& process, int64_t pid) const;
	bool   AnyShotRunning() const;
	int64_t LastExitPid(const std::string& node, const std::string& process) const; // 0: none
	std::string THost() const;     // the canary's T host ("" before canary/start chose it)
	std::string RHost() const;     // the canary's R host by its cluster name

	Io          m_io;
	RunSpec     m_spec;
	std::vector<Task> m_tasks;
	size_t      m_rollback_from = 0; // the first rollback task's index
	bool        m_rolling  = false;
	bool        m_paused   = false;
	bool        m_waiting  = false;
	std::string m_state    = "running";
	std::string m_message;
	std::string m_rollback_reason;
	int         m_next_seq = 1;
	int         m_back_loops = 0;
	int64_t     m_now_ms   = 0;
	int64_t     m_watched_ms = -1; // the tick whose first pass ran the watch
	int64_t     m_started_ms = 0;
	uint32_t    m_generation = 1; // a callback from before a rollback or abort is dropped
};

// The running deploy of this hs-control (at most one: hs_deploys.active), with the Io every run gets.
class Engine {
public:
	explicit Engine(Run::Io io) : m_io(std::move(io)) {}

	Run*  Current() { return m_run && m_run->Active() ? m_run.get() : nullptr; }
	Run*  Last() { return m_run.get(); } // the current one, or the last that ended here
	void  Begin(RunSpec spec, int next_seq, int64_t now_ms);
	// An active deploy found at hs-control's start (GetDeploy's JSON)
	bool  ResumeFrom(const nlohmann::json& deploy, int64_t now_ms, std::string& error);
	void  Tick(int64_t now_ms);
	bool  Starting() const { return m_starting; }
	void  SetStarting(bool starting) { m_starting = starting; } // a POST deploys between its checks and Begin

private:
	Run::Io              m_io;
	std::unique_ptr<Run> m_run;
	bool                 m_starting = false;
};

} // namespace hs::control::deploy
