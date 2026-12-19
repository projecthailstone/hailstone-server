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

// The host's handle on a zone thread (docs/server/zone-hosts.md 4.2-4.4, slices H5-4a and H5-4b).
//
// The host thread (the process's main thread) starts each zone on a thread of its own with Runner::Start: an 8 MB
// stack set explicitly (the glibc default for the main thread, where the zone ran before), and a body that is the
// zone part of main() (zone/main.cpp). The body marks its thread a zone thread before it reads anything shared or any
// packet (hs::zone_thread::Mark, H5-3d's RunAsSoleZoneThread rule).
//
// Each zone thread has an inbox (64 commands). The host posts to it; the zone thread runs the commands at its tick
// boundary (RunBoundary, phase 2 of zone-hosts.md 4.3: after the tick's clock, before anything of the zone runs), in
// posting order. A full inbox refuses the command ("busy"). The commands:
//   Exec{fn}            runs fn on the zone thread and posts its result back (exec_done). How the sibling designs hook
//                       in (snapshot, delta for the backup, load from state) without H knowing their formats.
//   Pause{deadline_ms}  freezes the zone (H5-4b, 4.3): no game logic, no client packets, no new clients, world and API
//                       messages queued, its clock stopped. At the deadline (0: DefaultMaxPauseMs, 750) the zone reads
//                       its owner (the owner check, S5-13's hs_zone_owner row): still its own epoch, it resumes
//                       (resumed{timeout}); a higher epoch, the move passed its commit point and only the commit message
//                       was lost: the pause becomes a hold (held). An owner it cannot read keeps it paused (retried).
//   Resume              ends a pause (resumed{command}). A hold ignores it (refused).
//   Hold{epoch}         freezes the zone like a pause, but it never resumes by itself: it ends only with Stop{moved_out}
//                       or Abort.
//   Abort{epoch}        of a hold (its epoch, or 0): ends in Stop{abandon}, never in running on. Of a pause (the move
//                       aborted before its commit point, zone-state.md 7.4): resumes (resumed{abort}).
//   Stop{kind}          ends the zone thread (StopKind). moved_out only from a hold; a hold takes only moved_out or
//                       abandon (a held zone's players belong to the new owner: nothing of them is saved here).
// 4.11's Attach comes with the host resume endpoint.
//
// The zone thread reports to the host through the host's inbox (Reports): started{port}, boot_failed{code, reason},
// exec_done{id, result}, done{id, code} (every other command: accepted or refused, with why), held{epoch},
// resumed{reason, paused ms}, stopped{code, kind, port}. Reports are never refused (each command gives one, and
// commands are bounded). When the body returns, the command inbox closes: a later command is refused, and commands
// still queued are answered "not run" (kExecNotRun). An exception that escapes the body is not caught: std::terminate
// at the throw site, the crash handler on the zone thread, as when the zone part ran on the main thread. A throw from
// an Exec function is caught and reported (kExecThrew).
//
// The zone loop's tick (zone-hosts.md 4.3) begins with BeginTick(): phase 1 (Timer::SetCurrentTime, skipped while
// frozen), phase 2 (the inbox, then a pause's deadline) and phase 3 (true: run the game this tick; false: frozen or
// stopping, so only the end of the tick runs). On a thaw the clock goes on from where it stopped
// (Timer::ThawCurrentTime), so no game Timer sees the pause.

#include "common/hs_inbox.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace hs::zone_thread {

inline constexpr size_t kInboxCapacity = 64;
inline constexpr size_t kStackBytes    = 8u * 1024u * 1024u;

// zone_host.max_pause_ms (zone-hosts.md 4.3): a Pause without a deadline of its own
inline constexpr uint32_t kDefaultMaxPauseMs = 750;
// how long a paused zone whose owner row could not be read waits before it reads again
inline constexpr uint32_t kOwnerRetryMs = 1000;

// exec_done and done codes
inline constexpr int kExecRan        = 0;  // done: accepted
inline constexpr int kExecThrew      = -1; // fn threw: text is what()
inline constexpr int kExecNotRun     = -2; // the zone thread ended before the boundary that would have run it
inline constexpr int kCommandRefused = -3; // done: the command does not apply in this state (text: why)

enum class CommandKind : uint8_t {
	Exec,
	Pause,
	Resume,
	Hold,
	Abort,
	Stop,
};

const char *CommandKindName(CommandKind kind);

