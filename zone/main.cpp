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
#include "common/crash.h"
#include "zone/hs_units.h"
#include "common/database/content_reads.h"
#include "common/database/database_update.h"
#include "common/eq_packet_structs.h"
#include "common/eq_stream_ident.h"
#include "common/eqemu_logsys.h"
#include "common/events/player_event_logs.h"
#include "common/evolving_items.h"
#include "common/file.h"
#include "common/guilds.h"
#include "common/memory_mapped_file.h"
#include "common/misc.h"
#include "common/net/eqstream.h"
#include "common/opcodemgr.h"
#include "common/patches/patches.h"
#include "common/path_manager.h"
#include "common/platform/posix/include_pthreads.h"
#include "common/profanity_manager.h"
#include "common/content_build.h"
#include "common/content_registry.h"
#include "common/rulesys.h"
#include "common/skill_caps.h"
#include "common/spdat.h"
#include "common/strings.h"
#include "common/timer.h"
#include "zone/achievement_manager.h"
#include "zone/api_service.h"
#include "zone/bot_command.h"
#include "zone/command.h"
#include "zone/fellowship.h"
#include "zone/guild_mgr.h"
#include "zone/hailstone_resume_hello.h"
#include "zone/host_resume_endpoint.h"
#include "zone/hailstone_server_policy.h"
#include "zone/hailstone_session.h"
#include "zone/zone_fence.h"
#include "zone/zone_owner.h"
#include "zone/zone_move.h"
#include "zone/zone_move_host.h"
#include "zone/zone_copy.h"
#include "zone/zone_copy_host.h"
#include "zone/zone_takeover_host.h"
#include "zone/zone_state_link.h"
#include "zone/zone_leases.h"
#include "zone/live_positions.h"
#include "zone/hailstone_zone_links.h"
#include "zone/lua_parser.h"
#include "zone/masterentity.h"
#include "zone/npc_scale_manager.h"
#include "zone/queryserv.h"
#include "zone/quest_parser_collection.h"
#include "zone/questmgr.h"
#include "zone/task_manager.h"
#include "zone/titles.h"
#include "zone/worldserver.h"
#include "zone/zone_cli.h"
#include "zone/zone_config.h"
#include "zone/zone_content_registry.h"
#include "zone/quest_data.h"
#include "common/database/script_store.h"
#include "common/dbcore.h"
#include "common/hs_crash_record.h"
#include "common/hs_node_watchdog.h"
#include "common/hs_signals.h"
#include "common/hs_tick_page.h"
#include "common/hs_zone_watch.h"
#include "zone/zone_db.h"
#include "zone/zone_thread_runner.h"
#include "zone/zone_host.h"
#include "zone/host_log_level.h"
#include "zone/zone_host_cluster.h"
#include "zone/host_world_link.h"
#include "common/hs_build_id.h"
#include "common/hs_release.h"
#include "common/hs_cluster.h"
#include "common/hs_host_protocol.h"
#include "zone/bot_database.h"
#include "zone/host_shared.h"
#include "zone/hailstone_quest_npcs.h"
#include "zone/zone_event_scheduler.h"
#include "zone/zone.h"
#include "zone/zonedb.h"

#include <algorithm>
#include <chrono>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <filesystem>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <utility>
#ifndef _WINDOWS
#include <pthread.h>
#include <unistd.h>
#endif

#ifdef _CRTDBG_MAP_ALLOC
#undef new
#define new new(_NORMAL_BLOCK, __FILE__, __LINE__)
#endif

volatile bool RunLoops = true;
#ifdef __FreeBSD__
#include <pthread_np.h>
#endif

#include "zone/tick_stats.h"
#include "zone/zone_globals.h"

// the per-zone core globals (zone_globals.h, zone-hosts.md 4.1): one copy per zone thread
thread_local EntityList  entity_list;
thread_local WorldServer worldserver;
thread_local constinit uint32 numclients = 0;
thread_local constinit ZonePtr<QueryServ>             QServ;
thread_local constinit ZonePtr<NpcScaleManager>       npc_scale_manager;
thread_local constinit ZonePtr<QuestParserCollection> parse;
thread_local constinit double frame_time = 0.0;

// class V (zone-hosts.md 3.10, slice H5-3d): reloadable data each zone loads for itself, one copy per zone thread
thread_local constinit npcDecayTimes_Struct npcCorpseDecayTimes[100] = {};
thread_local TitleManager                   title_manager;

const ZoneConfig *Config; // process-wide, read-only after start; the zone's port is per zone (zone_thread.h)

void Shutdown();
void EndZoneThread(hs::zone_thread::StopKind kind);
void ZoneProcessTeardown(const std::function<void()> &close_network = {});
void UpdateWindowTitle(char *iNewTitle);
void CatchSignal(int sig_num);
void RequestZoneShutdown();

extern void MapOpcodes();

bool CheckForCompatibleQuestPlugins();
namespace {
// A SIGINT or SIGTERM asks for the shutdown; the zone thread does it at its next tick (slice ZX). The handler only
// sets this: it may run on any thread, and inside any code of the zone thread (an allocation, a tick), so the
// shutdown itself (saves, the zone's destructor, two quest reloads) must not run in it. It stays set (read, not
// consumed), so every zone thread of the process acts on it.
std::atomic<int> g_shutdown_signal{0};
static_assert(std::atomic<int>::is_always_lock_free);
// When the first such signal came (steady clock, ms; 0: none yet). A second signal at least
// kForceExitAfterMs later ends the process at once (std::_Exit, no saves): a zone whose tick is stuck (a lock wait,
// a hung save) can still be stopped without SIGKILL. A second one sooner is taken as the same request delivered
// twice (a terminal's Ctrl-C to the process group and a supervisor's TERM, say) and ignored.
std::atomic<int64_t> g_first_signal_ms{0};
static_assert(std::atomic<int64_t>::is_always_lock_free);
constexpr int64_t kForceExitAfterMs = 2000;
// #shutdown confirm: this zone only, at its next tick (a zone host's other zones run on)
thread_local constinit bool t_zone_shutdown_requested = false;
}

namespace {

// What the host part hands a zone thread (zone-hosts.md 4.4's start record). In single-zone mode it comes from the
// Standalone debug mode: zone <shortname>[:port] [label] [instance].
struct ZoneStart {
	std::string zone_name     = ".";
	uint32      instance_id   = 0;
	uint16      port          = 0;
	std::string launcher_name = "NONE";
	std::string launched_name = ".";
	int         argc          = 0;
	char        **argv        = nullptr;
	// the zone thread's watch (H5-4c): the host's watchdog made it; the zone thread binds it at start
	hs::watchdog::ZoneWatch *watch = nullptr;
	// Zone::Bootup's is_static: single-zone mode and a host's --zones and FIFO starts boot static zones as always; a
	// zone world boots on demand into a host (zone.start, H5-5c) is dynamic and ends at its empty timer
	bool is_static = true;
	// S5-17 (zone-state.md 7.1): a planned move's shadow on its target host boots frozen and takes no epoch
	bool shadow = false;
};

ZoneStart ParseZoneStart(int argc, char **argv)
{
	ZoneStart s;
	s.argc = argc;
	s.argv = argv;
	if (ZoneCLI::RanSidecarCommand(argc, argv) || argc < 2) {
		return s;
	}
	if (argc == 4) {
		s.instance_id = Strings::ToInt(argv[3]);
	}
	s.launcher_name = argc >= 3 ? argv[2] : "NONE";
	std::string z_name;
	auto zone_port = Strings::Split(argv[1], ':');
	if (!zone_port.empty()) {
		z_name = zone_port[0];
	}
	if (zone_port.size() > 1) {
		s.port = static_cast<uint16>(Strings::ToInt(zone_port[1]));
	}
	s.launched_name = z_name;
	s.zone_name     = strncmp(z_name.c_str(), "dynamic_", 8) == 0 ? "." : z_name;
	return s;
}

// The rule set named by the `RuleSet` variable (else "default") into the calling thread's rules: a zone thread's own
// copy, or on the host thread the process copy (common/zone_thread_flag.h)
void LoadRuleSet(Database &db, const char *who)
{
	std::string tmp;
	if (db.GetVariable("RuleSet", tmp)) {
		LogInfo("Loading rule set [{}] ({})", tmp.c_str(), who);
		if (!RuleManager::Instance()->LoadRules(&db, tmp.c_str(), false)) {
			LogError("Failed to load ruleset [{}], falling back to defaults", tmp.c_str());
		}
	}
	else {
		if (!RuleManager::Instance()->LoadRules(&db, "default", false)) {
			LogInfo("No rule set configured, using default rules");
		}
	}
}

int ZoneThreadMain(const ZoneStart &start);

// The host's crash record and tick page (zone-hosts.md 4.7, zone-state.md 9.1; slice H5-4c): the crash handler writes
// logs/crash/<host>-<pid>.rec; the tick page is <state>/tick/<host>-<pid>.page, mapped for the life of the process
// and removed at a clean exit (after a crash hs-node reads it, then deletes it).
hs::tickpage::Writer g_tick_page;

void OpenCrashRecordAndTickPage(uint32 slots)
{
	const std::string host = hs::crash::HostName();
	std::string       error;
	if (!hs::crash::Open(PathManager::Instance()->GetLogPath() + "/crash", host, &error)) {
		LogWarning("[host] No crash record: {}", error);
	}

	// without hs-node (no HS_NODE_STATE: a hand start) nobody reads or deletes the pages of exited
	// processes, so each start removes the pages whose process is gone
	const std::string state = hs::tickpage::StateDir();
	std::error_code   ec;
	const auto        dir = std::filesystem::path(state) / "tick";
	std::filesystem::create_directories(dir, ec);
	const char *under_node = std::getenv("HS_NODE_STATE");
	if (!under_node || !*under_node) {
		for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
			const auto name = it->path().filename().string();
			const auto dash = name.rfind('-');
			const auto dot  = name.rfind(".page");
			if (dash == std::string::npos || dot == std::string::npos || dot != name.size() - 5 || dot <= dash + 1) {
				continue;
			}
			const int pid = Strings::ToInt(name.substr(dash + 1, dot - dash - 1));
#ifndef _WINDOWS
			if (pid > 0 && pid != getpid() && kill(pid, 0) != 0 && errno == ESRCH) {
				std::error_code rm;
				std::filesystem::remove(it->path(), rm);
			}
#endif
		}
	}
	const auto path = hs::tickpage::PagePath(state, host, static_cast<uint32>(getpid()));
	// one slot per zone thread; a single-zone process has one, a host (H5-5a) its max_zones
	if (!g_tick_page.Open(path, host, slots, &error)) {
		LogWarning("[host] No tick page: {}", error);
	}
	else {
		LogInfo("[host] Crash record [{}], tick page [{}]", hs::crash::RecordPath(), path);
	}
}

