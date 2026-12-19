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

// The drain-based rolling restart of zone hosts onto a release (docs/server/zone-hosts.md H5-8; hot-patch-ops.md
// 6.4 and 7.2 phase 7, which D5-6c's deploy roll builds on). Pairwise, one R host (the old one) at a time:
//
//   1. start   a T host of the new release on R's node: proc.start of releases/<T>/bin/zonehost, named
//              <base>-<t7> (process zonehost-<base>-<t7>), with R's settings (--like <base>) and a block that may
//              take the spare (ports "spare"). It waits for a free block (R's of the pair before comes back when it
//              stops), at most start_timeout_s. A T host of that name that is connected already and runs T (a roll
//              that failed before) is adopted: no start
//   2. hello   until T's ZoneHost link is up and T accepts zones
//   3. drain   R takes no new zones (host.drain with the roll's deadline; world boots new zones elsewhere, preferring
//              the hosts of the new release whose pairs are done, Cluster::SetPreferredRelease). From the start until
//              the pair is done T is held (Cluster::SetRollHold): world keeps as many of its slots free as R has zones
//              left to move there, and T is not among the preferred hosts
//   4. move    R's running zones go to T by S5-17's planned move (zone.move to R, target T), `parallel_moves` at a
//              time, the quietest first; a zone whose move fails is tried once more after kRetryBackoffS (a refusal
//              before the move reached R, such as a host list not caught up yet, is not a try). A zone whose second
//              try fails pauses the pair: the roll ends failed and R is undrained, so its players stay (hot-patch-ops.md
//              7.4). The same when R's deadline comes within kDeadlineMarginS with zones not moved. Only with cold_ok
//              is such a zone left to R's drain deadline (its players are saved and kicked there, zone-hosts.md 6.3;
//              hot-patch-ops.md 7.7)
//   5. empty   until R has no zone left (a moved zone's source stops once its players left, SourceHoldSeconds)
//   6. stop    R stops (host.shutdown, then hs-node's stop: not restarted); its block becomes the spare
//
// A step that fails (T not started or silent, a drain refused or unanswered, a pause, T gone, R's stop refused) ends
// the roll as failed; an abort ends it after the moves in flight. Either way, an R host the roll drained is undrained
// when it is still connected, so its drain deadline does not kick its players; T hosts stay up (zones may run there),
// and the preferred release goes back to the one before the roll. The roll lives in hs-control's memory, but the R
// hosts it drained are saved (Io::save: <server>/state/host-roll.json): after an hs-control restart, Recover undrains
// them (a restart ends the roll; it is not resumed: run it again, its T hosts are adopted).
//
// No sockets, clocks or SQL here: everything goes through Io (hs-control/main.cpp; stand-ins in
// tests/host_roll_test.h). Everything runs on the event loop's thread.

#include "common/json/json.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hs::control {

class HostRoll {
public:
	using json = nlohmann::json;
	using Done = std::function<void(bool ok, const std::string& message)>;

	static constexpr uint32_t kDefaultDeadlineS     = 900; // zone_host.defaults.drain_deadline_seconds' default
	static constexpr uint32_t kMaxDeadlineS         = 86400;
	static constexpr uint32_t kDefaultParallelMoves = 2;   // deploy.parallel_moves' default (hot-patch-ops.md 7.2)
	static constexpr uint32_t kMaxParallelMoves     = 8;
	static constexpr uint32_t kDefaultStartTimeoutS = 180;
	static constexpr uint32_t kMoveTries            = 2;   // a zone's move is tried twice (hot-patch-ops.md 7.4)
	static constexpr int64_t  kEmptyGraceS          = 120; // after R's deadline: its stops' saves and the moved-out holds
	static constexpr int64_t  kRetryBackoffS        = 10;  // before a zone's second try: two metrics periods
	static constexpr int64_t  kDeadlineMarginS      = 60;  // without cold_ok: the pair pauses this long before R's
	                                                       // deadline (at most a quarter of it) with zones not moved
	static constexpr size_t   kMaxBaseLength        = 16;  // an R host's base name: 24 (--host) minus "-<7>"
	static constexpr int64_t  kOrphanRetryS         = 10;  // Recover: an undrain that failed is tried again

