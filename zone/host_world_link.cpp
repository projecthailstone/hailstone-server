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
#include "zone/host_world_link.h"

#include "common/eqemu_logsys.h"
#include "common/event/event_loop.h"
#include "common/event/timer.h"
#include "common/hs_cluster.h"
#include "common/hs_control_protocol.h"
#include "common/hs_crash_record.h"
#include "common/hs_host_protocol.h"
#include "common/net/packet.h"
#include "common/net/servertalk_client_connection.h"
#include "common/servertalk.h"

#include "uv.h"

#include <memory>
#include <utility>

#ifdef __linux__
#include <pthread.h>
#endif

// The zone host's links to world and to hs-control (docs/server/zone-hosts.md 6.1; slices H5-5c, H5-6). See
// host_world_link.h.

namespace {
constexpr uint64 kConnectionCheckMs = 100; // how often the link thread looks whether the connection went
constexpr uint64 kStopFlushMs       = 200; // at Stop: the last messages' time on the wire before the close
}

HostLink::~HostLink()
{
	Stop();
}

bool HostLink::Start(Settings settings, std::function<void()> wake, std::string *error)
{
	if (m_thread.joinable()) {
		if (error) {
			*error = "already started";
		}
		return false;
	}
	if (settings.address.empty() || settings.port == 0) {
		if (error) {
			*error = "no " + settings.peer + " address or port in the config";
		}
		return false;
	}
	m_settings  = std::move(settings);
	m_wake_host = std::move(wake);
	m_stop      = false;
	m_ready     = false;
	try {
		m_thread = std::thread([this] { Main(); });
	}
	catch (const std::exception &e) {
		if (error) {
			*error = e.what();
		}
		return false;
	}
	std::unique_lock<std::mutex> lock(m_mutex);
	m_ready_cv.wait(lock, [this] { return m_ready; });
	return true;
}

void HostLink::Stop()
{
	if (!m_thread.joinable()) {
		return;
	}
	m_stop = true;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_async) {
			uv_async_send(static_cast<uv_async_t *>(m_async));
		}
	}
	m_thread.join();
}

void HostLink::Push(Message m)
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_in.push_back(std::move(m));
	}
	if (m_wake_host) {
		m_wake_host();
	}
}

std::vector<HostLink::Message> HostLink::Take()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	std::vector<Message>        out;
	out.swap(m_in);
	return out;
}

void HostLink::Send(const nlohmann::json &body, uint32 request_id, uint16 status)
{
	if (!m_connected.load()) {
		++m_dropped;
		return;
	}
	std::string bytes, error;
	uint16      opcode = ServerOP_HsCluster;
	bool        ok     = false;
	if (m_settings.carrier == Carrier::Control) {
		hs::control::protocol::Envelope envelope;
		envelope.request_id = request_id;
		envelope.status     = status;
		envelope.json       = hs::control::protocol::Dump(body);
		ok                  = hs::control::protocol::Encode(envelope, bytes, &error);
		opcode              = request_id != 0 ? ServerOP_HsControlReply : ServerOP_HsControlEvent;
	}
	else {
		hs::cluster::Envelope envelope;
		envelope.request_id = request_id;
		envelope.status     = status;
		envelope.json       = hs::control::protocol::Dump(body); // invalid UTF-8 replaced, never thrown
		ok                  = hs::cluster::Encode(envelope, bytes, &error);
	}
	if (!ok) {
		LogError("[host] {} link: [{}] not sent: {}", m_settings.peer, body.value("op", std::string("?")), error);
		++m_dropped;
		return;
	}
	std::lock_guard<std::mutex> lock(m_mutex);
	m_out.emplace_back(opcode, std::move(bytes));
	if (m_async) {
		uv_async_send(static_cast<uv_async_t *>(m_async));
	}
}