// The host thread's own work between the zone thread's reports (zone-hosts.md 4.7, slice H5-4c): the shutdown
// signals (blocked in every thread, taken here), hs-node's watchdog feed (this thread is never held up by zone work),
// and the zone watchdog once a second. A zone thread that never ends is the zone watchdog's to end, not hs-node's: it
// watches each zone from its first tick end to the end of its teardown (the teardown with db_abort_s).
std::vector<hs::watchdog::Event> HostDuties(hs::watchdog::Watchdog &watchdog, uint64 &next_check_ms)
{
	if (const int sig = hs::signals::TakePending(); sig != 0) {
		LogInfo("[host] Signal [{}]: shutting down {}", sig, hs::zone_thread::HostMode() ? "every zone" : "the zone");
		CatchSignal(sig); // the same request as before H5-4c: every zone thread shuts down at its next tick
	}
	hs::node::NoteWatchdogProgress();
	const uint64 now = hs::tickpage::MonotonicMs();
	if (now < next_check_ms) {
		return {};
	}
	next_check_ms = now + 1000;
	auto events = watchdog.Check(now);
	for (const auto &e : events) {
		switch (e.kind) {
			case hs::watchdog::EventKind::Recovered:
				LogInfo("[watchdog] {}", e.Describe());
				break;
			case hs::watchdog::EventKind::Abort:
				break; // DefaultAbort logged it (and did not return)
			default:
				LogError("[watchdog] {}", e.Describe());
				break;
		}
	}
	return events;
}

// /proc/self/status's VmRSS and Threads, and smaps_rollup's private pages, for the host's metrics (H5-5c)
void ReadHostProcessStats(hs::hosts::HostMetrics &m)
{
#ifdef __linux__
	const auto field = [](const char *path, const char *key) -> uint64 {
		FILE *f = std::fopen(path, "r");
		if (!f) {
			return 0;
		}
		char         line[256];
		uint64       total = 0;
		const size_t n     = std::strlen(key);
		while (std::fgets(line, sizeof(line), f)) {
			if (std::strncmp(line, key, n) == 0) {
				total += std::strtoull(line + n, nullptr, 10);
			}
		}
		std::fclose(f);
		return total;
	};
	m.rss_kb     = field("/proc/self/status", "VmRSS:");
	m.threads    = static_cast<uint32>(field("/proc/self/status", "Threads:"));
	m.private_kb = field("/proc/self/smaps_rollup", "Private_Clean:") + field("/proc/self/smaps_rollup", "Private_Dirty:");
#elif defined(_WIN32)
	m.rss_kb = hs::zonehost::ReadHeapStats().rss_kb;
#else
	(void) m;
#endif
}

// host.log_level: a category (its name or number) to a console level for the whole process (zone-hosts.md 4.7)
bool SetHostLogLevel(const std::string &category, int level, std::string &why)
{
	int id = -1;
	if (!category.empty() && std::all_of(category.begin(), category.end(), ::isdigit)) {
		id = Strings::ToInt(category);
	}
	else {
		for (int i = Logs::None + 1; i < Logs::MaxCategoryID; ++i) {
			if (strcasecmp(Logs::LogCategoryName[i], category.c_str()) == 0) {
				id = i;
				break;
			}
		}
	}
	if (id <= Logs::None || id >= Logs::MaxCategoryID) {
		why = "no log category [" + category + "]";
		return false;
	}
	auto &settings               = EQEmuLogSys::Instance()->log_settings[id];
	hs::zonehost::SetConsoleLevel(settings, static_cast<uint8>(level));
	LogInfo("[host] Log category [{}] console level [{}] (host.log_level)", Logs::LogCategoryName[id], level);
	return true;
}

// The host's log line for a zone thread's report (single-zone mode logs the same reports in main)
void LogZoneReport(const hs::zonehost::ZoneReport &z)
{
	using hs::zone_thread::ReportKind;
	const auto &r    = z.report;
	const auto  name = z.spec.Text();
	switch (r.kind) {
		case ReportKind::Started:
			LogInfo("[host] Zone [{}] started on port [{}] ({})", name, r.port, r.text);
			break;
		case ReportKind::BootFailed:
			LogError("[host] Zone [{}] did not start (exit code [{}]): {}", name, r.code, r.text);
			break;
		case ReportKind::Stopped:
			LogInfo(
				"[host] Zone [{}] ended (exit code [{}], stop [{}], port [{}] free){}", name, r.code,
				hs::zone_thread::StopKindName(r.stop), z.port, r.text.empty() ? "" : ": " + r.text
			);
			break;
		case ReportKind::ExecDone:
			LogDebug("[host] Zone [{}] exec [{}] done, code [{}]", name, r.id, r.code);
			break;
		case ReportKind::Done:
			LogInfo("[host] Zone [{}] command [{}] done, code [{}]: {}", name, r.id, r.code, r.text);
			break;
		case ReportKind::Held:
			LogInfo("[host] Zone [{}] held at epoch [{}] ({}): it never resumes by itself", name, r.epoch, r.text);
			break;
		case ReportKind::Resumed:
			LogInfo("[host] Zone [{}] resumed ({}) after [{}] ms frozen", name, r.text, r.code);
			break;
		case ReportKind::PauseWait:
			LogWarning("[host] Zone [{}] pause: {}", name, r.text);
			break;
	}
}

// <control>.status: the driver's status, replaced whole (a reader never sees half of it)
void WriteHostStatus(const hs::zonehost::ControlChannel &control, const hs::zonehost::Driver &driver)
{
	if (!control.IsOpen()) {
		return;
	}
	const std::string path = control.Path() + ".status";
	const std::string tmp  = path + ".tmp";
	std::error_code   ec;
	if (FILE *f = std::fopen(tmp.c_str(), "w")) {
		const std::string text = driver.StatusText();
		std::fwrite(text.data(), 1, text.size(), f);
		std::fclose(f);
		std::filesystem::rename(tmp, path, ec);
	}
}

// <control>.mem: the heap's numbers (H5-9a), before and after a trim when asked, replaced whole; also logged. A leak
// shows as in_use growing with each zone stop and start; free memory the allocator keeps as free (and rss) growing.
void WriteHostMem(const hs::zonehost::ControlChannel &control, bool trim)
{
	std::string text = "before " + hs::zonehost::HeapStatsLine(hs::zonehost::ReadHeapStats()) + "\n";
	if (trim) {
		const bool trimmed = hs::zonehost::TrimHeap();
		text += std::string(trimmed ? "trimmed " : "untrimmed ") + hs::zonehost::HeapStatsLine(hs::zonehost::ReadHeapStats()) + "\n";
	}
	for (const auto &l : Strings::Split(text, '\n')) {
		if (!l.empty()) {
			LogInfo("[host] Memory: {}", l);
		}
	}
	if (!control.IsOpen()) {
		return;
	}
	const std::string path = control.Path() + ".mem";
	const std::string tmp  = path + ".tmp";
	std::error_code   ec;
	if (FILE *f = std::fopen(tmp.c_str(), "w")) {
		std::fwrite(text.data(), 1, text.size(), f);
		std::fclose(f);
		std::filesystem::rename(tmp, path, ec);
	}
}

