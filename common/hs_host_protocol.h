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

// H's ops on the HsCluster link (docs/server/zone-hosts.md 6.1, 6.2; slice H5-5c). The carrier is W's: one
// ServerOP_HsCluster (0x47C8) with the HSCL envelope (common/hs_cluster.h). A zone host keeps one connection to world
// with the servertalk identity "ZoneHost" (kIdentity), beside its zones' own "Zone" connections; world sends it
// world.hello first (the host checks the epoch against the process's record), the host answers with `hello`.
//
//   hello              host -> world, on connect and after each accepted world.hello: the host, its block, caps and
//                      zones (HostHello); host -> hs-control on connect (H5-6, the same op on the THSC ZoneHost link
//                      of port 3011, with the host's hs-node names)
//   zone.start         world -> host, with a request_id: boot a zone on a zone thread (ZoneStart). Answered with the
//                      same op and request_id once the thread reported started (result ok, port) or failed (result
//                      failed, reason boot_failed), or at once when refused (result refused, reason one of kRefusal*)
//   zone.stop          world -> host, with a request_id: Stop{kind}; answered once the thread has ended
//   zone.control.status: hs-control -> host only; on the owning zone thread reports active/starting/inactive plus
//                        current occupancy and the host's static flag
//   zone.pause, zone.hold, zone.resume, zone.abort: world/hs-control -> host (H5-4b's freeze commands); answered with
//                      the zone thread's done report (ok, or refused with its reason)
//   zone.exec          refused: an Exec carries a function, which has no JSON form (the move designs add their ops)
//   host.drain / host.undrain  accepting changes; the zones keep running (zone-hosts.md 6.3)
//   host.shutdown      every zone stops with `kind`, then the host exits 0
//   host.log_level     a log category's console level for the whole process (zone-hosts.md 4.7)
//   metrics            host -> world every 5 s (HostMetrics)
//   zone.started, zone.stopped, zone.boot_failed, zone.held, zone.unpaused, zone.stuck, zone.db_stall,
//   zone.resume_hint   host -> world events (ZoneEvent)
//
// Replies carry status Ok (0), Refused (1) or Failed (2) in the envelope and the same words in "result". Fields a peer
// does not know are ignored, so builds of different ages talk during a rolling patch.
//
// Also the logic both ends run without sockets: the host's start check (DecideStart) and world's host list (HostList):
// hosts by connection, the host choice of 6.2 steps 2-3, boots in progress (6.2 step 1: kept 30 s), boot ids with the
// high bit set (never a ZoneServer id), and the routing of a GM boot and of a zone-to-zone into a zone being booted.

#include "common/json/json.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hs::hosts {

constexpr const char* kIdentity = "ZoneHost"; // the servertalk identity of a host's world link

namespace op {
constexpr const char* kHello         = "hello";
constexpr const char* kZoneStart     = "zone.start";
constexpr const char* kZoneStop      = "zone.stop";
constexpr const char* kZonePause     = "zone.pause";
constexpr const char* kZoneHold      = "zone.hold";
constexpr const char* kZoneResume    = "zone.resume";
constexpr const char* kZoneAbort     = "zone.abort";
constexpr const char* kZoneExec      = "zone.exec";
constexpr const char* kZoneLivePositions = "zone.live_positions";
constexpr const char* kZoneLiveMapGeometry = "zone.live_map_geometry"; // bounded collision triangle chunks for local Play terrain
constexpr const char* kZoneLiveMapPick = "zone.live_map_pick"; // bounded ray pick against the owning zone's collision map
constexpr const char* kZoneLiveInspect = "zone.live_inspect"; // on-demand bounded NPC/corpse loot snapshot
constexpr const char* kZoneLiveAction = "zone.live_action"; // audited operator action rechecked on the owning zone thread
constexpr const char* kZoneLiveLootEdit = "zone.live_loot_edit"; // compare-and-swap live loot edit on the owning zone thread
constexpr const char* kZoneControlStatus = "zone.control.status"; // hs-control -> host: owner-thread base-zone status
constexpr const char* kZoneControlKeep = "zone.control.keep"; // token-bound, renewable dynamic-base retention lease
constexpr const char* kZoneControlPlay = "zone.control.play"; // token-bound, short Play-viewer retention grant
constexpr const char* kZoneControlStop = "zone.control.stop"; // token-bound, confirmed dynamic-base stop
constexpr const char* kHostDrain     = "host.drain";
constexpr const char* kHostUndrain   = "host.undrain";
constexpr const char* kHostShutdown  = "host.shutdown";
constexpr const char* kHostLogLevel  = "host.log_level";
constexpr const char* kMetrics       = "metrics";
constexpr const char* kZoneStarted   = "zone.started";
constexpr const char* kZoneStopped   = "zone.stopped";
constexpr const char* kZoneBootFailed = "zone.boot_failed";
constexpr const char* kZoneHeld      = "zone.held";
constexpr const char* kZoneUnpaused  = "zone.unpaused";
constexpr const char* kZoneStuck     = "zone.stuck";
constexpr const char* kZoneDbStall   = "zone.db_stall";
constexpr const char* kZoneResumeHint = "zone.resume_hint";
} // namespace op