void HostLink::Main()
{
#ifdef __linux__
	pthread_setname_np(pthread_self(), m_settings.thread_name.substr(0, 15).c_str());
#endif
	EQEmuLogSys::MarkWorkerThread();
	hs::crash::SetThreadKind(hs::crash::ThreadKind::Network);

	auto &loop = EQ::EventLoop::Get();
	auto  client = std::make_unique<EQ::Net::ServertalkClient>(
		m_settings.address, m_settings.port, false, hs::hosts::kIdentity, m_settings.credentials
	);
	bool connected = false;

	const auto set_connected = [this, &connected](bool now) {
		if (now == connected) {
			return;
		}
		connected = now;
		m_connected.store(now);
		if (!now) {
			std::lock_guard<std::mutex> lock(m_mutex);
			m_out.clear(); // nothing queued for a connection that is gone reaches the next one
		}
		Message m;
		m.kind = now ? Message::Kind::Connected : Message::Kind::Disconnected;
		Push(std::move(m));
		if (now) {
			LogInfo("[host] {} link: connected to [{}:{}] as [{}]", m_settings.peer, m_settings.address, m_settings.port,
			        hs::hosts::kIdentity);
		}
		else {
			LogWarning("[host] {} link: lost; servertalk reconnects", m_settings.peer);
		}
	};

	client->OnConnect([&set_connected](EQ::Net::ServertalkClient *c) { set_connected(c != nullptr); });
	if (m_settings.carrier == Carrier::Control) {
		// hs-control's requests; a reply or an event toward the host has no meaning on this link (1.3's directions)
		client->OnMessage(ServerOP_HsControlRequest, [this](uint16, EQ::Net::Packet &p) {
			hs::control::protocol::Envelope envelope;
			Message                         m;
			std::string                     error;
			if (!hs::control::protocol::Decode(p.Data(), p.Length(), envelope, m.body, m.op, error)) {
				LogWarning("[host] {} link: a message was dropped: {}", m_settings.peer, error);
				return;
			}
			m.kind       = Message::Kind::Body;
			m.request_id = envelope.request_id;
			m.status     = envelope.status;
			Push(std::move(m));
		});
	}
	else {
		client->OnMessage(ServerOP_HsCluster, [this](uint16, EQ::Net::Packet &p) {
			hs::cluster::Envelope envelope;
			Message               m;
			std::string           error;
			if (!hs::cluster::Decode(p.Data(), p.Length(), envelope, m.body, m.op, error)) {
				LogWarning("[host] {} link: a message was dropped: {}", m_settings.peer, error);
				return;
			}
			m.kind       = Message::Kind::Body;
			m.request_id = envelope.request_id;
			m.status     = envelope.status;
			Push(std::move(m));
		});
	}

	const auto flush = [this, &client, &connected] {
		std::deque<std::pair<uint16, std::string>> out;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			out.swap(m_out);
		}
		for (auto &[opcode, bytes] : out) {
			if (!connected) {
				++m_dropped;
				continue;
			}
			EQ::Net::DynamicPacket p;
			p.PutData(0, bytes.data(), bytes.size());
			client->Send(opcode, p);
		}
	};

	bool   down    = false;
	uint64 stop_at = 0;
	std::function<void()> pass;
	EQ::Timer             check([&pass](EQ::Timer *) { pass(); });

	auto *async = new uv_async_t{};
	async->data = &pass;
	uv_async_init(loop.Handle(), async, [](uv_async_t *a) {
		if (!EQ::DispatchAllowed()) {
			return;
		}
		(*static_cast<std::function<void()> *>(a->data))();
	});

	const auto teardown = [&] {
		if (down) {
			return;
		}
		down = true;
		check.Stop();
		client.reset(); // closes the connection
		set_connected(false);
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_async = nullptr;
			m_out.clear();
		}
		uv_close(reinterpret_cast<uv_handle_t *>(async), [](uv_handle_t *h) { delete reinterpret_cast<uv_async_t *>(h); });
		loop.Shutdown();
	};
	pass = [&] {
		if (down) {
			return;
		}
		if (m_stop.load()) {
			// what the host queued last (the zones' stopped reports, a shutdown's answer) goes out, then a moment
			// for the socket to write it before the connection closes
			flush();
			const uint64 now = static_cast<uint64>(uv_now(loop.Handle()));
			if (stop_at == 0) {
				stop_at = now + kStopFlushMs;
			}
			if (now >= stop_at) {
				teardown();
			}
			return;
		}
		if (connected && !client->Handle()) {
			set_connected(false); // up only by OnConnect (after world's servertalk hello); down when the handle goes
		}
		flush();
	};

	check.Start(kConnectionCheckMs, true);
	LogInfo("[host] {} link: to [{}:{}] (thread {})", m_settings.peer, m_settings.address, m_settings.port,
	        m_settings.thread_name);
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_async = async;
		m_ready = true;
	}
	m_ready_cv.notify_all();

	if (!m_stop.load()) {
		loop.Run();
	}
	teardown();
	for (int i = 0; i < 4; ++i) {
		loop.Process(); // the close callbacks before the thread's loop goes
	}
	LogInfo("[host] {} link: stopped ([{}] messages dropped while it was away)", m_settings.peer, m_dropped.load());
}
