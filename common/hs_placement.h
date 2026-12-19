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

// Placement (docs/server/zone-hosts.md 6.3, 6.4; slice H5-7): hs-control owns the policy and the two runtime tables,
// and pushes a summary to world. Pure: no socket, clock, DB or log here, so the unit tests (tests/placement_test.h)
// drive every rule.
//
//   hs_zone_hosts       one row per zone host (name = the host's hello name), its capacity, block, state (starting,
//                       up, draining, down, failed), isolation flag and drain deadline. Written by hs-control from the
//                       hosts' hellos, link losses, drains and hs-node's crash-loop stops.
//   hs_zone_placement   one row per zone and instance: primary (where it runs, or for a pinned or isolated zone where it
//                       boots next), backup (the lowest-load other host, on another machine when there is one; S's
//                       continuous copies use it), pinned, static, weight (5-minute average), moved_at, isolated.
//                       A dynamic zone's row goes when the zone stops (unless pinned or isolated); a static zone keeps
//                       its row, so it boots on its primary again.
//
// Both are runtime tables (kRuntime in common/database/db_roles.cpp): losing them only resets placement, which is
// rebuilt from the hosts' hellos.
//
// Rules:
//   weight of a zone   1 + players / 10 + npcs / 200 + tick_p95_ms / 5, averaged over 5 minutes (WeightAverager)
//   busy zone          40 players or more, or a tick p95 of 20 ms or more
//   primary (new zone) the lowest-load connected, accepting, non-isolation host with a free slot and, for a busy zone,
//                      a free busy slot (ties: the most free slots, then the name)
//   backup             the lowest-load connected, accepting, non-isolation host other than the primary, on another
//                      machine when one exists
//   rebalancing        every 60 s: when the busiest host's load is over 1.5 x the mean, or a host is over a cap, the
//                      lightest zone whose move fixes it, at most one move per host per 5 minutes and never a zone
//                      moved in the last 10 minutes; pinned and isolated zones never. Before planned moves exist
//                      (S5-17) this is advice only: new boots are steered by world's own lowest-load choice.
//   isolation          an isolated zone boots only on an isolation host (max_zones 1); no other zone and no backup
//                      role is placed there. The isolation host is one that is free, preferring the backup's machine
//   counted crashes    a crash counts against a zone only when its crash record or tick page names one and it is not
//                      a fencing exit (75 world, 76 zone host), a stop that was asked for, or a watchdog:db abort
//                      (S5-21's automatic isolation reads CountedZone)
//   drain              the host owns its deadline (zone_host.defaults.drain_deadline_seconds, 900): warnings to the
//                      players at 5 and 1 minutes before (one at once when the drain is shorter), then every zone
//                      still on it stops with Stop{shutdown} (each player is saved and zones back in elsewhere)

#include "common/json/json.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace hs::placement {

constexpr const char* kHostsTable     = "hs_zone_hosts";
constexpr const char* kPlacementTable = "hs_zone_placement";

// Custom migrations (phase expand), runtime schema. The checks are SHOW CREATE TABLE of the bare name (qualified to
// the runtime schema on a split server, as hs_process_events' check is to the logs schema), condition "empty".
extern const char* const kCreateHostsSql;
extern const char* const kCreatePlacementSql;
inline constexpr const char* kHostsMigrationCheck     = "SHOW CREATE TABLE `hs_zone_hosts`";
inline constexpr const char* kPlacementMigrationCheck = "SHOW CREATE TABLE `hs_zone_placement`";

// --- numbers (zone-hosts.md 5, 6.3) ---

constexpr int64_t  kRebalanceEveryS   = 60;
constexpr double   kRebalanceRatio    = 1.5;
constexpr int64_t  kHostMoveGapS      = 300; // at most one move per host per 5 minutes
constexpr int64_t  kZoneMoveGapS      = 600; // never a zone moved in the last 10 minutes
constexpr int64_t  kWeightWindowS     = 300; // weights averaged over 5 minutes
constexpr uint32_t kBusyPlayers       = 40;
constexpr double   kBusyTickP95Ms     = 20.0;
constexpr uint32_t kDrainDeadlineS    = 900; // zone_host.defaults.drain_deadline_seconds
constexpr uint32_t kDrainDeadlineMaxS = 86400;
constexpr uint32_t kIsolationMaxZones = 1;

namespace state {
constexpr const char* kStarting = "starting";
constexpr const char* kUp       = "up";
constexpr const char* kDraining = "draining";
constexpr const char* kDown     = "down";
constexpr const char* kFailed   = "failed";
} // namespace state