// The zone host (zone-hosts.md 4.2-4.4, slice H5-5a): the host thread starts the zones of --zones, each on a zone thread
// of its own with a port from the block, then serves: its duties (signals, hs-node's feed, the watchdog), the zone
// threads' reports, and the control FIFO's commands (the local driver until world's host list, H5-5c). A shutdown
// signal (or `shutdown` on the FIFO) ends every zone (each saves its players, as a single zone does); the host ends
// when the last zone thread has ended. Without a control FIFO it also ends when no zone is left to run.
int RunHost(
	const hs::zonehost::Options &options, const hs::zonehost::Settings &settings, hs::watchdog::Watchdog &watchdog,
	char **argv
)
{
	using namespace hs::zonehost;
	const std::string launcher = "host:" + options.host;
	Driver            driver(
		options.host, PortPool(options.port_low, options.port_high), settings.max_zones,
		[&launcher, argv](const ZoneSpec &spec, uint16_t port, hs::watchdog::ZoneWatch *watch) {
			ZoneStart z;
			z.zone_name     = spec.name;
			z.instance_id   = spec.instance;
			z.port          = port;
			z.launcher_name = launcher;
			z.launched_name = spec.name;
			z.is_static     = spec.is_static;
			z.shadow        = spec.shadow;
			z.argc          = 1; // no console command on a host's zone thread
			z.argv          = argv;
			z.watch         = watch;
			return ZoneThreadMain(z);
		},
		&watchdog
	);

	// world's ZoneHost link (zone-hosts.md 6.1, H5-5c): world boots zones into this host, stops them, drains it and
	// shuts it down; the host reports its zones and metrics. The ops live on the host thread (ClusterOps), the socket
	// on the link's own thread.
	HostLink                     link;
	HostLink                     control_link; // hs-control's ZoneHost link on its port 3011 (zone-hosts.md 6.1, H5-6)
	hs::zonehost::ClusterIdentity identity;
	identity.host           = options.host;
	identity.machine        = settings.machine;
	identity.build          = hs::BuildId();
	if (const auto &release = hs::release::ThisRelease()) {
		identity.release = release->filename().string(); // H5-8: releases/<release>/bin/zonehost
	}
	identity.pid            = static_cast<uint32>(getpid());
	identity.address        = settings.address.empty() ? Config->WorldAddress : settings.address;
	identity.local_address  = settings.local_address.empty() ? Config->LocalAddress : settings.local_address;
	identity.max_busy_zones = settings.max_busy_zones;
	identity.isolation        = settings.isolation;        // H5-7: said in hello
	identity.drain_deadline_s = settings.drain_deadline_s; // H5-7: a host.drain without a deadline
	if (const char *v = std::getenv("HS_NODE_ID")) {
		identity.node = v; // hs-node's names: hs-control tells that node the host said hello (proc.ready)
	}
	if (const char *v = std::getenv("HS_NODE_NAME")) {
		identity.process = v;
	}
	ClusterOps ops(
		driver, identity,
		[&link](const nlohmann::json &body, uint32_t request_id, hs::hosts::Status status) {
			link.Send(body, request_id, static_cast<uint16>(status));
		},
		hs::cluster::ProcessEpochRecord()
	);
	ops.SetControlSend([&control_link](const nlohmann::json &body, uint32_t request_id, hs::hosts::Status status) {
		// on THSC a message without a request id is an event: an answer to a request that wanted none is not sent
		const auto op = body.value("op", std::string());
		if (request_id == 0 && op != hs::hosts::op::kHello && op != hs::hosts::op::kMetrics &&
		    op != "host.beat" && !hs::hosts::IsZoneEvent(op)) {
			return;
		}
		control_link.Send(body, request_id, static_cast<uint16>(status));
	});
	ops.SetLog([](bool warning, const std::string &line) {
		if (warning) {
			LogWarning("[host] {}", line);
		}
		else {
			LogInfo("[host] {}", line);
		}
	});
	ops.SetLogLevel(&SetHostLogLevel);
	ops.SetStats(&ReadHostProcessStats);
	// H5-7: a drain's warnings reach each zone's players from its own thread (an Exec at its tick boundary)
	ops.SetWarn([&driver](const ZoneSpec &spec, const std::string &text) {
		auto *runner = driver.Find(spec);
		if (!runner) {
			return;
		}
		hs::zone_thread::Command c;
		c.kind = hs::zone_thread::CommandKind::Exec;
		c.fn   = [text]() -> std::string {
			entity_list.Message(0, Chat::Yellow, "%s", text.c_str());
			return "";
		};
		if (runner->Send(std::move(c)) == 0) {
			LogWarning("[host] Drain warning not sent to zone [{}]: its inbox refused it", spec.Text());
		}
	});
	ops.SetLivePositions([](bool include_combat, bool include_health, std::optional<uint32_t> since) {
		return hs::live_positions::Capture(include_combat, include_health, since);
	});
	ops.SetLiveMapGeometry([](uint32_t first_triangle, uint32_t triangle_count) {
		return hs::live_positions::CaptureMapGeometry(first_triangle, triangle_count);
	});
	ops.SetLiveMapPick([](const glm::vec3 &from, const glm::vec3 &to) {
		return hs::live_positions::PickMapPoint(from, to);
	});
	ops.SetLiveInspect([](uint32_t id, uint8_t kind, uint32_t token, const std::string &name) {
		return hs::live_positions::Inspect(id, kind, token, name);
	});
	ops.SetLiveAction([](uint32_t id, uint8_t kind, uint32_t token, const std::string &name, const std::string &action, const glm::vec3 &position) {
		return hs::live_positions::Act(id, kind, token, name, action, position);
	});
	ops.SetLiveLootEdit([](uint32_t id, uint8_t kind, uint32_t token, const std::string &name, const std::string &edit_json) {
		return hs::live_positions::EditLoot(id, kind, token, name, edit_json);
	});
	ops.SetZoneOccupied([]() { return !entity_list.GetClientList().empty(); });
	ops.SetZoneRetentionKeep([](uint32_t duration_ms) { return zone && zone->KeepActiveForControl(duration_ms); });
	ops.SetZoneRetentionRemaining([]() { return zone ? zone->ControlRetentionRemainingMs() : 0; });
	ops.SetShutdown([&driver](hs::zone_thread::StopKind kind) {
		if (kind == hs::zone_thread::StopKind::Shutdown) {
			CatchSignal(SIGTERM); // the signal's path: every zone saves and ends, held zones settle as for a signal
			return;
		}
		driver.RefuseStarts();
		for (const auto &z : driver.Zones()) {
			std::string why;
			if (!driver.Stop(z.spec, kind, &why)) {
				LogWarning("[host] Host shutdown: zone [{}] not stopped: {}", z.spec.Text(), why);
			}
		}
	});
	// planned moves (zone-state.md 7, S5-17): the state link on the TCP port numbered like the resume port, and the
	// host thread's coordinator
	ZoneStateLink state_link;
	{
		ZoneStateLink::Settings ss;
		ss.listen_port = driver.Ports().ResumePort();
		ss.credentials = Config->SharedKey;
		std::string error;
		if (!state_link.Start(ss, [&driver] { driver.Notify(); }, &error)) {
			LogError("[host] No state link: {} (this host takes part in no zone move)", error);
		}
	}
	MoveHost mover(driver, state_link, options.host);
	// continuous copies (zone-state.md 8, S5-19): this host's zones to their backups, and other hosts' zones kept here
	CopyHost copier(driver, state_link, options.host);
	ops.SetExtraMetrics([&copier](nlohmann::json &metrics) { metrics["copies"] = copier.Metrics(); });
	// copy.stale / copy.fresh (zone-state.md 9.3): hs-control's alert that a zone has no live backup copy
	copier.SetEvents([&control_link](const nlohmann::json &body) { control_link.Send(body); });
	// crash takeovers (zone-state.md 9.4-9.6, S5-20): hs-control asks this host (the backup) to run a zone from its copy
	TakeoverHost taker(driver, copier, options.host);
	taker.on_start = mover.on_start = [&ops](const ZoneSpec &spec, uint32_t id) { ops.RememberZone(spec, id); };
	driver.SetOnReport([&ops, &mover, &copier, &taker](const ZoneReport &r) {
		LogZoneReport(r);
		ops.OnReport(r);
		mover.OnReport(r);
		copier.OnReport(r);
		taker.OnReport(r);
	});
	if (options.world_link) {
		HostWorldLink::Settings ls;
		ls.address     = Config->WorldIP;
		ls.port        = Config->WorldTCPPort;
		ls.credentials = Config->SharedKey;
		std::string error;
		if (!link.Start(ls, [&driver] { driver.Notify(); }, &error)) {
			LogError("[host] No world link: {} (only --zones and the control FIFO start zones)", error);
		}
	}
	else {
		LogInfo("[host] No world link (--no-world): only --zones and the control FIFO start zones");
	}
	bool control_link_up   = false; // started (it reconnects by itself)
	bool control_link_seen = false; // hs-control answered on it once: only then does it keep a --no-world host up
	if (options.control_link && !settings.control.empty()) {
		HostLink::Settings cs;
		std::string        error;
		if (hs::zonehost::ParseControlAddress(settings.control, cs.address, cs.port, &error)) {
			cs.credentials = Config->SharedKey;
			cs.carrier     = HostLink::Carrier::Control;
			cs.thread_name = "h:control";
			cs.peer        = "hs-control";
			if (control_link.Start(cs, [&driver] { driver.Notify(); }, &error)) {
				control_link_up = true;
			}
			else {
				LogError("[host] No hs-control link: {}", error);
			}
		}
		else {
			LogError("[host] No hs-control link: zone_host.defaults.control: {}", error);
		}
	}
	else {
		LogInfo("[host] No hs-control link ({})", options.control_link ? "zone_host.defaults.control is empty" : "--no-control-link");
	}

	LogInfo(
		"[host] Zone host [{}] (launcher [{}]): ports [{}-{}], resume port [{}], [{}] zone ports, max_zones [{}], "
		"max_pause_ms [{}]{}{}{}", options.host, launcher, options.port_low, options.port_high,
		driver.Ports().ResumePort(), driver.Ports().ZonePorts(), settings.max_zones, settings.max_pause_ms,
		settings.address.empty() ? "" : fmt::format(", address [{}]", settings.address),
		settings.machine.empty() ? "" : fmt::format(", machine [{}]", settings.machine),
		settings.isolation ? ", an isolation host" : ""
	);

	// the host resume endpoint on the block's first port, before any zone (zone-hosts.md 4.11, H5-5d)
	HostResumeEndpoint resume_endpoint;
	{
		std::string error;
		if (!resume_endpoint.Start(HostResumeEndpoint::FromRules(driver.Ports().ResumePort()), &error)) {
			LogError("[host] No resume endpoint on port [{}]: {}", driver.Ports().ResumePort(), error);
		}
	}

	ControlChannel control;
	if (!options.control.empty()) {
		std::string error;
		if (control.Open(options.control, &error)) {
			LogInfo("[host] Control FIFO [{}] (status in [{}.status])", options.control, options.control);
		}
		else {
			LogError("[host] No control FIFO: {}", error);
		}
	}

	for (const auto &spec : options.zones) {
		std::string why;
		if (driver.Start(spec, &why)) {
			LogInfo("[host] Starting zone [{}]", spec.Text());
		}
		else {
			LogError("[host] Zone [{}] not started: {}", spec.Text(), why);
		}
	}
	WriteHostStatus(control, driver);

	uint64 next_check_ms = 0;
	for (;;) {
		for (const auto &e : HostDuties(watchdog, next_check_ms)) {
			ops.OnWatchdog(e);
		}
		for (const auto peer : {hs::zonehost::Peer::World, hs::zonehost::Peer::Control}) {
			auto &l = peer == hs::zonehost::Peer::World ? link : control_link;
			for (auto &m : l.Take()) {
				switch (m.kind) {
					case HostLink::Message::Kind::Connected:
						if (peer == hs::zonehost::Peer::Control) {
							control_link_seen = true;
						}
						ops.Connected(peer);
						break;
					case HostLink::Message::Kind::Disconnected:
						ops.Disconnected(peer);
						break;
					case HostLink::Message::Kind::Body:
						if (m.op == hs::zone_move::op::kZoneMove && peer == hs::zonehost::Peer::Control) {
							// S5-17: hs-control asks this host to move one of its zones; answered when it ends
							const uint32 request_id = m.request_id;
							mover.OnRequest(m.body, [&control_link, request_id](const nlohmann::json &body, hs::hosts::Status status) {
								control_link.Send(body, request_id, static_cast<uint16>(status));
							});
							break;
						}
						if (m.op == hs::zone_takeover::op::kZoneTakeover && peer == hs::zonehost::Peer::Control) {
							// S5-20: hs-control asks this host (the zone's backup) to take the zone over; answered when
							// it runs here or the takeover failed
							const uint32 request_id = m.request_id;
							taker.OnRequest(m.body, [&control_link, request_id](const nlohmann::json &body, hs::hosts::Status status) {
								control_link.Send(body, request_id, static_cast<uint16>(status));
							});
							break;
						}
						if (m.op == hs::zone_copy::op::kZoneBackup && peer == hs::zonehost::Peer::Control) {
							// S5-19: hs-control names (or clears) the backup of one of this host's zones
							std::string why;
							const bool  ok = copier.OnAssignment(m.body, why);
							if (!ok) {
								LogWarning("[copy] zone.backup refused: {}", why);
							}
							if (m.request_id) {
								control_link.Send(ok ? nlohmann::json{{"op", hs::zone_copy::op::kZoneBackup}, {"ok", true}}
								                     : nlohmann::json{{"op", hs::zone_copy::op::kZoneBackup}, {"ok", false},
								                                      {"reason", why}},
									m.request_id, static_cast<uint16>(ok ? hs::hosts::Status::Ok : hs::hosts::Status::Refused));
							}
							break;
						}
						ops.OnMessage(m.op, m.body, m.request_id, hs::tickpage::MonotonicMs(), peer);
						break;
				}
				WriteHostStatus(control, driver);
			}
		}
		ops.Tick(hs::tickpage::MonotonicMs());
		for (const auto &m : state_link.Take()) {
			if (m.kind != ZoneStateLink::Message::Kind::Frame) {
				mover.OnLink(m); // a connection's up and down: both may use it
				copier.OnLink(m);
			}
			else if (CopyHost::IsCopyFrame(m.bytes)) {
				copier.OnLink(m);
			}
			else {
				mover.OnLink(m);
			}
		}
		mover.Pump(hs::tickpage::MonotonicMs());
		copier.Pump(hs::tickpage::MonotonicMs());
		taker.Pump(hs::tickpage::MonotonicMs());
		if (g_shutdown_signal.load() != 0 && !driver.RefusesStarts()) {
			driver.RefuseStarts(); // every zone thread ends at its next tick; no new one starts
			LogInfo("[host] Shutting down: [{}] zones end", driver.Count());
			WriteHostStatus(control, driver);
		}

		for (const auto &line : control.ReadLines()) {
			ControlCommand c;
			std::string    error;
			if (!ParseControlLine(line, c, &error)) {
				if (!error.empty()) {
					LogWarning("[host] Control [{}]: {}", line, error);
				}
				continue;
			}
			std::string why;
			switch (c.verb) {
				case ControlVerb::Start:
					if (driver.Start(c.zone, &why)) {
						LogInfo("[host] Control: starting zone [{}]", c.zone.Text());
					}
					else {
						LogWarning("[host] Control: zone [{}] not started: {}", c.zone.Text(), why);
					}
					break;
				case ControlVerb::Stop:
					if (driver.Stop(c.zone, c.stop, &why)) {
						LogInfo(
							"[host] Control: stopping zone [{}] ({})", c.zone.Text(), hs::zone_thread::StopKindName(c.stop)
						);
					}
					else {
						LogWarning("[host] Control: zone [{}] not stopped: {}", c.zone.Text(), why);
					}
					break;
				case ControlVerb::List:
					for (const auto &l : Strings::Split(driver.StatusText(), '\n')) {
						if (!l.empty()) {
							LogInfo("[host] Status: {}", l);
						}
					}
					break;
				case ControlVerb::Shutdown:
					LogInfo("[host] Control: shutdown");
					CatchSignal(SIGTERM); // as the signal: every zone saves and ends
					break;
				case ControlVerb::Mem:
					hs::zonehost::PrintHeapProfile();
					WriteHostMem(control, c.trim);
					break;
			}
			WriteHostStatus(control, driver);
		}

		if (driver.Pump(std::chrono::milliseconds(250)) > 0) {
			WriteHostStatus(control, driver);
		}

		if (driver.Count() == 0) {
			if (driver.RefusesStarts()) {
				break; // shut down: the last zone thread has ended
			}
			if (!control.IsOpen() && !options.world_link && !(control_link_up && control_link_seen)) {
				LogInfo("[host] No zone left to run, no control FIFO, no world link and no hs-control that connected: the host ends");
				break;
			}
		}
	}
	state_link.Stop();      // after the last zone thread: no move is left
	resume_endpoint.Stop(); // after the last zone thread: no relay is left on it
	link.Stop();            // the last zone.stopped reports and the shutdown's answer went before it
	control_link.Stop();
	LogInfo(
		"[host] Zone host [{}] ends: [{}] zone starts, [{}] zone threads ended, [{}] failed", options.host,
		driver.StartedCount(), driver.EndedCount(), driver.FailedCount()
	);
	// a host that was shut down ends cleanly whatever its zones did; one that ran out of zones says whether they failed
	return driver.RefusesStarts() || driver.FailedCount() == 0 ? 0 : 1;
}

} // namespace

