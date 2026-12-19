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

// The world leader lock, its watchdog and the fence (docs/server/world-ha.md 3, 11.2; slice W5-1b).
//
// Two world processes may run with the same configuration. Each starts as a standby: it holds a DB connection of its
// own (the lock connection), writes its hs_holders row (role 2) and tries GET_LOCK('hs_world_leader', 0) every
// try_ms. The one that takes it is the leader: it adds one to hs_counters.world_epoch, kills a same-machine old leader
// that still runs (11.2), and only then does world bind its ports and boot.
//
// The leader keeps the lock by pinging it every ping_ms. Every part of the fence is driven by one value, last_ok: the
// monotonic time at which the last successful ping was SENT. Three checks compare the time with last_ok + fence_ms:
// the watchdog's own 100 ms timer (Deadline::Check from a thread that never queries), the top of world's main loop,
// and the write gate in front of every statement on every DBcore connection of the process. A failed check, a ping
// that finds the lock lost or held elsewhere, or a heartbeat that finds this process's hs_holders row taken over is
// a fence: write run/<holder_id>.fenced, log one line, _exit(75) (no orderly shutdown: it would write to the DB).
//
// world.leader.fence false (the default until D5-4b puts world under hs-node) keeps every check, but a failed one
// logs "would fence" once per episode (until the next successful ping) and the process runs on. A leader that finds
// its lock free with the fence off takes it again, so a standby cannot lead beside it.
//
// The logic here is free of threads, clocks and SQL: world/world_leader.cpp runs it on two threads with the real
// clock, the real store (DbStore below) and a fencer that exits. tests/world_leader_test.h runs it with a fake clock
// and an in-memory DB.

#include "common/hs_named_lock.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class DBcore;
namespace Json { class Value; }