// true for the host -> world events above (zone.started ... zone.resume_hint)
bool IsZoneEvent(const std::string& op);

// The envelope's status on a reply
enum class Status : uint16_t { Ok = 0, Refused = 1, Failed = 2 };
const char* StatusName(Status s); // "ok", "refused", "failed"
bool        ParseStatus(const std::string& name, Status& out);

// zone.start refusals (zone-hosts.md 6.1) and the one failure
constexpr const char* kRefusalFull        = "full";        // max_zones
constexpr const char* kRefusalBusyCap     = "busy_cap";    // max_busy_zones (not counted before H5-7's weights)
constexpr const char* kRefusalDraining    = "draining";    // host.drain, or the host is shutting down
constexpr const char* kRefusalNoPort      = "no_port";     // no free port in the block
constexpr const char* kRefusalExists      = "exists";      // the zone and instance already run (or start) here
constexpr const char* kRefusalBadRequest  = "bad_request"; // a field is missing or wrong
constexpr const char* kRefusalNotAccepted = "world_refused"; // no accepted world.hello on this connection
constexpr const char* kRefusalUnknownZone = "unknown_zone";  // zone.stop/pause/...: the host runs no such zone
constexpr const char* kRefusalBusy        = "busy";          // the zone thread's inbox refused the command
constexpr const char* kRefusalUnsupported = "unsupported";   // zone.exec, an unknown log category
constexpr const char* kRefusalByZone      = "zone_refused";  // the zone thread refused the command (its done report)
constexpr const char* kFailureBootFailed  = "boot_failed";

constexpr size_t kMaxZonesListed = 512;
constexpr size_t kMaxName        = 64;

// --- hello (host -> world) ---

struct HostZone {
	std::string zone;            // short name
	uint32_t    zone_id     = 0; // 0: the host does not know it (a zone started by the local driver); world looks it up
	uint32_t    instance_id = 0;
	uint16_t    port        = 0;
	std::string state;           // "starting", "running", "stopping"
	uint32_t    players     = 0; // the host does not count players yet: world counts them from its zone servers
	uint64_t    epoch       = 0;
	bool        is_static   = false; // H5-7: "static" (always up); absent: dynamic
};

struct HostHello {
	std::string           host;           // = the hs_holders holder id of the host (world-ha.md 5)
	std::string           machine;
	std::string           build;
	uint32_t              pid            = 0;
	std::string           address;
	std::string           local_address;
	uint16_t              port_low       = 0;
	uint16_t              port_high      = 0;
	uint16_t              resume_port    = 0; // the block's first port (zone-hosts.md 4.11, H5-5d)
	uint32_t              max_zones      = 0;
	uint32_t              max_busy_zones = 0;
	bool                  accepting      = true;
	std::vector<HostZone> zones;
	// H5-6: hs-node's names for the host (HS_NODE_ID, HS_NODE_NAME; "" when started by hand). hs-control tells that
	// node (proc.ready) once the host's hello came on its ZoneHost link.
	std::string           node;
	std::string           process;
	// H5-7: an isolation host (zone_host.hosts.<n>.isolation, zone-hosts.md 6.3): max_zones 1; world and hs-control
	// place no zone on it but the one placement isolates there, and never make it a backup
	bool                  isolation      = false;
	// H5-7: the seconds left of a drain's deadline (0: not draining, or a drain without a deadline)
	uint32_t              drain_left_s   = 0;
	// H5-8: the release folder the host runs from (releases/<release>/bin/zonehost; hs::release::ThisRelease()), ""
	// for a host run from a build folder (bin/). hs-control's rolling restart and its preferred release go by it
	std::string           release;
};
nlohmann::json HelloJson(const HostHello& h);
bool ParseHello(const nlohmann::json& body, HostHello& out, std::string& error);

// --- zone.start (world -> host) ---