// The zone program's main(), split into the host part and the zone part (zone-hosts.md 4.2, slice H5-4a). The main
// thread is the host thread: it sets up what serves every zone of the process (the config, the host's connections and
// rules, the log system, player event settings, the migration check, signals, the quest script store, the content
// registry, the profanity list, the bots' casting chances), then starts the zone on a zone thread of its own
// (ZoneThreadMain, through hs::zone_thread::Runner) and waits for it to end. Single-zone mode: one zone thread, no
// host link; for debugging a named zone only.
int main(int argc, char **argv)
{
	// before any thread exists (zone-hosts.md 3.8, 4.2; slice H5-4c): every thread inherits a mask that blocks the
	// shutdown signals, and this (the host) thread takes them itself in its loop (HostDuties)
	hs::signals::BlockShutdownSignals();
	hs::crash::SetThreadKind(hs::crash::ThreadKind::Host);

	// Connector/C for the process, before any zone thread exists (zone-hosts.md 4.6)
	hs::db::LibraryInit();

	RegisterExecutablePlatform(ExePlatformZone);
	EQEmuLogSys::Instance()->LoadLogSettingsDefaults();

	set_exception_handler();

	// host mode (zone-hosts.md 4.2, 7.2; slice H5-5a): `zonehost --host NAME --ports LOW-HIGH [--zones ...]` (or
	// `zone --host ...`) runs several zones, each on a zone thread of its own. Its arguments are not console commands.
	const bool            host_cli = hs::zonehost::IsHostCommandLine(argc, argv);
	hs::zonehost::Options host_options;
	if (host_cli) {
		std::string error;
		if (!hs::zonehost::ParseOptions(argc, argv, host_options, &error)) {
			std::fprintf(stderr, "zonehost: %s\n%s", error.c_str(), hs::zonehost::Usage().c_str());
			return 2;
		}
		// before any zone thread: a zone thread always ends after Zone::Shutdown (it never sleeps holding a port and a
		// slot), and host-wide settings are the host's (set_logging_level is refused by a zone's API)
		hs::zone_thread::SetHostMode(true);
#ifndef _WIN32
		// the crash record's and tick page's host name: hs-node names its children (HS_NODE_NAME); a host started by
		// hand is zonehost-<NAME> (zone-hosts.md 7.3)
		setenv("HS_NODE_NAME", ("zonehost-" + host_options.host).c_str(), 0);
#endif
	}

	// silence logging if we ran a command
	if (!host_cli && (ZoneCLI::RanConsoleCommand(argc, argv) || ZoneCLI::RanTestCommand(argc, argv))) {
		EQEmuLogSys::Instance()->SilenceConsoleLogging();
	}

	PathManager::Instance()->Init();

#ifdef USE_MAP_MMFS
	if (argc == 3 && strcasecmp(argv[1], "convert_map") == 0) {
		if (!ZoneConfig::LoadConfig())
			return 1;
		Config = ZoneConfig::get();

		std::string mapfile = argv[2];
		std::transform(mapfile.begin(), mapfile.end(), mapfile.begin(), ::tolower);
		std::string filename = Config->MapDir;
		filename += mapfile;

		auto m = new Map();
		auto success = m->Load(filename, true);
		delete m;
		std::cout << mapfile.c_str() << " conversion " << (success ? "succeeded" : "failed") << std::endl;

		return 0;
	}
#endif /*USE_MAP_MMFS*/

	LogInfo("Loading server configuration");
	if (!ZoneConfig::LoadConfig()) {
		LogError("Loading server configuration failed");
		return 1;
	}
	Config = ZoneConfig::get();

	const ZoneStart start = host_cli ? ZoneStart{} : ParseZoneStart(argc, argv);

	// zone_host.defaults and zone_host.hosts.<NAME> (zone-hosts.md 7.3): max_zones, max_pause_ms (H5-4b's pause
	// without a deadline, also in single-zone mode), the address the host's zones give world
	std::vector<std::string>     host_setting_problems;
	const hs::zonehost::Settings host_settings = hs::zonehost::ParseSettings(
		Config->HailstormZoneHostDefaults, Config->HailstormZoneHosts, host_options.SettingsKey(), &host_setting_problems
	);
	hs::zone_thread::SetDefaultMaxPauseMs(host_settings.max_pause_ms);
	if (host_cli) {
		hs::zonehost::SetAdvertisedAddress(host_settings.address, host_settings.local_address);
		if (!host_options.like.empty()) {
			LogInfo("[host] Host [{}] takes the settings of zone_host.hosts.{} (--like)", host_options.host, host_options.like);
		}
	}

	// the host part's connections (host services, shared by every zone of the process, zone-hosts.md 4.6); each zone
	// thread connects its own `database` and `content_db`
	LogInfo("Connecting to MySQL");
	if (!hs::zone_db::ConnectHost(*Config)) {
		LogError("Cannot continue without the host's database connection");
		return 1;
	}

	// the host's rules: the process copy, read by the host part (the migration check, the content build, the player
	// event settings) and by threads that are not zone threads; each zone thread loads its own (H5-3b)
	LoadRuleSet(hs::zone_db::Host(), "host");
	EQ::InitializeDynamicLookups(); // process-wide inventory tables, from the rules

	// host wirings (H5-3c): log settings, player event settings and the migration check use the host's connection
	EQEmuLogSys::Instance()->SetDatabase(&hs::zone_db::Host())
		->SetLogPath(PathManager::Instance()->GetLogPath())
		->LoadLogDatabaseSettings(ZoneCLI::RanTestCommand(argc, argv))
		->SetGMSayHandler(&Zone::GMSayHookCallBackProcess) // a zone thread's lines only (the hook checks)
		->StartFileLogs();

	if (ZoneCLI::RanTestCommand(argc, argv)) {
		EQEmuLogSys::Instance()->SilenceConsoleLogging();
	}

	PlayerEventLogs::Instance()->SetDatabase(&hs::zone_db::Host())->Init();

	OpenCrashRecordAndTickPage(host_cli ? host_settings.max_zones : 1); // H5-4c; a slot per zone of a host (H5-5a)
	for (const auto &p : host_setting_problems) {
		LogWarning("[host] {}", p);
	}

	// hailstorm (docs/server/hot-patch-ops.md 5.2, slice D5-3a): always on, not gated by auto_database_updates any
	// more. Behind means an expand entry this build needs is not applied (or the upstream or bots version is low);
	// data and contract entries never stop a zone. It logs each missing entry.
	if (DatabaseUpdate::RefuseWhenBehind(hs::zone_db::Host(), "zone")) {
		LogWarning("Database is not up to date: shutting down in 5 seconds");
		std::this_thread::sleep_for(std::chrono::milliseconds(5000));
		LogInfo("Exiting due to pending database updates");
		std::exit(1);
	}

#ifdef _EQDEBUG
	_CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_LEAK_CHECK_DF);
