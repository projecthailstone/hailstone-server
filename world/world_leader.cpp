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
#include "world/world_leader.h"

#include "common/database.h"
#include "common/dbcore.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/event/event_loop.h"
#include "common/hs_build_id.h"
#include "common/path_manager.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace WorldLeader {

namespace {

using namespace hs::world_leader;

class LogReporter : public Reporter {
public:
	void Info(const std::string& line) override { LogInfo("{}", line); }
	void Error(const std::string& line) override { LogError("{}", line); }
};

// The fence (world-ha.md 2.5, 3.3): the marker, one line on stderr (the log line was written by Deadline::Fail), and
// _exit(75). No orderly shutdown: it would write to the DB.
class ExitFencer : public Fencer {
public:
	std::string run_dir;
	std::string holder_id;
	uint64_t    proc_start = 0;

	void Fence(const std::string& reason) override
	{
#ifndef _WIN32
		const uint32_t pid = static_cast<uint32_t>(getpid());
#else
		const uint32_t pid = 0;
#endif
		WriteFencedMarker(run_dir, holder_id, FencedMarkerLine(pid, proc_start, kExitFenced, reason));
		std::fprintf(stderr, "world: fenced (exit %d): %s\n", kExitFenced, reason.c_str());
		std::fflush(stderr);
		std::fflush(stdout);
		_exit(kExitFenced);
	}
};

struct State {
	Config        config;
	Identity      id;
	SteadyClock   clock;
	LogReporter   reporter;
	ExitFencer    fencer;
	RealProcesses procs;
	Database      lock_db;
	Database      heartbeat_db;
	std::unique_ptr<DbStore>  store;
	std::unique_ptr<Deadline> deadline;
	std::unique_ptr<Watchdog> watchdog;