enum class StartReason : uint8_t { Boot, GmBoot, MoveIn, Takeover };
const char* StartReasonName(StartReason r); // "boot", "gm_boot", "move_in", "takeover"
bool        ParseStartReason(const std::string& name, StartReason& out);

struct ZoneStart {
	std::string    zone;            // short name: the host names zones by it (world knows the zone table)
	uint32_t       zone_id     = 0;
	uint32_t       instance_id = 0;
	bool           is_static   = false; // false: a dynamic zone, which ends at its empty timer (Stop{idle})
	StartReason    reason      = StartReason::Boot;
	nlohmann::json start_from;           // opaque to H (zone-state.md's state reference); null: boot from the DB
	std::string    admin;                // gm_boot: who asked (logged)
	std::string    boot_token;           // World-minted per-run UUID; optional for rolling compatibility
};
nlohmann::json ZoneStartJson(const ZoneStart& s);
bool ParseZoneStart(const nlohmann::json& body, ZoneStart& out, std::string& error);

// A reply to zone.start, zone.stop and the freeze ops
struct Reply {
	std::string op;
	Status      status = Status::Ok;
	std::string reason;  // refused/failed: a kRefusal* or kFailureBootFailed
	std::string message; // for the log and the GM
	std::string zone;
	uint32_t    zone_id     = 0;
	uint32_t    instance_id = 0;
	uint16_t    port        = 0;
	nlohmann::json data; // an op's optional payload (null: none); passed through as it came
};
nlohmann::json ReplyJson(const Reply& r);
bool ParseReply(const nlohmann::json& body, Reply& out, std::string& error);

// --- zone.stop and the freeze ops (world -> host) ---

struct ZoneCommand {
	std::string zone;
	uint32_t    zone_id     = 0;
	uint32_t    instance_id = 0;
	std::string kind;            // zone.stop: "shutdown" (default), "idle", "moved_out", "abandon"
	uint32_t    deadline_ms = 0; // zone.pause (0: the host's max_pause_ms)
	uint64_t    epoch       = 0; // zone.hold, zone.abort
};
nlohmann::json ZoneCommandJson(const std::string& op, const ZoneCommand& c);
bool ParseZoneCommand(const nlohmann::json& body, ZoneCommand& out, std::string& error);

// --- host.* (world -> host) ---

struct HostCommand {
	std::string kind = "shutdown"; // host.shutdown
	uint32_t    deadline_s = 0;    // host.drain
	std::string category;          // host.log_level: a category name or its number
	int         level = 0;         // host.log_level: 0 (off) - 3
};
nlohmann::json HostCommandJson(const std::string& op, const HostCommand& c);
bool ParseHostCommand(const std::string& op, const nlohmann::json& body, HostCommand& out, std::string& error);

// --- metrics (host -> world) ---

struct HostMetrics {
	std::string           host;
	bool                  accepting = true;
	uint32_t              max_zones = 0;
	uint64_t              rss_kb     = 0;
	uint64_t              private_kb = 0;
	uint32_t              threads    = 0;
	std::vector<HostZone> zones;
	uint32_t              drain_left_s = 0; // H5-7: as in hello
};
nlohmann::json MetricsJson(const HostMetrics& m);
bool ParseMetrics(const nlohmann::json& body, HostMetrics& out, std::string& error);

// --- zone events (host -> world) ---

struct ZoneEvent {
	std::string op;          // one of the zone.* events
	std::string zone;
	uint32_t    zone_id     = 0;
	uint32_t    instance_id = 0;
	uint16_t    port        = 0;
	std::string kind;        // zone.stopped: the stop kind; zone.unpaused: the resume reason; zone.stuck: the phase
	std::string reason;      // zone.boot_failed, zone.stuck/db_stall: the text
	int         code        = 0; // exit code; zone.unpaused: the ms it was frozen; stuck: ms since the last tick
	uint64_t    epoch       = 0; // zone.held
};
nlohmann::json ZoneEventJson(const ZoneEvent& e);
bool ParseZoneEvent(const nlohmann::json& body, ZoneEvent& out, std::string& error);

// --- The host's start check ---

struct StartCheck {
	bool     shutting_down = false;
	bool     draining      = false;
	bool     exists        = false; // the zone and instance run or start on the host
	uint32_t zones         = 0;     // zone threads now (starting, running, stopping)
	uint32_t max_zones     = 0;
	uint32_t free_ports    = 0;
};
// "" when the start may go ahead, else the refusal (kRefusal*), checked in this order: draining (shutting down
// counts), exists, full, no_port
std::string DecideStart(const StartCheck& c);

// --- World's host list (zone-hosts.md 6.2) ---

