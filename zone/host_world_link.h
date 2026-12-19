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

// The zone host's links (docs/server/zone-hosts.md 6.1): one servertalk connection each, with the identity
// "ZoneHost", carrying H's ops (common/hs_host_protocol.h):
//
//   to world (slice H5-5c)       ServerOP_HsCluster, HSCL envelope (common/hs_cluster.h); thread "h:world"
//   to hs-control (slice H5-6)   port 3011 (control.host_port), THSC envelope (common/hs_control_protocol.h) on the
//                                fixed directions of step5-plan.md 1.3: requests come on ServerOP_HsControlRequest,
//                                the host answers on ServerOP_HsControlReply and sends hello, metrics and the zone
//                                events on ServerOP_HsControlEvent; thread "h:control"
//
// The host's zones keep their own "Zone" connections; these are the host's.
//
// Each runs on a thread of its own with its own event loop (the host thread has none: it waits on its zones'
// reports), like the resume endpoint's "h:resume". What world sends is decoded there and queued for the host thread,
// which is woken (the driver's Notify) and takes it with Take(); what the host sends is queued and written by the link
// thread. A lost connection is retried by servertalk every 100 ms (the client's own timer); the host thread sees
// Connected and Disconnected messages in order with the rest.

#include "common/json/json.hpp"
#include "common/types.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class HostLink {
public:
	enum class Carrier : uint8 { Cluster, Control };

	struct Settings {
		std::string address;      // the peer's servertalk address and port (world: eqemu_config.json's world.tcp)
		uint16      port = 0;
		std::string credentials;  // the shared key
		Carrier     carrier     = Carrier::Cluster;
		std::string thread_name = "h:world";
		std::string peer        = "World"; // in log lines
	};

	struct Message {
		enum class Kind : uint8 { Connected, Disconnected, Body };
		Kind           kind       = Kind::Body;
		std::string    op;
		nlohmann::json body;
		uint32         request_id = 0;
		uint16         status     = 0;
	};

	HostLink() = default;
	~HostLink(); // Stop
	HostLink(const HostLink &)            = delete;
	HostLink &operator=(const HostLink &) = delete;

	// Starts the thread; `wake` is called (on the link thread) after each message is queued
	bool Start(Settings settings, std::function<void()> wake, std::string *error = nullptr);
	// Closes the connection and joins the thread
	void Stop();

	// Any thread: queued for the link thread; dropped (counted) while not connected. On the Control carrier a message
	// with a request id goes as a reply, one without as an event.
	void Send(const nlohmann::json &body, uint32 request_id = 0, uint16 status = 0);
	// Host thread: what arrived since the last call, in order
	std::vector<Message> Take();

	uint64 Dropped() const { return m_dropped.load(); }

private:
	struct Loop;
	void Main();
	void Push(Message m);

	Settings              m_settings;
	std::function<void()> m_wake_host;
	std::thread           m_thread;
	std::atomic<bool>     m_stop{false};
	std::atomic<bool>     m_connected{false};
	std::atomic<uint64>   m_dropped{0};

	std::mutex              m_mutex; // m_in, m_out, m_async, m_ready
	std::condition_variable m_ready_cv;
	bool                    m_ready = false;
	void                   *m_async = nullptr; // the loop's uv_async_t (null once closed)
	std::vector<Message>    m_in;
	std::deque<std::pair<uint16, std::string>> m_out; // ServerOP and encoded envelope
};

using HostWorldLink = HostLink;
