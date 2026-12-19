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

// hs-control's link to world (docs/server/management.md, "Talking to world", slice M3): a servertalk client with
// the identity "HsControl", authenticated by the shared key of eqemu_config.json. It reconnects by itself (the
// servertalk client retries every 100 ms); the link counts as up from world's hello until the connection drops.
// Requests wait for their reply with a timeout; when the link drops every waiting request fails at once.
// Everything here runs on the event loop's thread.

#include "common/hs_control_protocol.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace EQ {
class Timer;
namespace Net {
class ServertalkClient;
class Packet;
} // namespace Net
} // namespace EQ

namespace hs::control {

class WorldLink {
public:
	struct Options {
		std::string address;          // world's servertalk address
		int         port = 9000;
		std::string shared_key;
		uint64_t    request_timeout_ms = 30000; // an apply waits for the publish lock at most 0 s, then runs
	};
	using Result = protocol::PendingRequests::Result;
	using Done   = protocol::PendingRequests::Done;

	// What world last said about itself: the hello, then feed.version and zones.changed events on top.
	struct State {
		bool           connected    = false;
		int64_t        since        = 0;   // unix time of the hello (connected) or of the drop
		std::string    build;
		std::string    feed_set;
		uint32_t       feed_version = 0;
		bool           feed_on      = false;
		std::string    feed_by;            // who moved it last (gm, boot, control), when an event said
		nlohmann::json zones = nlohmann::json::array();
	};
	// An event as world sent it ({"op": ..., ...}), after the state took it. For step 5's WebSocket topics.
	using EventFn = std::function<void(const std::string& op, const nlohmann::json& body)>;
	// A request world sends (ServerOP_HsControlRequest the other way, slice N8c: op ingame.policy). `reply` sends
	// ServerOP_HsControlReply with the request's id, at most once, on the connection that is up then.
	using ReplyFn   = std::function<void(protocol::Status, nlohmann::json)>;
	using RequestFn = std::function<void(const std::string& op, const nlohmann::json& body, ReplyFn reply)>;

	explicit WorldLink(Options options);
	~WorldLink();

	WorldLink(const WorldLink&)            = delete;
	WorldLink& operator=(const WorldLink&) = delete;

	bool         Connected() const { return m_state.connected; }
	const State& GetState() const { return m_state; }
	void         OnEvent(EventFn fn) { m_on_event = std::move(fn); }
	void         OnRequest(RequestFn fn) { m_on_request = std::move(fn); }

	// Sends {"op": op, ...fields}. `done` is called once, on the loop: with world's reply, or unanswered (not
	// connected, timed out, or the link dropped). Unanswered requests may still have run in world.
	void Request(const std::string& op, nlohmann::json fields, Done done, uint64_t timeout_ms = 0);

private:
	void OnMessage(uint16_t opcode, EQ::Net::Packet& p);
	void Tick();
	void HandleEvent(const std::string& op, const nlohmann::json& body);
	void HandleRequest(uint32_t request_id, const std::string& op, const nlohmann::json& body);

	Options                                m_options;
	std::unique_ptr<EQ::Net::ServertalkClient> m_client;
	std::unique_ptr<EQ::Timer>             m_timer;
	protocol::PendingRequests              m_pending;
	State                                  m_state;
	EventFn                                m_on_event;
	RequestFn                              m_on_request;
};

// The unix time now and the steady milliseconds now (the request table's clock).
int64_t  UnixNow();
uint64_t SteadyMs();

} // namespace hs::control