#endif

	LogInfo("CURRENT_VERSION [{}]", CURRENT_VERSION);

	/*
	* Setup nice signal handlers (before the zone thread exists; the handler only sets a flag every zone thread reads).
	* On Linux every thread blocks SIGINT and SIGTERM since H5-4c and the host thread takes them (HostDuties), so the
	* handlers run only where nothing blocks them (Windows).
	*/
	if (signal(SIGINT, CatchSignal) == SIG_ERR) {
		LogError("Could not set signal handler");
		return 1;
	}
	if (signal(SIGTERM, CatchSignal) == SIG_ERR) {
		LogError("Could not set signal handler");
		return 1;
	}
#ifndef WIN32
	if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) {
		LogError("Could not set signal handler");
		return 1;
	}
#endif

	// the quest script store: one snapshot on the host's content connection, which every zone thread's parser reads
	// (3.10, H5-3c/H5-3d); before the plugin check reads it
	hs::host_shared::QuestStore();

	if (!CheckForCompatibleQuestPlugins()) {
		LogError("Incompatible quest plugins detected, please update your plugins to the latest version");
		return 1;
	}

	// Items and spells: the content registry's current version, which world builds at its boot
	// (docs/server/content-registry.md, section 7.4). Waits for world if it is still building. The host opens it
	// (the mappings are shared); each zone thread then takes its own pin (zone-hosts.md 4.8).
	{
		// this build's own "current" and only segments of its own layout (docs/server/hot-patch-ops.md 4.5, slice
		// D5-2b): two releases with different content layouts run side by side, each on the segments it reads
		std::string  layout_note;
		const uint64 layout = hs::content::ContentLayoutHash(&layout_note);
		if (!layout_note.empty()) {
			LogWarning("Content registry: {}", layout_note);
		}
		const uint64 own = hs::content::BuildHash(hs::content::ItemBuildRulesFromServer(&hs::zone_db::Host()));
		hs::content::Registry::Instance().SetBuild(own, [](uint64 b) { return hs::content::LayoutReads(b); });
		LogInfo(
			"Content registry: this zone is build [{}] (content layout [{}])", hs::content::Hex16(own),
			hs::content::Hex16(layout)
		);
		std::string error;
		if (!hs::content::Registry::Instance().OpenCurrent(std::chrono::seconds(120), error)) {
			LogError("Loading items and spells failed: {}", error);
			return 1;
		}
		const auto& v = hs::content::Now();
		LogInfo(
			"Content registry: set [{}] version [{}] build [{}], [{}] spell ids, items up to id [{}]",
			hs::content::Hex16(v.SetId()),
			v.Number(),
			hs::content::Hex16(v.BuildHash()),
			Strings::Commify(v.SpellCount()),
			Strings::Commify(v.ItemMaxId())
		);
		// the host thread keeps no pin of its own (zone-hosts.md 4.8: each zone thread holds its own): OpenCurrent's swap
		// made this version the registry's latest, which the zone thread's Current() returns until it takes its pin, and
		// which the host thread's Now() falls back to (g_now, the newest swap of any thread). Holding the boot version
		// here for the life of the process would keep it mapped and cached past every hot patch.
		hs::content::Registry::Instance().ForgetThread();
	}

	if (!hs::host_shared::ProfanityList()) { // host-shared list (3.10), host wiring
		LogError("Loading profanity list failed!");
	}

	// the bots' spell casting chances: loaded once, never reloaded (class R, H5-3d), on the host's connection
	if (RuleB(Bots, Enabled) && hs::zone_db::Host().DoesTableExist("bot_command_settings")) {
		LogInfo("Loading bot spell casting chances");
		if (!BotDatabase::LoadBotSpellCastingChances(hs::zone_db::Host())) {
			LogError("Bot spell casting chances loading failed");
		}
	}

	// DBT (zone-state.md 16.17): the host's own loads are done; at Hailstorm:UnitMode 2 or more its sessions take the
	// strict timeouts, since zone threads use them (keepalives, log and player event writes)
	if (hs::zone_db::ApplyHostOptions(RuleI(Hailstorm, UnitMode))) {
		LogInfo("[units] Host connections: strict DB timeouts (Hailstorm:UnitMode [{}]): connect [{}] s, read and "
		        "write [{}] s, down hold [{}] ms", RuleI(Hailstorm, UnitMode), DBcoreOptions::kStrictConnectS,
		        DBcoreOptions::kStrictReadS, DBcoreOptions::kStrictDownHoldMs);
	}

	// the zone, on its own thread (zone-hosts.md 4.4): the host waits for its reports until it ends
	// the zone watchdog (zone-hosts.md 4.7, owner answer 4.3; slice H5-4c): zone_host.defaults in hailstorm.json
	std::vector<std::string> watchdog_problems;
	hs::watchdog::Watchdog   watchdog(
		hs::watchdog::ParseSettings(Config->HailstormZoneHostDefaults, &watchdog_problems), &g_tick_page,
		&hs::watchdog::Watchdog::DefaultAbort
	);
	for (const auto &p : watchdog_problems) {
		LogWarning("[watchdog] {}", p);
	}
	hs::watchdog::SetProcessWatchdog(&watchdog);
	LogInfo(
		"[watchdog] A zone that ends no tick is reported at [{}] s and aborts the host at [{}] s ([{}] s in a DB call)",
		watchdog.GetSettings().alert_s, watchdog.GetSettings().abort_s, watchdog.GetSettings().db_abort_s
	);

	int exit_code = 0;
	if (host_cli) {
		exit_code = RunHost(host_options, host_settings, watchdog, argv);
	}
	else {
		ZoneStart zone_start = start;
		zone_start.watch     = watchdog.Add();
		hs::zone_thread::Runner runner(start.zone_name);
		std::string             error;
		if (!runner.Start([&zone_start] { return ZoneThreadMain(zone_start); }, &error)) {
			LogError("[host] Could not start the zone thread: {}", error);
			return 1;
		}
		uint64 next_check_ms = 0;
		for (bool ended = false; !ended;) {
			HostDuties(watchdog, next_check_ms);
			hs::zone_thread::Report r;
			if (!runner.Reports().WaitPop(r, std::chrono::milliseconds(250))) {
				continue;
			}
			switch (r.kind) {
				case hs::zone_thread::ReportKind::Started:
					LogInfo("[host] Zone thread started: [{}] port [{}]", r.text, r.port);
					break;
				case hs::zone_thread::ReportKind::BootFailed:
					LogError("[host] The zone thread did not start: {}", r.text);
					ended = true;
					break;
				case hs::zone_thread::ReportKind::Stopped:
					LogInfo(
						"[host] Zone thread ended (exit code [{}], stop [{}], port [{}]){}", r.code,
						hs::zone_thread::StopKindName(r.stop), r.port, r.text.empty() ? "" : ": " + r.text
					);
					ended = true;
					break;
				case hs::zone_thread::ReportKind::ExecDone:
					LogDebug("[host] Exec [{}] done, code [{}]", r.id, r.code);
					break;
				case hs::zone_thread::ReportKind::Done:
					LogInfo("[host] Command [{}] done, code [{}]: {}", r.id, r.code, r.text);
					break;
				case hs::zone_thread::ReportKind::Held:
					LogInfo("[host] Zone held at epoch [{}] ({}): it never resumes by itself", r.epoch, r.text);
					break;
				case hs::zone_thread::ReportKind::Resumed:
					LogInfo("[host] Zone resumed ({}) after [{}] ms frozen", r.text, r.code);
					break;
				case hs::zone_thread::ReportKind::PauseWait:
					LogWarning("[host] Zone pause: {}", r.text);
					break;
			}
		}
		exit_code = runner.Join();
		watchdog.Remove(zone_start.watch);
	}
	hs::watchdog::SetProcessWatchdog(nullptr);
	// the process's character lease worker (one per holder, shared by its zones): after every zone thread ended, it runs
	// what they posted (their clients' releases) and removes the holder row (W5-4a; each zone only left it, H5-5a)
	ZoneLeases::Stop();
	g_tick_page.Close(true); // a clean end: no page left for anyone to read

	// the host's teardown, after every zone thread has ended: Config is read by every zone thread until then
	safe_delete(Config);
	LogInfo("[host] Shutdown complete");
	EQEmuLogSys::Instance()->CloseFileLogs();
	return exit_code;
}