// How a zone thread ends (zone-hosts.md 4.4)
enum class StopKind : uint8_t {
	None,     // not ending
	Idle,     // the zone's empty timer fired: Zone::Shutdown as today, then the thread ends
	Shutdown, // each client saved and kicked to world, the zone's state saved if the rule says so (a signal, #shutdown)
	MovedOut, // a move handed the zone and its clients to another host: no kick, no save; torn down
	Abandon,  // crash-loop, operator, or an aborted hold: no save
};

const char *StopKindName(StopKind kind);
bool        ParseStopKind(const std::string &name, StopKind &out);

enum class FreezeState : uint8_t {
	Running,
	Paused, // before a move's commit point: resumes on Resume, on Abort, or at its deadline with its own epoch
	Held,   // after it: never resumes; ends with Stop{moved_out} or Abort (Stop{abandon})
};

const char *FreezeStateName(FreezeState state);

enum class ResumeReason : uint8_t {
	Command, // Resume
	Timeout, // the pause's deadline, the epoch still the zone's own
	Abort,   // Abort of a pause
};

const char *ResumeReasonName(ResumeReason reason);

// how a signal finds a frozen zone (SettleFrozenForSignal)
enum class FrozenSignal : uint8_t {
	NotFrozen,  // running (or resumed by a queued command): the saving Shutdown
	StillOwner, // paused, the owner is the zone's own epoch (or no owner check): the saving Shutdown
	OwnerUnread,// paused, the owner could not be read: the saving Shutdown (its saves are fenced by the leases)
	Held,       // held (already, by a queued Hold, or by the owner read): ends abandon
};

struct Command {
	CommandKind                  kind = CommandKind::Exec;
	uint64_t                     id   = 0;
	std::function<std::string()> fn;              // Exec
	uint32_t                     deadline_ms = 0; // Pause (0: DefaultMaxPauseMs)
	uint64_t                     epoch       = 0; // Hold (the epoch that took the zone), Abort (the held epoch, 0: any)
	StopKind                     stop        = StopKind::None; // Stop

	static Command MakePause(uint32_t deadline_ms);
	static Command MakeResume();
	static Command MakeHold(uint64_t epoch);
	static Command MakeAbort(uint64_t epoch);
	static Command MakeStop(StopKind kind);
};

enum class ReportKind : uint8_t {
	Started,    // the zone thread is up: port (0 in sleep mode until world gives one), text the zone's short name
	BootFailed, // the body returned before it reported Started: code its exit code, text the reason
	ExecDone,   // id the Exec's id, code kExecRan/kExecThrew/kExecNotRun, text fn's result or the error
	Stopped,    // the body returned after Started: code its exit code, stop how it ended, port the zone's last port
	Done,       // id a Pause/Resume/Hold/Abort/Stop's id, code kExecRan or kCommandRefused/kExecNotRun, text why
	Held,       // the zone is held: epoch the epoch that took it, text "command" or "deadline"
	Resumed,    // a pause ended and the zone runs again: text the ResumeReason, code the milliseconds it was frozen
	PauseWait,  // a pause's deadline passed but the owner row could not be read: still paused, read again later
};

const char *ReportKindName(ReportKind kind);

struct Report {
	ReportKind  kind = ReportKind::Started;
	uint64_t    id   = 0;
	int         code = 0;
	uint16_t    port = 0;
	std::string text;
	uint64_t    epoch = 0;
	StopKind    stop  = StopKind::None;
};

class Runner {
public:
	// the body: the zone part, on the zone thread; returns the zone's exit code (0: ended cleanly)
	using Body = std::function<int()>;

	explicit Runner(std::string name);
	~Runner(); // joins a thread still running: a zone thread is never detached
	Runner(const Runner &)            = delete;
	Runner &operator=(const Runner &) = delete;

	// ---- host side ----

	// Creates the zone thread (kStackBytes of stack) running body. False, with the reason, when it could not.
	bool Start(Body body, std::string *error = nullptr);

	// Queues fn for the zone thread's next tick boundary. Its id (>= 1), or 0 when refused: the inbox is full
	// ("busy"), or the thread has ended or never started. The result comes back as exec_done with this id.
	uint64_t Exec(std::function<std::string()> fn);

	// Queues a command as it is (its id is set when 0). False when refused, as Exec.
	bool Post(Command command);
	// Post, returning the command's id (0: refused). Its answer is a done report with this id.
	uint64_t Send(Command command);

	// The host's inbox: this zone thread's reports. Any thread may wait on it; the host thread does.
	Inbox<Report> &Reports() { return m_reports; }

