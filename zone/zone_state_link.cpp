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
#include "zone/zone_state_link.h"

#include "common/eqemu_logsys.h"
#include "common/event/event_loop.h"
#include "common/event/timer.h"
#include "common/hs_crash_record.h"
#include "common/hs_zone_move.h"
#include "common/net/packet.h"
#include "common/net/servertalk_client_connection.h"
#include "common/net/servertalk_server.h"
#include "common/servertalk.h"

#include "uv.h"

#include <map>
#include <memory>
#include <utility>

#ifdef __linux__
#include <pthread.h>
#endif

namespace {
constexpr uint64 kCheckMs    = 100;
constexpr uint64 kStopFlushMs = 200;
} // namespace

ZoneStateLink::~ZoneStateLink()
{
	Stop();
}

bool ZoneStateLink::Start(Settings settings, std::function<void()> wake, std::string *error)
{
	if (m_thread.joinable()) {
		if (error) {
			*error = "already started";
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

void ZoneStateLink::Stop()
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

void ZoneStateLink::Push(Message m)
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_in.push_back(std::move(m));
	}
	if (m_wake_host) {
		m_wake_host();
	}
}

std::vector<ZoneStateLink::Message> ZoneStateLink::Take()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	std::vector<Message>        out;
	out.swap(m_in);
	return out;
}

uint32 ZoneStateLink::Connect(const std::string &address, uint16 port)
{
	Command c;
	c.kind    = Command::Kind::Connect;
	c.conn    = m_next_conn.fetch_add(1);
	c.address = address;
	c.port    = port;
	const uint32 id = c.conn;
	std::lock_guard<std::mutex> lock(m_mutex);
	m_commands.push_back(std::move(c));
	if (m_async) {
		uv_async_send(static_cast<uv_async_t *>(m_async));
	}
	return id;
}

void ZoneStateLink::Close(uint32 conn)
{
	Command c;
	c.kind = Command::Kind::Close;
	c.conn = conn;
	std::lock_guard<std::mutex> lock(m_mutex);
	m_commands.push_back(std::move(c));
	if (m_async) {
		uv_async_send(static_cast<uv_async_t *>(m_async));
	}
}

void ZoneStateLink::Send(uint32 conn, std::string bytes)
{
	Command c;
	c.kind  = Command::Kind::Send;
	c.conn  = conn;
	c.bytes = std::move(bytes);
	std::lock_guard<std::mutex> lock(m_mutex);
	m_commands.push_back(std::move(c));
	if (m_async) {
		uv_async_send(static_cast<uv_async_t *>(m_async));
	}
}

