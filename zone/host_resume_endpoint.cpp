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
#include "zone/host_resume_endpoint.h"

#include "common/eq_stream_ident.h"
#include "common/eqemu_logsys.h"
#include "common/event/event_loop.h"
#include "common/event/timer.h"
#include "common/hailstone/resume.h"
#include "common/hs_crash_record.h"
#include "common/misc.h"
#include "common/net/eqstream.h"
#include "common/patches/patches.h"
#include "common/rulesys.h"
#include "zone/hailstone_resume_hello.h"
#include "zone/zone_config.h"
#include "zone/zone_thread_runner.h"
#include "fmt/format.h"

#include "uv.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
#include <functional>
#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#ifdef __linux__
#include <pthread.h>
#endif

// The zone host's resume endpoint (docs/server/zone-hosts.md 4.11; slice H5-5d). See host_resume_endpoint.h.

namespace {

namespace hr = hs::resume;

// The stock stream manager binds with UV_UDP_REUSEADDR and ignores the result, so a port another socket holds (a zone
// world handed it, another host's block) is shared silently: unicast datagrams then reach only one of the two. A bind
// without SO_REUSEADDR fails on Linux while any socket holds the port, so a test bind first tells it (H5-5d review).
bool UdpPortFree(uint16 port, std::string *why)
{
	const auto fd = ::socket(AF_INET, SOCK_DGRAM, 0);
#ifdef _WIN32
	if (fd == INVALID_SOCKET) {
		*why = fmt::format("no socket for the bind test: Winsock {}", WSAGetLastError());
		return false;
	}
	// Unlike POSIX, the Windows default can allow a second socket to share a bound UDP port.
	const BOOL exclusive = TRUE;
	if (setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&exclusive), sizeof(exclusive))) {
		*why = fmt::format("cannot make the bind test exclusive: Winsock {}", WSAGetLastError());
		closesocket(fd);
		return false;
	}
#else
	if (fd < 0) {
		*why = fmt::format("no socket for the bind test: {}", std::strerror(errno));
		return false;
	}
#endif
	sockaddr_in a{};
	a.sin_family      = AF_INET;
	a.sin_port        = htons(port);
	a.sin_addr.s_addr = htonl(INADDR_ANY);
	const int rc      = ::bind(fd, reinterpret_cast<const sockaddr *>(&a), sizeof(a));
#ifdef _WIN32
	const int err = rc ? uv_translate_sys_error(WSAGetLastError()) : 0;
	closesocket(fd);
#else
	const int err = rc ? uv_translate_sys_error(errno) : 0;
	::close(fd);
#endif
	if (rc != 0) {
		*why = fmt::format("UDP port [{}] cannot be bound ({}): another socket holds it", port, uv_strerror(err));
		return false;
	}
	return true;
}

uint64 SteadyMs()
{
	return static_cast<uint64>(
		std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()
	);
}

constexpr uint64 kKeyCheckMs = 5000; // resume.key is read again this often (hs-control rotates it by rename)

// the zone thread's registration (class Z: one per zone thread)
thread_local uint64            t_registration = 0;
thread_local HsResumeAcceptor *t_acceptor     = nullptr;

} // namespace

// --- the endpoint ---

HostResumeEndpoint::~HostResumeEndpoint()
{
	Stop();
}

HostResumeEndpoint::Settings HostResumeEndpoint::FromRules(uint16 port)
{
	Settings s;
	s.port = port;
	// as a zone opens its own port (zone/main.cpp)
	EQStreamManagerInterfaceOptions opts(port, false, RuleB(Network, CompressZoneStream));
	opts.reliable_stream_options.resend_delay_ms     = RuleI(Network, ResendDelayBaseMS);
	opts.reliable_stream_options.resend_delay_factor = RuleR(Network, ResendDelayFactor);
	opts.reliable_stream_options.resend_delay_min    = RuleI(Network, ResendDelayMinMS);
	opts.reliable_stream_options.resend_delay_max    = RuleI(Network, ResendDelayMaxMS);
	opts.reliable_stream_options.outgoing_data_rate  = RuleR(Network, ClientDataRate);
	s.stream_options = opts;

	s.core.limits.per_ip_per_s   = static_cast<uint32>(std::max(0, RuleI(Zone, ResumeHelloPerIPPerS)));
	s.core.limits.per_char_per_s = static_cast<uint32>(std::max(0, RuleI(Zone, ResumeHelloPerCharPerS)));
	s.core.limits.lifetime_s     = static_cast<uint32>(std::max(0, RuleI(Zone, ResumeTokenLifetimeS)));
	s.key_file                   = hr::KeyFileBeside(ZoneConfig::get()->ControlSecretKeyFile);
	return s;
}

