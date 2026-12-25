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

// hs-node's pure parts (docs/server/hot-patch-ops.md 6, slice D5-4a): the configuration, the restart policy
// (back-off, crash window, fenced exits), port blocks, the hang watchdog's clock, the crash record, argument
// placeholders, /proc parsing and log retention. Time is passed in (milliseconds on CLOCK_MONOTONIC) so
// tests/hs_node_test.h drives every rule; hs-node/supervisor.h does the processes.

#include "common/json/json.hpp"
#include "common/hs_node_system.h"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hs::node {

// --- Configuration: hailstorm.json's "node" block (step5-plan.md 1.8, hot-patch-ops.md 13.6) ---

enum class RestartMode { Always, OnFailure, Never };
const char*                RestartModeName(RestartMode mode); // "always", "on-failure", "never"
std::optional<RestartMode> ParseRestartMode(std::string_view name);

// One entry of the process table.
//
//   {"name": "world", "bin": "bin/world", "args": [], "restart": "always", "after": ["login"],
//    "ready_tcp": "127.0.0.1:9001", "ports": "block", "watchdog": false, "kind": "", "env": {"K": "V"},
//    "cwd": "", "stop_timeout_s": 10, "autostart": true, "release": ""}
//
// bin is relative to the server folder unless absolute; with "release" it is a bare name in releases/<release>/bin/.
// args may hold {name}, {node}, {server}, {state}, {ports} ("7000-7024"), {port_low}, {port_high}, {watchdog_fd}.
// ports: "" none, "block" a block of node.block ports leased from the pool (kept across restarts, given back when the
// process stops for good), "spare" a block that may take the spare (a deploy's T host, a takeover host).
// ready_tcp: the process counts as ready once that address accepts a connection (entries naming it in "after" wait for
// it); without it, ready once started. kind "zonehost" (H5-6): an exit that the crash record or the tick page
// attributes to a zone is not counted against the process (S counts it against the zone).
struct ProcessSpec {
	std::string                        name;
	std::string                        bin;
	std::string                        release;
	std::vector<std::string>           args;
	RestartMode                        restart = RestartMode::Always;
	std::vector<std::string>           after;
	std::string                        ready_tcp;
	std::string                        ports;
	bool                               watchdog = false;
	std::string                        kind;
	std::map<std::string, std::string> env;
	std::string                        cwd;
	int                                stop_timeout_s = 10;
	bool                               autostart      = true;
};

// A process name: 1-64 of [a-z0-9_.-], starting with a letter or digit.
bool           ValidProcessName(std::string_view name);
nlohmann::json SpecJson(const ProcessSpec& spec);
// Every field but name is optional; false with `error` naming the first bad field.
bool           ParseSpec(const nlohmann::json& j, ProcessSpec& out, std::string& error);
// A spec sent over the node link (proc.start with bin): ParseSpec, but only a release's binary (release set, bin a
// bare name, so it always goes through VerifyRelease), and never env, cwd or autostart, which only hailstorm.json sets
// (hot-patch-ops.md 6.2-6.3: the link starts verified releases, not arbitrary commands).
bool           ParseLinkSpec(const nlohmann::json& j, ProcessSpec& out, std::string& error);

struct NodeConfig {
	std::string              id;      // node.id; empty: the host name
	std::string              machine; // node.machine; empty: the id
	std::vector<std::string> control; // node.control: hs-control's listener(s), "host:port"; empty: no link
	std::string              ports;   // node.ports "7000-7099"; empty: no pool
	int                      port_low       = 0;
	int                      port_high      = -1;
	int                      block          = 25;
	int                      spare_blocks   = 1;
	int                      hang_kill_ms   = 3000;
	int                      crash_limit    = 3;
	int                      crash_window_s = 300;
	int                      log_days       = 14;
	// zone_host.defaults.stuck_abort_seconds: how old an unfinished tick must be for the tick page to name its zone
	int                      stuck_abort_s  = 60;
	std::string              release_key;    // deploy.release_key (relative to the server folder); empty: release.pub
	std::vector<ProcessSpec> processes;      // node.processes, started at boot (autostart) in this order
};