namespace hs::world_leader {

inline constexpr int kExitFenced = 75; // world fenced itself (world-ha.md 2.5); hs-node does not count it as a crash

// hs_holders.kind and .role for world rows (world-ha.md 5.1).
inline constexpr int kKindWorld  = 1;
inline constexpr int kRoleNone   = 0; // a world row whose process no longer leads (demoted by the next leader)
inline constexpr int kRoleLeader = 1;
inline constexpr int kRoleStandby = 2;

// The environment variable that overrides world.leader.holder_id, so two worlds can share one configuration
// (the one control container, world-ha.md 11.2).
inline constexpr const char* kHolderIdEnv = "HS_WORLD_HOLDER_ID";

// hailstorm.json world.leader (step5-plan.md 1.8).
struct Config {
	std::string holder_id;                    // empty: DefaultHolderId(machine)
	bool        fence                  = false;
	uint32_t    ping_ms                = 1000;
	uint32_t    fence_ms               = 5000;
	uint32_t    kill_after_ms          = 8000;
	uint32_t    lock_session_timeout_s = 10;   // the lock connection's wait_timeout
	uint32_t    try_ms                 = 1000;
	uint32_t    bind_retry_s           = 30;
	uint32_t    check_ms               = 100;  // the watchdog's deadline check (not configurable)
	uint32_t    bind_retry_every_ms    = 500;  // (not configurable)
	uint32_t    kill_wait_ms           = 3000; // how long a new leader waits for a killed same-machine leader to go
};

// Reads the world.leader block (a missing or non-object block gives the defaults). A key of the wrong type or out of
// range keeps its default and adds a warning. kill_after_ms must be above fence_ms and lock_session_timeout_s * 1000
// above fence_ms too (3.4: the old leader's gate is closed before anyone can take over); when not, the three keep
// their defaults and a warning says why.
Config ParseConfig(const Json::Value& block, std::vector<std::string>& warnings);

// "world-<machine>", cut to 64 characters, with characters ValidHolderId refuses replaced by '_'.
std::string DefaultHolderId(const std::string& machine);

// A holder id goes into SQL as a literal: letters, digits, '_', '-', '.', 1-64 characters.
bool ValidHolderId(const std::string& id);

// hs-node names every child in HS_NODE_NAME (hot-patch-ops.md 6.6). The entry named "world" keeps the plain id.
inline constexpr const char* kNodeNameEnv   = "HS_NODE_NAME";
inline constexpr const char* kWorldNodeName = "world";
inline constexpr size_t      kNodeSuffixMax = 32; // "-<node_name>" longer than this: its start, '-', 8 hex of a hash

// The holder id this process uses: kHolderIdEnv when set, else the config's, else DefaultHolderId. An invalid one
// (from either source) is refused with a reason. Without kHolderIdEnv, a world that hs-node runs under an entry other
// than "world" (`node_name`: a standby entry such as world-b, or a deploy's world-<sha7> started over the node link,
// which cannot set env) gets "-<node_name>" added (characters ValidHolderId refuses replaced by '_'; a suffix over
// kNodeSuffixMax becomes '-', the name's first 22 characters, '-' and 8 hex of an FNV-1a hash of the whole name; the
// id before it is cut so the whole fits 64), so two worlds of one hailstorm.json on one machine never share an id
// (slice D5-5, hot-patch-ops.md 8.2 R-W2).
std::optional<std::string> ResolveHolderId(const Config& config, const char* env_value, const std::string& machine,
	std::string& error, const char* node_name = nullptr);

// ---- the clock, the fence and the log ----

class Clock {
public:
	virtual ~Clock()               = default;
	virtual int64_t NowMs() const  = 0; // monotonic milliseconds
};

class SteadyClock : public Clock {
public:
	int64_t NowMs() const override;
};

// What a fence does. The real one (world) writes the marker and calls _exit(75), so it never returns. A test's
// records the reason and returns.
class Fencer {
public:
	virtual ~Fencer()                               = default;
	virtual void Fence(const std::string& reason)   = 0;
};

class Reporter {
public:
	virtual ~Reporter()                                    = default;
	virtual void Info(const std::string& line)             = 0;
	virtual void Error(const std::string& line)            = 0;
};

// last_ok, the deadline and the decision to fence. Shared by the pinger thread, the deadline thread, the main loop and
// the write gate, so every member is atomic.
class Deadline {
public:
	Deadline(const Config& config, const Clock& clock, Fencer& fencer, Reporter& reporter);

	// The lock was just taken by a query sent at `sent_ms`: the deadline runs from here.
	void Arm(int64_t sent_ms);
	bool Armed() const { return m_armed.load(); }

	// A ping sent at `sent_ms` succeeded. Ends a "would fence" episode.
	void PingOk(int64_t sent_ms);

	int64_t LastOk() const { return m_last_ok.load(); }

	// True when armed and `now_ms` is at or past last_ok + fence_ms: the gate is closed.
	bool Expired(int64_t now_ms) const;

	// One of the three checks: the deadline against the clock now. True: carry on. False: fenced (only seen when the
	// fencer returns, as in tests); with the fence off the check always returns true and logs "would fence" instead.
	bool Check(const char* where);

	// A fence for another reason (the lock lost, the holder row taken over, no port). With the fence off: one
	// "would fence" line per episode, and false is never returned.
	bool Fail(const std::string& reason);

	bool Fenced() const { return m_fenced.load(); }
	bool FenceOn() const { return m_fence_on; }
	int  WouldFenceCount() const { return m_would_fence.load(); } // "would fence" lines logged so far

private:
	const bool     m_fence_on;
	const int64_t  m_fence_ms;
	const Clock&   m_clock;
	Fencer&        m_fencer;
	Reporter&      m_reporter;