namespace {

// The zone part of main() (zone-hosts.md 4.2), on the zone's own thread: its connections and rules, its per-zone data,
// its parser, its world link, the zone and its loop, then the per-zone teardown. Returns the zone's exit code.
int ZoneThreadMain(const ZoneStart &start)
{
	// this thread owns the zone (zone-hosts.md 4.1): marked before it reads any shared table or any packet, so a
	// host-shared rewrite that needs to be the sole zone thread (hs::zone_thread::RunAsSoleZoneThread, H5-3d) counts it
	hs::zone_thread::Mark();
	// the crash record's thread kind, the watchdog's watch (H5-4c); SIGABRT from outside goes to the host thread
	hs::signals::BlockAbortHere();
	hs::crash::SetThreadKind(hs::crash::ThreadKind::Zone);
	hs::watchdog::Bind(start.watch);
	// Connector/C for this thread, whose `database` and `content_db` are made now so they outlive every other per-zone
	// object the thread makes (zone-hosts.md 4.6, slice H5-3c)
	hs::zone_db::ThreadStart();

	const int  argc = start.argc;
	char     **argv = start.argv;

	// a start that ends before its loop: the same per-zone teardown as a normal end, so a zone host that retries a
	// failing start (an unreachable DB, a bad zone name) leaks nothing per attempt (zone-hosts.md 3.8: QueryServ, the
	// command tables, the scale manager, the parser, the world connection). ZoneProcessTeardown takes what was not made.
	const auto failed_start = [] {
		HsHostResume::ZoneEnded(); // the host's resume endpoint stops routing to this zone (H5-5d)
		ZoneProcessTeardown();
		return 1;
	};

	QServ = new QueryServ;

	worldserver.SetLauncherName(start.launcher_name.c_str());
	worldserver.SetLaunchedName(start.launched_name.c_str());
	if (start.port != 0) {
		hs::zone_thread::SetPort(start.port);
	}
	const char *zone_name = start.zone_name.c_str();

	// this zone thread's own `database` and `content_db` (H5-3c)
	if (!hs::zone_db::ConnectZone(*Config)) {
		return failed_start();
	}

	// rules: this zone thread's own copy
	LoadRuleSet(database, "zone");

	// command handler (no sidecar or test commands)
	if (ZoneCLI::RanConsoleCommand(argc, argv) && !(ZoneCLI::RanSidecarCommand(argc, argv) || ZoneCLI::RanTestCommand(argc, argv))) {
		EQEmuLogSys::Instance()->EnableConsoleLogging();
		ZoneCLI::CommandHandler(argc, argv);
	}

	// hailstorm (D5-13): content_db's plain reads through a content-only user or a replica, when hailstorm.json asks
	// (database.content_reads; hot-patch-ops.md 12.7)
	hs::db::content_reads::AttachFromConfig(content_db, *Config, PathManager::Instance()->GetServerPath());

	// hailstorm (world-ha.md 6.3, slice W5-5b): with units on, a row lock never holds this zone for the server's
	// default 50 s. Set now on this session and by the init command on every reconnect: hs::zone_db::ApplyUnitOptions
	// (H5-3c), which every zone thread runs once its rules are loaded.
	if (hs::zone_db::ApplyUnitOptions(RuleI(Hailstorm, UnitMode))) {
		LogInfo("[units] Units on (Hailstorm:UnitMode [{}]): innodb_lock_wait_timeout 2 s on the zone connection",
		        RuleI(Hailstorm, UnitMode));
	}
	// the unit fence (world-ha.md 6.4, slice W5-5c): on this zone thread; it checks only with Hailstorm:UnitMode 2 or
	// more, read at each commit
	ZoneFence::Install();
	// the save policy's batch flush (W5-6, world-ha.md 7): Client::MarkSaveNow's full Save at the end of the action,
	// for the client of that character in this zone thread's entity list (one gone since is skipped)
	hs::save::SetSaver([](uint32 character_id, std::string_view reasons) {
		if (Client* c = entity_list.GetClientByCharID(character_id)) {
			c->SaveNowFromBatch(reasons);
		}
	});
	if (ZoneFence::On()) {
		LogInfo("[units] Fence on (Hailstorm:UnitMode [{}]): units commit only while their characters' leases are "
		        "this zone's", RuleI(Hailstorm, UnitMode));
		if (RuleI(Hailstorm, UnitMode) == 2) {
			// world-ha.md 6.10: a fenced rollback leaves the participants' memory ahead of the DB until W5-5d's
			// poison (UnitMode 3) refuses their later writes; mode 2 is for the live tests only
			LogWarning("[units] Hailstorm:UnitMode 2 is a test mode: a unit rolled back by the fence does not poison or "
			           "kick its players yet (W5-5d, UnitMode 3), so their later saves can write what the rollback undid");
		}
	}

	// zone wirings (H5-3c): rules, skill caps, guilds, evolving items, content flags, scheduled events and saylinks
	// use this zone thread's own connections. SkillCaps, EvolvingItemsManager and the SayLinkEngine are per zone
	// thread (class V, H5-3d), so each holds its own zone thread's connection (zone-hosts.md 4.6's rule)
	SkillCaps::Instance()->SetContentDatabase(&content_db)->LoadSkillCaps();

	/* Guilds */
	guild_mgr.SetDatabase(&database)->SetContentDatabase(&content_db);
	GuildBanks = nullptr;

	// the client opcode handler tables are this zone thread's (class V, H5-3d)
	MapOpcodes();

	database.LoadVariables();

	ZoneStore::Instance()->LoadZones(content_db);

	if (ZoneStore::Instance()->GetZones().empty()) {
		LogError("Failed to load zones data, check your schema for possible errors");
		return failed_start();
	}
	// The host can answer loading while the zone starts.
	HsHostResume::ZoneLoading(ZoneID(zone_name), start.instance_id, zone_name);

	// the quest script store was loaded by the host part; the zone's parser pins it at its own reload (H5-3d)
	HsQuestNpcs::Init();
	hs::quests::data::InitZone(); // quest data (docs/server/quest-data.md 4.3), before quests load

	// this zone thread's pin on the content registry (zone-hosts.md 4.8): the version this build's "current" names now,
	// as a zone process opens at its boot, not the one the host opened. A host with no zone running hears no content
	// apply (world tells zones), so its own version may be old and its files already swept (wave 13: a host idle across
	// two applies failed every boot with "no manifest ... v399"). The mappings stay shared through the registry's cache.
	// From here on the thread swaps only at its own tick boundary (ZoneContentRegistry::SwapIfPrepared).
	{
		std::string error;
		if (!hs::content::Registry::Instance().OpenCurrent(std::chrono::seconds(30), error)) {
			LogError("Loading items and spells failed: {}", error.empty() ? "no current version" : error);
			return failed_start();
		}
	}

	// the campsite kits name spells: after them (docs/server/hailstone-native.md section 5)
	Fellowships::LoadKits(true);

	guild_mgr.LoadGuilds();
	content_db.LoadFactionData();
	title_manager.LoadTitles();
	content_db.LoadTributes();

	// Load evolving item data
	EvolvingItemsManager::Instance()->SetDatabase(&database);
	EvolvingItemsManager::Instance()->SetContentDatabase(&content_db);
	EvolvingItemsManager::Instance()->LoadEvolvingItems();

	database.GetDecayTimes(npcCorpseDecayTimes);

	// the command tables are this zone thread's (class V, H5-3d)
	int retval = command_init();
	if (retval < 0) {
		LogError("Command loading failed");
	}
	else {
		LogInfo("Loaded [{}] commands loaded", Strings::Commify(std::to_string(retval)));
	}

	WorldContentService::Instance()->SetDatabase(&database)
		->SetContentDatabase(&content_db)
		->SetExpansionContext()
		->ReloadContentFlags();

	ZoneEventScheduler::Instance()->SetDatabase(&database)->LoadScheduledEvents();
	HsZoneLinks::Register(); // the map's zone links follow the fed zone table
	HsServerPolicy::Register(); // the policy's server keys (fast camp), checked against the journal
	HsSession::Register(); // Server Management's min_status for the session flags (0x1433, 0x1442)

	EQ::SayLinkEngine::SetDatabase(&database);
	EQ::SayLinkEngine::LoadCachedSaylinks();

	if (RuleB(Bots, Enabled) && database.DoesTableExist("bot_command_settings")) {
		LogInfo("Loading bot commands");
		int botretval = bot_command_init();
		if (botretval < 0) {
			LogError("Bot command loading failed");
		}
		else {
			LogInfo("[{}] bot commands loaded", botretval);
		}
	}

	/**
	 * NPC Scale Manager
	 */
	npc_scale_manager = new NpcScaleManager;
	npc_scale_manager->LoadScaleData();

	if (RuleB(TaskSystem, EnableTaskSystem) && !TaskManager::Instance()->LoadTasks()) {
		LogError("Task definitions failed to load; refusing to start the zone");
		return failed_start();
	}

	if (!AchievementManager::Instance().Load()) {
		LogError("Achievement system failed to load; refusing to start the zone");
		return failed_start();
	}

	parse = new QuestParserCollection();
#ifdef LUA_EQEMU
	parse->RegisterQuestInterface(LuaParser::Instance(), "lua");
#endif


	//now we have our parser, load the quests
	LogInfo("Loading quests");
	parse->ReloadQuests();

	QServ->CheckForConnectState();

	// character online leases (world-ha.md 5.1, slice W5-4a): with Hailstorm:LeaseMode on, the lease worker starts
	// now (it connects and writes the holder row in the background); otherwise at the first tick after the mode is on
	if (ZoneLeases::Mode() != hs::lease::Mode::Off) {
		ZoneLeases::Ensure();
	}

	// hailstorm (W5-3, world-ha.md 3.5): the highest world epoch so far, so a restarted host refuses an older world too
	WorldServer::SeedWorldEpoch();
	worldserver.Connect();
	worldserver.SetScheduler(ZoneEventScheduler::Instance());

	// sidecar command handler
	if (ZoneCLI::RanConsoleCommand(argc, argv)
		&& (ZoneCLI::RanSidecarCommand(argc, argv) || ZoneCLI::RanTestCommand(argc, argv))) {
		EQEmuLogSys::Instance()->EnableConsoleLogging();
		ZoneCLI::CommandHandler(argc, argv);
	}

	Timer InterserverTimer(INTERSERVER_TIMER); // paces the who list update (the DB pings go by the steady clock: end_of_tick)
	Timer UpdateWhoTimer(RuleI(Zone, UpdateWhoTimer) * 1000); // updates who list every 2 minutes
	Timer WorldserverProcess(1000);

#ifdef EQPROFILE
#ifdef PROFILE_DUMP_TIME
	Timer profile_dump_timer(PROFILE_DUMP_TIME * 1000);
	profile_dump_timer.Start();
#endif
#endif
	hs::zone_move_z::SetBootShadow(start.shadow);
	if (!*zone_name || !strcmp(zone_name, ".") || !Zone::Bootup(ZoneID(zone_name), start.instance_id, start.is_static)) {
		LogError("Could not boot zone [{}]. Specify a zone name or use zonehost --host.", zone_name);
		zone = nullptr;
		return failed_start();
	}

	//register all the patches we have avaliable with the stream identifier.
	EQStreamIdentifier stream_identifier;
	RegisterAllPatches(stream_identifier);
	// hailstorm (client-resume.md 7.1, C5-4a): a resume attempt's stream opens with a hello (RoF2_resume); world
	// never registers it. The acceptor answers it without making a Client.
	RegisterResumePatches(stream_identifier);
	HsResumeAcceptor resume_acceptor;

#ifdef __linux__
	LogDebug("Zone thread running with thread id [{}]", pthread_self());
#elif defined(__FreeBSD__)
	LogDebug("Zone thread running with thread id [{}]", pthread_getthreadid_np());
#endif

	bool worldwasconnected       = worldserver.Connected();
	bool eqsf_open               = false;
	bool websocker_server_opened = false;

	Timer quest_timers(100);
	UpdateWindowTitle(nullptr);
	std::shared_ptr<EQStreamInterface>                 eqss;
	EQStreamInterface                                  *eqsi;
	std::unique_ptr<EQ::Net::EQStreamManager>          eqsm;
	std::chrono::time_point<std::chrono::system_clock> frame_prev = std::chrono::system_clock::now();
	std::unique_ptr<EQ::Net::WebsocketServer>          ws_server;

	TickStats tick_stats; // HS_TICK_STATS=<seconds>: one HS_TICK line per period (tick_stats.h)
	Timer unit_summary_timer(60000); // [units] summary line (W5-5b)

	// phase 8 of the tick (zone-hosts.md 4.3): runs in every tick, frozen or not. The DB pings go by the steady clock,
	// not a game Timer: the zone clock stops while frozen, and a long hold must still keep its connections alive. The
	// who list goes by its game Timer and only in a tick that runs: a frozen zone tells world nothing about its players
	// (a held zone's belong to the new owner).
	auto next_ping = std::chrono::steady_clock::now() + std::chrono::milliseconds(INTERSERVER_TIMER);
	auto end_of_tick = [&](bool frozen) {
		QServ->CheckForConnectState();

		if (const auto now = std::chrono::steady_clock::now(); now >= next_ping) {
			next_ping = now + std::chrono::milliseconds(INTERSERVER_TIMER);
			database.ping();
			content_db.ping();
			hs::zone_db::PingHost();
		}
		if (!frozen && InterserverTimer.Check()) {
			InterserverTimer.Start();
			if (UpdateWhoTimer.Check()) {
				UpdateWhoTimer.SetTimer(RuleI(Zone, UpdateWhoTimer) * 1000); // in-case it was changed
				entity_list.UpdateWho();
			}
		}

		tick_stats.End(zone && is_zone_loaded ? zone->GetShortName() : nullptr);
	};

	auto loop_fn = [&](EQ::Timer *t) {
		// a signal (CatchSignal: every zone of the process) or #shutdown confirm (RequestZoneShutdown: this zone)
		hs::watchdog::TickScope watch_tick; // the tick's start and end for the watchdog and the tick page (H5-4c)
		if (g_shutdown_signal.load() != 0 || std::exchange(t_zone_shutdown_requested, false)) {
			// the shutdown saves every player: watched with the teardown's limit (db_abort_s), not the 60 s one (H5-4c)
			hs::watchdog::BeginTeardown();
			// a frozen zone first runs the commands already in its inbox and, still paused, reads its owner as the
			// pause's deadline does (zone-hosts.md 4.3): the Hold of a move past its commit point may be queued or lost
			const auto settled = hs::zone_thread::SettleFrozenForSignal();
			if (const auto stop = hs::zone_thread::EndingWith(); stop != hs::zone_thread::StopKind::None) {
				EndZoneThread(stop); // a Stop (or a hold's Abort) that was queued
				return;
			}
			// a held zone's players belong to the new owner: it ends abandon, without saving, kicking or logging
			// them out (hs::zone_thread::Teardown: handed off)
			if (settled == hs::zone_thread::FrozenSignal::Held || hs::zone_thread::Held()) {
				EndZoneThread(hs::zone_thread::StopKind::Abandon);
				return;
			}
			if (settled == hs::zone_thread::FrozenSignal::OwnerUnread) {
				LogWarning(
					"Zone shutdown while paused: the owner could not be read; the zone saves its players as their "
					"owner (each save is fenced by its lease)"
				);
			}
			hs::zone_thread::NoteEndKind(hs::zone_thread::StopKind::Shutdown);
			Shutdown();
			return;
		}
		tick_stats.Begin();

		// phases 1-3 (zone-hosts.md 4.3): the clock (not while frozen), the tick boundary (the host's commands to this
		// zone, run before anything of the zone runs this tick and outside any unit; a pause's deadline), and whether
		// the game runs this tick (not while paused or held: H5-4b)
		const bool runs = hs::zone_thread::BeginTick();
		if (const auto stop = hs::zone_thread::EndingWith(); stop != hs::zone_thread::StopKind::None) {
			EndZoneThread(stop);
			return;
		}
		// S5-13 (zone-state.md 9.2): a zone that lost its epoch, or could not renew its lease for OwnerLeaseMS, stops
		// here whatever its world link does: no save, no kick (Hailstorm:UnitMode 2 or more; below, it logs and runs
		// on). Not while frozen: a paused zone's deadline reads the owner and becomes a hold instead (H5-4b).
		if (runs && is_zone_loaded && ZoneOwner::Process()) {
			EndZoneThread(hs::zone_thread::StopKind::Abandon);
			return;
		}
		// DBT (zone-state.md 16.17): the zone connection's options follow the zone's phase, here outside any unit. At
		// Hailstorm:UnitMode 2 or more a running zone takes the strict timeouts (a zone cut from the DB reaches the
		// check above within about 3 s); a boot keeps the longer ones. Only a comparison when nothing changed.
		hs::zone_db::SyncPhase(RuleI(Hailstorm, UnitMode), is_zone_loaded);
		if (!runs) {
			// frozen: no game logic, no client packets, no new clients; world and API messages are held at their
			// entry points. The streams keep acknowledging on the loop. The frame clock skips the pause too.
			// S5-17: a moved-out source sends its players the loading screen and forwards what world sends it
			hs::zone_move_z::FrozenTick();
			frame_prev = std::chrono::system_clock::now();
			end_of_tick(true);
			return;
		}
		hs::watchdog::SetPhase(hs::watchdog::TickPhase::Game); // past the boundary: the zone's own work (H5-4c)

		// hailstorm (world-ha.md 6.2, W5-5b): the tick's catch-all unit for writes that belong to no action. An
		// action unit inside the tick commits what the catch-all wrote so far, and the catch-all resumes after it.
		hs::db::UnitScope tick_unit(database, "tick", 0, hs::db::UnitKind::CatchAll, hs::UnitsOn());
		if (unit_summary_timer.Check()) {
			hs::db::LogStatsSummary(60);
		}

		/**
		 * Calculate frame time
		 */
		std::chrono::time_point<std::chrono::system_clock> frame_now = std::chrono::system_clock::now();
		frame_time = std::chrono::duration_cast<std::chrono::duration<double>>(frame_now - frame_prev).count();
		frame_prev = frame_now;

		/**
		 * Websocket server
		 */
		if (!websocker_server_opened && hs::zone_thread::Port() != 0) {
			LogInfo("Websocket Server listener started on address [{}] port [{}]", Config->TelnetIP.c_str(), hs::zone_thread::Port());
			ws_server = std::make_unique<EQ::Net::WebsocketServer>(Config->TelnetIP, hs::zone_thread::Port());
			RegisterApiService(ws_server);
			websocker_server_opened = true;
		}

		/**
		 * EQStreamManager
		 */
		if (!eqsf_open && hs::zone_thread::Port() != 0) {
			LogInfo("Starting EQ Network server on port [{}]", hs::zone_thread::Port());

			EQStreamManagerInterfaceOptions opts(hs::zone_thread::Port(), false, RuleB(Network, CompressZoneStream));
			opts.reliable_stream_options.resend_delay_ms     = RuleI(Network, ResendDelayBaseMS);
			opts.reliable_stream_options.resend_delay_factor = RuleR(Network, ResendDelayFactor);
			opts.reliable_stream_options.resend_delay_min    = RuleI(Network, ResendDelayMinMS);
			opts.reliable_stream_options.resend_delay_max    = RuleI(Network, ResendDelayMaxMS);
			opts.reliable_stream_options.outgoing_data_rate  = RuleR(Network, ClientDataRate);
			eqsm      = std::make_unique<EQ::Net::EQStreamManager>(opts);
			eqsf_open = true;

			eqsm->OnNewConnection(
				[&stream_identifier](std::shared_ptr<EQ::Net::EQStream> stream) {
					stream_identifier.AddStream(stream);
					LogInfo(
						"New connection from address [{}] port [{}]",
						long2ip(stream->GetRemoteIP()),
						ntohs(stream->GetRemotePort())
					);
				}
			);
		}

		//give the stream identifier a chance to do its work....
		stream_identifier.Process();

		//check the stream identifier for any now-identified streams
		std::string identified_patch;
		while ((eqsi = stream_identifier.PopIdentified(&identified_patch))) {
			//now that we know what patch they are running, start up their client object
			struct in_addr in;
			in.s_addr = eqsi->GetRemoteIP();
			// hailstorm (client-resume.md 7.3, C5-4a): a resume hello's stream goes to the acceptor, never to a new
			// Client (no entity id is handed out for it)
			if (resume_acceptor.Route(eqsi, identified_patch)) {
				LogInfo("Resume stream from [{}]:[{}]", inet_ntoa(in), ntohs(eqsi->GetRemotePort()));
				continue;
			}
			LogInfo("New client from [{}]:[{}]", inet_ntoa(in), ntohs(eqsi->GetRemotePort()));
			auto client = new Client(eqsi);
			entity_list.AddClient(client);
		}
		resume_acceptor.Process();

		if (worldserver.Connected()) {
			worldwasconnected = true;
		}
		else {
			if (worldwasconnected && is_zone_loaded) {
				entity_list.ChannelMessageFromWorld(
					0,
					0,
					ChatChannel_Broadcast,
					0,
					0,
					100,
					"WARNING: World server connection lost"
				);
				worldwasconnected = false;
			}
		}

		// H5-4b: world messages and API calls held while the zone was frozen, in order of arrival, before anything new
		worldserver.ReplayPaused();
		hs::zone_move_z::RunningTick(); // S5-17: a move's target: parked references and messages that ran out
		hs::zone_copy_z::Tick();        // S5-19: the continuous copy's delta to the backup, when one is due
		if (ws_server) {
			ws_server->ReplayHeld();
		}

		if (WorldserverProcess.Check()) {
			worldserver.Process();
		}

		// character online leases (world-ha.md 5.4, slice W5-4a): the lease worker's answers, retries, reconcile
		ZoneLeases::Process();

		// the content registry's tick boundary (content-registry.md 8.3): a prepared version is swapped in here,
		// before any entity runs, with its follow-ups and the ack to world
		ZoneContentRegistry::SwapIfPrepared();

		if (is_zone_loaded) {
			{
				entity_list.GroupProcess();
				entity_list.DoorProcess();
				entity_list.ObjectProcess();
				entity_list.CorpseProcess();
				entity_list.TrapProcess();
				entity_list.RaidProcess();
				entity_list.Process();
				entity_list.MobProcess();
				entity_list.BeaconProcess();
				entity_list.EncounterProcess();

				ZoneEventScheduler::Instance()->Process(zone, WorldContentService::Instance());
				HsZoneLinks::Process();

				if (zone) {
					if (!zone->Process()) {
						zone->Shutdown();
					}
				}

				if (quest_timers.Check()) {
					quest_manager.Process();
				}
			}
		}

		end_of_tick(false);
	};

	EQ::Timer process_timer(loop_fn);
	process_timer.Start(32, true);

	// the zone is up: the host's started report
	if (auto *self = hs::zone_thread::Self()) {
		self->ReportStarted(hs::zone_thread::Port(), zone ? zone->GetShortName() : ".");
	}
	// the host's resume endpoint relays resume streams for this zone to its acceptor from now on (H5-5d)
	HsHostResume::ZoneRunning(&resume_acceptor);

	EQ::EventLoop::Get().Run();
	HsHostResume::ZoneEnded(); // no more relayed streams: one posted now is never run, and its client's stream closed
	// no more ticks: the teardown is still watched, from now and with db_abort_s only (a save of every player may take
	// long), so a teardown that hangs ends the process even with no second signal coming (#shutdown, world) while
	// this host thread keeps feeding hs-node
	hs::watchdog::BeginTeardown();

	// the port goes back to the host with the stopped report
	if (auto *self = hs::zone_thread::Self()) {
		self->NotePort(hs::zone_thread::Port());
	}

	// main's own handles on the loop go inside the teardown, after the zone and its clients and before the world
	// connection (slice ZX)
	ZoneProcessTeardown([&] {
		process_timer.Stop();
		// the console log hook dispatches to the websocket server: drop it first, or the teardown's last log
		// lines go through a null server
		EQEmuLogSys::Instance()->SetConsoleHandler({});
		ws_server.reset();
		eqsm.reset();
	});

	return 0;
}

} // namespace

