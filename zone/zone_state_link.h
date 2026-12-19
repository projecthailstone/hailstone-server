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

// The zone host's state link (docs/server/zone-state.md 8.1; slice S5-17): servertalk with the identity "ZoneState"
// and one ServerOP (ServerOP_HsZoneState), on a thread of its own ("h:state") with its own event loop, as the host's
// other links (zone/host_world_link.h). It listens on the TCP port numbered like the host's resume port (a move's
// target), and connects out to another host's (a move's source). Each connection has an id; the host thread takes
// what arrived (Take) and sends frames by id (Send, any thread). Frames are common/hs_zone_move.h's.

#include "common/types.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class ZoneStateLink {
public:
	struct Settings {
		uint16      listen_port = 0; // 0: no listener (the host cannot be a move's target)
		std::string credentials;     // the shared key
	};
	struct Message {
		enum class Kind : uint8 { Up, Down, Frame };
		Kind        kind = Kind::Frame;
		uint32      conn = 0;
		bool        inbound = false; // accepted by the listener (another host is the move's source)
		std::string bytes;
	};

	ZoneStateLink() = default;
	~ZoneStateLink(); // Stop
	ZoneStateLink(const ZoneStateLink &)            = delete;
	ZoneStateLink &operator=(const ZoneStateLink &) = delete;

	bool Start(Settings settings, std::function<void()> wake, std::string *error = nullptr);
	void Stop();
	bool Running() const { return m_thread.joinable(); }

	// Any thread. A new outbound connection's id (Up when it is identified, Down when it fails or goes)
	uint32 Connect(const std::string &address, uint16 port);
	void   Close(uint32 conn);
	// Any thread: queued for the link thread; dropped (counted) when the connection is not up
	void   Send(uint32 conn, std::string bytes);
	// Host thread: what arrived since the last call, in order
	std::vector<Message> Take();
	uint64 Dropped() const { return m_dropped.load(); }

private:
	struct Command {
		enum class Kind : uint8 { Connect, Close, Send };
		Kind        kind = Kind::Send;
		uint32      conn = 0;
		std::string address;
		uint16      port = 0;
		std::string bytes;
	};
	void Main();
	void Push(Message m);

	Settings              m_settings;
	std::function<void()> m_wake_host;
	std::thread           m_thread;
	std::atomic<bool>     m_stop{false};
	std::atomic<uint32>   m_next_conn{1};
	std::atomic<uint64>   m_dropped{0};

	std::mutex              m_mutex; // m_in, m_commands, m_async, m_ready
	std::condition_variable m_ready_cv;
	bool                    m_ready = false;
	void                   *m_async = nullptr;
	std::vector<Message>    m_in;
	std::deque<Command>     m_commands;
};