	// Diagnostic only. The pinger publishes static labels so a deadline check
	// never has to wait for a query, a lock or the pinger itself.
	friend class Watchdog;
	std::atomic<const char*> m_ping_stage{"taking leadership"};
	std::atomic<bool>    m_armed{false};
	std::atomic<int64_t> m_last_ok{0};
	std::atomic<bool>    m_fenced{false};
	std::atomic<bool>    m_episode{false}; // a "would fence" line was logged since the last successful ping
	std::atomic<int>     m_would_fence{0};
};

// ---- the database ----

// An hs_holders row as the watchdog writes or reads it.
struct HolderRow {
	std::string holder_id;
	uint64_t    epoch        = 0;
	int         role         = kRoleNone;
	uint64_t    lock_conn_id = 0;
	uint64_t    main_conn_id = 0;
	std::string machine;
	uint32_t    pid          = 0;
	uint64_t    proc_start   = 0;
	std::string build;
	int64_t     age_ms       = 0; // read only: NOW(3) - heartbeat_at, by the DB clock
};

// The SQL the DB store runs, for the tests.
std::string WriteHolderSql(const HolderRow& row, const std::function<std::string(const std::string&)>& escape);
std::string HeartbeatSql(const std::string& holder_id, uint64_t epoch, uint64_t main_conn_id);
std::string UpdateRoleSql(const std::string& holder_id, uint64_t epoch, int role, uint64_t lock_conn_id);
std::string OtherLeadersSql(const std::string& self);
std::string ReadHolderSql(const std::string& holder_id);
std::string DemoteOthersSql(const std::string& self);

// Database operations owned by the watchdog. Each call is one statement (or NextCounter's one atomic step);
// nullopt or false is a failed query.
class Store {
public:
	virtual ~Store() = default;
	// The connection NamedLock runs GET_LOCK / IS_USED_LOCK / RELEASE_LOCK on.
	virtual hs::db::LockConnection& LockConn() = 0;
	// hs_counters: one more for `name` (holder_epoch, world_epoch).
	virtual std::optional<uint64_t> NextCounter(std::string_view name) = 0;
	virtual bool WriteHolder(const HolderRow& row) = 0;
	// The rows the heartbeat matched (CLIENT_FOUND_ROWS): 1 normally, 0 when another process took the row.
	virtual std::optional<uint64_t> Heartbeat(const std::string& holder_id, uint64_t epoch, uint64_t main_conn_id) = 0;
	virtual bool UpdateRole(const std::string& holder_id, uint64_t epoch, int role, uint64_t lock_conn_id) = 0;
	// World rows with role 1 other than `self`, with their heartbeat age by the DB clock.
	virtual std::optional<std::vector<HolderRow>> OtherLeaders(const std::string& self) = 0;
	virtual bool DemoteOthers(const std::string& self) = 0;
	// The row for `holder_id` (any kind and role, with its heartbeat age by the DB clock). The outer nullopt is a
	// failed query; the inner one is no such row.
	virtual std::optional<std::optional<HolderRow>> ReadHolder(const std::string& holder_id) = 0;
	// IS_USED_LOCK(name): the holding connection, 0 when free.
	virtual std::optional<uint64_t> LockHolder(const std::string& lock_name) = 0;
	virtual bool KillConnection(uint64_t conn_id) = 0;
};

// Heartbeat commits use a separate session so a write timeout cannot drop the named lock.
class DbStore : public Store {
public:
	DbStore(DBcore& db, DBcore& heartbeat_db);
	hs::db::LockConnection& LockConn() override { return m_lock_conn; }
	std::optional<uint64_t> NextCounter(std::string_view name) override;
	bool WriteHolder(const HolderRow& row) override;
	std::optional<uint64_t> Heartbeat(const std::string& holder_id, uint64_t epoch, uint64_t main_conn_id) override;
	bool UpdateRole(const std::string& holder_id, uint64_t epoch, int role, uint64_t lock_conn_id) override;
	std::optional<std::vector<HolderRow>> OtherLeaders(const std::string& self) override;
	bool DemoteOthers(const std::string& self) override;
	std::optional<std::optional<HolderRow>> ReadHolder(const std::string& holder_id) override;
	std::optional<uint64_t> LockHolder(const std::string& lock_name) override;
	bool KillConnection(uint64_t conn_id) override;

private:
	DBcore&                      m_db;
	DBcore&                      m_heartbeat_db;
	hs::db::DBcoreLockConnection m_lock_conn;
};

// ---- processes (the same-machine kill, 11.2) ----

// From /proc/<pid>/stat: field 3 (state) and field 22 (start time in clock ticks). The command name (field 2) may hold
// spaces and parentheses, so the fields are counted after its last ')'. Nothing when the text does not parse.
struct ProcStat {
	char     state      = '?';
	uint64_t start_time = 0;
};
std::optional<ProcStat> ParseProcStat(const std::string& stat);

class Processes {
public:
	virtual ~Processes() = default;
	// The process's /proc stat, nothing when there is no such process.
	virtual std::optional<ProcStat> Stat(uint32_t pid) = 0;
	virtual bool Kill(uint32_t pid, uint64_t expected_start) = 0; // SIGKILL
	virtual void SleepMs(uint32_t ms) = 0;
};

class RealProcesses : public Processes {
public:
	std::optional<ProcStat> Stat(uint32_t pid) override;
	bool Kill(uint32_t pid, uint64_t expected_start) override;
	void SleepMs(uint32_t ms) override;
};

enum class KillOutcome {
	OtherMachine, // the row is from another machine: nothing to do (the floating IP separates them)
	Self,         // the row names this process (never killed)
	Gone,         // no such process, or already a zombie
	OtherProcess, // the pid is alive but its start time differs: a reused pid, never killed
	Killed,       // SIGKILL sent and the process went
	StillThere,   // SIGKILL sent (or refused) and it had not gone within the wait
};
const char* KillOutcomeName(KillOutcome o);

// The same-machine rule (world-ha.md 11.2): SIGKILL `old`'s pid when it is on `machine`, is not `self_pid`, and its
// /proc start time equals the row's proc_start; then wait up to `wait_ms` for it to be gone (or a zombie).
KillOutcome KillSameMachineLeader(const HolderRow& old, const std::string& machine, uint32_t self_pid,
	Processes& procs, uint32_t wait_ms);

// What /proc says about the process an hs_holders row names (no signal sent).
enum class HolderProcess {
	OtherMachine, // the row is from another machine: /proc cannot tell
	Gone,         // same machine: no such process, a zombie, or the pid now belongs to another process
	Alive,        // same machine: the pid runs with the row's start time
	Unknown,      // same machine: the pid runs but the row has no start time to compare
};
HolderProcess ProbeHolderProcess(const HolderRow& row, const std::string& machine, Processes& procs);

// This process's start time (field 22 of /proc/self/stat), 0 when unreadable.
uint64_t SelfProcStart();

// ---- the watchdog's DB work ----

struct Identity {
	std::string holder_id;
	std::string machine;
	uint32_t    pid        = 0;
	uint64_t    proc_start = 0;
	std::string build;
};

// The pinger thread's work, one Step() at a time. Standby: every try_ms, keep the holder row (role 2) and try the
// lock; when another world holds it and its row's heartbeat is older than kill_after_ms by the DB clock, KILL its
// connections and try again (3.4). Leader: every ping_ms, check the lock and heartbeat the row; a success moves
// last_ok. The deadline itself is checked by Deadline::Check from the other thread.
//
// A free lock alone is not enough to lead (review of W5-1b): the leader's lock session can end while the leader runs
// on (its lock connection's read timeout, a TCP reset, a DB restart), and its gate stays open until last_ok +
// fence_ms. So a standby does not even try GET_LOCK while another world's leader row has heartbeated within
// kill_after_ms by the DB clock, unless /proc shows that process gone (same machine). The leader whose session ended
// then fences at its next ping (Lost), or with the fence off takes the lock straight back.
//
// Before its first hs_holders write a standby reads the row of its own holder id: a live process on this machine with
// that row makes it refuse (Refused(): world exits 1) instead of overwriting the row; a fresh row from another machine
// makes it wait until that row is kill_after_ms old.
class Watchdog {
public:
	Watchdog(const Config& config, const Identity& id, Store& store, Processes& procs, const Clock& clock,
		Deadline& deadline, Reporter& reporter);

