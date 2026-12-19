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

// The zone host process (docs/server/zone-hosts.md 4.2-4.4, 4.9, 7.3; slice H5-5a).
//
//   bin/zonehost --host NAME --ports LOW-HIGH [--zones a,b@5,c] [--control FIFO]
//
// `zonehost` is the zone executable under a second name (`zone --host ...` is the same). One process runs several
// zones, each on a zone thread of its own (H5-4a's Runner), started for now by this local driver: the zones named by
// --zones at start, and later ones asked for on the control FIFO (`start`, `stop`). World's host list (H5-5c) and
// hs-control's link (H5-6) take the driver's place later; until then each zone connects to world as a normal "Zone"
// with launcher name `host:<NAME>`, so world's zone list shows which host runs it.
//
// The block LOW-HIGH comes from hs-node (4.9; by hand until D5-4b). Its first port is the host's resume endpoint
// (4.11, opened by H5-5d) and is never given to a zone; each zone takes the lowest free port above it and gives it
// back when its thread ends. A zone past zone_host.defaults.max_zones (or past the block) is refused ("full").
//
// Everything here runs on the host thread except the bodies the driver starts. The Driver has no lock of its own:
// only the host thread calls it. Reports from the zone threads wake it through each runner's report inbox.

#include "common/hs_zone_watch.h"
#include "zone/zone_thread_runner.h"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace Json {
class Value;
}

namespace hs::zonehost {

inline constexpr uint32_t kDefaultMaxZones = 20;   // zone_host.defaults.max_zones (zone-hosts.md 5)
inline constexpr size_t   kMaxHostNameLength = 24; // "host:<name>" fits world's 32-byte launcher name

// A zone the host runs: its short name and instance (0: the zone itself). Written `name` or `name@instance`.
struct ZoneSpec {
	std::string name;
	uint32_t    instance = 0;
	// how the zone boots (not part of its identity): static (the default, as --zones and the FIFO always did) never
	// ends at its empty timer; a dynamic zone (world's on-demand boot, zone.start is_static false) does (Stop{idle})
	bool        is_static = true;
	bool        shadow = false; // a planned move's frozen copy on its target (S5-17): boots frozen, takes no epoch

	std::string Text() const; // "qeynos2", "qeynos2@5"
	bool operator==(const ZoneSpec &o) const { return name == o.name && instance == o.instance; }
};
bool ParseZoneSpec(std::string_view text, ZoneSpec &out, std::string *error = nullptr);

// The command line of host mode
struct Options {
	std::string           host;           // --host NAME
	bool                  world_link = true; // --no-world: no ZoneHost link to world (H5-5c), the local driver only
	bool                  control_link = true; // --no-control-link: no ZoneHost link to hs-control (H5-6)
	uint16_t              port_low  = 0;  // --ports LOW-HIGH
	uint16_t              port_high = 0;
	std::vector<ZoneSpec> zones;          // --zones (the local driver's start list)
	std::string           control;        // --control FIFO (the local driver's later commands); "" none
	// --like NAME (H5-8): the host takes the settings of zone_host.hosts.<NAME> (its address, machine, isolation), as a
	// rolling restart's new host does for the host it replaces ("1-abc1234" --like 1); "" its own entry
	std::string           like;
	// The key of zone_host.hosts this host reads: --like, else --host
	const std::string    &SettingsKey() const { return like.empty() ? host : like; }
};

// True when this is host mode: any argument is `--host`, or the program was started as `zonehost`
bool        IsHostCommandLine(int argc, char **argv);
bool        ParseOptions(int argc, char **argv, Options &out, std::string *error = nullptr);
std::string Usage();
bool        ValidHostName(std::string_view name);

// zone_host.defaults (and zone_host.hosts.<NAME>) in hailstorm.json (zone-hosts.md 7.3). The watchdog's own keys are
// read by hs::watchdog::ParseSettings.
struct Settings {
	uint32_t    max_zones    = kDefaultMaxZones;
	uint32_t    max_pause_ms = hs::zone_thread::kDefaultMaxPauseMs;
	uint32_t    max_busy_zones = 2; // zone_host.defaults.max_busy_zones: reported in hello (counted with H5-7's weights)
	std::string address;       // zone_host.hosts.<NAME>.address: the address the host's zones give world ("" config's)
	std::string local_address; // zone_host.hosts.<NAME>.local_address
	std::string machine;       // zone_host.hosts.<NAME>.machine (logged; placement reads it later, H5-7)
	std::string control = "127.0.0.1:3011"; // zone_host.defaults.control: hs-control's ZoneHost listener ("" none; H5-6)
	// H5-7 (zone-hosts.md 6.3, 7.3): zone_host.defaults.drain_deadline_seconds, a drain's deadline when host.drain gives
	// none (1-86400)
	uint32_t    drain_deadline_s = 900;
	// H5-7: zone_host.hosts.<NAME>.isolation: an isolation host (max_zones 1 whatever else is set; said in hello)
	bool        isolation = false;
};
// "host:port" (an IPv6 host in brackets) of zone_host.defaults.control
bool ParseControlAddress(const std::string &text, std::string &host, uint16_t &port, std::string *error = nullptr);
// A missing or bad key keeps its default; each bad one is added to problems
Settings ParseSettings(const Json::Value &defaults, const Json::Value &hosts, const std::string &host,
                       std::vector<std::string> *problems = nullptr);

// The address the zones of this host give world in ServerOP_SetConnectInfo, when the host's entry names one (process-
// wide, set by the host part before any zone thread starts; empty: the zone config's, as in single-zone mode)
void               SetAdvertisedAddress(std::string address, std::string local_address);
const std::string &AdvertisedAddress();
const std::string &AdvertisedLocalAddress();

// The process's memory as the allocator sees it (zone-hosts.md H5-9a): what tells a leak (in_use grows with each zone
// stop and start) from memory the allocator keeps (in_use flat, RSS grows). glibc's mallinfo2 (every arena); RSS from
// /proc. A sanitizer build (ASan, TSan, MSan; told at compile time) reports allocator "sanitizer" and heap numbers of 0:
// its allocator is not glibc's, and mallinfo2 would show only glibc's idle arena.
struct HeapStats {
	std::string allocator;     // "glibc", "sanitizer" (heap numbers 0) or "unknown" (no mallinfo2; heap numbers 0)
	uint64_t    rss_kb = 0;    // VmRSS
	uint64_t    in_use = 0;    // bytes the program holds (uordblks + hblkhd)
	uint64_t    free   = 0;    // bytes the allocator holds free in its arenas (fordblks)
	uint64_t    mapped = 0;    // of in_use, bytes in direct mappings (hblkhd)
};
HeapStats ReadHeapStats();
// Gives free memory back to the OS (glibc: malloc_trim(0)). True when some was given back.
bool TrimHeap();
// An ASan build (-DEQEMU_SANITIZE=address) prints the live heap by allocation stack to stderr; others do nothing
void PrintHeapProfile();
// One line: "allocator=glibc rss_kb=... in_use=... free=... mapped=..." (what h5_5a.sh and h5_9a_mem.sh read)
std::string HeapStatsLine(const HeapStats &s);

// The host's port block: the first port is the resume endpoint's, the others are the zones'
class PortPool {
public:
	PortPool() = default;
	PortPool(uint16_t low, uint16_t high);