constexpr uint32_t kBootIdBit    = 0x80000000u; // a host boot's id: never a ZoneServer id (those count up from 1)
constexpr uint64_t kBootKeepMs   = 30000;       // a boot in progress is kept this long (6.2 step 1)
inline bool IsBootId(uint32_t id) { return (id & kBootIdBit) != 0; }

// The weight of a zone (6.3): 1 + players / 10 + npcs / 200 + tick_p95_ms / 5
double ZoneWeight(uint32_t players, uint32_t npcs, double tick_p95_ms);

struct HostEntry {
	uint64_t              conn = 0;   // world's id for the host's connection
	HostHello             hello;      // as last said (accepting and the zones kept current by metrics and events)
	std::vector<HostZone> zones;
	bool                  accepting = true;
	uint64_t              rss_kb     = 0;
	uint64_t              private_kb = 0;
	uint32_t              threads    = 0;
	uint64_t              last_seen_ms = 0;
};

struct Boot {
	uint32_t    id          = 0; // kBootIdBit | sequence
	uint32_t    zone_id     = 0;
	uint32_t    instance_id = 0;
	std::string zone;
	std::string host;
	uint64_t    conn        = 0;
	uint32_t    request_id  = 0;
	uint64_t    started_ms  = 0;
	StartReason reason      = StartReason::Boot;
	std::string admin;           // gm_boot: told the outcome
	bool        is_static   = false; // the start's is_static (a retried start sends it again)
	std::string boot_token;          // stable across retries and retained after ZoneUp by the host
	bool        answered    = false; // the host said ok (or exists): it waits for the zone's own registration
	bool        exists      = false; // the host refused it as `exists`: the zone may be one that is ending (an idle
	                                 // timeout or a stop): its zone.stopped sends the start again (ZoneEnded)
	uint32_t    retries     = 0;     // starts sent again after an `exists` (at most kBootRetries)
};

// The starts a boot sends again after `exists` and the zone's zone.stopped (ZoneEnded)
constexpr uint32_t kBootRetries = 2;

// The zone.start of a boot (its zone, ids, reason, is_static and admin)
ZoneStart StartOf(const Boot& b);

class HostList {
public:
	// A hello on connection `conn`. A host of the same name on another connection is replaced (its connection id is
	// returned in `replaced`, 0 when none); that connection's boots stay until Gone is called for it.
	void Hello(uint64_t conn, const HostHello& hello, uint64_t now_ms, uint64_t* replaced = nullptr);
	// The connection went: the host is removed, and every boot on it is removed and returned (they failed). Answered
	// ones too: a boot still here has not registered with world (ZoneUp removes it), and a link that drops is most
	// often a host that died (kill -9, a crash) with its zone threads; kept, they would hand their stale id to every
	// zone-in for kBootKeepMs instead of booting again. A host that lives on says hello again and a new boot finds
	// its zone (`exists`, then the zone's registration).
	std::vector<Boot> Gone(uint64_t conn);
	void Metrics(uint64_t conn, const HostMetrics& m, uint64_t now_ms);
	// zone.started / zone.stopped / zone.boot_failed keep the host's zone list current between metrics
	void Event(uint64_t conn, const ZoneEvent& e, uint64_t now_ms);
	void SetAccepting(uint64_t conn, bool accepting);
	// World's player count for a zone of a host (from the zone server whose launcher is host:<name>)
	void SetPlayers(const std::string& host, uint32_t zone_id, uint32_t instance_id, uint32_t players);

	const HostEntry* Find(const std::string& name) const;
	const HostEntry* FindConn(uint64_t conn) const;
	const std::map<uint64_t, HostEntry>& Hosts() const { return m_hosts; }

	// The zone slots a host has free: max_zones minus its zones and the boots it has in progress (never below 0)
	uint32_t FreeSlots(const HostEntry& h) const;
	// The free zone ports of the host's block minus its zones and boots in progress
	uint32_t FreePorts(const HostEntry& h) const;
	// The sum of the host's zone weights (6.3)
	double Load(const HostEntry& h) const;

