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

// The zone host's resume endpoint (docs/server/zone-hosts.md 4.11, client-resume.md 7.2; slice H5-5d).
//
// The host (RunHost, zone/main.cpp) starts it on the first port of its block before any zone, and stops it after the
// last zone thread has ended. It runs on a thread of its own, "h:resume", with its own event loop: the first piece of
// the host's network thread (zone-hosts.md 3.5). That thread owns the UDP socket, the stream identifier (every patch
// is registered, and a stream that is not RoF2_resume is closed), and hs::resume::HostResumeCore, which reads each
// hello, runs client-resume.md 5.4 steps 1-5 and relays the stream to the zone thread that runs the token's zone
// (common/hailstone/resume_host.h, common/net/relayed_stream.h).
//
// Each zone thread of the host tells the endpoint about its zone through the process's ZoneRegistry:
//   HsHostResume::ZoneLoading  before Zone::Bootup: the zone is being built (a hello for it is answered "loading"
//                              and held);
//   HsHostResume::ZoneRunning  once its acceptor exists: relayed streams are posted to its inbox (Exec at the tick
//                              boundary) and handed to the acceptor (HsResumeAcceptor::AddRelayed);
//   HsHostResume::ZoneEnded    when its loop has ended (a stream posted after that is never run: it is released, and
//                              the endpoint closes the client's stream).
// In single-zone mode no endpoint runs and these do nothing (hs::zone_thread::HostMode() is false).

#include "common/eq_stream_intf.h"
#include "common/hailstone/resume_host.h"
#include "common/types.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

class HsResumeAcceptor;

class HostResumeEndpoint {
public:
	struct Settings {
		uint16                                  port = 0;
		EQStreamManagerInterfaceOptions         stream_options{0, false, false};
		hs::resume::HostResumeCore::Options     core;
		std::string                             key_file;     // resume.key (beside hs-control's secret.key)
		uint32                                  busy_poll_ms = 5;  // the pass while streams or relays exist
		uint32                                  idle_poll_ms = 50; // the pass with nothing open
	};

	HostResumeEndpoint() = default;
	~HostResumeEndpoint(); // Stop
	HostResumeEndpoint(const HostResumeEndpoint&)            = delete;
	HostResumeEndpoint& operator=(const HostResumeEndpoint&) = delete;

	// Starts the thread and waits until its socket is open. False (with why) when the thread could not start.
	bool Start(Settings settings, std::string* error = nullptr);
	// Closes every held stream and relay, the socket and the loop, and joins the thread (the host's last step)
	void Stop();
	bool   Running() const { return m_running.load(std::memory_order_acquire); }
	uint16 Port() const { return m_settings.port; }

	// The settings from the calling (host) thread's rules and the process's config: port, the zone's stream options
	// (Network:*), the hello limits (Zone:ResumeHello*), resume.key's path
	static Settings FromRules(uint16 port);

private:
	struct Loop; // the thread's loop state (its handles)

	void Main();

	Settings                m_settings;
	std::thread             m_thread;
	std::atomic<bool>       m_running{false};
	std::atomic<bool>       m_stop{false};
	std::mutex              m_mutex;   // m_ready, m_wake
	std::condition_variable m_ready_cv;
	bool                    m_ready = false;
	void                   *m_wake  = nullptr; // the loop's uv_async_t, under m_mutex (null once closed)
};

// The zone thread's side (no-ops outside host mode)
namespace HsHostResume {
// Before Zone::Bootup: this zone is being built on this host
void ZoneLoading(uint32 zone_id, uint32 instance_id, const std::string& short_name);
// The zone is up and its acceptor takes relayed streams (on the zone thread; `acceptor` lives until ZoneEnded)
void ZoneRunning(HsResumeAcceptor* acceptor);
// The zone thread's loop has ended (before its teardown): no more streams for it
void ZoneEnded();
} // namespace HsHostResume
