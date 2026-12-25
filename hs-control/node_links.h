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

// hs-control's servertalk listener on control.host_port (3011; step5-plan.md 1.9 and 1.11, slice D5-4a) and the
// node links on it (identity "HsNode", common/hs_node_protocol.h). The listener tells its peers apart by identity:
// D5-4a registers "HsNode"; H5-6 registers "ZoneHost" on the same ControlListener (OnIdentity, hs-control/host_links.h). Every message is the
// THSC envelope on ServerOP_HsControlRequest/Reply/Event with step5-plan.md 1.3's fixed directions.
//
// NodeLinks keeps each node's last hello (its process table, port pool and releases), updated by proc.exit and
// metrics events, the newest 50 exits per node, and the requests sent to each node with their timeouts. A node whose
// node_protocol this build does not know is kept for GET processes but never commanded (hot-patch-ops.md 4.3).
// Everything runs on the event loop's thread.

#include "common/hs_control_protocol.h"
#include "common/json/json.hpp"

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace EQ {
class Timer;
namespace Net {
class ServertalkServer;
class ServertalkServerConnection;
class Packet;
} // namespace Net
} // namespace EQ

namespace hs::control {

class ControlListener {
public:
	using Connection = std::shared_ptr<EQ::Net::ServertalkServerConnection>;
	using ConnFn     = std::function<void(Connection)>;

	ControlListener();
	~ControlListener();

	// Starts listening (servertalk with the shared key). False with `error` when the address is refused by the listen
	// rule. The bind itself is not checked by the servertalk server: a busy port shows as nobody connecting.
	bool Listen(const std::string& address, int port, const std::string& shared_key, bool allow_non_loopback,
	            std::string& error);
	// A peer of `identity` connected (after the shared-key handshake), or went.
	void OnIdentity(const std::string& identity, ConnFn connected, ConnFn removed);
	void RemoveIdentity(const std::string& identity);

	bool               Listening() const { return m_listening; }
	const std::string& Address() const { return m_address; }
	int                Port() const { return m_port; }

private:
	std::unique_ptr<EQ::Net::ServertalkServer> m_server;
	bool                                      m_listening = false;
	std::string                               m_address;
	int                                       m_port = 0;
};

class NodeLinks {
public:
	using Result  = protocol::PendingRequests::Result;
	using Done    = protocol::PendingRequests::Done;
	using EventFn = std::function<void(const nlohmann::json& event)>; // the "processes" WebSocket topic's data

	static constexpr size_t kExitsKept = 50;

	explicit NodeLinks(ControlListener& listener, uint64_t request_timeout_ms = 30000);
	~NodeLinks();
	NodeLinks(const NodeLinks&)            = delete;
	NodeLinks& operator=(const NodeLinks&) = delete;

	// GET processes: {"listener": {...}, "nodes": [{"node", "machine", "connected", "since", "node_protocol",
	// "compatible", "build", "pid", "releases", "port_pool", "processes", "exits", "metrics_at"}]}
	nlohmann::json Json() const;

	// The nodes whose table holds a process of that name.
	std::vector<std::string> NodesWith(const std::string& process) const;
	// The connected nodes this build may command.
	std::vector<std::string> CommandableNodes() const;
	// Why `node` can't be commanded now ("" when it can).
	std::string Refusal(const std::string& node) const;

	// Sends {"op": op, ...fields} to the node; `done` once, with its reply or unanswered.
	void Request(const std::string& node, const std::string& op, nlohmann::json fields, Done done, uint64_t timeout_ms = 0);

	void OnEvent(EventFn fn) { m_on_event = std::move(fn); }

	// Pure parts the unit tests drive: snapshots and process transitions merged into a node's record.
	struct Node {
		std::string               id;
		std::string               machine;
		std::string               build;
		int                       node_protocol = 0;
		int                       pid           = 0;
		bool                      connected     = false;
		int64_t                   since         = 0;
		nlohmann::json            releases      = nlohmann::json::array();
		nlohmann::json            system        = nullptr;
		nlohmann::json            port_pool     = nlohmann::json::object();
		nlohmann::json            processes     = nlohmann::json::array();
		std::deque<nlohmann::json> exits;
		int64_t                   metrics_at    = 0;
		std::string               conn_uuid;
	};
	static void           ApplyHello(Node& node, const nlohmann::json& hello, int64_t now);
	static void           ApplyStarted(Node& node, const nlohmann::json& started);
	static void           ApplyExit(Node& node, const nlohmann::json& exit);
	static void           ApplyMetrics(Node& node, const nlohmann::json& metrics, int64_t now);
	static bool           Compatible(const Node& node);
	static nlohmann::json NodeJson(const Node& node);

private:
	struct Link;

	void Connected(std::shared_ptr<EQ::Net::ServertalkServerConnection> c);
	void Removed(std::shared_ptr<EQ::Net::ServertalkServerConnection> c);
	void OnMessage(const std::string& uuid, uint16_t opcode, EQ::Net::Packet& p);
	void Tick();

	ControlListener&                   m_listener;
	uint64_t                           m_timeout_ms;
	std::map<std::string, Node>        m_nodes;  // by node id
	std::map<std::string, std::unique_ptr<Link>> m_links; // by connection uuid
	std::unique_ptr<EQ::Timer>         m_timer;
	EventFn                            m_on_event;
};

} // namespace hs::control
