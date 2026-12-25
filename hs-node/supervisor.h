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

// hs-node's process table (docs/server/hot-patch-ops.md 6.1-6.4, slice D5-4a). hs-node is the parent of every
// game process in its container; nothing is adopted, so every exit status is read with waitpid. It
//
// - starts each entry (fork + execve; its own process group; stdout and stderr appended to logs/node/<name>.log;
//   the server folder as its working folder unless "cwd"; a release's binary only after the release verifies);
//   when an entry ends, what it left in its process group is SIGKILLed (a forked child keeps no port from its restart);
// - restarts by the policy of node_core.h (back-off 1 s doubling to 60 s; node.crash_limit abnormal exits within
//   node.crash_window_s stop the restarts; exits 75 and 76 restarted and never counted);
// - runs the hang watchdog over a socket pair (fd 3 in the child, HS_NODE_WATCHDOG_FD);
// - reads the crash record (logs/crash/*-<pid>.rec) after every exit and the tick page (state/tick/*-<pid>.page)
//   after a SIGKILL, and reports both with proc.exit;
// - leases port blocks, moves core files to cores/<release>/<name>.<pid>, measures memory and CPU every 10 s, and
//   deletes logs older than node.log_days;
// - writes its table to state/node.json at every change, and upgrades itself by re-exec: execve keeps the pid, so the
//   children stay its children; the new image reads state/node.json (--resume) and waits for them as before.
//
// Everything runs on EQ::EventLoop's thread.

#include "hs-node/node_core.h"
#ifdef __linux__
#include "hs-node/host_metrics.h"
#endif

#include "common/json/json.hpp"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

typedef struct uv_poll_s   uv_poll_t;
typedef struct uv_signal_s uv_signal_t;
typedef struct uv_timer_s  uv_timer_t;

namespace hs::node {

class Supervisor {
public:
	struct Options {
		std::string              server_dir; // absolute; children's working folder and the base of relative paths
		std::string              state_dir;  // absolute; node.json, tick/
		std::string              log_dir;    // absolute; node/<name>.log, crash/
		NodeConfig               config;
		std::string              build;      // hs-node's build id
		std::string              release_key_override; // HS_RELEASE_PUB: a key file, or "none" (no check: tests only)
	};

	// A reply to hs-control (or hsctl through it): ok, or refused/failed with a message.
	struct Result {
		bool           ok      = false;
		bool           refused = false; // the request was wrong for the state (409/400), not a failure
		std::string    message;
		nlohmann::json body = nlohmann::json::object();
	};
	using Done    = std::function<void(Result)>;
	using EventFn = std::function<void(const std::string& op, const nlohmann::json& body)>;

	explicit Supervisor(Options options);
	~Supervisor();
	Supervisor(const Supervisor&)            = delete;
	Supervisor& operator=(const Supervisor&) = delete;

	// Starts the timers and the SIGCHLD watch, then the table: with `resume` the table of state/node.json (after a
	// re-exec: its children are still ours), otherwise the configured entries with autostart.
	bool Start(bool resume, std::string& error);

	// proc.start: {name} starts a known entry (clearing a crash-loop stop); with bin (and the other spec fields, see
	// ParseLinkSpec: a release's binary only, no env or cwd) it adds or replaces a stopped entry that proc.start added
	// before; an entry of hailstorm.json is never replaced. Answered once the process runs (or waits for its "after").
	Result StartProcess(const nlohmann::json& request);
	// proc.stop: {name, signal?: "TERM"|"INT"|"KILL"|"HUP"|"QUIT"|"NONE", timeout_s?}: the signal, then SIGKILL after
	// the timeout; answered when it has exited. Not restarted until started again. "NONE" (H5-6) sends nothing now: the
	// asker ends the process another way (a zone host's host.shutdown); a later stop with a signal sends that one.
	void   StopProcess(const nlohmann::json& request, Done done);
	// proc.restart: {name, signal?, timeout_s?, delay_ms?}: stops it (as proc.stop) and starts it again, both here, so
	// it works when the asker is the process itself (hs-control). With delay_ms (1 to 10000) it is answered at once and
	// restarted after the delay. A process that is not running is started.
	void   RestartZone(const nlohmann::json& request, Done done);
	void   RestartInstallation(const nlohmann::json& request, Done done);
	void   RestartProcess(const nlohmann::json& request, Done done);
	// release.fetch {sha}: a release present here and verifying is ok; fetching from another machine comes with D5-15.
	Result FetchRelease(const nlohmann::json& request);

