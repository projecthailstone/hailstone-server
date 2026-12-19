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

// hs-node's link to hs-control (hot-patch-ops.md 6.3; common/hs_node_protocol.h): a servertalk client with the
// identity "HsNode" to the first address of node.control, the next one after 15 s without a connection. On every
// connection it sends node.hello (its whole table), then proc.started, proc.exit and metrics events as they happen;
// proc.started and proc.exit events made while no link was up are kept (the newest 100) and sent after the hello.
// hs-control's requests (proc.start, proc.stop, proc.restart, proc.ready, release.fetch) go to the supervisor and are
// answered on the connection they came on.

#include "hs-node/supervisor.h"

#include "common/json/json.hpp"

#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace EQ {
class Timer;
namespace Net {
class ServertalkClient;
class Packet;
} // namespace Net
} // namespace EQ

namespace hs::node {

class NodeLink {
public:
	NodeLink(Supervisor& supervisor, std::vector<std::string> addresses, std::string shared_key);
	~NodeLink();
	NodeLink(const NodeLink&)            = delete;
	NodeLink& operator=(const NodeLink&) = delete;

	// From the supervisor: sent now when connected; a proc.exit is kept for the next connection otherwise.
	void Event(const std::string& op, const nlohmann::json& body);

	bool Connected() const { return m_connected; }

private:
	void Connect();
	void OnConnected();
	void OnMessage(uint16_t opcode, EQ::Net::Packet& p);
	void Tick();
	void Send(uint16_t opcode, uint16_t status, uint32_t request_id, const nlohmann::json& body);

	Supervisor&                                 m_supervisor;
	std::vector<std::string>                    m_addresses;
	std::string                                 m_shared_key;
	size_t                                      m_index = 0;
	std::unique_ptr<EQ::Net::ServertalkClient>  m_client;
	std::unique_ptr<EQ::Timer>                  m_timer;
	bool                                        m_connected   = false;
	uint64_t                                    m_since_ms    = 0; // when the current address was tried first
	std::deque<nlohmann::json>                  m_pending_exits;
};

} // namespace hs::node