	uint16_t ResumePort() const { return m_low; }
	size_t   ZonePorts() const { return m_used.size(); } // ports a zone may take
	size_t   InUse() const;
	uint16_t Take();               // the lowest free zone port; 0 when none is free
	bool     Give(uint16_t port);  // false: not one of the block's zone ports, or not taken

private:
	uint16_t          m_low = 0;
	std::vector<bool> m_used; // index i: port m_low + 1 + i
};

// The local driver's control FIFO: one command per line
//   start <zone>[@<instance>]
//   stop <zone>[@<instance>] [shutdown|idle|abandon|moved_out]   (default shutdown: the players are saved and kicked)
//   list                                                         (rewrites the status file and logs it)
//   shutdown                                                     (as SIGTERM: every zone saves and the host ends)
//   mem [trim]                                                   (the heap's numbers to <FIFO>.mem and the log; with
//                                                                 trim, a second line after giving free pages back: H5-9a)
enum class ControlVerb : uint8_t { Start, Stop, List, Shutdown, Mem };
struct ControlCommand {
	ControlVerb             verb = ControlVerb::List;
	ZoneSpec                zone;
	zone_thread::StopKind   stop = zone_thread::StopKind::Shutdown;
	bool                    trim = false; // mem trim
};
// Blank lines and lines starting with '#' are not commands (false, error empty)
bool ParseControlLine(std::string_view line, ControlCommand &out, std::string *error = nullptr);

// The FIFO itself (POSIX): made (mode 0600) when missing, read without blocking; the host keeps a writer of its own
// open, so a writer that comes and goes never ends the reads. The FIFO is removed at Close when Open made it.
class ControlChannel {
public:
	ControlChannel() = default;
	~ControlChannel();
	ControlChannel(const ControlChannel &)            = delete;
	ControlChannel &operator=(const ControlChannel &) = delete;