void ZoneStateLink::Main()
{
#ifdef __linux__
	pthread_setname_np(pthread_self(), "h:state");
#endif
	EQEmuLogSys::MarkWorkerThread();
	hs::crash::SetThreadKind(hs::crash::ThreadKind::Network);

	auto &loop = EQ::EventLoop::Get();

	struct Out {
		std::unique_ptr<EQ::Net::ServertalkClient> client;
		bool                                       up = false;
	};
	std::map<uint32, Out>                                                    outs;
	std::map<uint32, std::weak_ptr<EQ::Net::ServertalkServerConnection>>    ins;
	std::map<EQ::Net::ServertalkServerConnection *, uint32>                  in_ids;
	std::unique_ptr<EQ::Net::ServertalkServer>                               server;

	if (m_settings.listen_port) {
		EQ::Net::ServertalkServerOptions opts;
		opts.port        = m_settings.listen_port;
		opts.credentials = m_settings.credentials;
		server           = std::make_unique<EQ::Net::ServertalkServer>();
		server->Listen(opts);
		server->OnConnectionIdentified(hs::zone_move::kIdentity, [&, this](std::shared_ptr<EQ::Net::ServertalkServerConnection> c) {
			const uint32 id = m_next_conn.fetch_add(1);
			ins[id]         = c;
			in_ids[c.get()] = id;
			c->OnMessage(ServerOP_HsZoneState, [this, id](uint16, EQ::Net::Packet &p) {
				Message m;
				m.kind    = Message::Kind::Frame;
				m.conn    = id;
				m.inbound = true;
				m.bytes.assign(static_cast<const char *>(p.Data()), p.Length());
				Push(std::move(m));
			});
			LogInfo("[host] State link: a source host connected (connection [{}])", id);
			Message m;
			m.kind    = Message::Kind::Up;
			m.conn    = id;
			m.inbound = true;
			Push(std::move(m));
		});
		server->OnConnectionRemoved(hs::zone_move::kIdentity, [&, this](std::shared_ptr<EQ::Net::ServertalkServerConnection> c) {
			auto it = in_ids.find(c.get());
			if (it == in_ids.end()) {
				return;
			}
			const uint32 id = it->second;
			in_ids.erase(it);
			ins.erase(id);
			Message m;
			m.kind    = Message::Kind::Down;
			m.conn    = id;
			m.inbound = true;
			Push(std::move(m));
		});
	}

	const auto send_to = [&, this](uint32 conn, const std::string &bytes) {
		EQ::Net::DynamicPacket p;
		p.PutData(0, const_cast<char *>(bytes.data()), bytes.size());
		if (auto o = outs.find(conn); o != outs.end()) {
			if (o->second.up && o->second.client) {
				o->second.client->Send(ServerOP_HsZoneState, p);
				return;
			}
		}
		else if (auto i = ins.find(conn); i != ins.end()) {
			if (auto c = i->second.lock()) {
				c->Send(ServerOP_HsZoneState, p);
				return;
			}
		}
		++m_dropped;
	};

	const auto connect = [&, this](uint32 conn, const std::string &address, uint16 port) {
		Out o;
		o.client = std::make_unique<EQ::Net::ServertalkClient>(address, port, false, hs::zone_move::kIdentity,
			m_settings.credentials);
		o.client->OnConnect([this, conn, &outs](EQ::Net::ServertalkClient *c) {
			auto it = outs.find(conn);
			if (it == outs.end()) {
				return;
			}
			const bool now = c != nullptr;
			if (now == it->second.up) {
				return;
			}
			it->second.up = now;
			Message m;
			m.kind = now ? Message::Kind::Up : Message::Kind::Down;
			m.conn = conn;
			Push(std::move(m));
		});
		o.client->OnMessage(ServerOP_HsZoneState, [this, conn](uint16, EQ::Net::Packet &p) {
			Message m;
			m.kind = Message::Kind::Frame;
			m.conn = conn;
			m.bytes.assign(static_cast<const char *>(p.Data()), p.Length());
			Push(std::move(m));
		});
		outs[conn] = std::move(o);
		LogInfo("[host] State link: connecting to [{}:{}] (connection [{}])", address, port, conn);
	};

	const auto close = [&, this](uint32 conn) {
		if (auto o = outs.find(conn); o != outs.end()) {
			const bool was_up = o->second.up;
			outs.erase(o); // closes the connection
			if (was_up) {
				Message m;
				m.kind = Message::Kind::Down;
				m.conn = conn;
				Push(std::move(m));
			}
			return;
		}
		if (auto i = ins.find(conn); i != ins.end()) {
			if (auto c = i->second.lock()) {
				if (auto h = c->Handle()) {
					h->Disconnect();
				}
			}
		}
	};

	bool   down    = false;
	uint64 stop_at = 0;
	std::function<void()> pass;
	EQ::Timer check([&pass](EQ::Timer *) { pass(); });

	auto *async = new uv_async_t{};
	async->data = &pass;
	uv_async_init(loop.Handle(), async, [](uv_async_t *a) {
		if (!EQ::DispatchAllowed()) {
			return;
		}
		(*static_cast<std::function<void()> *>(a->data))();
	});

	const auto run_commands = [&] {
		std::deque<Command> cmds;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			cmds.swap(m_commands);
		}
		for (auto &c : cmds) {
			switch (c.kind) {
				case Command::Kind::Connect: connect(c.conn, c.address, c.port); break;
				case Command::Kind::Close: close(c.conn); break;
				case Command::Kind::Send: send_to(c.conn, c.bytes); break;
			}
		}
	};

	const auto teardown = [&] {
		if (down) {
			return;
		}
		down = true;
		check.Stop();
		outs.clear();
		ins.clear();
		in_ids.clear();
		server.reset();
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_async = nullptr;
			m_commands.clear();
		}
		uv_close(reinterpret_cast<uv_handle_t *>(async), [](uv_handle_t *h) { delete reinterpret_cast<uv_async_t *>(h); });
		loop.Shutdown();
	};
	pass = [&] {
		if (down) {
			return;
		}
		run_commands();
		if (m_stop.load()) {
			const uint64 now = static_cast<uint64>(uv_now(loop.Handle()));
			if (stop_at == 0) {
				stop_at = now + kStopFlushMs;
			}
			if (now >= stop_at) {
				teardown();
			}
			return;
		}
		for (auto &[id, o] : outs) {
			if (o.up && o.client && !o.client->Handle()) {
				o.up = false;
				Message m;
				m.kind = Message::Kind::Down;
				m.conn = id;
				Push(std::move(m));
			}
		}
	};

	check.Start(kCheckMs, true);
	if (m_settings.listen_port) {
		LogInfo("[host] State link: listening on TCP port [{}] as [{}] (thread h:state)", m_settings.listen_port,
			hs::zone_move::kIdentity);
	}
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
		loop.Process();
	}
	LogInfo("[host] State link: stopped ([{}] frames dropped)", m_dropped.load());
}