// "qeynos2" or "qeynos2@5"; the key of a zone and instance when the name is not known is "#<id>@<instance>"
std::string ZoneText(const std::string& zone, uint32_t instance_id);
std::string ZoneKey(uint32_t zone_id, uint32_t instance_id);

double ZoneWeight(uint32_t players, uint32_t npcs, double tick_p95_ms);
bool   IsBusy(uint32_t players, double tick_p95_ms);

// --- hs_zone_hosts ---

struct HostRow {
	std::string name;
	std::string machine;
	std::string address;
	std::string local_address;
	uint32_t    port_low       = 0;
	uint32_t    port_high      = 0;
	uint32_t    resume_port    = 0;
	std::string build;
	uint32_t    pid            = 0;
	uint32_t    max_zones      = 0;
	uint32_t    max_busy_zones = 0;
	std::string state          = state::kUp;
	bool        isolation      = false;
	int64_t     drain_deadline = 0; // unix seconds, 0 none
	int64_t     started_at     = 0; // unix seconds of the hello of this run
	int64_t     last_seen      = 0;
	std::string node;               // hs-node's id and process name for the host ("" started by hand)
	std::string process;
};
// A host's hello (as common/hs_host_protocol.h HelloJson writes it) as a row: state up, or draining when it does not
// accept (it keeps its drain_left_s as the deadline)
// `hello`: a hello, or HostLinks' host JSON (its `since`, the hello's time, becomes started_at; else `now`)
HostRow HostRowFromHello(const nlohmann::json& hello, int64_t now);
// INSERT ... ON DUPLICATE KEY UPDATE, every string through `escape` (DBcore::Escape)
std::string UpsertHostSql(const HostRow& row, const std::function<std::string(const std::string&)>& escape);
// state (and last_seen) only; drain_deadline is cleared unless the state is draining
std::string HostStateSql(const std::string& name, const std::string& state, int64_t drain_deadline, int64_t now,
                         const std::function<std::string(const std::string&)>& escape);

// --- hs_zone_placement ---

struct Placement {
	uint32_t    zone_id     = 0;
	uint32_t    instance_id = 0;
	std::string zone;              // the short name (not in the design's column list: for hsctl and the GUI)
	std::string primary;
	std::string backup;
	bool        pinned      = false;
	bool        is_static   = false;
	double      weight      = 1.0;
	int64_t     moved_at    = 0;   // unix seconds of its last planned move (0 never)
	bool        isolated    = false;
	int64_t     updated_at  = 0;

	std::string Key() const { return ZoneKey(zone_id, instance_id); }
	bool operator==(const Placement& o) const;
};
nlohmann::json PlacementJson(const Placement& p);
bool           ParsePlacement(const nlohmann::json& j, Placement& out, std::string& error);

std::string UpsertPlacementSql(const Placement& p, const std::function<std::string(const std::string&)>& escape);
std::string DeletePlacementSql(uint32_t zone_id, uint32_t instance_id);
// SELECT of every row; PlacementFromRow takes its columns in that order (null columns as "")
extern const char* const kSelectPlacementSql;
Placement PlacementFromRow(const std::vector<std::string>& columns);

// --- the hosts and zones as hs-control sees them ---

struct ZoneLoad {
	std::string zone;
	uint32_t    zone_id     = 0;
	uint32_t    instance_id = 0;
	uint32_t    players     = 0;
	uint32_t    npcs        = 0;
	double      tick_p95_ms = 0;
	double      weight      = 1.0; // the 5-minute average
	bool        busy        = false;
	bool        is_static   = false;
	std::string Key() const { return ZoneKey(zone_id, instance_id); }
};

struct HostView {
	std::string           name;
	std::string           machine;
	bool                  connected      = false;
	bool                  accepting      = false;
	bool                  isolation      = false;
	uint32_t              max_zones      = 0;
	uint32_t              max_busy_zones = 0;
	std::vector<ZoneLoad> zones;

	double   Load() const;
	uint32_t BusyZones() const;
	uint32_t FreeSlots() const;
	bool     Usable() const { return connected && accepting && !isolation; }
};

// The hosts of HostLinks::Json()["hosts"] (each host's hello, zones and metrics as kept) with world's zone list
// (WorldLink's state zones: players per zone and instance) for the players, and the averaged weights
std::vector<HostView> HostsFrom(const nlohmann::json& hosts, const nlohmann::json& world_zones);

// Weights averaged over kWeightWindowS per zone key
class WeightAverager {
public:
	void   Add(const std::string& key, int64_t now, double weight);
	double Average(const std::string& key, int64_t now, double fallback = 1.0) const;
	void   Forget(const std::string& key) { m_samples.erase(key); }
	size_t Size() const { return m_samples.size(); }

private:
	std::map<std::string, std::vector<std::pair<int64_t, double>>> m_samples;
};

