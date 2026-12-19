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

// hs-control's side of crash takeover (docs/server/zone-state.md 9.1-9.2, 9.5-9.6; slice S5-20). The decision is
// common/hs_zone_takeover.h's Decider; this feeds it and does the I/O through `Io`, so the unit tests drive it with
// stand-ins:
//
//   in    the zone hosts (HostLinks::Json()["hosts"]) and the backups Cluster sent (zone.backup) at every tick and
//         before every host event; host.lost, host.hello (with the hello's pid), zone.stopped; hs-node's proc.exit of
//         a zone host's process
//   out   the owner row read on a worker (hs_zone_owner); zone.takeover to the backup host (30 s); the "cluster"
//         WebSocket topic's zone.takeover events (asked, done, given up) and a log line each
//
// After a takeover the zone runs on its old backup: Cluster's recompute makes that host its primary and names a new
// backup (zone-hosts.md 6.3's rule), and S5-19's zone.backup starts the stream, which carries the kept fulls (11.4).
// Everything runs on the event loop's thread; Tick runs every 250 ms and after every event.

#include "common/hs_control_protocol.h"
#include "common/hs_zone_copy.h"
#include "common/hs_zone_takeover.h"
#include "common/json/json.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace hs::control {

class Takeovers {
public:
	using Result = protocol::PendingRequests::Result;
	using Done   = std::function<void(Result)>;

	struct Io {
		std::function<std::string(const hs::zone_takeover::Request&, const std::string&, bool)> isolate;
		std::function<void(nlohmann::json)> record;
		// a request on a host's link: (host, op, body, done, timeout_ms)
		std::function<void(const std::string&, const std::string&, nlohmann::json, Done, uint64_t)> host;
		// HostLinks::Json()["hosts"]
		std::function<nlohmann::json()> hosts;
		// the backups Cluster sent last (Cluster::SentBackups)
		std::function<std::vector<hs::zone_copy::Assignment>()> sent;
		// hs_zone_owner's row of a zone, read on a worker: done(row) on the loop
		std::function<void(uint32_t zone_id, uint32_t instance_id, std::function<void(hs::zone_takeover::OwnerRow)>)>
			owner;
		// the WebSocket topic "cluster"
		std::function<void(const nlohmann::json&)> publish;
		// a log line (warning true: LogWarning)
		std::function<void(bool, const std::string&)> log;
		// the clock (ms) for answers that come between ticks; null: the last tick's
		std::function<uint64_t()> clock;
	};

	explicit Takeovers(Io io) : m_io(std::move(io)) {}

	// HostLinks' events (host.lost, host.hello, zone.stopped; others ignored). `pid`: the host's pid after a hello
	void OnHostEvent(const nlohmann::json& event, int pid, uint64_t now_ms);
	// hs-node's proc.exit of a zone host's process (`host`: HostLinks::HostOf its node and process)
	void OnProcExit(const nlohmann::json& exit, const std::string& host, uint64_t now_ms);
	void Tick(uint64_t now_ms);
	void Restore(nlohmann::json rows);
	nlohmann::json Incidents() const { return m_history; }

	// GET cluster's "takeovers"
	nlohmann::json Json(uint64_t now_ms) const { return m_decider.Json(now_ms); }
	const hs::zone_takeover::Decider& Decider() const { return m_decider; }

private:
	void     Observe(uint64_t now_ms);
	uint64_t Now() const;
	void Note(bool warning, const std::string& line);
	void Publish(nlohmann::json event);

	struct Promotion {
		hs::zone_takeover::Request request;
		std::string host;
		std::string node;
		nlohmann::json body;
		uint64_t until;
	};
	std::map<std::tuple<std::string, uint32_t, uint32_t>, uint64_t> m_failures;
	std::map<std::string, Promotion> m_promotions;
	nlohmann::json m_history = nlohmann::json::array();
	void Record(const hs::zone_takeover::Request& r, const std::string& host, const std::string& kind,
		uint64_t seq, const std::string& note);
	void Dispatch(const std::string& key, Promotion p);
	Io                         m_io;
	hs::zone_takeover::Decider m_decider;
	uint64_t                   m_now = 0; // the clock of the last tick or event (answers come between them)
};

} // namespace hs::control