	bool Open(const std::string &path, std::string *error = nullptr);
	void Close();
	bool IsOpen() const { return m_read_fd >= 0; }
	const std::string &Path() const { return m_path; }
	// The complete lines that arrived since the last call (a partial line waits for its end)
	std::vector<std::string> ReadLines();

private:
	std::string m_path;
	std::string m_partial;
	int         m_read_fd  = -1;
	int         m_write_fd = -1;
	bool        m_made     = false;
};

// One zone the driver runs, as the host sees it
enum class ZoneState : uint8_t { Starting, Running, Stopping };
const char *ZoneStateName(ZoneState s);

struct ZoneInfo {
	ZoneSpec    spec;
	uint16_t    port  = 0;
	ZoneState   state = ZoneState::Starting;
	std::string short_name; // the started report's name ("." while asleep)
};

// A report from a zone thread, with the zone it came from
struct ZoneReport {
	ZoneSpec            spec;
	uint16_t            port = 0; // the port the host gave the zone
	zone_thread::Report report;
};

class Driver {
public:
	// The zone part, on the new zone thread: the zone, the port the host gave it, its watchdog watch (null without a
	// watchdog). Returns the zone's exit code.
	using Body     = std::function<int(const ZoneSpec &spec, uint16_t port, hs::watchdog::ZoneWatch *watch)>;
	using OnReport = std::function<void(const ZoneReport &)>;

	Driver(std::string host, PortPool ports, uint32_t max_zones, Body body,
	       hs::watchdog::Watchdog *watchdog = nullptr);
	~Driver(); // joins every zone thread still running (it does not stop them: stop them first)
	Driver(const Driver &)            = delete;
	Driver &operator=(const Driver &) = delete;

	// Starts spec on a zone thread of its own, on the lowest free port. False, with why: refused (after a shutdown),
	// already running, full (max_zones or the block), or the thread could not be made.
	bool Start(const ZoneSpec &spec, std::string *why = nullptr);
	// Asks the zone to stop (Stop{kind} at its next tick boundary). False, with why, when the host runs no such zone
	// or its inbox refused the command. Its stopped report comes through Pump; `id` gets the command's id (its done
	// report carries it).
	bool Stop(const ZoneSpec &spec, zone_thread::StopKind kind, std::string *why = nullptr, uint64_t *id = nullptr);
	// Wakes a Pump that waits (another source of work for the host thread: the world link, H5-5c). Any thread.
	void Notify() { Wake(); }

	// Waits up to `wait` for a report from any zone thread, then hands every report there is to the report hook in
	// arrival order per zone; a zone that ended (stopped, boot_failed) is joined and its port and slot are freed
	// before Pump returns. The number of reports handled.
	size_t Pump(std::chrono::milliseconds wait);

	// No more starts (the host is shutting down)
	void RefuseStarts() { m_refuse_starts = true; }
	bool RefusesStarts() const { return m_refuse_starts; }

	void SetOnReport(OnReport fn) { m_on_report = std::move(fn); }

	size_t                Count() const { return m_zones.size(); }
	std::vector<ZoneInfo> Zones() const;
	uint32_t              MaxZones() const { return m_max_zones; }
	const PortPool       &Ports() const { return m_ports; }
	const std::string    &Host() const { return m_host; }
	std::string           LauncherName() const { return "host:" + m_host; }
	// The status file's text: a header line, then one line per zone ("<zone> <instance> <port> <state> <short name>")
	std::string           StatusText() const;

	// counters since the host started
	uint64_t StartedCount() const { return m_started; }    // started reports
	uint64_t EndedCount() const { return m_ended; }        // zone threads joined
	uint64_t FailedCount() const { return m_failed; }      // boot failures and non-zero exit codes
	int      LastExitCode() const { return m_last_exit; }

	// the runner of a zone (tests and the host's own commands); null when the host runs no such zone
	zone_thread::Runner *Find(const ZoneSpec &spec);

private:
	struct Slot {
		ZoneInfo                             info;
		std::unique_ptr<zone_thread::Runner> runner;
		hs::watchdog::ZoneWatch             *watch = nullptr;
		bool                                 ended = false;
	};

	Slot *FindSlot(const ZoneSpec &spec);
	void  Reap(); // joins the ended zones and frees their ports, watches and slots
	void  Wake();

	std::string                        m_host;
	PortPool                           m_ports;
	uint32_t                           m_max_zones;
	Body                               m_body;
	hs::watchdog::Watchdog            *m_watchdog = nullptr;
	OnReport                           m_on_report;
	std::vector<std::unique_ptr<Slot>> m_zones;
	bool                               m_refuse_starts = false;
	uint64_t                           m_started       = 0;
	uint64_t                           m_ended         = 0;
	uint64_t                           m_failed        = 0;
	int                                m_last_exit     = 0;

	// the zone threads' report posts wake Pump (each runner's report inbox wake hook)
	std::mutex              m_wake_mutex;
	std::condition_variable m_wake_cv;
	uint64_t                m_wakes = 0; // under m_wake_mutex
	uint64_t                m_seen  = 0; // host thread only
};

} // namespace hs::zonehost