// Reads the node block (and zone_host.defaults.stuck_abort_seconds, deploy.release_key) of a hailstorm.json text.
// Missing keys keep their defaults; wrong types or ranges are errors, unknown keys warnings.
void ParseNodeConfig(const std::string& hailstorm_json, NodeConfig& out, std::vector<std::string>& errors,
                     std::vector<std::string>& warnings);

// "7000-7099" -> 7000, 7099. False for anything else (or low > high, or outside 1-65535).
bool ParsePortRange(std::string_view text, int& low, int& high);
// "host:port" (IPv4 or a name; "[v6]:port"). False when the port is missing or out of range.
bool ParseHostPort(std::string_view text, std::string& host, int& port);

// --- Exits and the restart policy (hot-patch-ops.md 6.2, step5-plan.md 4.37) ---

struct ExitInfo {
	bool exited  = false; // exited with `status`; else ended by `signal`
	int  status  = 0;
	int  signal  = 0;
	bool core    = false;
	bool stop    = false; // hs-node asked it to stop (proc.stop, its own shutdown)
	bool hang    = false; // the watchdog killed it
	bool by_zone = false; // a zone host's crash the crash record or tick page attributes to a zone (not counted)
};

enum class ExitClass {
	Clean,    // exit 0
	Abnormal, // any other exit status, a signal, a hang
	Fenced,   // exit 75 or 76: restarted, never counted
	Stopped,  // asked to stop: not restarted
};
ExitClass   Classify(const ExitInfo& e);
const char* ReasonName(const ExitInfo& e); // protocol::reason: exit, crash, hang, fenced, stop

class RestartPolicy {
public:
	static constexpr uint64_t kBackoffFirstMs = 1000;
	static constexpr uint64_t kBackoffMaxMs   = 60000;
	static constexpr uint64_t kStableRunMs    = 60000; // a run this long resets the back-off

	RestartPolicy(int crash_limit = 3, uint64_t crash_window_ms = 300000)
		: m_limit(crash_limit), m_window_ms(crash_window_ms) {}

	struct Decision {
		bool     restart    = false;
		uint64_t delay_ms   = 0;
		bool     counted    = false; // the exit went into the crash window
		bool     crash_loop = false; // the limit was reached: stopped, not restarted
		int      in_window  = 0;     // abnormal exits in the window, this one included
	};
	// An exit of a process that ran `ran_ms`. Abnormal exits are counted (unless by_zone); the `crash_limit`-th within
	// the window stops the restarts. Fenced exits restart after the first back-off and leave the window and the
	// back-off alone. Clean exits restart only with RestartMode::Always; Never restarts nothing.
	Decision OnExit(ExitClass c, bool by_zone, RestartMode mode, uint64_t now_ms, uint64_t ran_ms);
	// A start asked by hand (proc.start) clears the window and the back-off.
	void     Reset();

	uint64_t                    Backoff() const { return m_backoff; }
	const std::deque<uint64_t>& Window() const { return m_window; }
	int                         InWindow(uint64_t now_ms);

	nlohmann::json Json() const; // {"backoff_ms", "window": [ms...]}
	void           Load(const nlohmann::json& j);

private:
	void Prune(uint64_t now_ms);

	int                  m_limit;
	uint64_t             m_window_ms;
	uint64_t             m_backoff = kBackoffFirstMs;
	std::deque<uint64_t> m_window;
};

// --- Port blocks (hot-patch-ops.md 6.4) ---

// The pool [low, high] cut into blocks of `block` ports (a remainder is not used). `spare` blocks stay free for leases
// that may take the spare: an ordinary lease is refused when it would leave fewer than `spare` blocks free.
class PortPool {
public:
	struct Lease {
		int low  = 0;
		int high = 0;
	};

	PortPool() = default;
	PortPool(int low, int high, int block, int spare);

	int  Blocks() const { return static_cast<int>(m_owner.size()); }
	int  Free() const;
	// The owner's block (the one it holds, if any), or nullopt when none is free for it.
	std::optional<Lease> Take(const std::string& owner, bool may_take_spare);
	// A block an owner held before a re-exec; false when it is not a block of this pool or is someone else's.
	bool Restore(const std::string& owner, int low);
	void Give(const std::string& owner);
	std::optional<Lease> Held(const std::string& owner) const;