	struct Options {
		std::string              release;          // T: a release folder name, or a unique prefix of 7+ characters
		std::vector<std::string> hosts;            // R hosts by name or process, in order; empty: every eligible host
		uint32_t                 deadline_s      = kDefaultDeadlineS;
		uint32_t                 parallel_moves  = kDefaultParallelMoves;
		std::string              mode            = "shadow"; // S5-17's move mode: shadow or bytes
		uint32_t                 start_timeout_s = kDefaultStartTimeoutS;
		bool                     cold_ok         = false; // a zone that cannot be moved is left to R's deadline (kicked)
	};
	// POST hosts/roll's body: {release, hosts?, deadline_s?, parallel_moves?, mode?, start_timeout_s?, cold_ok?}
	static bool ParseOptions(const json& body, Options& out, std::string& error);

	// The T host's name for R host `r_host` and release `release`: R's base (its name without an earlier roll's
	// "-<7 hex>" ending) and the release's first 7 characters, "1-abc1234"; at most 24 characters (zonehost's --host:
	// Start refuses a base longer than kMaxBaseLength, which would be cut and lose its zone_host.hosts entry)
	static std::string BaseOf(const std::string& r_host);
	static std::string THostName(const std::string& r_host, const std::string& release);
	// proc.start's entry for a T host (hs-node's ParseLinkSpec: a release's binary)
	static json TSpec(const std::string& t_host, const std::string& base, const std::string& release);

	struct MoveResult {
		bool        ok = false;
		bool        sent = true; // false: refused before it reached the source host (its plan): not a try
		std::string reason;   // a failure's reason
		json        body;     // the source host's answer (epoch, freeze_ms, timings)
	};

	struct Io {
		// GET cluster's hosts (Cluster::Json()["hosts"]): host, process, node, connected, accepting, isolation,
		// release, zones [{zone, zone_id, instance_id, players, state}]
		std::function<json()> hosts;
		// GET processes' nodes (NodeLinks::Json()["nodes"]): node, connected, releases, port_pool {free}
		std::function<json()> nodes;
		// proc.start {spec} on that node
		std::function<void(const std::string& node, json spec, Done done)> start;
		// host.drain {deadline_s} / host.undrain (Cluster::Drain, Undrain: the rows and world's push follow)
		std::function<void(const std::string& host, uint32_t deadline_s, Done done)> drain;
		std::function<void(const std::string& host, Done done)> undrain;
		// S5-17's planned move of a running zone from the host that runs it to `target`
		std::function<void(const std::string& zone, uint32_t instance_id, const std::string& target,
		                   const std::string& mode, std::function<void(MoveResult)> done)> move;
		// the zone host stopped as hsctl proc stop does (host.shutdown first; not restarted)
		std::function<void(const std::string& host, Done done)> stop;
		// Cluster::SetPreferredRelease
		std::function<void(const std::string& release)> prefer;
		// Cluster::SetRollHold: the T host of the pair in progress and the slots its moves still need; {} none
		std::function<void(const std::map<std::string, uint32_t>& hold)> hold;
		// the R hosts the roll holds drained, {"roll", "release", "drained": [{host, deadline_at_ms}]} (empty
		// "drained": nothing to keep), kept where a restarted hs-control finds it for Recover; may be null
		std::function<void(const json& state)> save;
		// the WebSocket topic "cluster" (op host.roll); may be null
		std::function<void(const json& event)> publish;
		// a log line (warning true: LogWarning); may be null
		std::function<void(bool warning, const std::string& line)> log;
	};
	// An audit row of the roll's own actions: (action, target_key, result "ok"|"failed", message)
	using AuditFn = std::function<void(const std::string& action, const std::string& target, const std::string& result,
	                                   const std::string& message)>;

	explicit HostRoll(Io io) : m_io(std::move(io)) {}

	// Plans and starts a roll. False with an HTTP status and the reason when one is running or the plan cannot start
	// (no such release on R's node, a host that is unknown, not connected, an isolation host, not under hs-node, or
	// already on T; nothing to roll). `by` is the admin who asked.
	bool Start(const Options& options, const std::string& by, AuditFn audit, int64_t now_ms, int& status,
	           std::string& error);
	// Ends the running roll after the moves in flight (undrains its R host when that still has zones)
	bool Abort(const std::string& by, int64_t now_ms, std::string& error);
	// Every second (while Running or Recovering)
	void Tick(int64_t now_ms);