	// Waits for the zone thread to end; its body's exit code (-1 when it never started)
	int Join();

	bool StartedThread() const { return m_thread_started.load(std::memory_order_acquire); }
	bool Ended() const { return m_ended.load(std::memory_order_acquire); }
	const std::string &Name() const { return m_name; }

	// ---- zone side (on the zone thread, through Self()) ----

	// The tick boundary: runs the commands queued now, oldest first, each reported back. The number run.
	size_t RunBoundary();

	// The zone is up (once; later calls are ignored)
	void ReportStarted(uint16_t port, std::string zone_name);
	// The zone's port changed (world gave one after a sleep-mode start): the stopped report hands it back
	void NotePort(uint16_t port) { m_port.store(port, std::memory_order_release); }

	// ---- the freeze (H5-4b), zone side ----

	// phases 1-3 of the tick (zone-hosts.md 4.3); true: the game runs this tick
	bool BeginTick();
	FreezeState State() const { return static_cast<FreezeState>(m_state.load(std::memory_order_acquire)); }
	bool        Frozen() const { return State() != FreezeState::Running; }
	// the stop a command asked for (None while the zone runs on)
	StopKind StopRequested() const { return static_cast<StopKind>(m_stop.load(std::memory_order_acquire)); }
	// the zone thread ends this way on its own (a signal while held: abandon; the empty timer: idle). A stop already
	// asked for is kept.
	void StopSelf(StopKind kind);
	// how the zone ended, when no command said: the stopped report's kind (the zone's own Shutdown paths set it)
	void NoteEndKind(StopKind kind);
	// Runs a freeze command (Pause, Resume, Hold) now, from an Exec on the zone thread: the Exec's work and the freeze
	// happen at the same boundary, with no tick between (S5-17's step 0 and the pause). The code and why as a done
	// report would carry them (nothing is reported).
	int FreezeHere(const Command &c, std::string &why) { return RunFreezeCommand(c, why); }
	// a signal reached the frozen zone: see hs::zone_thread::SettleFrozenForSignal (zone thread)
	FrozenSignal SettleForSignal();

	// The zone's ownership epoch (S5-13 sets it when it takes the zone; 0 until then)
	void     SetEpoch(uint64_t epoch) { m_epoch = epoch; }
	uint64_t Epoch() const { return m_epoch; }
	uint64_t HeldEpoch() const { return m_held_epoch.load(std::memory_order_acquire); }

	// Reads the zone's owner epoch at a pause's deadline (S5-13: its hs_zone_owner row). False: could not read it
	// (the zone stays paused and reads again after kOwnerRetryMs). None set: the zone is its own owner (no owner table
	// before S5-13), so a pause resumes at its deadline. Set before Start, or on the zone thread.
	using OwnerCheck = std::function<bool(uint64_t &owner_epoch)>;
	void SetOwnerCheck(OwnerCheck check) { m_owner_check = std::move(check); }

	// Runs on the zone thread at each resume, after the clock was thawed (S5-17's hook, #zonestate pause's report).
	// Set on the zone thread.
	using ResumeHook = std::function<void(ResumeReason reason, uint64_t frozen_ms)>;
	void SetResumeHook(ResumeHook hook) { m_resume_hook = std::move(hook); }

	// The clock of the freeze's deadlines, in milliseconds (default: steady). Tests set a fake one before Start.
	using Clock = std::function<int64_t()>;
	void SetClock(Clock clock) { m_clock = std::move(clock); }

	// counters (any thread): game ticks run (BeginTick returned true), milliseconds frozen in all
	uint64_t GameTicks() const { return m_game_ticks.load(std::memory_order_acquire); }
	uint64_t FrozenMsTotal() const { return m_frozen_ms_total.load(std::memory_order_acquire); }

	// what the zone thread was given (tests): its stack size as the thread itself sees it, 0 where unknown
	size_t StackBytesSeen() const { return m_stack_seen.load(std::memory_order_acquire); }

	Inbox<Command> &Commands() { return m_commands; }

private:
	struct Thread; // the platform thread

	void Run(); // the thread's entry: the body, then the inbox's close and the last report

	int64_t Now() const;
	void    Freeze(FreezeState to);
	void    Thaw(ResumeReason reason);
	void    EnterHold(uint64_t epoch, const char *why);
	void    CheckPauseDeadline();
	// runs one freeze command; the done report's code and text
	int     RunFreezeCommand(const Command &c, std::string &why);