	// One step. Returns how many milliseconds until the next step is due (never more than check_ms).
	int64_t Step();

	bool     Leader() const { return m_leader.load(); }
	bool     Refused() const { return m_refused.load(); } // another live process uses this holder id: exit 1
	uint64_t WorldEpoch() const { return m_world_epoch.load(); } // 0 until taken
	uint64_t HolderEpoch() const { return m_holder_epoch; }
	uint64_t LockConnId() const { return m_lock.ConnectionId(); }
	bool     HolderRowWritten() const { return m_row_written; }
	const Identity& Id() const { return m_id; }

	// world's main connection id (CONNECTION_ID() on `database`), written with the next heartbeat: KILL CONNECTION
	// targets it too (3.4).
	void SetMainConnId(uint64_t id) { m_main_conn_id.store(id); }

	// Planned stop (orderly shutdown): RELEASE_LOCK and the row's role to 0. Only when not fenced.
	void Release();

	// For the tests: the same-machine kills done at takeover.
	const std::vector<std::pair<HolderRow, KillOutcome>>& Kills() const { return m_kills; }

private:
	void StandbyStep(int64_t now);
	void LeaderStep(int64_t now);
	void BecomeLeader(int64_t sent);
	bool EnsureHolderRow(int role);
	bool TakeWorldEpoch();
	bool KillStaleLeader();
	enum class OwnRow { Free, Wait, NoAnswer };
	OwnRow CheckOwnRow();
	bool LiveLeaderBlocks();