	// A zone host counts as having reported hello (exits after it can be attributed to a zone).
	void MarkReady(const std::string& name);
	// proc.ready {name, pid} (H5-6): hs-control saw the zone host's hello on its ZoneHost link. Refused unless `name`
	// is a zonehost entry running that pid.
	Result MarkHostReady(const nlohmann::json& request);

	nlohmann::json HelloJson() const; // node.hello's fields
	nlohmann::json ReleasesJson() const; // the release folders here (releases/<name>), in node.hello and each metrics
	nlohmann::json TableJson() const; // the process table, as GET processes shows it

	// proc.exit and metrics events, for the node link.
	void OnEvent(EventFn fn) { m_on_event = std::move(fn); }

	// SIGTERM to every child (the reverse of the start order), SIGKILL to those still there after their timeout; then
	// `done`. Nothing restarts after it.
	void Shutdown(std::function<void()> done);

	// Writes state/node.json and execve's `argv` (argv[0] the binary). The binary is first run with --node-protocol
	// and must answer a number. Returns only on failure (with `error`); on success this process is the new image.
	bool ReExec(const std::vector<std::string>& argv, std::string& error);

	// The test hook of the re-exec self-test (hs-node selftest-reexec): the last exit of `name` as proc.exit sent it.
	nlohmann::json LastExit(const std::string& name) const;
	int            Pid(const std::string& name) const;

	static Supervisor* Instance() { return s_instance; }

private:
	struct Proc;
	struct Installation;
	std::unique_ptr<Installation> m_installation;
	void AdvanceInstallation();

	void   Tick();
	void   Metrics();
	void   PruneLogsNow();
	void   Reap();
	void   HandleExit(Proc& p, int wait_status);
	bool   TryStart(Proc& p, std::string& error);
	bool   DepsReady(const Proc& p, std::string& waiting_for) const;
	bool   CheckReady(Proc& p);
	bool   VerifyRelease(const std::string& release, std::string& error);
	void   WatchFd(Proc& p);
	void   UnwatchFd(Proc& p, bool close_fd);
	void   OnWatchdogReadable(Proc& p);
	void   Persist() const;
	bool   LoadTable(std::string& error);
	void   Emit(const std::string& op, const nlohmann::json& body);
	Proc*  Find(const std::string& name);
	const Proc* Find(const std::string& name) const;
	Proc&  Add(const ProcessSpec& spec);
	nlohmann::json ProcJson(const Proc& p) const;
	std::string    BinPath(const ProcessSpec& spec) const;

	Options                            m_options;
	PortPool                           m_pool;
	std::vector<std::unique_ptr<Proc>> m_procs; // in start order
	std::map<std::string, bool>        m_verified_releases;
	EventFn                            m_on_event;
	uv_timer_t*                        m_tick_timer    = nullptr;
	uv_timer_t*                        m_metrics_timer = nullptr;
	uv_timer_t*                        m_prune_timer   = nullptr;
	uv_signal_t*                       m_sigchld       = nullptr;
	bool                               m_shutting_down = false;
	std::function<void()>              m_shutdown_done;
#ifdef __linux__
	HostMetrics                        m_host_metrics;
#endif
	uint64_t                           m_last_tick_ms  = 0; // Tick's last run (a stall of the loop is logged)

	static Supervisor* s_instance;
};

// The state/node.json path for a state folder.
std::string NodeJsonPath(const std::string& state_dir);

} // namespace hs::node