// The zone's teardown after its loop ended, on its zone thread, before its thread_locals are destroyed (slice ZX,
// zone-hosts.md 4.2): the entities and the zone (clients are saved and kicked through their streams, so the network is
// still up), the quest parser; then every handle this zone owns on its event loop (close_network: the zone thread's
// stream manager, websocket server and tick timer; then QueryServ and the world connection), while the loop still
// exists. The loop is a thread_local that the thread's end destroys before worldserver (built before the loop), so
// nothing may close a handle after this. The host's part (Config, the host's log file) is the host thread's, after
// every zone thread has ended.
void ZoneProcessTeardown(const std::function<void()> &close_network)
{
	entity_list.Clear();
	entity_list.RemoveAllEncounters(); // gotta do it manually or rewrite lots of shit :P

	if (parse) { // null after a start that failed before the parser was made (ZoneThreadMain's failed_start)
		parse->ClearInterfaces();
	}

	if (zone != 0) {
		zone->SetSaveZoneState(false);
		zone->Shutdown(true);
	}
	// after every client is gone (their releases are posted): this zone leaves the process's lease worker, which the host
	// stops once every zone thread has ended (main; a zone host's other zones still use it, H5-5a)
	ZoneLeases::ZoneEnd();
	//Fix for Linux world server problem.
	safe_delete(npc_scale_manager);
	command_deinit();
	bot_command_deinit();
	safe_delete(parse);

	if (close_network) {
		close_network();
	}
	safe_delete(QServ);
	worldserver.Disconnect();

	LogInfo("Proper zone shutdown complete.");
	EQEmuLogSys::Instance()->CloseFileLogs();
}