	Config            m_config;
	Identity          m_id;
	Store&            m_store;
	Processes&        m_procs;
	const Clock&      m_clock;
	Deadline&         m_deadline;
	Reporter&         m_reporter;
	hs::db::NamedLock m_lock;

	std::atomic<bool>     m_leader{false};
	std::atomic<bool>     m_refused{false};
	std::atomic<uint64_t> m_world_epoch{0};
	std::atomic<uint64_t> m_main_conn_id{0};
	uint64_t              m_holder_epoch = 0;
	bool                  m_row_written  = false;
	bool                  m_row_clash_logged = false;
	bool                  m_epoch_error_logged = false;
	bool                  m_own_row_checked    = false;
	bool                  m_own_row_wait_logged = false;
	std::string           m_free_wait_logged; // "<holder>:<epoch>" of the leader row last logged as waited for
	int64_t               m_next_due     = 0;
	std::vector<std::pair<HolderRow, KillOutcome>> m_kills;
};

// ---- small pieces world uses ----

// Waits for a port to be free: `in_use` is asked every `every_ms` until it says no (true) or `limit_ms` has passed
// (false). `sleep_ms` and `clock` are injected for the tests.
bool WaitForPort(const std::function<bool()>& in_use, const Clock& clock, const std::function<void(uint32_t)>& sleep_ms,
	uint32_t every_ms, uint32_t limit_ms);

// The fenced marker (world-ha.md 2.5): one line "pid=<pid> proc_start=<n> code=<c> reason=<text>\n", the reason with
// newlines replaced. WriteFencedMarker writes it to <dir>/<name>.fenced with open/write/close (no stdio, no DB) and
// makes <dir> when missing.
std::string FencedMarkerLine(uint32_t pid, uint64_t proc_start, int code, const std::string& reason);
bool WriteFencedMarker(const std::string& dir, const std::string& name, const std::string& line);

} // namespace hs::world_leader
