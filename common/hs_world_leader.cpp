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
#include "common/hs_world_leader.h"

#include "common/dbcore.h"
#include "common/hs_counters.h"
#include "common/json/json.h"

#include "fmt/format.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <thread>

#ifndef _WIN32
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#else
#include <windows.h>
#include <filesystem>
#endif

namespace hs::world_leader {

// ---- configuration ----

namespace {

bool ReadU32(const Json::Value& block, const char* key, uint32_t lo, uint32_t hi, uint32_t& out,
	std::vector<std::string>& warnings)
{
	if (!block.isMember(key)) {
		return false;
	}
	const auto& v = block[key];
	// isInt64 before asInt64: asInt64 throws for an integral value above INT64_MAX
	if (v.isIntegral() && v.isInt64() && v.asInt64() >= lo && v.asInt64() <= hi) {
		out = static_cast<uint32_t>(v.asInt64());
		return true;
	}
	warnings.push_back(fmt::format("world.leader.{} must be a whole number from {} to {}: kept {}", key, lo, hi, out));
	return false;
}

bool HolderChar(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
	       c == '.';
}

} // namespace

Config ParseConfig(const Json::Value& block, std::vector<std::string>& warnings)
{
	Config c;
	if (block.isNull()) {
		return c;
	}
	if (!block.isObject()) {
		warnings.push_back("world.leader is not an object: defaults used");
		return c;
	}
	if (block.isMember("holder_id")) {
		if (block["holder_id"].isString() && ValidHolderId(block["holder_id"].asString())) {
			c.holder_id = block["holder_id"].asString();
		}
		else {
			warnings.push_back("world.leader.holder_id must be 1-64 letters, digits, '_', '-' or '.': ignored");
		}
	}
	if (block.isMember("fence")) {
		if (block["fence"].isBool()) {
			c.fence = block["fence"].asBool();
		}
		else {
			warnings.push_back("world.leader.fence must be true or false: kept false");
		}
	}
	ReadU32(block, "ping_ms", 100, 60000, c.ping_ms, warnings);
	ReadU32(block, "try_ms", 100, 60000, c.try_ms, warnings);
	ReadU32(block, "bind_retry_s", 0, 600, c.bind_retry_s, warnings);

	Config timing = c;
	ReadU32(block, "fence_ms", 500, 600000, timing.fence_ms, warnings);
	ReadU32(block, "kill_after_ms", 500, 600000, timing.kill_after_ms, warnings);
	ReadU32(block, "lock_session_timeout_s", 1, 3600, timing.lock_session_timeout_s, warnings);
	// 3.4: the old leader's gate closes (fence_ms) before a standby kills its connections (kill_after_ms) and before
	// the DB frees an idle session's lock (wait_timeout), and a ping comes at least once per fence period.
	if (timing.kill_after_ms <= timing.fence_ms ||
	    static_cast<uint64_t>(timing.lock_session_timeout_s) * 1000 <= timing.fence_ms) {
		warnings.push_back(fmt::format(
			"world.leader: kill_after_ms ({}) and lock_session_timeout_s ({} s) must both be above fence_ms ({}): the "
			"three keep their defaults ({}, {} s, {})",
			timing.kill_after_ms, timing.lock_session_timeout_s, timing.fence_ms, c.kill_after_ms,
			c.lock_session_timeout_s, c.fence_ms));
	}
	else {
		c.fence_ms               = timing.fence_ms;
		c.kill_after_ms          = timing.kill_after_ms;
		c.lock_session_timeout_s = timing.lock_session_timeout_s;
	}
	if (c.ping_ms >= c.fence_ms) {
		const uint32_t ping = std::min<uint32_t>(1000, c.fence_ms / 2);
		warnings.push_back(fmt::format("world.leader.ping_ms ({}) must be below fence_ms ({}): set to {}", c.ping_ms,
			c.fence_ms, ping));
		c.ping_ms = ping;
	}
	return c;
}

bool ValidHolderId(const std::string& id)
{
	return !id.empty() && id.size() <= 64 && std::all_of(id.begin(), id.end(), HolderChar);
}

std::string DefaultHolderId(const std::string& machine)
{
	std::string id = "world-" + (machine.empty() ? std::string("host") : machine);
	for (auto& ch : id) {
		if (!HolderChar(ch)) {
			ch = '_';
		}
	}
	if (id.size() > 64) {
		id.resize(64);
	}
	return id;
}

std::optional<std::string> ResolveHolderId(const Config& config, const char* env_value, const std::string& machine,
	std::string& error, const char* node_name)
{
	if (env_value && *env_value) {
		if (!ValidHolderId(env_value)) {
			error = fmt::format("{} [{}] is not a valid holder id (1-64 letters, digits, '_', '-', '.')", kHolderIdEnv,
				env_value);
			return std::nullopt;
		}
		return std::string(env_value);
	}
	std::string id = !config.holder_id.empty() ? config.holder_id : DefaultHolderId(machine);
	if (node_name && *node_name && std::string_view(node_name) != kWorldNodeName) {
		// D5-5: a second world entry of the same hailstorm.json (world-b, a deploy's world-<sha7>)
		std::string suffix = std::string("-") + node_name;
		for (auto& ch : suffix) {
			if (!HolderChar(ch)) {
				ch = '_';
			}
		}
		if (suffix.size() > kNodeSuffixMax) {
			// a long name keeps its start and gains a hash of the whole name, so two names that share their first
			// characters (two dev releases' world-<name>) never give one id
			uint32_t h = 2166136261u; // FNV-1a
			for (unsigned char ch : std::string_view(node_name)) {
				h = (h ^ ch) * 16777619u;
			}
			suffix.resize(kNodeSuffixMax - 9);
			suffix += fmt::format("-{:08x}", h);
		}
		if (id.size() + suffix.size() > 64) {
			id.resize(64 - suffix.size());
		}
		id += suffix;
	}
	return id;
}

// ---- clock and deadline ----

int64_t SteadyClock::NowMs() const
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

Deadline::Deadline(const Config& config, const Clock& clock, Fencer& fencer, Reporter& reporter)
	: m_fence_on(config.fence)
	, m_fence_ms(config.fence_ms)
	, m_clock(clock)
	, m_fencer(fencer)
	, m_reporter(reporter)
{
}

void Deadline::Arm(int64_t sent_ms)
{
	m_last_ok.store(sent_ms);
	m_episode.store(false);
	m_armed.store(true);
}

void Deadline::PingOk(int64_t sent_ms)
{
	// pings are sequential on one thread, but keep last_ok from ever moving back
	int64_t cur = m_last_ok.load();
	while (sent_ms > cur && !m_last_ok.compare_exchange_weak(cur, sent_ms)) {
	}
	if (m_episode.exchange(false)) {
		m_reporter.Info("World leader: pings succeed again; the \"would fence\" episode is over");
	}
}

bool Deadline::Expired(int64_t now_ms) const
{
	return m_armed.load() && now_ms - m_last_ok.load() >= m_fence_ms;
}

bool Deadline::Check(const char* where)
{
	if (m_fenced.load()) {
		return false;
	}
	const int64_t now = m_clock.NowMs();
	if (!Expired(now)) {
		return true;
	}
	return Fail(fmt::format("no successful leader ping for {} ms (limit {} ms), seen by the {} (pinger: {})",
		now - m_last_ok.load(), m_fence_ms, where, m_ping_stage.load()));
}

bool Deadline::Fail(const std::string& reason)
{
	if (m_fenced.load()) {
		return false;
	}
	if (!m_fence_on) {
		if (!m_episode.exchange(true)) {
			m_would_fence.fetch_add(1);
			m_reporter.Error(fmt::format("World leader: would fence (exit {}) but world.leader.fence is false: {}",
				kExitFenced, reason));
		}
		return true;
	}
	if (m_fenced.exchange(true)) {
		return false;
	}
	m_reporter.Error(fmt::format("World leader: FENCED (exit {}): {}", kExitFenced, reason));
	m_fencer.Fence(reason); // the real fencer never returns
	return false;
}

// ---- SQL ----

std::string WriteHolderSql(const HolderRow& r, const std::function<std::string(const std::string&)>& escape)
{
	return fmt::format(
		"INSERT INTO hs_holders (holder_id, kind, epoch, role, lock_conn_id, main_conn_id, machine, pid, proc_start, "
		"build, started_at, heartbeat_at) VALUES ('{}', {}, {}, {}, {}, {}, '{}', {}, {}, '{}', NOW(3), NOW(3)) "
		"ON DUPLICATE KEY UPDATE kind = VALUES(kind), epoch = VALUES(epoch), role = VALUES(role), "
		"lock_conn_id = VALUES(lock_conn_id), main_conn_id = VALUES(main_conn_id), machine = VALUES(machine), "
		"pid = VALUES(pid), proc_start = VALUES(proc_start), build = VALUES(build), started_at = VALUES(started_at), "
		"heartbeat_at = VALUES(heartbeat_at)",
		r.holder_id, kKindWorld, r.epoch, r.role, r.lock_conn_id, r.main_conn_id, escape(r.machine), r.pid,
		r.proc_start, escape(r.build));
}

std::string HeartbeatSql(const std::string& holder_id, uint64_t epoch, uint64_t main_conn_id)
{
	return fmt::format(
		"UPDATE hs_holders SET heartbeat_at = NOW(3), main_conn_id = {} WHERE holder_id = '{}' AND epoch = {}",
		main_conn_id, holder_id, epoch);
}

std::string UpdateRoleSql(const std::string& holder_id, uint64_t epoch, int role, uint64_t lock_conn_id)
{
	return fmt::format(
		"UPDATE hs_holders SET role = {}, lock_conn_id = {}, heartbeat_at = NOW(3) WHERE holder_id = '{}' AND "
		"epoch = {}",
		role, lock_conn_id, holder_id, epoch);
}

std::string OtherLeadersSql(const std::string& self)
{
	return fmt::format(
		"SELECT holder_id, epoch, lock_conn_id, main_conn_id, machine, pid, proc_start, build, "
		"TIMESTAMPDIFF(MICROSECOND, heartbeat_at, NOW(3)) DIV 1000 FROM hs_holders "
		"WHERE kind = {} AND role = {} AND holder_id <> '{}'",
		kKindWorld, kRoleLeader, self);
}

std::string ReadHolderSql(const std::string& holder_id)
{
	return fmt::format(
		"SELECT holder_id, epoch, lock_conn_id, main_conn_id, machine, pid, proc_start, build, "
		"TIMESTAMPDIFF(MICROSECOND, heartbeat_at, NOW(3)) DIV 1000, role FROM hs_holders WHERE holder_id = '{}'",
		holder_id);
}

std::string DemoteOthersSql(const std::string& self)
{
	return fmt::format("UPDATE hs_holders SET role = {} WHERE kind = {} AND role = {} AND holder_id <> '{}'",
		kRoleNone, kKindWorld, kRoleLeader, self);
}

// ---- DbStore ----

namespace {

uint64_t U64(const char* s)
{
	return s ? std::strtoull(s, nullptr, 10) : 0;
}

// The first nine columns of OtherLeadersSql and ReadHolderSql.
HolderRow ReadRowColumns(MySQLRequestRow& row)
{
	HolderRow h;
	h.holder_id    = row[0] ? row[0] : "";
	h.epoch        = U64(row[1]);
	h.lock_conn_id = U64(row[2]);
	h.main_conn_id = U64(row[3]);
	h.machine      = row[4] ? row[4] : "";
	h.pid          = static_cast<uint32_t>(U64(row[5]));
	h.proc_start   = U64(row[6]);
	h.build        = row[7] ? row[7] : "";
	h.age_ms       = row[8] ? std::strtoll(row[8], nullptr, 10) : 0;
	return h;
}

} // namespace

DbStore::DbStore(DBcore& db, DBcore& heartbeat_db)
	: m_db(db), m_heartbeat_db(heartbeat_db), m_lock_conn(db) {}

std::optional<uint64_t> DbStore::NextCounter(std::string_view name)
{
	hs::counters::DbStore counters(m_db);
	return hs::counters::NextEpoch(counters, name);
}

bool DbStore::WriteHolder(const HolderRow& row)
{
	if (!ValidHolderId(row.holder_id)) {
		return false;
	}
	return m_db.QueryDatabase(WriteHolderSql(row, [this](const std::string& s) { return m_db.Escape(s); })).Success();
}

std::optional<uint64_t> DbStore::Heartbeat(const std::string& holder_id, uint64_t epoch, uint64_t main_conn_id)
{
	if (!ValidHolderId(holder_id)) {
		return std::nullopt;
	}
	auto r = m_heartbeat_db.QueryDatabase(HeartbeatSql(holder_id, epoch, main_conn_id));
	if (!r.Success()) {
		return std::nullopt;
	}
	return r.RowsAffected();
}

bool DbStore::UpdateRole(const std::string& holder_id, uint64_t epoch, int role, uint64_t lock_conn_id)
{
	if (!ValidHolderId(holder_id)) {
		return false;
	}
	auto r = m_db.QueryDatabase(UpdateRoleSql(holder_id, epoch, role, lock_conn_id));
	return r.Success() && r.RowsAffected() == 1;
}

std::optional<std::vector<HolderRow>> DbStore::OtherLeaders(const std::string& self)
{
	if (!ValidHolderId(self)) {
		return std::nullopt;
	}
	auto r = m_db.QueryDatabase(OtherLeadersSql(self));
	if (!r.Success()) {
		return std::nullopt;
	}
	std::vector<HolderRow> out;
	for (auto row : r) {
		HolderRow h = ReadRowColumns(row);
		h.role      = kRoleLeader;
		out.push_back(std::move(h));
	}
	return out;
}

std::optional<std::optional<HolderRow>> DbStore::ReadHolder(const std::string& holder_id)
{
	if (!ValidHolderId(holder_id)) {
		return std::nullopt;
	}
	auto r = m_db.QueryDatabase(ReadHolderSql(holder_id));
	if (!r.Success()) {
		return std::nullopt;
	}
	std::optional<HolderRow> out;
	for (auto row : r) {
		HolderRow h = ReadRowColumns(row);
		h.role      = row[9] ? std::atoi(row[9]) : kRoleNone;
		out         = std::move(h);
	}
	return out;
}

bool DbStore::DemoteOthers(const std::string& self)
{
	if (!ValidHolderId(self)) {
		return false;
	}
	return m_db.QueryDatabase(DemoteOthersSql(self)).Success();
}

std::optional<uint64_t> DbStore::LockHolder(const std::string& lock_name)
{
	if (!hs::db::ValidLockName(lock_name)) {
		return std::nullopt;
	}
	std::vector<std::optional<std::string>> row;
	if (!m_lock_conn.QueryRow(fmt::format("SELECT IS_USED_LOCK('{}')", lock_name), row) || row.empty()) {
		return std::nullopt;
	}
	return row[0] ? std::strtoull(row[0]->c_str(), nullptr, 10) : 0;
}

bool DbStore::KillConnection(uint64_t conn_id)
{
	if (conn_id == 0) {
		return false;
	}
	return m_db.QueryDatabase(fmt::format("KILL CONNECTION {}", conn_id)).Success();
}

// ---- processes ----

std::optional<ProcStat> ParseProcStat(const std::string& stat)
{
	const auto close = stat.rfind(')');
	if (close == std::string::npos) {
		return std::nullopt;
	}
	// after ") ": field 3 is the state, then fields 4..; field 22 is the 20th token after the comm
	std::istringstream in(stat.substr(close + 1));
	std::string        tok;
	ProcStat           st;
	for (int field = 3; field <= 22; ++field) {
		if (!(in >> tok)) {
			return std::nullopt;
		}
		if (field == 3) {
			if (tok.size() != 1) {
				return std::nullopt;
			}
			st.state = tok[0];
		}
		else if (field == 22) {
			char* end = nullptr;
			errno     = 0;
			st.start_time = std::strtoull(tok.c_str(), &end, 10);
			if (errno != 0 || !end || *end != '\0' || tok.empty()) {
				return std::nullopt;
			}
		}
	}
	return st;
}

#ifdef _WIN32
static uint64_t CreationTime(HANDLE process)
{
	FILETIME created{}, exited{}, kernel{}, user{};
	if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
	return (uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}
#endif

std::optional<ProcStat> RealProcesses::Stat(uint32_t pid)
{
#ifdef _WIN32
	const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
	if (!process) {
		if (GetLastError() == ERROR_INVALID_PARAMETER) return std::nullopt;
		return ProcStat{}; // an inaccessible process is not proof the old leader exited
	}
	const ProcStat info{WaitForSingleObject(process, 0) == WAIT_OBJECT_0 ? 'X' : 'R', CreationTime(process)};
	CloseHandle(process);
	return info;
#else
	std::ifstream f(fmt::format("/proc/{}/stat", pid));
	if (!f) {
		return std::nullopt;
	}
	std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	return ParseProcStat(text);
#endif
}

bool RealProcesses::Kill(uint32_t pid, uint64_t expected_start)
{
#ifndef _WIN32
	(void)expected_start;
	return pid > 1 && ::kill(static_cast<pid_t>(pid), SIGKILL) == 0;
#else
	if (pid <= 1 || pid == GetCurrentProcessId() || !expected_start) return false;
	const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pid);
	if (!process) return false;
	// Recheck creation time on the very handle used to terminate. PID reuse must never target a different process.
	const bool stopped = CreationTime(process) == expected_start && TerminateProcess(process, 137);
	CloseHandle(process);
	return stopped;
#endif
}

void RealProcesses::SleepMs(uint32_t ms)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

uint64_t SelfProcStart()
{
#ifdef _WIN32
	return CreationTime(GetCurrentProcess());
#else
	std::ifstream f("/proc/self/stat");
	if (!f) {
		return 0;
	}
	std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	auto        st = ParseProcStat(text);
	return st ? st->start_time : 0;
#endif
}

const char* KillOutcomeName(KillOutcome o)
{
	switch (o) {
		case KillOutcome::OtherMachine: return "other machine";
		case KillOutcome::Self: return "this process";
		case KillOutcome::Gone: return "already gone";
		case KillOutcome::OtherProcess: return "pid reused by another process";
		case KillOutcome::Killed: return "killed";
		case KillOutcome::StillThere: return "still there";
	}
	return "?";
}

HolderProcess ProbeHolderProcess(const HolderRow& row, const std::string& machine, Processes& procs)
{
	if (row.machine != machine) {
		return HolderProcess::OtherMachine;
	}
	if (row.pid <= 1) {
		return HolderProcess::Gone;
	}
	auto st = procs.Stat(row.pid);
	if (!st || st->state == 'Z' || st->state == 'X') {
		return HolderProcess::Gone;
	}
	if (row.proc_start == 0 || st->start_time == 0) {
		return HolderProcess::Unknown;
	}
	return st->start_time == row.proc_start ? HolderProcess::Alive : HolderProcess::Gone;
}

KillOutcome KillSameMachineLeader(const HolderRow& old, const std::string& machine, uint32_t self_pid,
	Processes& procs, uint32_t wait_ms)
{
	if (old.machine != machine) {
		return KillOutcome::OtherMachine;
	}
	if (old.pid == self_pid) {
		return KillOutcome::Self;
	}
	if (old.pid <= 1) {
		return KillOutcome::Gone;
	}
	auto st = procs.Stat(old.pid);
	if (!st || st->state == 'Z' || st->state == 'X') {
		return KillOutcome::Gone;
	}
	// A row without a start time can never identify a process. If only the
	// live query failed, the previously identified leader may still be running.
	if (!old.proc_start) return KillOutcome::OtherProcess;
	if (!st->start_time) return KillOutcome::StillThere;
	if (st->start_time != old.proc_start) {
		return KillOutcome::OtherProcess;
	}
	procs.Kill(old.pid, old.proc_start);
	constexpr uint32_t kStep = 20;
	for (uint32_t waited = 0;; waited += kStep) {
		auto now = procs.Stat(old.pid);
		if (!now || now->state == 'Z' || now->state == 'X' || (now->start_time && now->start_time != old.proc_start)) {
			return KillOutcome::Killed;
		}
		if (waited >= wait_ms) {
			return KillOutcome::StillThere;
		}
		procs.SleepMs(kStep);
	}
}

// ---- the watchdog ----

Watchdog::Watchdog(const Config& config, const Identity& id, Store& store, Processes& procs, const Clock& clock,
	Deadline& deadline, Reporter& reporter)
	: m_config(config)
	, m_id(id)
	, m_store(store)
	, m_procs(procs)
	, m_clock(clock)
	, m_deadline(deadline)
	, m_reporter(reporter)
	, m_lock(store.LockConn(), hs::db::kWorldLeaderLock, false)
{
}

int64_t Watchdog::Step()
{
	const int64_t now = m_clock.NowMs();
	if (m_deadline.Fenced() || m_refused.load()) {
		return m_config.check_ms;
	}
	if (now >= m_next_due) {
		if (m_leader.load()) {
			LeaderStep(now);
		}
		else {
			StandbyStep(now);
		}
	}
	const int64_t left = m_next_due - m_clock.NowMs();
	return std::clamp<int64_t>(left, 0, m_config.check_ms);
}

bool Watchdog::EnsureHolderRow(int role)
{
	if (m_row_written) {
		return true;
	}
	if (m_holder_epoch == 0) {
		auto e = m_store.NextCounter(hs::counters::kHolderEpoch);
		if (!e) {
			if (!m_epoch_error_logged) {
				m_epoch_error_logged = true;
				m_reporter.Error("World leader: no holder epoch from hs_counters yet (the table may wait for this "
				                 "boot's migrations); the hs_holders row is written once it can be");
			}
			return false;
		}
		m_holder_epoch = *e;
	}
	HolderRow row;
	row.holder_id    = m_id.holder_id;
	row.epoch        = m_holder_epoch;
	row.role         = role;
	row.lock_conn_id = role == kRoleLeader ? m_lock.ConnectionId() : 0;
	row.main_conn_id = m_main_conn_id.load();
	row.machine      = m_id.machine;
	row.pid          = m_id.pid;
	row.proc_start   = m_id.proc_start;
	row.build        = m_id.build;
	if (!m_store.WriteHolder(row)) {
		return false;
	}
	m_row_written = true;
	m_reporter.Info(fmt::format("World leader: hs_holders row [{}] epoch [{}] role [{}] machine [{}] pid [{}]",
		m_id.holder_id, m_holder_epoch, role == kRoleLeader ? "leader" : "standby", m_id.machine, m_id.pid));
	return true;
}

bool Watchdog::TakeWorldEpoch()
{
	if (m_world_epoch.load() != 0) {
		return true;
	}
	auto e = m_store.NextCounter(hs::counters::kWorldEpoch);
	if (!e) {
		return false;
	}
	m_world_epoch.store(*e);
	m_reporter.Info(fmt::format("World leader: world_epoch [{}]", *e));
	return true;
}

bool Watchdog::KillStaleLeader()
{
	auto leaders = m_store.OtherLeaders(m_id.holder_id);
	if (!leaders) {
		return false;
	}
	auto holder = m_store.LockHolder(hs::db::kWorldLeaderLock);
	if (!holder || *holder == 0) {
		return false;
	}
	for (const auto& row : *leaders) {
		// Only the row whose lock connection holds the lock now: an older row (a leader long gone) names connections
		// that may have been reused, and a leader whose row is not written yet is not judged at all.
		if (row.lock_conn_id != *holder) {
			continue;
		}
		if (row.age_ms <= static_cast<int64_t>(m_config.kill_after_ms)) {
			return false;
		}
		m_reporter.Error(fmt::format(
			"World leader: leader [{}] (pid [{}] on [{}]) has not heartbeated for [{}] ms (limit [{}] ms): killing its "
			"connections [{}] and [{}]",
			row.holder_id, row.pid, row.machine, row.age_ms, m_config.kill_after_ms, row.lock_conn_id,
			row.main_conn_id));
		m_store.KillConnection(row.lock_conn_id);
		if (row.main_conn_id != 0) {
			m_store.KillConnection(row.main_conn_id);
		}
		return true;
	}
	return false;
}

Watchdog::OwnRow Watchdog::CheckOwnRow()
{
	if (m_own_row_checked) {
		return OwnRow::Free;
	}
	auto r = m_store.ReadHolder(m_id.holder_id);
	if (!r) {
		return OwnRow::NoAnswer; // no table yet (a first boot) or a failed query: write nothing this time
	}
	if (*r && (*r)->role != kRoleNone) {
		const HolderRow& row   = **r;
		const auto       probe = ProbeHolderProcess(row, m_id.machine, m_procs);
		if (probe == HolderProcess::Alive || probe == HolderProcess::Unknown) {
			m_refused.store(true);
			m_reporter.Error(fmt::format(
				"World leader: holder id [{}] is in use by a running world on this machine (pid [{}], role [{}]): "
				"not starting. Give each world its own ({} or world.leader.holder_id)",
				m_id.holder_id, row.pid, row.role == kRoleLeader ? "leader" : "standby", kHolderIdEnv));
			return OwnRow::Wait;
		}
		if (probe == HolderProcess::OtherMachine && row.age_ms <= static_cast<int64_t>(m_config.kill_after_ms)) {
			if (!m_own_row_wait_logged) {
				m_own_row_wait_logged = true;
				m_reporter.Error(fmt::format(
					"World leader: holder id [{}] has a fresh hs_holders row from machine [{}] (pid [{}], heartbeat "
					"[{}] ms old): waiting until it is [{}] ms old. Give each world its own ({} or "
					"world.leader.holder_id)",
					m_id.holder_id, row.machine, row.pid, row.age_ms, m_config.kill_after_ms, kHolderIdEnv));
			}
			return OwnRow::Wait;
		}
	}
	m_own_row_checked = true;
	return OwnRow::Free;
}

bool Watchdog::LiveLeaderBlocks()
{
	auto leaders = m_store.OtherLeaders(m_id.holder_id);
	if (!leaders) {
		// with this process's row written the tables exist, so this is a failed query: judge again next time. Without
		// it (a first boot before the migrations) no leader row can exist either.
		return m_row_written;
	}
	for (const auto& row : *leaders) {
		if (row.age_ms > static_cast<int64_t>(m_config.kill_after_ms)) {
			continue; // its gate closed long ago: the free lock may be taken, a held one killed (KillStaleLeader)
		}
		if (ProbeHolderProcess(row, m_id.machine, m_procs) == HolderProcess::Gone) {
			continue; // it died on this machine: nothing of it can write any more
		}
		// It may still run with its gate open. Say so once when its heartbeat stops while the lock is free.
		const std::string key = fmt::format("{}:{}", row.holder_id, row.epoch);
		if (row.age_ms > 2 * static_cast<int64_t>(m_config.ping_ms) && m_free_wait_logged != key) {
			auto holder = m_store.LockHolder(hs::db::kWorldLeaderLock);
			if (holder && *holder == 0) {
				m_free_wait_logged = key;
				m_reporter.Info(fmt::format(
					"World leader: the leader lock is free but leader [{}] (pid [{}] on [{}]) heartbeated [{}] ms ago: "
					"waiting until [{}] ms, when its gate has surely closed",
					row.holder_id, row.pid, row.machine, row.age_ms, m_config.kill_after_ms));
			}
		}
		return true;
	}
	return false;
}

void Watchdog::StandbyStep(int64_t now)
{
	m_next_due = now + m_config.try_ms;

	if (!m_row_written) {
		const auto own = CheckOwnRow();
		if (own == OwnRow::Wait) {
			return; // refused, or another machine's process may still use this id: neither the row nor the lock
		}
		if (own == OwnRow::Free) {
			EnsureHolderRow(kRoleStandby);
		}
	}
	else {
		auto rows = m_store.Heartbeat(m_id.holder_id, m_holder_epoch, 0);
		if (rows && *rows == 0 && !m_row_clash_logged) {
			m_row_clash_logged = true;
			m_reporter.Error(fmt::format("World leader: hs_holders row [{}] epoch [{}] was taken by another process "
			                             "with the same holder id: give each world its own ({} or world.leader.holder_id)",
				m_id.holder_id, m_holder_epoch, kHolderIdEnv));
		}
	}

	// 3.4 path 1, made safe: a free lock is taken only when no other leader may still run with its gate open
	if (LiveLeaderBlocks()) {
		return;
	}

	int64_t sent = m_clock.NowMs();
	auto    r    = m_lock.Take();
	if (r == hs::db::LockResult::HeldElsewhere && KillStaleLeader()) {
		sent = m_clock.NowMs();
		r    = m_lock.Take();
	}
	if (r == hs::db::LockResult::Taken) {
		BecomeLeader(sent);
	}
}

void Watchdog::BecomeLeader(int64_t sent)
{
	m_deadline.Arm(sent);
	m_reporter.Info(fmt::format("World leader: [{}] took the leader lock (connection [{}])", m_id.holder_id,
		m_lock.ConnectionId()));

	// the previous leaders' rows, read before they are demoted: the same-machine kill (11.2) needs their pid
	auto others = m_store.OtherLeaders(m_id.holder_id);

	if (!TakeWorldEpoch()) {
		m_reporter.Error("World leader: could not take a world_epoch yet (hs_counters); retried with every ping");
	}

	if (others) {
		for (const auto& old : *others) {
			const auto outcome = KillSameMachineLeader(old, m_id.machine, m_id.pid, m_procs, m_config.kill_wait_ms);
			m_kills.emplace_back(old, outcome);
			if (outcome != KillOutcome::OtherMachine) {
				m_reporter.Info(fmt::format("World leader: previous leader [{}] pid [{}] on this machine: {}",
					old.holder_id, old.pid, KillOutcomeName(outcome)));
			}
		}
		m_store.DemoteOthers(m_id.holder_id);
	}

	if (m_row_written) {
		if (!m_store.UpdateRole(m_id.holder_id, m_holder_epoch, kRoleLeader, m_lock.ConnectionId())) {
			m_reporter.Error("World leader: could not mark the hs_holders row as leader; retried by the heartbeat");
			m_row_written = false; // EnsureHolderRow writes it whole again
		}
	}
	if (!m_row_written) {
		EnsureHolderRow(kRoleLeader);
	}

	m_leader.store(true);
	m_next_due = m_clock.NowMs(); // ping at once: the kill wait may have used part of the fence period
}

void Watchdog::LeaderStep(int64_t now)
{
	m_next_due = now + m_config.ping_ms;

	const int64_t sent = now;
	hs::db::NamedLock::Conflict conflict;
	m_deadline.m_ping_stage.store("checking lock");
	auto r = m_lock.Check(&conflict);

	// pieces that could not be done at takeover (the tables come with this boot's migrations)
	if (r == hs::db::LockResult::Taken) {
		m_deadline.m_ping_stage.store("checking holder and epoch");
		if (!m_row_written) {
			EnsureHolderRow(kRoleLeader);
		}
		if (m_world_epoch.load() == 0) {
			TakeWorldEpoch();
		}
	}

	// the heartbeat is part of a ping that found the lock ours: a world whose lock is gone must not look alive
	std::optional<uint64_t> rows;
	if (m_row_written && r == hs::db::LockResult::Taken) {
		m_deadline.m_ping_stage.store("writing heartbeat");
		rows = m_store.Heartbeat(m_id.holder_id, m_holder_epoch, m_main_conn_id.load());
		if (rows && *rows == 0) {
			m_deadline.Fail(fmt::format("hs_holders row [{}] epoch [{}] was taken over by another process",
				m_id.holder_id, m_holder_epoch));
			return;
		}
		// The write ran on another session. Verify ownership again before crediting the original send time.
		m_deadline.m_ping_stage.store("rechecking lock");
		r = m_lock.Check(&conflict);
	}

	switch (r) {
		case hs::db::LockResult::Taken:
			if (!m_row_written || rows) {
				m_deadline.PingOk(sent);
				m_deadline.m_ping_stage.store("between pings");
			}
			else {
				m_deadline.m_ping_stage.store("heartbeat failed");
			}
			return;
		case hs::db::LockResult::Lost:
		case hs::db::LockResult::Free:
			m_deadline.Fail("the leader lock is free: this world's lock session ended");
			if (!m_deadline.FenceOn()) {
				// fence off: run on as leader, so take the lock back before a standby can
				const int64_t again = m_clock.NowMs();
				if (m_lock.Take() == hs::db::LockResult::Taken) {
					m_reporter.Info(fmt::format("World leader: took the leader lock again (connection [{}]); "
					                            "world.leader.fence is false",
						m_lock.ConnectionId()));
					if (m_row_written) {
						m_store.UpdateRole(m_id.holder_id, m_holder_epoch, kRoleLeader, m_lock.ConnectionId());
					}
					m_deadline.PingOk(again);
				}
			}
			return;
		case hs::db::LockResult::HeldElsewhere:
			m_deadline.Fail(fmt::format("the leader lock is held by another connection "
				"(acquired on [{}], checked on [{}], holder [{}])",
				m_lock.ConnectionId(), conflict.observer, conflict.holder));
			return;
		case hs::db::LockResult::Error:
			m_deadline.m_ping_stage.store("lock check failed");
			return; // the deadline decides
	}
}

void Watchdog::Release()
{
	if (m_deadline.Fenced() || !m_leader.load()) {
		return;
	}
	m_lock.Release();
	if (m_row_written) {
		m_store.UpdateRole(m_id.holder_id, m_holder_epoch, kRoleNone, 0);
	}
	m_leader.store(false);
}

// ---- small pieces ----

bool WaitForPort(const std::function<bool()>& in_use, const Clock& clock, const std::function<void(uint32_t)>& sleep_ms,
	uint32_t every_ms, uint32_t limit_ms)
{
	const int64_t start = clock.NowMs();
	while (in_use()) {
		if (clock.NowMs() - start >= limit_ms) {
			return false;
		}
		sleep_ms(every_ms);
	}
	return true;
}

std::string FencedMarkerLine(uint32_t pid, uint64_t proc_start, int code, const std::string& reason)
{
	std::string r = reason;
	std::replace(r.begin(), r.end(), '\n', ' ');
	std::replace(r.begin(), r.end(), '\r', ' ');
	return fmt::format("pid={} proc_start={} code={} reason={}\n", pid, proc_start, code, r);
}

bool WriteFencedMarker(const std::string& dir, const std::string& name, const std::string& line)
{
#ifndef _WIN32
	::mkdir(dir.c_str(), 0755); // EEXIST is fine
	const std::string path = dir + "/" + name + ".fenced";
	const int         fd   = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) {
		return false;
	}
	size_t off = 0;
	while (off < line.size()) {
		const ssize_t n = ::write(fd, line.data() + off, line.size() - off);
		if (n <= 0) {
			if (n < 0 && errno == EINTR) {
				continue;
			}
			::close(fd);
			return false;
		}
		off += static_cast<size_t>(n);
	}
	return ::close(fd) == 0;
#else
	std::error_code ec;
	std::filesystem::create_directory(dir, ec);
	if (ec) return false;
	std::ofstream file(std::filesystem::path(dir) / (name + ".fenced"), std::ios::binary | std::ios::trunc);
	file << line;
	file.close();
	return file.good();
#endif
}

} // namespace hs::world_leader
