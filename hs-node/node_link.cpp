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
#include "hs-node/node_link.h"

#include "common/eqemu_logsys.h"
#include "common/event/timer.h"
#include "common/hs_control_protocol.h"
#include "common/hs_node_protocol.h"
#include "common/hs_tick_page.h"
#include "common/net/servertalk_client_connection.h"
#include "common/servertalk.h"

namespace hs::node {

using nlohmann::json;
namespace cproto = hs::control::protocol;
namespace nproto = hs::node::protocol;

namespace {
constexpr uint64_t kRotateAfterMs  = 15000;
constexpr size_t   kMaxPendingExits = 100;
} // namespace

NodeLink::NodeLink(Supervisor& supervisor, std::vector<std::string> addresses, std::string shared_key)
	: m_supervisor(supervisor), m_addresses(std::move(addresses)), m_shared_key(std::move(shared_key))
{
	Connect();
	m_timer = std::make_unique<EQ::Timer>(500, true, [this](EQ::Timer*) { Tick(); });
}

NodeLink::~NodeLink()
{
	m_timer.reset();
	m_client.reset();
}

void NodeLink::Connect()
{
	std::string host;
	int         port = 0;
	ParseHostPort(m_addresses[m_index], host, port);
	m_client = std::make_unique<EQ::Net::ServertalkClient>(host, port, false, nproto::kIdentity, m_shared_key);
	m_client->OnConnect([this](EQ::Net::ServertalkClient* c) {
		if (c) {
			OnConnected();
		}
	});
	m_client->OnMessage([this](uint16_t opcode, EQ::Net::Packet& p) { OnMessage(opcode, p); });
	m_since_ms = tickpage::MonotonicMs();
	LogInfo("Node link: connecting to hs-control at [{}] as [{}]", m_addresses[m_index], nproto::kIdentity);
}

void NodeLink::OnConnected()
{
	// OnConnect can come twice for one connection (connect, then the server's hello); hs-control merges a second hello
	const bool was = m_connected;
	m_connected    = true;
	auto hello  = m_supervisor.HelloJson();
	hello["op"] = nproto::op::kHello;
	Send(ServerOP_HsControlEvent, 0, 0, hello);
	if (!was) {
		LogInfo("Node link: connected to hs-control at [{}]", m_addresses[m_index]);
		while (!m_pending_exits.empty()) {
			Send(ServerOP_HsControlEvent, 0, 0, m_pending_exits.front());
			m_pending_exits.pop_front();
		}
	}
}

void NodeLink::Tick()
{
	if (m_connected && !m_client->Handle()) {
		m_connected = false;
		m_since_ms  = tickpage::MonotonicMs();
		LogWarning("Node link: lost hs-control at [{}]; reconnecting", m_addresses[m_index]);
	}
	if (!m_connected && m_addresses.size() > 1 && tickpage::MonotonicMs() - m_since_ms >= kRotateAfterMs) {
		m_index = (m_index + 1) % m_addresses.size();
		Connect();
	}
}

void NodeLink::Event(const std::string& op, const json& body)
{
	json out = body;
	out["op"] = op;
	if (m_connected && m_client->Handle()) {
		Send(ServerOP_HsControlEvent, 0, 0, out);
		return;
	}
	if (op == nproto::op::kExit || op == nproto::op::kStarted) { // both become hs_process_events rows (H5-6)
		m_pending_exits.push_back(std::move(out));
		while (m_pending_exits.size() > kMaxPendingExits) {
			m_pending_exits.pop_front();
		}
	}
}

void NodeLink::Send(uint16_t opcode, uint16_t status, uint32_t request_id, const json& body)
{
	if (!m_client || !m_client->Handle()) {
		return;
	}
	cproto::Envelope e;
	e.status     = status;
	e.request_id = request_id;
	e.json       = cproto::Dump(body);
	std::string bytes, error;
	if (!cproto::Encode(e, bytes, &error)) {
		LogError("Node link: [{}] not sent: {}", body.value("op", std::string()), error);
		return;
	}
	EQ::Net::DynamicPacket p;
	p.PutData(0, bytes.data(), bytes.size());
	m_client->Send(opcode, p);
}

void NodeLink::OnMessage(uint16_t opcode, EQ::Net::Packet& p)
{
	if (opcode != ServerOP_HsControlRequest) {
		if (opcode != ServerOP_KeepAlive) {
			LogDebug("Node link: opcode [{:#06x}] ignored", opcode);
		}
		return;
	}
	cproto::Envelope e;
	json             body;
	std::string      op, error;
	if (!cproto::Decode(p.Data(), p.Length(), e, body, op, error)) {
		LogWarning("Node link: packet dropped: {}", error);
		return;
	}
	const uint32_t id = e.request_id;
	// the connection the request came on: a reply that comes later (a stop answers when the process has gone) is
	// dropped when the link has reconnected since, since the new link numbers its requests from 1 again and the old id
	// would answer an unrelated request there
	std::weak_ptr<EQ::Net::TCPConnection> conn = m_client ? m_client->Handle() : nullptr;
	auto reply = [this, id, op, conn](const Supervisor::Result& r) {
		if (id == 0) {
			return;
		}
		const auto now = m_client ? m_client->Handle() : nullptr;
		if (conn.expired() || !now || now != conn.lock()) {
			LogInfo("Node link: the reply to [{}] request [{}] is dropped: the link reconnected since", op, id);
			return;
		}
		json out = r.body.is_object() ? r.body : json::object();
		out["op"] = op;
		if (!r.ok) {
			out["message"] = r.message;
		}
		const auto status = r.ok ? cproto::Status::Ok : r.refused ? cproto::Status::Refused : cproto::Status::Failed;
		Send(ServerOP_HsControlReply, static_cast<uint16_t>(status), id, out);
	};
	if (op == nproto::op::kStart) {
		reply(m_supervisor.StartProcess(body));
	}
	else if (op == nproto::op::kStop) {
		m_supervisor.StopProcess(body, reply);
	}
	else if (op == nproto::op::kRestartInstallation) {
		m_supervisor.RestartInstallation(body, reply);
	}
	else if (op == nproto::op::kRestartZone) {
		m_supervisor.RestartZone(body, reply);
	}
	else if (op == nproto::op::kRestart) {
		m_supervisor.RestartProcess(body, reply);
	}
	else if (op == nproto::op::kReleaseFetch) {
		reply(m_supervisor.FetchRelease(body));
	}
	else if (op == nproto::op::kReady) {
		reply(m_supervisor.MarkHostReady(body));
	}
	else if (id != 0) {
		Send(ServerOP_HsControlReply, static_cast<uint16_t>(cproto::Status::UnknownOp), id, json{{"op", op}, {"message", "unknown op"}});
	}
}

} // namespace hs::node