// The primary for a new zone; null when no host can take it
const HostView* ChoosePrimary(const std::vector<HostView>& hosts, bool busy);
// The backup of a zone running on `primary`; null when there is no other usable host
const HostView* ChooseBackup(const std::vector<HostView>& hosts, const std::string& primary);
// The isolation host for zone `key`: a connected isolation host that runs no other zone and that no other isolated
// placement names, preferring `prefer_machine`; one already named for `key` is kept. Null when none is free.
const HostView* ChooseIsolationHost(const std::vector<HostView>& hosts, const std::vector<Placement>& rows,
                                    const std::string& key, const std::string& prefer_machine);

// --- rebalancing ---

struct MoveAdvice {
	bool        any = false;
	std::string zone;
	uint32_t    zone_id     = 0;
	uint32_t    instance_id = 0;
	std::string from;
	std::string to;
	double      weight = 0;
	std::string reason; // "load" (over 1.5 x the mean) or "cap" (zones or busy zones over the host's caps)
	std::string note;   // why nothing is advised when a host is over: windows, pinned zones, no target
};
// `host_moved`: the unix time of each host's last move (from or to). Zones' moved_at come from `rows`.
MoveAdvice Rebalance(const std::vector<HostView>& hosts, const std::vector<Placement>& rows,
                     const std::map<std::string, int64_t>& host_moved, int64_t now);
nlohmann::json MoveAdviceJson(const MoveAdvice& m);

// --- the recompute hs-control runs (events and every 60 s) ---

struct Recomputed {
	std::vector<Placement>   upsert; // rows new or changed
	std::vector<Placement>   remove; // rows of zones that ended (dynamic, not pinned, not isolated)
	bool                     changed = false;
};
// Brings `rows` up to date with the running zones: a running zone's primary is the host it runs on (an isolated zone
// on a host that is not an isolation host keeps its isolation host: it moves at its next boot; a zone not isolated
// that runs on an isolation host, cleared but not stopped yet, names none); its backup is kept while still
// a usable host other than the primary on another machine when one exists, else chosen again; weights are the
// averages; rows of dynamic zones no longer running anywhere go unless pinned or isolated. `rows` is changed in place.
Recomputed Recompute(const std::vector<HostView>& hosts, std::map<std::string, Placement>& rows, int64_t now);

// --- counted crashes (S5-21 reads it) ---

// The zone a proc.exit (hs-node's event) counts against: "" for a fencing exit (status 75 or 76, reason fenced), a stop,
// a watchdog:db abort, or an exit whose crash record and tick page name no zone
std::string CountedZone(const nlohmann::json& proc_exit);

// --- the push to world (op "placement" on hs-control's world link, ServerOP_HsControlRequest) ---

constexpr const char* kOpPlacement = "placement";

struct Push {
	std::vector<Placement>   zones;
	std::vector<std::string> isolation_hosts;
	std::vector<std::string> draining;
	int64_t                  at = 0;
	// H5-8: the hosts of the preferred release (a rolling restart's new release): world boots a zone with no primary
	// on one of them when one can take it. Absent or empty: no preference (a world before H5-8 ignores the key)
	std::vector<std::string> prefer;
	// H5-8: slots world keeps free on a host for zones a rolling restart is moving there (host -> count): world's own
	// boots see that many fewer free slots and ports on it, so new zones cannot take the room the moves need. A host
	// named here is also left out of `prefer` until its pair is done. Absent: none
	std::map<std::string, uint32_t> reserve;
};
nlohmann::json PushJson(const Push& p);
bool           ParsePush(const nlohmann::json& body, Push& out, std::string& error);

// Where world boots a zone (zone-hosts.md 6.2 step 2): an isolated zone only on its primary; a pinned or static zone
// on its primary when it can take it; any other zone by world's own choice ("")
struct BootHint {
	std::string preferred;
	bool        only = false;
};
BootHint HintFor(const Push& push, uint32_t zone_id, uint32_t instance_id);

// --- the drain's deadline on the host ---

// Seconds before the deadline at which players are warned (zone-hosts.md 6.3)
constexpr uint32_t kDrainWarnings[] = {300, 60};

enum class DrainStep : uint8_t { None, Warn, Deadline };
// What the host does now for a drain whose deadline is `deadline_ms` (monotonic): a warning when a warning point was
// crossed since the last one (`warned` keeps the points done; several crossed at once give one warning), the deadline
// once. `left_s` is the seconds left (rounded up).
DrainStep NextDrainStep(uint64_t deadline_ms, uint64_t now_ms, uint32_t& warned, bool& deadline_done, uint32_t& left_s);
// The players' warning
std::string DrainWarning(uint32_t left_s);

} // namespace hs::placement