	// 6.2 steps 2-3: `preferred` (hs-control's primary, "" none) when it is connected, accepting and has a free slot
	// and port; else the accepting host with free slots and the lowest load, preferring `build` when given, else the
	// preferred hosts (SetPreferredHosts, H5-8) when there are any (ties: the
	// most free slots, then the name). An isolation host (IsIsolation) is chosen only as the preferred host with
	// `only_preferred` (a zone placement isolates there, H5-7); with it nothing else is chosen. Null when none.
	const HostEntry* Choose(const std::string& preferred = "", const std::string& build = "",
	                        bool only_preferred = false) const;
	// H5-7: an isolation host: its hello says so, or hs-control's placement names it (SetIsolationHosts)
	bool IsIsolation(const HostEntry& h) const;
	void SetIsolationHosts(std::vector<std::string> hosts) { m_isolation = std::move(hosts); }
	// H5-8: the hosts on the preferred release (hs-control's placement "prefer": during and after a rolling restart,
	// the hosts of its new release). Without a `build`, Choose prefers them the way it prefers `build`
	void SetPreferredHosts(std::vector<std::string> hosts) { m_preferred = std::move(hosts); }
	bool IsPreferred(const HostEntry& h) const;
	// H5-8: slots kept free for a rolling restart's moves (hs-control's placement "reserve"): Choose sees that many
	// fewer free slots and ports on the host
	void     SetReservedSlots(std::map<std::string, uint32_t> reserve) { m_reserved = std::move(reserve); }
	uint32_t Reserved(const HostEntry& h) const;
	// No accepting host with a free slot
	bool AnyAvailable() const { return Choose() != nullptr; }

	// --- boots in progress ---

	// The boot of this zone and instance in progress (kept kBootKeepMs), else null
	const Boot* Booting(uint32_t zone_id, uint32_t instance_id, uint64_t now_ms) const;
	const Boot* FindBoot(uint32_t boot_id) const;
	// A new boot on `host` (its id and request id are set here)
	const Boot& StartBoot(const HostEntry& host, const ZoneStart& start, uint64_t now_ms);
	// The host's reply to a boot's zone.start: ok marks it answered (it stays until the zone registers or it expires);
	// a refusal or failure removes it and returns it. `exists` keeps it too (marked exists): the zone is there or on
	// its way and registers, or it is ending and its zone.stopped comes (ZoneEnded).
	std::optional<Boot> Answer(uint64_t conn, uint32_t request_id, const Reply& reply);
	// zone.stopped of a zone on that connection, for a boot of it the host has answered. A boot refused as `exists`
	// (the zone was ending as it came) is started again: `retry` is set, the boot gets a new request id and start
	// time and is returned (send StartOf(it) with its request id); after kBootRetries, or for a boot the host took
	// (ok: its zone ended before it registered), it is removed and returned with `retry` false (it failed). A boot
	// not answered yet is left alone (the host answers it after the stop: its slot is free by then).
	std::optional<Boot> ZoneEnded(uint64_t conn, uint32_t zone_id, uint32_t instance_id, const std::string& zone,
	                              uint64_t now_ms, bool& retry);
	// The zone registered with world (its ZoneServer::SetZone): the boot is done and removed (returned)
	std::optional<Boot> ZoneUp(uint32_t zone_id, uint32_t instance_id);
	// zone.boot_failed for a boot of that zone on that connection: removed and returned
	std::optional<Boot> BootFailed(uint64_t conn, uint32_t zone_id, uint32_t instance_id, const std::string& zone);
	// The boots older than kBootKeepMs, removed (their players are left to World:ZoneAutobootTimeoutMS)
	std::vector<Boot> Expire(uint64_t now_ms);
	size_t BootCount() const { return m_boots.size(); }

private:
	HostEntry* FindConnMut(uint64_t conn);
	uint32_t   PendingOn(uint64_t conn) const;

	std::map<uint64_t, HostEntry> m_hosts; // by connection
	std::vector<Boot>             m_boots;
	std::vector<std::string>      m_isolation; // H5-7: isolation hosts by hs-control's placement
	std::vector<std::string>      m_preferred; // H5-8: hosts of the preferred release
	std::map<std::string, uint32_t> m_reserved; // H5-8: slots kept for a rolling restart's moves
	uint32_t                      m_next_boot    = 1;
	uint32_t                      m_next_request = 1;
};

// --- World's routing of the boot paths (6.2's table) ---

// ServerOP_ZoneToZoneRequest from the egress zone when the ingress zone is not running: TriggerBootup's id gives the
// egress its response (1: booting, 0: no server), and the ingress server is FindByID's (null for a host boot's id, so
// nothing goes to an ingress that is not loaded: today's booting ingress drops the packet anyway).
template <typename Find>
auto ZoneToZoneBoot(uint32_t boot_id, Find find) -> std::pair<uint8_t, decltype(find(boot_id))>
{
	if (boot_id == 0) {
		return {0, nullptr};
	}
	return {1, IsBootId(boot_id) ? nullptr : find(boot_id)};
}

} // namespace hs::hosts