bool HostResumeEndpoint::Start(Settings settings, std::string *error)
{
	if (m_running.load()) {
		if (error) {
			*error = "already running";
		}
		return false;
	}
	if (std::string why; !UdpPortFree(settings.port, &why)) {
		// no endpoint rather than one sharing the port: hellos would reach whichever socket the kernel picks
		if (error) {
			*error = why;
		}
		return false;
	}
	m_settings = std::move(settings);
	m_stop     = false;
	m_ready    = false;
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
	m_running = true;
	return true;
}

void HostResumeEndpoint::Stop()
{
	if (!m_thread.joinable()) {
		return;
	}
	m_stop = true;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_wake) {
			uv_async_send(static_cast<uv_async_t *>(m_wake));
		}
	}
	m_thread.join();
	m_running = false;
}

struct HostResumeEndpoint::Loop {
	EQStreamIdentifier                        identifier;
	std::unique_ptr<EQ::Net::EQStreamManager> manager;
	std::unique_ptr<hr::HostResumeCore>       core;
	std::unique_ptr<hr::KeyRingFile>          keys;
	uv_async_t                               *async      = nullptr;
	uint64                                    keys_at_ms = 0;
	bool                                      keys_ok    = false;
	bool                                      keys_logged = false;
	bool                                      busy       = false;
	bool                                      down       = false;
};

