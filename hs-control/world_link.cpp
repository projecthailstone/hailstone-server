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
#include "hs-control/world_link.h"

#include "common/eqemu_logsys.h"
#include "common/event/timer.h"
#include "common/net/servertalk_client_connection.h"
#include "common/servertalk.h"

#include <chrono>
#include <ctime>

namespace hs::control {

namespace proto = protocol;
using nlohmann::json;

int64_t UnixNow()
{
	return static_cast<int64_t>(std::time(nullptr));
}

uint64_t SteadyMs()
{
	return static_cast<uint64_t>(
		std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()
	);
}

WorldLink::WorldLink(Options options) : m_options(std::move(options))
{
	m_client = std::make_unique<EQ::Net::ServertalkClient>(
		m_options.address, m_options.port, false, proto::kIdentity, m_options.shared_key
	);
	m_client->OnMessage([this](uint16_t opcode, EQ::Net::Packet& p) { OnMessage(opcode, p); });
	m_timer = std::make_unique<EQ::Timer>(250, true, [this](EQ::Timer*) { Tick(); });
	LogInfo("World link: connecting to world at [{}:{}] as [{}]", m_options.address, m_options.port, proto::kIdentity);
}

WorldLink::~WorldLink()
{
	// waiting requests are dropped unanswered: their replies would go to an HTTP server that is already gone
	m_timer.reset();
}

void WorldLink::Request(const std::string& op, json fields, Done done, uint64_t timeout_ms)
{
	if (!m_state.connected || !m_client->Handle()) {
		Result r;
		r.error = "world is not connected";
		if (done) {
			done(std::move(r));
		}
		return;
	}
	if (!fields.is_object()) {
		fields = json::object();
	}
	fields["op"] = op;

	proto::Envelope e;
	e.json = proto::Dump(fields);
	const auto id = m_pending.Add(SteadyMs(), timeout_ms ? timeout_ms : m_options.request_timeout_ms, std::move(done));
	e.request_id  = id;

	std::string bytes, error;
	if (!proto::Encode(e, bytes, &error)) {
		LogError("World link: [{}] not sent: {}", op, error);
		m_pending.Resolve(id, proto::Status::Failed, json{{"op", op}, {"message", error}});
		return;
	}
	EQ::Net::DynamicPacket p;
	p.PutData(0, bytes.data(), bytes.size());
	m_client->Send(ServerOP_HsControlRequest, p);
}

void WorldLink::OnMessage(uint16_t opcode, EQ::Net::Packet& p)
{
	if (opcode != ServerOP_HsControlReply && opcode != ServerOP_HsControlEvent && opcode != ServerOP_HsControlRequest) {
		if (opcode != ServerOP_KeepAlive) {
			LogDebug("World link: opcode [{:#06x}] ignored", opcode);
		}
		return;
	}
	proto::Envelope e;
	json            body;
	std::string     op, error;
	if (!proto::Decode(p.Data(), p.Length(), e, body, op, error)) {
		LogWarning("World link: packet dropped: {}", error);
		return;
	}
	if (opcode == ServerOP_HsControlEvent) {
		HandleEvent(op, body);
		return;
	}
	if (opcode == ServerOP_HsControlRequest) {
		HandleRequest(e.request_id, op, body);
		return;
	}
	if (!m_pending.Resolve(e.request_id, static_cast<proto::Status>(e.status), std::move(body))) {
		LogInfo("World link: a late reply to request [{}] ([{}]) was dropped", e.request_id, op);
	}
}

void WorldLink::HandleRequest(uint32_t request_id, const std::string& op, const json& body)
{
	auto reply = [this, request_id, op](proto::Status status, json answer) {
		if (!m_client->Handle()) {
			LogInfo("World link: the reply to world's request [{}] ([{}]) was dropped: not connected", request_id, op);
			return;
		}
		if (!answer.is_object()) {
			answer = json::object();
		}
		if (!answer.contains("op")) {
			answer["op"] = op;
		}
		proto::Envelope e;
		e.status     = static_cast<uint16_t>(status);
		e.request_id = request_id;
		e.json       = proto::Dump(answer);
		std::string bytes, error;
		if (!proto::Encode(e, bytes, &error)) {
			LogError("World link: the reply to [{}] not sent: {}", op, error);
			return;
		}
		EQ::Net::DynamicPacket p;
		p.PutData(0, bytes.data(), bytes.size());
		m_client->Send(ServerOP_HsControlReply, p);
	};
	if (!m_on_request) {
		reply(proto::Status::UnknownOp, json{{"op", op}, {"message", "unknown op"}});
		return;
	}
	m_on_request(op, body, std::move(reply));
}

void WorldLink::HandleEvent(const std::string& op, const json& body)
{
	if (op == proto::op::kHello) {
		const bool was = m_state.connected;
		if (was) {
			// World sends hello only on a new connection: the old one dropped and the client reconnected between two
			// Ticks. World answers only the connection that asked, so what waited on the old one never gets a reply.
			// (A request sent on the new connection before this hello fails too; its late reply is dropped.)
			const auto failed = m_pending.FailAll("world reconnected");
			if (failed) {
				LogWarning("World link: world reconnected; {} requests failed", failed);
			}
		}
		m_state.connected    = true;
		m_state.since        = UnixNow();
		m_state.build        = body.value("build", std::string());
		m_state.feed_set     = body.value("feed_set", std::string());
		m_state.feed_version = body.value("feed_version", 0u);
		m_state.feed_on      = body.value("feed_on", false);
		m_state.feed_by.clear();
		m_state.zones = body.contains("zones") && body["zones"].is_array() ? body["zones"] : json::array();
		LogInfo(
			"World link: {} world build [{}], content version [{}] (set {}), [{}] zone servers",
			was ? "hello again from" : "connected to", m_state.build, m_state.feed_version, m_state.feed_set,
			m_state.zones.size()
		);
		// content.published for change sets still pending (M4a/M4b) is sent from here
	}
	else if (op == proto::op::kFeedVersion) {
		m_state.feed_set     = body.value("set", m_state.feed_set);
		m_state.feed_version = body.value("version", m_state.feed_version);
		m_state.feed_on      = body.value("on", m_state.feed_on);
		m_state.feed_by      = body.value("by", std::string());
		LogInfo(
			"World link: content version [{}] (set {}) by [{}]", m_state.feed_version, m_state.feed_set, m_state.feed_by
		);
	}
	else if (op == proto::op::kZonesChanged) {
		if (body.contains("zones") && body["zones"].is_array()) {
			m_state.zones = body["zones"];
		}
	}
	else {
		LogInfo("World link: event [{}] ignored", op);
		return;
	}
	if (m_on_event) {
		m_on_event(op, body);
	}
}

void WorldLink::Tick()
{
	if (m_state.connected && !m_client->Handle()) {
		m_state.connected = false;
		m_state.since     = UnixNow();
		const auto failed = m_pending.FailAll("the link to world dropped");
		LogWarning("World link: lost the connection to world ({} requests failed); reconnecting", failed);
		if (m_on_event) {
			m_on_event("disconnected", json::object());
		}
	}
	if (const auto n = m_pending.Expire(SteadyMs())) {
		LogWarning("World link: [{}] requests timed out", n);
	}
}

} // namespace hs::control