// A stop the host asked for (zone-hosts.md 4.4, H5-4b), or a signal while held, at the tick boundary: the zone ends
// that way and the loop stops; ZoneThreadMain's teardown follows. moved_out and abandon save nothing and kick no one;
// moved_out and an abandoned hold also tell world nothing of the players leaving (hs::zone_thread::Teardown, read by
// Zone::Shutdown and ~Client).
void EndZoneThread(hs::zone_thread::StopKind kind)
{
	using hs::zone_thread::StopKind;
	// the zone's end (saves, a shutdown) is watched with the teardown's limit, not the 60 s one (H5-4c)
	hs::watchdog::BeginTeardown();
	if (auto *self = hs::zone_thread::Self()) {
		self->StopSelf(kind); // a signal's abandon; a command's kind is already set
	}
	LogInfo("Zone thread ending: stop [{}]", hs::zone_thread::StopKindName(kind));
	switch (kind) {
		case StopKind::Idle:
			if (zone) {
				zone->Shutdown(); // as the empty timer does
			}
			break;
		case StopKind::Shutdown:
			Shutdown();
			return;
		default:
			if (zone) {
				zone->Shutdown(true);
			}
			break;
	}
	EQEmuLogSys::Instance()->CloseFileLogs();
	EQ::EventLoop::Get().Shutdown();
}

void Shutdown()
{
	if (zone) {
		zone->Shutdown(true);
	}
	LogInfo("Shutting down...");
	EQEmuLogSys::Instance()->CloseFileLogs();
	EQ::EventLoop::Get().Shutdown();
}

namespace {
int64_t SignalSafeNowMs()
{
#ifndef _WINDOWS
	timespec ts{};
	clock_gettime(CLOCK_MONOTONIC, &ts); // async-signal-safe
	return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
#else
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}
} // namespace

void CatchSignal(int sig_num)
{
	// async-signal-safe only (slice ZX): the zone threads' next ticks run Shutdown(). A second signal, at least
	// kForceExitAfterMs after the first, forces the exit (g_first_signal_ms).
	const int     sig   = sig_num != 0 ? sig_num : SIGTERM;
	const int64_t now   = std::max<int64_t>(SignalSafeNowMs(), 1);
	int64_t       first = 0;
	if (g_first_signal_ms.compare_exchange_strong(first, now)) {
		g_shutdown_signal.store(sig);
		return;
	}
	if (now - first < kForceExitAfterMs) {
		return; // the same request, delivered twice
	}
#ifndef _WINDOWS
	static const char msg[] = "zone: a second signal during the shutdown, exiting now (no saves)\n";
	(void) !write(STDERR_FILENO, msg, sizeof(msg) - 1);
#endif
	std::_Exit(128 + sig);
}

// #shutdown confirm (zone/gm_commands/shutdown.cpp): this zone shuts down at its next tick, as on a signal, but
// only this zone; the command handler (and the GM's client in it) has returned by then
void RequestZoneShutdown()
{
	t_zone_shutdown_requested = true;
}

/* Update Window Title with relevant information */
void UpdateWindowTitle(char *iNewTitle)
{
#ifdef _WINDOWS
	char tmp[500];
	if (iNewTitle) {
		snprintf(tmp, sizeof(tmp), "%i: %s", hs::zone_thread::Port(), iNewTitle);
	}
	else {
		if (zone) {
#if defined(GOTFRAGS) || defined(_EQDEBUG)
			snprintf(tmp, sizeof(tmp), "%i: %s, %i clients, %i", hs::zone_thread::Port(), zone->GetShortName(), numclients, getpid());
#else
			snprintf(tmp, sizeof(tmp), "%s :: clients: %i inst_id: %i inst_ver: %i :: port: %i", zone->GetShortName(), numclients, zone->GetInstanceID(), zone->GetInstanceVersion(), hs::zone_thread::Port());
#endif
		}
		else {
#if defined(GOTFRAGS) || defined(_EQDEBUG)
			snprintf(tmp, sizeof(tmp), "%i: stopped, %i", hs::zone_thread::Port(), getpid());
#else
			snprintf(tmp, sizeof(tmp), "%i: stopped", hs::zone_thread::Port());
#endif
		}
	}
	SetConsoleTitle(tmp);
#endif
}

bool CheckForCompatibleQuestPlugins()
{
	bool lua_found  = false;

	auto& store = hs::quests::ScriptStore::Instance();

	auto check_dir = [&](const std::string& dir_path, bool& found) {
		// quests in the content database: look at the stored scripts directly in that folder
		const auto prefix = store.Enabled() ? store.Key(dir_path + "/x") : std::string();
		if (!prefix.empty()) {
			const auto folder = prefix.substr(0, prefix.size() - 1);
			for (const auto& key : store.List(folder)) {
				std::string body;
				if (key.find('/', folder.size()) == std::string::npos &&
					store.Read(dir_path + "/" + key.substr(folder.size()), body) &&
					Strings::Contains(body, "CheckHandin")) {
					found = true;
					return;
				}
			}
			return;
		}
		if (!File::Exists(dir_path)) { return; }
		try {
			for (const auto& file : fs::directory_iterator(dir_path)) {
				if (!file.is_regular_file()) { continue; }
				auto r = File::GetContents(file.path().string());
				if (Strings::Contains(r.contents, "CheckHandin")) {
					found = true;
					return;
				}
			}
		}
		catch (const fs::filesystem_error& ex) {
			LogError("Failed to check for compatible quest plugins: {}", ex.what());
		}
    };

	for (const auto& path : PathManager::Instance()->GetLuaModulePaths()) {
		check_dir(path, lua_found);
	}

	if (!lua_found) { LogError("Failed to find CheckHandin in the Lua module quest directories"); }

	return lua_found;
}