	// At hs-control's start: what Io::save kept. The R hosts an ended roll left drained are undrained once their
	// link is up (when it does not come back before their deadline, nothing is left to save). No roll starts until done
	void Recover(const json& saved, int64_t now_ms);
	bool Recovering() const { return !m_orphans.empty(); }

	bool Running() const { return m_state == "running" || m_state == "aborting"; }
	// GET hosts/roll's body: the last roll ({"state": "none"} before any)
	json Json(int64_t now_ms) const;

private:
	struct ZoneMove {
		std::string zone;
		uint32_t    zone_id     = 0;
		uint32_t    instance_id = 0;
		uint32_t    tries       = 0;
		bool        in_flight   = false;
		bool        moved       = false;
		bool        left        = false; // its tries are used up (cold_ok: R's drain deadline stops it)
		std::string last_error;
		uint64_t    freeze_ms   = 0;
		int64_t     retry_at_ms = 0;     // no try before
		uint32_t    refusals    = 0;     // plan-time refusals (not tries)
	};
	struct Pair {
		std::string r_host;
		std::string r_process;
		std::string node;
		std::string base;
		std::string t_host;
		std::string t_process;
		std::string phase = "pending"; // pending start hello drain move empty stop done failed aborted
		std::string message;
		int64_t     phase_at_ms   = 0;
		int64_t     deadline_at_ms = 0; // R's drain deadline (move, empty)
		bool        asked          = false; // the phase's request is out
		bool        drained        = false; // the drain request went out (it may have been taken unanswered)
		bool        undrained      = false; // undone after the roll ended (or nothing to undo)
		bool        adopt          = false; // T is connected and on T already: no start
		std::string pause;                  // a zone that cannot be moved: the pair ends after the moves in flight
		std::map<std::string, ZoneMove> zones; // by "<zone>@<instance>"
		uint32_t    moved          = 0;
		uint32_t    left           = 0;
	};

	void   Phase(Pair& p, const std::string& phase, int64_t now_ms, const std::string& message = "");
	void   Fail(Pair& p, const std::string& why, int64_t now_ms);
	void   Finish(const std::string& state, int64_t now_ms);
	void   StepStart(Pair& p, int64_t now_ms);
	void   StepHello(Pair& p, int64_t now_ms);
	void   StepMove(Pair& p, int64_t now_ms);
	void   StepEmpty(Pair& p, int64_t now_ms);
	json   HostOf(const json& hosts, const std::string& name) const;
	size_t InFlight(const Pair& p) const;
	void   Note(bool warning, const std::string& line) const;
	void   Publish(int64_t now_ms) const;
	json   PairJson(const Pair& p) const;
	void   SetPrefer(const std::string& release);
	void   UpdateHold();
	void   Save();
	void   StepOrphans(int64_t now_ms);
	void   Step(int64_t now_ms);

	struct Orphan {
		std::string host;
		int64_t     deadline_at_ms = 0;
		int64_t     next_try_ms    = 0;
		bool        asked          = false;
	};

	Io                m_io;
	AuditFn           m_audit;
	Options           m_options;
	std::string       m_release;   // T, resolved
	std::string       m_by;
	std::string       m_state = "none"; // none running aborting done failed aborted
	std::string       m_message;
	int64_t           m_started_ms = 0;
	int64_t           m_ended_ms   = 0;
	uint32_t          m_id         = 0;
	std::vector<Pair> m_pairs;
	size_t            m_current    = 0;
	// a callback that arrives after the roll it was for has ended is dropped (the roll's id)
	uint32_t          m_generation = 0;
	int64_t           m_now_ms     = 0; // the last Tick's clock: what the Io's answers go by
	std::string       m_preferred;      // what this roll (or the one before) set Io::prefer to
	std::string       m_prefer_before;  // the preferred release before the running roll: back to it unless done
	std::map<std::string, uint32_t> m_hold;
	bool              m_hold_sent  = false;
	std::string       m_saved;          // the last Io::save, dumped
	std::vector<Orphan> m_orphans;      // Recover's hosts still to undrain
};

} // namespace hs::control
