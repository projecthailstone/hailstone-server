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

// World restarts (docs/server/hot-patch-ops.md 8.2, slice D5-5): the planned handover from the leading world to a
// standby, as one operation with a result. POST world/handover and hsctl world handover run it now; the deploy's world
// phase (7.2 phase 8, D5-6c) runs it with `release` set to T. The steps, in order:
//
//   1. read     the world rows of hs_holders (kind 1): the leader (role 1) and the standbys (role 2), each alive when it
//               heartbeated within kFreshMs
//   2. standby  (R-W2) with `release`: start world-<sha7> from that release over the node link, wait for its row as a
//               standby (matched by node machine and pid), then stop every other live standby so that this one, not an
//               old-build standby, takes the lock. With `standby` (an entry of hs-node's table): the same with that
//               entry (started if it does not run). Neither: any ready standby, else one is started (a world entry
//               that is not running) and its row waited for. Without `release`, a standby of another build than the
//               leader's is refused unless `any_build` is set
//   3. handover (R-W1) world.handover to the leader on the HsControl link; its reply is "done" (lock released, the
//               process exits) or "refused" with world's reason. Unanswered: the leader rows decide
//   4. leader   wait until another world's row leads (role 1, alive: another holder id, or the old holder id with
//               another holder epoch or pid, as after `force`); `leader_ms` is from the handover's send to then
//               (target kTargetMs). With a target (release or standby), any other world leading fails the run.
//               A new leader on another build, with neither release nor any_build, adds a warning
//   5. serving  wait until hs-control's world link has gone down and come back up (the new leader listens)
//   6. restart  with `restart_ucs` / `restart_login`: proc.restart of every ucs / loginserver entry (8.3, 8.4)
//
// R-W3 (a standby touches no registry file; a takeover from a handover, or a warm takeover, withdraws nothing) is world's
// (common/hs_world_handover.h); R-W4 (zones hold world-bound messages through the gap) is W5-3's HandoverHold.
// Everything here runs on the caller's loop; Env is what it needs from hs-control, and the unit tests fake it.

#include "common/json/json.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace hs::control::world_restart {

using json = nlohmann::json;

constexpr int64_t  kFreshMs  = 5000; // a world row heartbeated within this is alive (world's own check, kStandbyFreshMs)
constexpr uint64_t kTargetMs = 5000; // hot-patch-ops.md 8.2: from the handover to the standby leading

// One world row of hs_holders.
struct WorldRow {
	std::string holder_id;
	int         role   = 0;  // 1 leader, 2 standby, 0 neither
	int64_t     age_ms = -1; // NOW(3) - heartbeat_at, by the DB clock (-1: unknown)
	std::string machine;
	uint32_t    pid = 0;
	std::string build;
	uint64_t    epoch = 0; // the holder epoch: a new one for every process start, so a restarted entry's row differs

	bool Alive() const { return age_ms >= 0 && age_ms <= kFreshMs; }
};
// SELECT holder_id, role, age_ms, machine, pid, build, epoch FROM hs_holders WHERE kind = 1.
std::string WorldRowsSql();

struct Options {
	bool        force = false;          // world hands over with no standby (hs-node restarts it; it leads again)
	std::string standby;                // the entry to lead next: started if needed, every other standby stopped
	                                    // ("": any ready standby, else a world entry that is not running is started)
	std::string node;                   // the node of `standby` or of the release's standby ("": found)
	std::string release;                // a release folder name (a sha, or a dev release's name): the new leader's build
	bool        any_build     = false;  // without release: a standby of another build than the leader's may lead
	bool        restart_ucs   = false;
	bool        restart_login = false;
	std::string admin;                  // who asked, for world's log
	std::string source;                 // api, hsctl, deploy
	uint64_t    standby_wait_ms   = 60000;
	uint64_t    handover_wait_ms  = 15000;
	uint64_t    leader_wait_ms    = 30000;
	uint64_t    serving_wait_ms   = 60000;
	uint64_t    poll_ms           = 200;
};
// The request body: {force, standby, node, release, any_build, restart_ucs, restart_login, standby_wait_s,
// leader_wait_s, serving_wait_s}. Unknown fields and wrong types are refused.
bool ParseOptions(const json& body, Options& out, std::string& error);

// The standby entry a release runs as: "world-" and the release's first 7 characters (a dev release: its name, cut to
// 32). Empty for a name that is no release folder.
std::string ReleaseStandbyName(const std::string& release);
// Its node-link entry: the release's world binary, restarted always, 30 s to stop.
json ReleaseStandbySpec(const std::string& release);

// A process of a node's table (GET processes' "nodes[].processes[]") with its node.
struct Proc {
	std::string node;
	std::string machine;
	json        proc;
};
std::vector<Proc> WorldProcs(const json& nodes, bool commandable_only = true);
std::vector<Proc> ProcsByBin(const json& nodes, const std::string& bin);
// The process (on a node of `row`'s machine) whose pid is the row's.
std::optional<Proc> ProcOfRow(const json& nodes, const WorldRow& row);

class Env {
public:
	virtual ~Env() = default;
	virtual uint64_t NowMs() = 0;
	virtual void     After(uint64_t ms, std::function<void()> fn) = 0;
	// hs_holders' world rows; nullopt when the query failed
	virtual void ReadWorlds(std::function<void(std::optional<std::vector<WorldRow>>)> done) = 0;
	// NodeLinks::Json() (empty object without a node listener)
	virtual json Nodes() = 0;
	// A request on the node link: done(answered, ok, body or {message}, error)
	struct Answer {
		bool        answered = false;
		bool        ok       = false;
		json        body     = json::object();
		std::string error;
		std::string Why() const;
	};
	virtual void NodeRequest(const std::string& node, const std::string& op, json fields, std::function<void(Answer)> done,
		uint64_t timeout_ms) = 0;
	// world.handover on the HsControl link
	virtual void Handover(json body, std::function<void(Answer)> done, uint64_t timeout_ms) = 0;
	virtual bool WorldConnected() = 0;
	virtual void Note(const std::string& line) = 0;
};

struct Result {
	std::string result = "failed";      // done, refused, failed
	std::string stage;                  // where it ended: read, standby, handover, leader, serving, restart, done
	std::string message;
	std::string old_leader, new_leader, new_build;
	std::string standby_started;        // the entry started (node/name), if any
	std::vector<std::string> standbys_stopped;
	int64_t standby_ready_ms  = -1;     // from the start to a standby row (0: one was ready)
	int64_t handover_reply_ms = -1;
	int64_t leader_ms         = -1;     // from the handover's send to another world (another holder, or the same
	                                    // holder id in a new process: a forced handover's restarted entry) leading
	int64_t serving_ms        = -1;     // from the handover's send to hs-control's link to world being up again
	int64_t hosts             = -1;     // zone servers world told (its reply)
	std::vector<std::string> restarted;
	std::vector<std::string> errors;
	std::vector<std::string> steps;     // "<ms> <what>", for the audit and the log

	json ToJson() const;
};

// Runs the steps; `done` is called once, on the Env's loop.
void Run(Env& env, Options options, std::function<void(Result)> done);

} // namespace hs::control::world_restart