	nlohmann::json Json() const; // {"low", "high", "block", "spare", "blocks": [{"low","high","owner"}...]}

private:
	int                      m_low   = 0;
	int                      m_block = 0;
	int                      m_spare = 0;
	std::vector<std::string> m_owner; // "" free
};

// --- The hang watchdog's clock (hot-patch-ops.md 6.2) ---

// Armed by the first byte. No byte for hang_ms: Abort (SIGABRT, then SIGCONT); still there kill_after_ms later: Kill.
class Watchdog {
public:
	enum class Action { None, Abort, Kill };

	explicit Watchdog(uint64_t hang_ms = 3000, uint64_t kill_after_ms = 5000)
		: m_hang_ms(hang_ms), m_kill_after_ms(kill_after_ms) {}

	void   Reset(); // a new run
	void   OnByte(uint64_t now_ms);
	Action Tick(uint64_t now_ms);

	bool     Armed() const { return m_armed; }
	bool     Fired() const { return m_abort_at != 0; }
	uint64_t LastByte() const { return m_last; }

private:
	uint64_t m_hang_ms;
	uint64_t m_kill_after_ms;
	bool     m_armed    = false;
	uint64_t m_last     = 0;
	uint64_t m_abort_at = 0;
	bool     m_killed   = false;
};

// --- The crash record (zone-hosts.md 4.7, H5-4c writes it) ---

// One JSON line per crash in logs/crash/<host>-<pid>.rec:
// {"host","pid","signal","thread_kind","zone","instance","reason","time"}; reason "signal" or "watchdog:<phase>".
struct CrashRecord {
	std::string host;
	uint32_t    pid      = 0;
	int         signal   = 0;
	std::string thread_kind;
	std::string zone;
	uint32_t    instance = 0;
	std::string reason;
	int64_t     time     = 0;
	std::string line; // the line as written (proc.exit's breadcrumb)
};
// The last line of `text` that is a JSON object with a pid; nullopt when none is.
std::optional<CrashRecord> ParseCrashRecord(std::string_view text);
// The record of `pid` in `dir` (a file named "*-<pid>.rec"), when written at or after `not_before` (unix seconds; a
// record of an earlier process with the same pid is ignored).
std::optional<CrashRecord> FindCrashRecord(const std::filesystem::path& dir, uint32_t pid, int64_t not_before);
// Whether a zone host's crash belongs to a zone (zone-state.md 11.1): a zone or tagged job names a zone, and its reason is not
// watchdog:db (a DB stall is never counted against a zone).
bool AttributedToZone(const CrashRecord& record);

// --- Arguments, /proc and logs ---

// Replaces {key} by vars[key] in each argument; an unknown {key} stays as written.
std::vector<std::string> ExpandArgs(const std::vector<std::string>& args, const std::map<std::string, std::string>& vars);

struct Memory {
	uint64_t rss_kb     = 0;
	uint64_t pss_kb     = 0;
	uint64_t private_kb = 0; // Private_Clean + Private_Dirty
};
// /proc/<pid>/smaps_rollup's text.
Memory   ParseSmapsRollup(std::string_view text);
// utime + stime (clock ticks) from /proc/<pid>/stat's text; 0 when it does not parse.
uint64_t ParseStatCpuTicks(std::string_view text);

// Removes log files older than `days` under `dir` (recursively): names ending in .log or .rec, or holding ".log."
// (a rotated log). Returns how many were removed.
int PruneLogs(const std::filesystem::path& dir, int days, std::filesystem::file_time_type now);

// A running child's log (logs/node/<name>.log, which the child holds open with O_APPEND) past `max_bytes`: copied to
// <path>.<suffix>, then truncated in place, so the child's next write lands at the start of the same file. Lines the
// child writes between the copy and the truncation are lost (logrotate's copytruncate). True when rotated; false when
// it was not past the size, or with `error` when the copy or the truncation failed.
bool RotateLogInPlace(const std::filesystem::path& path, uintmax_t max_bytes, const std::string& suffix, std::string& error);

} // namespace hs::node