	std::mutex              mutex;
	std::condition_variable wake;
	bool                    stop = false;
	std::thread             pinger;
	std::thread             checker;
};

State* g = nullptr;

// A check refused: another thread is fencing (it writes the marker and calls _exit(75)). This thread must not go on,
// neither with the statement or packet it was about to handle nor by failing it (a prepared statement throws, and an
// uncaught throw would abort the process before the exit 75). So it waits for the exit. The fencing thread holds no
// lock this thread can hold; if the exit still has not come after 10 s, this thread makes it.
[[noreturn]] void WaitForFenceExit()
{
	for (int i = 0; i < 200; ++i) {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	std::fprintf(stderr, "world: fenced (exit %d): the fencing thread did not exit\n", kExitFenced);
	_exit(kExitFenced);
}

bool CheckOrWait(const char* where)
{
	if (!g || !g->deadline || g->deadline->Check(where)) {
		return true;
	}
	WaitForFenceExit(); // with the fence off Check never refuses
}

bool Gate()
{
	return CheckOrWait("write gate");
}

bool DispatchGate()
{
	return CheckOrWait("event loop");
}

std::string MachineName()
{
#ifndef _WIN32
	char buf[256] = {};
	if (gethostname(buf, sizeof(buf) - 1) == 0 && buf[0]) {
		return buf;
	}
#endif
	return "host";
}

void SleepUnlessStopped(int64_t ms)
{
	std::unique_lock lock(g->mutex);
	g->wake.wait_for(lock, std::chrono::milliseconds(std::max<int64_t>(ms, 10)), [] { return g->stop; });
}

bool Stopping()
{
	std::scoped_lock lock(g->mutex);
	return g->stop;
}

} // namespace

bool Start()
{
	if (g) {
		return true;
	}
	g = new State();

	const auto* c = EQEmuConfig::get();
	std::vector<std::string> warnings;
	g->config = ParseConfig(c->HailstormWorldLeader, warnings);
	for (const auto& w : warnings) {
		LogWarning("hailstorm.json {}", w);
	}

	const std::string machine = MachineName();
	std::string       error;
	auto              holder  = ResolveHolderId(g->config, std::getenv(kHolderIdEnv), machine, error, std::getenv(kNodeNameEnv));
	if (!holder) {
		LogError("World leader: {}", error);
		return false;
	}

	g->id.holder_id  = *holder;
	g->id.machine    = machine.size() > 64 ? machine.substr(0, 64) : machine;
#ifndef _WIN32
	g->id.pid        = static_cast<uint32_t>(getpid());
#endif
	g->id.proc_start = SelfProcStart();
	g->id.build      = hs::BuildId();
	if (g->id.build.size() > 64) {
		g->id.build.resize(64);
	}

	g->fencer.run_dir    = PathManager::Instance()->GetServerPath() + "/run";
	g->fencer.holder_id  = g->id.holder_id;
	g->fencer.proc_start = g->id.proc_start;

	// The lock connection (3.2 step 2): its own session, short timeouts, the DB frees the lock after wait_timeout of
	// silence, no retry. If the DB is down now, DBcore reconnects at the watchdog's next query.
	auto opts         = DBcoreOptions::LockConnection();
	opts.init_command = fmt::format("SET SESSION wait_timeout = {}", g->config.lock_session_timeout_s);
	g->lock_db.SetOptions(opts);
	if (!g->lock_db.Connect(c->DatabaseHost, c->DatabaseUsername, c->DatabasePassword, c->DatabaseDB, c->DatabasePort,
		"world leader lock")) {
		LogWarning("World leader: the lock connection is not open yet; the watchdog keeps trying");
	}

	g->heartbeat_db.SetOptions(opts);
	if (!g->heartbeat_db.Connect(c->DatabaseHost, c->DatabaseUsername, c->DatabasePassword, c->DatabaseDB,
		c->DatabasePort, "world leader heartbeat")) {
		LogWarning("World leader: the heartbeat connection is not open yet; the watchdog keeps trying");
	}

	g->store    = std::make_unique<DbStore>(g->lock_db, g->heartbeat_db);
	g->deadline = std::make_unique<Deadline>(g->config, g->clock, g->fencer, g->reporter);
	g->watchdog = std::make_unique<Watchdog>(g->config, g->id, *g->store, g->procs, g->clock, *g->deadline,
		g->reporter);

	DBcore::SetQueryGate(&Gate);
	EQ::SetDispatchGate(&DispatchGate);

	LogInfo(
		"World leader: standby as [{}] on [{}] pid [{}]; fence [{}] ping [{}] ms fence after [{}] ms kill after [{}] ms "
		"lock wait_timeout [{}] s try every [{}] ms bind retry [{}] s",
		g->id.holder_id, g->id.machine, g->id.pid, g->config.fence ? "on" : "off (log only)", g->config.ping_ms,
		g->config.fence_ms, g->config.kill_after_ms, g->config.lock_session_timeout_s, g->config.try_ms,
		g->config.bind_retry_s);

	// Both threads only log to the console and the file: the GMSay, Discord and console hooks reach world's zone list
	// and servertalk connections, which belong to the main thread (EQEmuLogSys::MarkWorkerThread).
	g->pinger = std::thread([] {
		EQEmuLogSys::MarkWorkerThread();
		while (!Stopping()) {
			SleepUnlessStopped(g->watchdog->Step());
		}
	});
	// The deadline check needs no query, so it runs on a thread that never waits for the DB (3.3).
	g->checker = std::thread([] {
		EQEmuLogSys::MarkWorkerThread();
		while (!Stopping()) {
			g->deadline->Check("watchdog");
			SleepUnlessStopped(g->config.check_ms);
		}
	});
	return true;
}

Wait WaitForLeadership(const volatile bool& run)
{
	if (!g) {
		return Wait::Stopped;
	}
	while (!g->watchdog->Leader()) {
		if (g->watchdog->Refused()) {
			return Wait::Refused;
		}
		if (!run) {
			return Wait::Stopped;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	LogInfo("World leader: [{}] leads with world_epoch [{}]; booting", g->id.holder_id, g->watchdog->WorldEpoch());
	return Wait::Leader;
}

bool CheckMainLoop()
{
	return CheckOrWait("main loop");
}

bool Fail(const std::string& reason)
{
	return !g || g->deadline->Fail(reason);
}

void SetMainConnectionId(uint64_t id)
{
	if (g) {
		g->watchdog->SetMainConnId(id);
	}
}

const Config& Settings()
{
	static const Config defaults;
	return g ? g->config : defaults;
}

uint64_t WorldEpoch()
{
	return g ? g->watchdog->WorldEpoch() : 0;
}

bool Leading()
{
	return !g || g->watchdog->Leader();
}

const std::string& HolderId()
{
	static const std::string none;
	return g ? g->id.holder_id : none;
}

void Stop()
{
	if (!g) {
		return;
	}
	{
		std::scoped_lock lock(g->mutex);
		g->stop = true;
	}
	g->wake.notify_all();
	if (g->pinger.joinable()) {
		g->pinger.join();
	}
	if (g->checker.joinable()) {
		g->checker.join();
	}
	g->watchdog->Release();
	DBcore::SetQueryGate(nullptr);
	EQ::SetDispatchGate(nullptr);
	// g stays: other threads may still be finishing statements through the (now unset) gate
}

} // namespace WorldLeader