void HostResumeEndpoint::Main()
{
#ifdef __linux__
	pthread_setname_np(pthread_self(), "h:resume");
#endif
	// its log lines go to the console and the host's file only, never a zone's GM say or Discord hooks
	EQEmuLogSys::MarkWorkerThread();
	hs::crash::SetThreadKind(hs::crash::ThreadKind::Network);

	auto &loop = EQ::EventLoop::Get();
	Loop  l;
	RegisterAllPatches(l.identifier);
	RegisterResumePatches(l.identifier);
	l.keys = std::make_unique<hr::KeyRingFile>(m_settings.key_file);
	l.core = std::make_unique<hr::HostResumeCore>(hr::ZoneRegistry::Host(), m_settings.core);

	l.manager = std::make_unique<EQ::Net::EQStreamManager>(m_settings.stream_options);
	l.manager->OnNewConnection([&l](std::shared_ptr<EQ::Net::EQStream> stream) {
		l.identifier.AddStream(stream);
		LogInfo(
			"Resume endpoint: new connection from [{}]:[{}]", long2ip(stream->GetRemoteIP()), ntohs(stream->GetRemotePort())
		);
	});

	// one pass of the endpoint: the async wakes one (a relay's push from a zone thread, or Stop), the timer paces the rest
	std::function<void()> pass;
	EQ::Timer             timer([&pass](EQ::Timer *) { pass(); });

	l.async = new uv_async_t{};
	l.async->data = &pass;
	uv_async_init(loop.Handle(), l.async, [](uv_async_t *a) {
		if (!EQ::DispatchAllowed()) {
			return;
		}
		(*static_cast<std::function<void()> *>(a->data))();
	});
	l.core->SetWake([async = l.async] { uv_async_send(async); });

	const auto teardown = [&] {
		if (l.down) {
			return;
		}
		l.down = true;
		l.core->Shutdown();
		timer.Stop();
		l.manager.reset();
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_wake = nullptr;
		}
		l.core->SetWake({});
		uv_close(reinterpret_cast<uv_handle_t *>(l.async), [](uv_handle_t *h) { delete reinterpret_cast<uv_async_t *>(h); });
		l.async = nullptr;
		loop.Shutdown();
	};
	pass = [&] {
		if (l.down) {
			return;
		}
		if (m_stop.load(std::memory_order_acquire)) {
			teardown();
			return;
		}
		const uint64 now_ms = SteadyMs();
		if (!l.keys_ok || now_ms - l.keys_at_ms >= kKeyCheckMs) {
			std::string error;
			l.keys_ok    = l.keys->Refresh(&error);
			l.keys_at_ms = now_ms;
			if (!l.keys_ok && !l.keys_logged) {
				LogError(
					"Resume endpoint: no usable resume key in [{}]{}{}: every hello is refused (reason 1)",
					m_settings.key_file, error.empty() ? "" : ": ", error
				);
				l.keys_logged = true;
			}
			else if (l.keys_ok) {
				l.keys_logged = false;
			}
		}

		l.identifier.Process();
		std::string        patch;
		EQStreamInterface *s = nullptr;
		while ((s = l.identifier.PopIdentified(&patch))) {
			if (IsResumePatch(patch)) {
				LogInfo("Resume endpoint: resume stream from [{}]", hr::HelloStreams::Where(s));
				l.core->Add(s, now_ms);
				continue;
			}
			// only resumes come here: a zone-in goes to the zone's own port
			LogInfo(
				"Resume endpoint: closed a [{}] stream from [{}]: only resume hellos are taken here", patch,
				hr::HelloStreams::Where(s)
			);
			s->Close();
			s->ReleaseFromUse();
			delete s;
		}
		l.core->Process(now_ms, static_cast<uint32>(std::time(nullptr)), l.keys_ok ? &l.keys->Ring() : nullptr);

		// a short pace while a stream or a relay is open, a long one with nothing open
		const bool busy = l.core->Busy();
		if (busy != l.busy) {
			l.busy = busy;
			timer.Stop();
			timer.Start(busy ? m_settings.busy_poll_ms : m_settings.idle_poll_ms, true);
		}
	};
	timer.Start(m_settings.idle_poll_ms, true);

	LogInfo(
		"Resume endpoint: listening on UDP port [{}] (thread h:resume), resume key [{}]", m_settings.port,
		m_settings.key_file
	);
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_wake  = l.async;
		m_ready = true;
	}
	m_ready_cv.notify_all();

	if (!m_stop.load()) {
		loop.Run();
	}
	teardown();
	// the close callbacks (the socket, the async, the timers) before the thread's loop goes
	for (int i = 0; i < 4; ++i) {
		loop.Process();
	}
	const auto &c = l.core->GetCounters();
	LogInfo(
		"Resume endpoint: stopped: [{}] hellos, [{}] routed, [{}] refused, [{}] refused loading, [{}] dropped, [{}] not "
		"taken by a zone thread", c.hellos, c.routed, c.refused, c.loading, c.dropped, c.attach_refused
	);
}

// --- the zone thread's side ---

namespace HsHostResume {

void ZoneLoading(uint32 zone_id, uint32 instance_id, const std::string &short_name)
{
	if (!hs::zone_thread::HostMode() || zone_id == 0) {
		return;
	}
	if (t_registration != 0) {
		hr::ZoneRegistry::Host().Remove(t_registration);
	}
	t_registration = hr::ZoneRegistry::Host().AddLoading(zone_id, static_cast<uint16>(instance_id), short_name);
}

void ZoneRunning(HsResumeAcceptor *acceptor)
{
	auto *runner = hs::zone_thread::Self();
	if (!hs::zone_thread::HostMode() || t_registration == 0 || !runner || !acceptor) {
		return;
	}
	t_acceptor = acceptor;
	hr::ZoneRegistry::Host().SetRunning(t_registration, [runner](std::unique_ptr<EQStreamInterface> stream) {
		// the stream travels in a shared holder (the inbox's functions are copyable): run, it goes to the acceptor;
		// never run (the zone ended first), the holder releases it and the endpoint closes the client's stream
		auto holder = std::make_shared<std::unique_ptr<EQStreamInterface>>(std::move(stream));
		return runner->Exec([holder]() -> std::string {
			if (!t_acceptor || !*holder) {
				return "no acceptor: the relayed stream is released";
			}
			t_acceptor->AddRelayed(holder->release());
			return "attached a relayed resume stream";
		}) != 0;
	});
}

void ZoneEnded()
{
	if (t_registration != 0) {
		hr::ZoneRegistry::Host().Remove(t_registration);
		t_registration = 0;
	}
	t_acceptor = nullptr;
}

} // namespace HsHostResume
