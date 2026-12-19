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

// hs-control's placement (docs/server/zone-hosts.md 6.3, 6.4, 7.4; slice H5-7). The policy is
// common/hs_placement.h's; this holds the state and does the I/O through `Io`, so the unit tests drive it with stand-ins.
//
//   rows          hs_zone_placement, loaded at start and kept current: from the hosts' zones (every 5 s, and at
//                 each host event) by hs::placement::Recompute; each change written on a worker
//   host rows     hs_zone_hosts: a host's hello (up, or draining), its link loss (down), a drain or undrain, an
//                 isolation host being started (starting), hs-node's crash-loop stop of a zone host (failed); every
//                 connected host's row again every 60 s (last_seen)
//   push          the `placement` op to world (hs::placement::PushJson): at world's hello, after every change, and
//                 every 60 s
//   rebalance     every 60 s, hs::placement::Rebalance's advice; before planned moves (S5-17) it is advice only, shown
//                 in GET cluster and logged once per change
//   drain         host.drain {deadline_s} on the host's link (the host keeps the deadline, warns its players and
//                 stops what is left at it); undrain the same
//   isolate       the zone's row isolated, its primary an isolation host: a free connected one, else a configured
//                 one (zone_host.hosts.<n>.isolation, process zonehost-<n>) that hs-node starts; with `stop` the zone
//                 stops where it runs, so its next boot is on the isolation host. When that host is still being
//                 started the stop waits for its hello (up to kPendingStopS; world could not boot the zone before
//                 it). An isolated row whose host is configured here but down (a restart, a crash, an idle stop) has
//                 its host started again (every tick, at most once per kIsolationStartGapS); a host being stopped
//                 as idle is not chosen as a running one. clear: isolation off; an isolation host idle for 2 minutes
//                 with no isolated zone named on it is stopped (host.shutdown first, as hsctl proc stop does)
//   zone stop     zone.stop {kind} to the host that runs it
//
// Everything runs on the event loop's thread.

#include "common/hs_control_protocol.h"
#include "common/hs_placement.h"
#include "common/hs_zone_copy.h"
#include "common/json/json.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hs::control {

class Cluster {
public:
	using Result = protocol::PendingRequests::Result;
	using Done   = std::function<void(Result)>;
	using Sql    = std::function<std::string(const std::function<std::string(const std::string&)>& escape)>;

	struct Io {
		// a request on a host's link: (host, op, body, done, timeout_ms)
		std::function<void(const std::string&, const std::string&, nlohmann::json, Done, uint64_t)> host;
		// HostLinks::Json()["hosts"]
		std::function<nlohmann::json()> hosts;
		// world's zone list as the world link last said it (players per zone)
		std::function<nlohmann::json()> world_zones;
		// the placement op to world; done may be null
		std::function<void(nlohmann::json, Done)> world;
		// SQL statements on a worker, in order (each made with the worker's escape)
		std::function<void(std::vector<Sql>)> db;
		// hs_zone_placement's rows, read on a worker; done(rows, ok) on the loop
		std::function<void(std::function<void(std::vector<hs::placement::Placement>, bool)>)> load;
		// the WebSocket topic "cluster"
		std::function<void(const nlohmann::json&)> publish;
		// proc.start {name} on the node that has the process: done(ok, message)
		std::function<void(const std::string& process, std::function<void(bool, const std::string&)>)> start_process;
		// a zone host stopped as hsctl proc stop does (host.shutdown first): done(ok, message)
		std::function<void(const std::string& host, std::function<void(bool, const std::string&)>)> stop_host;
		// a log line (warning true: LogWarning)
		std::function<void(bool, const std::string&)> log;
	};

	// zone_host.hosts.<n> with "isolation": true in hailstorm.json: hs-node's process zonehost-<n>
	struct IsolationEntry {
		std::string host;    // the host's name ("<n>")
		std::string process; // "zonehost-<n>"
		std::string machine;
	};
	static std::vector<IsolationEntry> IsolationEntries(const std::string& hailstorm_json);

	static constexpr int64_t kIdleIsolationStopS  = 120;
	static constexpr int64_t kIsolationStartGapS  = 60;  // a start of the same isolation process asked again after
	static constexpr int64_t kPendingStopS        = 180; // an isolate's stop given up when its host has not said hello

	Cluster(Io io, std::vector<IsolationEntry> isolation);

	// The rows from the DB (once at start); recomputes and pushes when they are in
	void Load(int64_t now);
	// Every 5 s: weights, recompute, writes; every 60 s: rebalance, host rows, push, idle isolation hosts
	void Tick(int64_t now);
	// HostLinks' events (host.hello, host.lost, zone.*)
	void OnHostEvent(const nlohmann::json& event, int64_t now);
	// world said hello: it gets the placement at once
	void OnWorldHello();
	// H5-8: the release whose hosts world boots new zones on first (the push's "prefer": the connected hosts whose
	// hello names it); "" none. A rolling restart sets its new release; kept until changed (pushed at once)
	void SetPreferredRelease(const std::string& release, int64_t now);
	const std::string& PreferredRelease() const { return m_prefer_release; }
	// H5-8: a rolling restart's hold on its new hosts (host -> slots kept for the zones still to move there): world
	// keeps that many slots free (the push's "reserve") and the hosts are left out of "prefer" until their pair is
	// done. Pushed at once when it changes
	void SetRollHold(std::map<std::string, uint32_t> hold, int64_t now);
	// hs-node's proc.exit: a zone host's crash-loop stop marks its row failed (`host`: HostLinks::HostOf its node and
	// process, "" none)
	void OnProcExit(const nlohmann::json& exit, const std::string& host, int64_t now);

