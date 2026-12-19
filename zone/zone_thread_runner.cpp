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
#include "zone/zone_thread_runner.h"

#include "common/timer.h"
#include "common/zone_thread_flag.h" // g_host_mode (H5-4c), read by HostMode()

#include <chrono>
#include <cstring>
#include <algorithm>
#include <climits>
#include <exception>
#include <utility>

#ifdef _WINDOWS
#include <thread>
#else
#include <pthread.h>
#endif

namespace hs::zone_thread {

namespace {

// the runner that started the calling thread (class Z by nature: set by that thread for itself)
thread_local constinit Runner *t_self = nullptr;

std::atomic<uint32_t> g_default_max_pause_ms{kDefaultMaxPauseMs};

} // namespace

const char *CommandKindName(CommandKind kind)
{
	switch (kind) {
		case CommandKind::Exec: return "exec";
		case CommandKind::Pause: return "pause";
		case CommandKind::Resume: return "resume";
		case CommandKind::Hold: return "hold";
		case CommandKind::Abort: return "abort";
		case CommandKind::Stop: return "stop";
	}
	return "?";
}

const char *StopKindName(StopKind kind)
{
	switch (kind) {
		case StopKind::None: return "none";
		case StopKind::Idle: return "idle";
		case StopKind::Shutdown: return "shutdown";
		case StopKind::MovedOut: return "moved_out";
		case StopKind::Abandon: return "abandon";
	}
	return "?";
}

bool ParseStopKind(const std::string &name, StopKind &out)
{
	for (auto k : {StopKind::Idle, StopKind::Shutdown, StopKind::MovedOut, StopKind::Abandon}) {
		if (name == StopKindName(k)) {
			out = k;
			return true;
		}
	}
	return false;
}

const char *FreezeStateName(FreezeState state)
{
	switch (state) {
		case FreezeState::Running: return "running";
		case FreezeState::Paused: return "paused";
		case FreezeState::Held: return "held";
	}
	return "?";
}

const char *ResumeReasonName(ResumeReason reason)
{
	switch (reason) {
		case ResumeReason::Command: return "command";
		case ResumeReason::Timeout: return "timeout";
		case ResumeReason::Abort: return "abort";
	}
	return "?";
}

Command Command::MakePause(uint32_t deadline_ms)
{
	Command c;
	c.kind        = CommandKind::Pause;
	c.deadline_ms = deadline_ms;
	return c;
}

Command Command::MakeResume()
{
	Command c;
	c.kind = CommandKind::Resume;
	return c;
}

Command Command::MakeHold(uint64_t epoch)
{
	Command c;
	c.kind  = CommandKind::Hold;
	c.epoch = epoch;
	return c;
}

Command Command::MakeAbort(uint64_t epoch)
{
	Command c;
	c.kind  = CommandKind::Abort;
	c.epoch = epoch;
	return c;
}

Command Command::MakeStop(StopKind kind)
{
	Command c;
	c.kind = CommandKind::Stop;
	c.stop = kind;
	return c;
}

const char *ReportKindName(ReportKind kind)
{
	switch (kind) {
		case ReportKind::Started: return "started";
		case ReportKind::BootFailed: return "boot_failed";
		case ReportKind::ExecDone: return "exec_done";
		case ReportKind::Stopped: return "stopped";
		case ReportKind::Done: return "done";
		case ReportKind::Held: return "held";
		case ReportKind::Resumed: return "resumed";
		case ReportKind::PauseWait: return "pause_wait";
	}
	return "?";
}

#ifdef _WINDOWS
struct Runner::Thread {
	std::thread t; // inherits the stack reserve of zone.exe or zonehost.exe
};
#else
struct Runner::Thread {
	pthread_t t{};
};
#endif

Runner::Runner(std::string name) : m_name(std::move(name)) {}

Runner::~Runner()
{
	Join();
}

bool Runner::Start(Body body, std::string *error)
{
	if (m_thread_started.load(std::memory_order_acquire)) {
		if (error) {
			*error = "already started";
		}
		return false;
	}
	m_body   = std::move(body);
	m_thread = std::make_unique<Thread>();
	// set before the thread exists, so the zone thread (or a thread it starts) that posts to its own runner at once is
	// never refused, and the store is ordered before its first read (pthread_create is the release); reset on failure
	m_thread_started.store(true, std::memory_order_release);
#ifdef _WINDOWS
	try {
		m_thread->t = std::thread([this] { Run(); });
	}
	catch (const std::exception &e) {
		if (error) {
			*error = std::string("creating the thread: ") + e.what();
		}
		m_thread_started.store(false, std::memory_order_release);
		m_thread.reset();
		return false;
	}
#else
	pthread_attr_t attr;
	if (int rc = pthread_attr_init(&attr); rc != 0) {
		if (error) {
			*error = std::string("pthread_attr_init: ") + std::strerror(rc);
		}
		m_thread_started.store(false, std::memory_order_release);
		m_thread.reset();
		return false;
	}
	int rc = pthread_attr_setstacksize(&attr, kStackBytes);
	if (rc == 0) {
		rc = pthread_create(
			&m_thread->t, &attr, [](void *self) -> void * {
				static_cast<Runner *>(self)->Run();
				return nullptr;
			}, this
		);
	}
	pthread_attr_destroy(&attr);
	if (rc != 0) {
		if (error) {
			*error = std::string("pthread_create: ") + std::strerror(rc);
		}
		m_thread_started.store(false, std::memory_order_release);
		m_thread.reset();
		return false;
	}
#endif
	return true;
}

void Runner::Run()
{
	t_self = this;
	NameThisThread(m_name);
#if defined(__linux__)
	pthread_attr_t attr;
	if (pthread_getattr_np(pthread_self(), &attr) == 0) {
		size_t size = 0;
		if (pthread_attr_getstacksize(&attr, &size) == 0) {
			m_stack_seen.store(size, std::memory_order_release);
		}
		pthread_attr_destroy(&attr);
	}
#endif
	// No try/catch around the body: an exception that escapes the zone part finds no handler, so std::terminate runs at
	// the throw site with the stack intact (SIGABRT, the crash handler on this thread: its backtrace, the [Crash]
	// lines, the crash report), as it did when the zone part ran on the main thread. Catching it here would unwind
	// ZoneThreadMain's locals (the stream manager, the loop's handles) outside ZoneProcessTeardown's order while the
	// zone and its clients are still alive. Only Exec functions are caught (RunBoundary): they are the host's.
	const int   code = m_body ? m_body() : 0;
	std::string why;

	// no command runs after the body: answer what is left, refuse the rest
	for (auto &c : m_commands.Close()) {
		Report r;
		r.kind = c.kind == CommandKind::Exec ? ReportKind::ExecDone : ReportKind::Done;
		r.id   = c.id;
		r.code = kExecNotRun;
		r.text = "not run: the zone thread ended";
		m_reports.Post(std::move(r), true);
	}
	if (!m_reported_started.load(std::memory_order_acquire)) {
		if (why.empty()) {
			why = "the zone ended before it started (exit code " + std::to_string(code) + ")";
		}
		m_reports.Post({ReportKind::BootFailed, 0, code, 0, why}, true);
	}
	else {
		// the slot and the port go back to the host (zone-hosts.md 4.4 "End"): the stopped report says how it ended
		// and which port it had
		Report r;
		r.kind = ReportKind::Stopped;
		r.code = code;
		r.port = m_port.load(std::memory_order_acquire);
		r.stop = StopRequested() != StopKind::None ? StopRequested() : m_end_kind;
		r.text = why;
		m_reports.Post(std::move(r), true);
	}
	m_exit_code = code; // read by Join after the thread ended (the join orders it)
	t_self      = nullptr;
	m_ended.store(true, std::memory_order_release);
}

uint64_t Runner::Exec(std::function<std::string()> fn)
{
	Command c;
	c.kind = CommandKind::Exec;
	c.id   = m_next_id.fetch_add(1, std::memory_order_relaxed);
	c.fn   = std::move(fn);
	const uint64_t id = c.id;
	return Post(std::move(c)) ? id : 0;
}

uint64_t Runner::Send(Command command)
{
	if (command.id == 0) {
		command.id = m_next_id.fetch_add(1, std::memory_order_relaxed);
	}
	const uint64_t id = command.id;
	return Post(std::move(command)) ? id : 0;
}

bool Runner::Post(Command command)
{
	if (!m_thread_started.load(std::memory_order_acquire)) {
		return false;
	}
	if (command.id == 0) {
		command.id = m_next_id.fetch_add(1, std::memory_order_relaxed);
	}
	return m_commands.Post(std::move(command));
}

int Runner::Join()
{
	if (!m_thread_started.load(std::memory_order_acquire) || m_joined) {
		return m_joined ? m_exit_code : -1;
	}
#ifdef _WINDOWS
	m_thread->t.join();
#else
	pthread_join(m_thread->t, nullptr);
#endif
	m_joined = true;
	return m_exit_code;
}

size_t Runner::RunBoundary()
{
	const size_t n = m_commands.Drain([this](Command &c) {
		Report r;
		r.kind = ReportKind::ExecDone;
		r.id   = c.id;
		switch (c.kind) {
			case CommandKind::Exec:
				try {
					r.text = c.fn ? c.fn() : std::string();
					r.code = kExecRan;
				}
				catch (const std::exception &e) {
					r.code = kExecThrew;
					r.text = e.what();
				}
				catch (...) {
					r.code = kExecThrew;
					r.text = "threw";
				}
				break;
			default:
				r.kind = ReportKind::Done;
				r.code = RunFreezeCommand(c, r.text);
				break;
		}
		m_reports.Post(std::move(r), true);
	});
	CheckPauseDeadline();
	return n;
}

int64_t Runner::Now() const
{
	if (m_clock) {
		return m_clock();
	}
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

void Runner::Freeze(FreezeState to)
{
	if (State() == FreezeState::Running) {
		m_frozen_at = Now();
	}
	m_state.store(static_cast<uint8_t>(to), std::memory_order_release);
}

void Runner::Thaw(ResumeReason reason)
{
	if (State() == FreezeState::Running) {
		return;
	}
	const int64_t frozen = std::max<int64_t>(Now() - m_frozen_at, 0);
	m_frozen_ms_total.fetch_add(static_cast<uint64_t>(frozen), std::memory_order_acq_rel);
	m_owner_wait = false;
	// the clock goes on from where it stopped: no game Timer sees the pause (zone-hosts.md 4.3)
	Timer::ThawCurrentTime();
	m_state.store(static_cast<uint8_t>(FreezeState::Running), std::memory_order_release);
	Report r;
	r.kind = ReportKind::Resumed;
	r.code = static_cast<int>(std::min<int64_t>(frozen, INT32_MAX));
	r.text = ResumeReasonName(reason);
	m_reports.Post(std::move(r), true);
	if (m_resume_hook) {
		auto hook = m_resume_hook; // a copy: the hook may replace or clear itself
		hook(reason, static_cast<uint64_t>(frozen));
	}
}

void Runner::EnterHold(uint64_t epoch, const char *why)
{
	Freeze(FreezeState::Held);
	m_held_epoch.store(epoch, std::memory_order_release);
	m_owner_wait = false;
	Report r;
	r.kind  = ReportKind::Held;
	r.epoch = epoch;
	r.text  = why;
	m_reports.Post(std::move(r), true);
}

void Runner::CheckPauseDeadline()
{
	if (State() != FreezeState::Paused || Now() < m_deadline) {
		return;
	}
	// zone-hosts.md 4.3: at the deadline a pause does not simply resume. It reads its owner first: a higher epoch
	// means the move passed its commit point and only the commit message was lost, so it holds.
	if (!m_owner_check) {
		Thaw(ResumeReason::Timeout); // no owner table before S5-13: the zone is its own owner
		return;
	}
	uint64_t owner = 0;
	bool     read  = false;
	try {
		read = m_owner_check(owner);
	}
	catch (...) {
		read = false;
	}
	if (!read) {
		m_deadline = Now() + kOwnerRetryMs;
		if (!m_owner_wait) {
			m_owner_wait = true;
			Report r;
			r.kind = ReportKind::PauseWait;
			r.text = "the owner could not be read at the pause's deadline: still paused, reading again";
			m_reports.Post(std::move(r), true);
		}
		return;
	}
	if (owner > m_epoch) {
		EnterHold(owner, "deadline");
		return;
	}
	Thaw(ResumeReason::Timeout);
}

int Runner::RunFreezeCommand(const Command &c, std::string &why)
{
	const FreezeState state = State();
	switch (c.kind) {
		case CommandKind::Pause: {
			if (state == FreezeState::Held) {
				why = "held: a hold does not become a pause";
				return kCommandRefused;
			}
			if (StopRequested() != StopKind::None) {
				why = "stopping";
				return kCommandRefused;
			}
			const uint32_t budget = c.deadline_ms ? c.deadline_ms : DefaultMaxPauseMs();
			Freeze(FreezeState::Paused);
			m_deadline = Now() + budget;
			why        = state == FreezeState::Paused ? "paused again: new deadline" : "paused";
			return kExecRan;
		}
		case CommandKind::Resume:
			if (state == FreezeState::Held) {
				why = "held: only Stop{moved_out} or Abort ends a hold";
				return kCommandRefused;
			}
			why = state == FreezeState::Paused ? "resumed" : "not paused";
			Thaw(ResumeReason::Command);
			return kExecRan;
		case CommandKind::Hold:
			if (state == FreezeState::Held) {
				if (c.epoch > HeldEpoch()) {
					m_held_epoch.store(c.epoch, std::memory_order_release);
				}
				why = "already held";
				return kExecRan;
			}
			if (StopRequested() != StopKind::None) {
				why = "stopping";
				return kCommandRefused;
			}
			EnterHold(c.epoch, "command");
			why = "held";
			return kExecRan;
		case CommandKind::Abort:
			if (state == FreezeState::Held) {
				if (c.epoch != 0 && c.epoch != HeldEpoch()) {
					why = "stale: held at epoch " + std::to_string(HeldEpoch()) + ", abort names " +
						std::to_string(c.epoch);
					return kCommandRefused;
				}
				m_stop.store(static_cast<uint8_t>(StopKind::Abandon), std::memory_order_release);
				why = "abandon";
				return kExecRan;
			}
			if (state == FreezeState::Paused) {
				why = "resumed: the move aborted before its commit point";
				Thaw(ResumeReason::Abort);
				return kExecRan;
			}
			why = "nothing to abort";
			return kExecRan;
		case CommandKind::Stop:
			if (c.stop == StopKind::None) {
				why = "no stop kind";
				return kCommandRefused;
			}
			if (state == FreezeState::Held && c.stop != StopKind::MovedOut && c.stop != StopKind::Abandon) {
				why = std::string("held: ") + StopKindName(c.stop) + " would save players the new owner has";
				return kCommandRefused;
			}
			if (state != FreezeState::Held && c.stop == StopKind::MovedOut) {
				why = "moved_out needs a hold";
				return kCommandRefused;
			}
			if (StopRequested() == StopKind::None) {
				m_stop.store(static_cast<uint8_t>(c.stop), std::memory_order_release);
			}
			why = StopKindName(StopRequested());
			return kExecRan;
		case CommandKind::Exec:
			break;
	}
	why = "not a freeze command";
	return kCommandRefused;
}

bool Runner::BeginTick()
{
	// phase 1: the clock, not while frozen (it stays where it stopped)
	if (!Frozen()) {
		Timer::SetCurrentTime();
	}
	// phase 2: the inbox, then a pause's deadline
	RunBoundary();
	// phase 3
	if (Frozen() || StopRequested() != StopKind::None) {
		return false;
	}
	m_game_ticks.fetch_add(1, std::memory_order_acq_rel);
	return true;
}

void Runner::StopSelf(StopKind kind)
{
	if (StopRequested() == StopKind::None && kind != StopKind::None) {
		m_stop.store(static_cast<uint8_t>(kind), std::memory_order_release);
	}
}

void Runner::NoteEndKind(StopKind kind)
{
	if (m_end_kind == StopKind::None) {
		m_end_kind = kind;
	}
}

FrozenSignal Runner::SettleForSignal()
{
	if (!Frozen()) {
		return FrozenSignal::NotFrozen;
	}
	// the commands already here first (a Hold or Stop on its way when the signal came; a pause's deadline)
	RunBoundary();
	switch (State()) {
		case FreezeState::Running: return FrozenSignal::NotFrozen;
		case FreezeState::Held: return FrozenSignal::Held;
		case FreezeState::Paused: break;
	}
	if (!m_owner_check) {
		return FrozenSignal::StillOwner; // no owner table before S5-13: the zone is its own owner
	}
	uint64_t owner = 0;
	bool     read  = false;
	try {
		read = m_owner_check(owner);
	}
	catch (...) {
		read = false;
	}
	if (!read) {
		return FrozenSignal::OwnerUnread;
	}
	if (owner > m_epoch) {
		EnterHold(owner, "signal");
		return FrozenSignal::Held;
	}
	return FrozenSignal::StillOwner;
}

void Runner::ReportStarted(uint16_t port, std::string zone_name)
{
	if (m_reported_started.exchange(true, std::memory_order_acq_rel)) {
		return;
	}
	m_port.store(port, std::memory_order_release);
	m_reports.Post({ReportKind::Started, 0, 0, port, std::move(zone_name)}, true);
}

Runner *Self()
{
	return t_self;
}

size_t RunInboxAtBoundary()
{
	return t_self ? t_self->RunBoundary() : 0;
}

bool BeginTick()
{
	if (!t_self) {
		Timer::SetCurrentTime();
		return true;
	}
	return t_self->BeginTick();
}

bool Frozen()
{
	return t_self && t_self->Frozen();
}

bool Held()
{
	return t_self && t_self->State() == FreezeState::Held;
}

StopKind EndingWith()
{
	return t_self ? t_self->StopRequested() : StopKind::None;
}

bool SavesOnTeardown()
{
	return Teardown().saves;
}

TeardownPolicy TeardownPolicyFor(FreezeState state, StopKind stop)
{
	TeardownPolicy p;
	p.saves      = stop != StopKind::MovedOut && stop != StopKind::Abandon;
	p.handed_off = stop == StopKind::MovedOut || (stop == StopKind::Abandon && state == FreezeState::Held);
	return p;
}

TeardownPolicy Teardown()
{
	if (!t_self) {
		return {};
	}
	return TeardownPolicyFor(t_self->State(), t_self->StopRequested());
}

const char *FrozenSignalName(FrozenSignal s)
{
	switch (s) {
		case FrozenSignal::NotFrozen: return "not_frozen";
		case FrozenSignal::StillOwner: return "still_owner";
		case FrozenSignal::OwnerUnread: return "owner_unread";
		case FrozenSignal::Held: return "held";
	}
	return "?";
}

FrozenSignal SettleFrozenForSignal()
{
	return t_self ? t_self->SettleForSignal() : FrozenSignal::NotFrozen;
}

void NoteEndKind(StopKind kind)
{
	if (t_self) {
		t_self->NoteEndKind(kind);
	}
}

uint32_t DefaultMaxPauseMs()
{
	return g_default_max_pause_ms.load(std::memory_order_relaxed);
}

void SetDefaultMaxPauseMs(uint32_t ms)
{
	g_default_max_pause_ms.store(ms ? ms : kDefaultMaxPauseMs, std::memory_order_relaxed);
}

bool HostMode()
{
	return g_host_mode.load(std::memory_order_relaxed);
}

void SetHostMode(bool on)
{
	g_host_mode.store(on, std::memory_order_relaxed);
}

void NameThisThread(const std::string &zone)
{
	if (!t_self) {
		return;
	}
#if defined(__linux__)
	const std::string name = ("z:" + zone).substr(0, 15);
	pthread_setname_np(pthread_self(), name.c_str());
#else
	(void) zone;
#endif
}

} // namespace hs::zone_thread