	std::string             m_name;
	Body                    m_body;
	Inbox<Command>          m_commands{kInboxCapacity};
	Inbox<Report>           m_reports{kInboxCapacity};
	std::unique_ptr<Thread> m_thread;
	std::atomic<bool>       m_thread_started{false}; // read by Post from any thread, the zone thread included
	bool                    m_joined         = false;
	int                     m_exit_code      = -1;
	std::atomic<bool>       m_reported_started{false};
	std::atomic<bool>       m_ended{false};
	std::atomic<uint64_t>   m_next_id{1};
	std::atomic<size_t>     m_stack_seen{0};
	std::atomic<uint16_t>   m_port{0};

	// the freeze: written only by the zone thread; atomics so tests and the host may read them
	std::atomic<uint8_t>  m_state{static_cast<uint8_t>(FreezeState::Running)};
	std::atomic<uint8_t>  m_stop{static_cast<uint8_t>(StopKind::None)};
	StopKind              m_end_kind   = StopKind::None;
	uint64_t              m_epoch      = 0;
	std::atomic<uint64_t> m_held_epoch{0};
	int64_t               m_deadline   = 0; // a pause's, on m_clock
	int64_t               m_frozen_at  = 0;
	bool                  m_owner_wait = false; // the owner could not be read at the deadline (reported once a pause)
	OwnerCheck            m_owner_check;
	ResumeHook            m_resume_hook;
	Clock                 m_clock;
	std::atomic<uint64_t> m_game_ticks{0};
	std::atomic<uint64_t> m_frozen_ms_total{0};
};

// The runner of the calling zone thread; null on any other thread (the host thread, a worker) and on a zone thread
// that no Runner started (the unit tests' zone threads)
Runner *Self();

// The calling zone thread's tick boundary: RunBoundary of Self(), nothing without one.
size_t RunInboxAtBoundary();

// Phases 1-3 of the calling zone thread's tick: Runner::BeginTick of Self(); without one, the clock and true. The zone
// loop calls it first thing in each tick.
bool BeginTick();

// The calling zone thread's freeze (false/Running/None on a thread no Runner started)
bool        Frozen();
bool        Held();
StopKind    EndingWith(); // the stop asked for (a command, or StopSelf)
// false while a zone ends moved_out or abandoned: no client is saved or kicked, no zone state is saved
bool        SavesOnTeardown();

// What a zone's teardown does with its players (zone-hosts.md 4.4; ~Client and Zone::Shutdown read it)
struct TeardownPolicy {
	// Save(2), the parcel coins' return, the zone's state; each client saved and kicked to world. False on moved_out
	// and abandon.
	bool saves = true;
	// The players belong to the new owner: the zone ends moved_out, or abandon from a hold (a signal while held,
	// Abort{epoch} of a hold: the target took the epoch, zone-state.md 7.2 step 5 and 7.4). Nothing tells world or the
	// DB they left (group, guild online, who list, trader and buyer mode, poison), and their leases are not released
	// (they moved with the players).
	bool handed_off = false;
};
TeardownPolicy TeardownPolicyFor(FreezeState state, StopKind stop);
TeardownPolicy Teardown(); // the calling zone thread's (TeardownPolicyFor its state and EndingWith)

// A signal (or #shutdown) reaches a frozen zone (zone-hosts.md 4.3): before it decides how to end, it runs the commands
// already in its inbox (a Hold or a Stop queued there) and, while still paused, reads its owner as the pause's
// deadline does: a higher epoch means the move passed its commit point and only the Hold was lost or still on its way,
// so the zone holds (held{signal}) and ends abandon without saving or kicking the players the new owner has.
const char  *FrozenSignalName(FrozenSignal s);
FrozenSignal SettleFrozenForSignal(); // the calling zone thread's; NotFrozen without a Runner
void        NoteEndKind(StopKind kind); // Self()->NoteEndKind, nothing without one

// zone_host.max_pause_ms (process-wide; H5-5a sets it from hailstorm.json)
uint32_t DefaultMaxPauseMs();
void     SetDefaultMaxPauseMs(uint32_t ms);

bool HostMode();
void SetHostMode(bool on);

// Names the calling thread "z:<zone>" (15 characters at most: ps -L, top -H, /proc/<pid>/task/<tid>/comm), so an
// operator or a script sees which thread runs which zone. Only on a thread a Runner started: the process's main thread
// keeps its name (it is the process's name in ps and pgrep). Runner::Start's thread is named after the runner; Zone::
// Bootup renames it after the zone it booted.
void NameThisThread(const std::string &zone);

} // namespace hs::zone_thread
