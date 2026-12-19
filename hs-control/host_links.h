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

// The zone hosts' links on hs-control's port 3011 (docs/server/zone-hosts.md 6.1, 7.2; step5-plan.md 1.3 and 1.11;
// slice H5-6): identity "ZoneHost" on D5-4a's ControlListener, beside hs-node's "HsNode". The THSC envelope with the
// fixed directions of 1.3: hs-control's requests on ServerOP_HsControlRequest (zone.start, zone.stop, the freeze ops,
// host.drain, host.undrain, host.shutdown, host.log_level), the host's replies on ServerOP_HsControlReply and its
// hello, metrics (every 5 s) and zone events (zone.started, zone.stopped, zone.stuck, ...) on ServerOP_HsControlEvent.
// The ops and bodies are H's (common/hs_host_protocol.h), the same as on the host's link to world.
//
// HostLinks keeps each host's hello, its zones (from the hello and the metrics, kept current by zone.started,
// zone.stopped and zone.boot_failed), its last metrics and its newest zone events, and the requests sent to it. When
// a host's hello names its hs-node (node, process) it tells that node with proc.ready {name, pid}, so hs-node counts
// a crash its crash record puts on a zone against the zone from then on, not against the host (hot-patch-ops.md 6.2,
// 6.6); it retries until the node answers. zone.stuck and zone.db_stall are logged as warnings (the alert, zone-hosts.md
// 4.7), and so is copy.stale (S5-19: a zone without a live backup copy, zone-state.md 9.3); copy.fresh is its end.
// Everything runs on the event loop's thread.

#include "hs-control/node_links.h"

#include "common/hs_control_protocol.h"
#include "common/json/json.hpp"

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace hs::control {

class HostLinks {
public:
	using Result  = protocol::PendingRequests::Result;
	using Done    = protocol::PendingRequests::Done;
	using EventFn = std::function<void(const nlohmann::json& event)>; // the "processes" WebSocket topic's data
	// proc.ready to a node: (node, process, pid, done(answered, ok, message))
	using ReadyFn = std::function<void(const std::string& node, const std::string& process, int pid,
	                                   std::function<void(bool answered, bool ok, const std::string& message)>)>;

	static constexpr size_t kEventsKept = 50;

	HostLinks(ControlListener& listener, uint64_t request_timeout_ms = 30000);
	~HostLinks();
	HostLinks(const HostLinks&)            = delete;
	HostLinks& operator=(const HostLinks&) = delete;

	void OnEvent(EventFn fn) { m_on_event = std::move(fn); }
	void SetReady(ReadyFn fn) { m_ready = std::move(fn); }

	// {"hosts": [HostJson...]}, by name
	nlohmann::json Json() const;
	// The host whose hello named this hs-node process ("" none)
	std::string HostOf(const std::string& node, const std::string& process) const;
	bool        Connected(const std::string& host) const;
	// The pid the host's last hello gave (0: none)
	int         Pid(const std::string& host) const;

	// Sends {"op": op, ...fields} to the host; `done` once, with its reply or unanswered
	void Request(const std::string& host, const std::string& op, nlohmann::json fields, Done done, uint64_t timeout_ms = 0);

	// Pure parts the unit tests drive.
	struct Host {
		std::string                name;
		bool                       connected = false;
		int64_t                    since     = 0;
		std::string                conn_uuid;
		nlohmann::json             hello = nlohmann::json::object(); // the last hello as sent
		nlohmann::json             zones = nlohmann::json::array();  // [{zone, zone_id, instance_id, port, state}]
		nlohmann::json             metrics;                          // the last metrics as sent (null: none yet)
		int64_t                    metrics_at = 0;
		std::deque<nlohmann::json> events;                           // newest first
		std::string                ready;  // "" not asked, "asking", "ok", or "refused: ..." (hs-node's answer)
		int                        ready_pid = 0; // the pid `ready` is about
	};
	// A hello (true) or a body that is not one (false, `error`)
	static bool           ApplyHello(Host& host, const nlohmann::json& hello, int64_t now, std::string& error);
	static void           ApplyMetrics(Host& host, const nlohmann::json& metrics, int64_t now);
	// zone.started adds or replaces the zone, zone.stopped and zone.boot_failed remove it; every event is kept
	static void           ApplyZoneEvent(Host& host, const nlohmann::json& event, int64_t now);
	static nlohmann::json HostJson(const Host& host);
	// Whether the host's hello asks for proc.ready now: it names a node, a process and a pid, and that pid was not
	// asked yet (or the asking was not answered)
	static bool           NeedsReady(const Host& host);

private:
	struct Link;

	void Connected(std::shared_ptr<EQ::Net::ServertalkServerConnection> c);
	void Removed(std::shared_ptr<EQ::Net::ServertalkServerConnection> c);
	void OnMessage(const std::string& uuid, uint16_t opcode, EQ::Net::Packet& p);
	void Tick();
	void AskReady(Host& host);

	ControlListener&                             m_listener;
	uint64_t                                     m_timeout_ms;
	std::map<std::string, Host>                  m_hosts; // by host name
	std::map<std::string, std::unique_ptr<Link>> m_links; // by connection uuid
	std::unique_ptr<EQ::Timer>                   m_timer;
	EventFn                                      m_on_event;
	ReadyFn                                      m_ready;
};

} // namespace hs::control