	// --- operations (the API) ---
	struct Answer {
		int            status = 200;
		std::string    code;    // an error's code ("not_found", "refused", "conflict", "host_not_connected", ...)
		std::string    message;
		nlohmann::json body = nlohmann::json::object();
	};
	using Reply = std::function<void(Answer)>;

	// a host by its name or its hs-node process name (zonehost-1); "" none known
	std::string ResolveHost(const std::string& name) const;
	void Drain(const std::string& host, uint32_t deadline_s, int64_t now, Reply reply);
	void Undrain(const std::string& host, int64_t now, Reply reply);
	// `zone`: a short name or a zone id; instance 0 the base zone
	void Isolate(const std::string& zone, uint32_t instance_id, bool stop, int64_t now, Reply reply);
	void RestoreIsolation(const nlohmann::json& rows);
	std::string IsolateFailure(uint32_t id, uint32_t instance, const std::string& zone, const std::string& backup, bool down);
	void Pin(const std::string& zone, uint32_t instance_id, bool pinned, int64_t now, Reply reply);
	void Clear(const std::string& zone, uint32_t instance_id, int64_t now, Reply reply);
	void StopZone(const std::string& zone, uint32_t instance_id, const std::string& kind, Reply reply);

	// GET cluster's body: hosts (with zones, weights, backups, drain, process state when `processes` gives one),
	// placement rows, the rebalancer's advice, isolation entries
	nlohmann::json Json(int64_t now, const nlohmann::json& processes = nlohmann::json()) const;

	const std::map<std::string, hs::placement::Placement>& Rows() const { return m_rows; }
	// S5-20: the backups last sent to the hosts (zone.backup), one per running zone: what a takeover decides on
	std::vector<hs::zone_copy::Assignment> SentBackups() const;
	size_t PendingStops() const { return m_pending_stops.size(); }
	hs::placement::Push PushOf(int64_t now) const;
	bool                Loaded() const { return m_loaded; }

private:
	struct ZoneRef {
		std::string key;
		uint32_t    zone_id     = 0;
		uint32_t    instance_id = 0;
		std::string zone;
		std::string host; // where it runs ("" not running)
	};
	bool Find(const std::string& zone, uint32_t instance_id, const std::vector<hs::placement::HostView>& hosts,
	          ZoneRef& out) const;
	std::vector<hs::placement::HostView> Hosts();
	void Recompute(int64_t now);
	void Write(const hs::placement::Placement& p);
	void Remove(const hs::placement::Placement& p);
	void HostRow(const nlohmann::json& hello, int64_t now);
	void HostState(const std::string& host, const std::string& state, int64_t deadline, int64_t now);
	void Push(int64_t now);
	void Publish(const nlohmann::json& event);
	void Note(bool warning, const std::string& line);
	void StopIdleIsolation(const std::vector<hs::placement::HostView>& hosts, int64_t now);
	void Rebalance(const std::vector<hs::placement::HostView>& hosts, int64_t now);
	// hs-node starts the isolation process (not while one is asked, recently asked, or the host is being stopped)
	// true when it was asked now
	bool StartIsolation(const IsolationEntry& e, int64_t now);
	// every isolated row whose configured isolation host is down: started again
	void KeepIsolationUp(const std::vector<hs::placement::HostView>& hosts, int64_t now);
	// zone.stop {shutdown} to the host the zone runs on, for an isolate's stop
	void StopForIsolation(const ZoneRef& z, Done done);
	// the isolates' stops that wait for their isolation host's hello: run (hello), or given up (Tick)
	void RunPendingStops(const std::string& host);
	// S5-19 (zone-state.md 8.1): each running zone's backup told to its host (zone.backup), when it changes and again
	// every hs::zone_copy::kReassertS
	void Backups(int64_t now);

	struct PendingStop {
		std::string key;      // the zone's ZoneKey
		std::string zone;
		uint32_t    zone_id     = 0;
		uint32_t    instance_id = 0;
		std::string iso_host; // the isolation host whose hello lets it run
		int64_t     asked = 0;
	};

	Io                                              m_io;
	std::vector<IsolationEntry>                     m_isolation;
	// Only expire placements created by the ladder. Operator isolation and
	// the fourth rung require an explicit clear.
	std::map<std::string, std::pair<std::string, int64_t>> m_auto_isolation;
	std::map<std::string, hs::placement::Placement> m_rows; // by ZoneKey
	hs::placement::WeightAverager                   m_weights;
	std::map<std::string, int64_t>                  m_host_moved;    // the rebalancer's windows (moves come with S5-17)
	std::map<std::string, int64_t>                  m_drain_at;      // host -> unix deadline of a drain asked here
	std::map<std::string, int64_t>                  m_idle_since;    // isolation host -> unix time it became idle
	std::set<std::string>                           m_stopping;      // isolation hosts asked to stop
	std::set<std::string>                           m_starting;      // isolation processes asked to start
	std::map<std::string, int64_t>                  m_start_asked;   // isolation process -> unix time of the last ask
	std::map<std::string, PendingStop>              m_pending_stops; // by ZoneKey
	std::map<std::string, std::pair<hs::zone_copy::Assignment, int64_t>> m_backups; // S5-19: sent, by Key()
	hs::placement::MoveAdvice                       m_advice;
	std::string                                     m_advice_text;
	std::string                                     m_prefer_release; // H5-8
	std::map<std::string, uint32_t>                 m_roll_hold;      // H5-8
	int64_t                                         m_next_minute = 0;
	bool                                            m_loaded      = false;
	bool                                            m_loading     = false;
};

} // namespace hs::control
