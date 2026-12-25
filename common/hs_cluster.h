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
#ifndef HS_COMMON_CLUSTER_H
#define HS_COMMON_CLUSTER_H

// The HsCluster link between world and the zone hosts (docs/server/world-ha.md 2.1, 3.5, 3.6, 4.4; slice W5-3).
// One ServerOP, ServerOP_HsCluster (0x47C8, common/servertalk.h), carries one envelope, little-endian:
//
//   0  u32 magic       0x4c435348 ("HSCL")
//   4  u16 format      1
//   6  u16 status      0
//   8  u32 request_id  0 unless a reply is expected
//   12 u32 json_len    at most 1 MiB
//   16 json_len bytes  one JSON object, UTF-8: {"op": "...", ...}
//
// W's ops (zone-hosts.md adds H's in H5-5c):
//   world.hello        world -> host, first thing on every connection: world_epoch, holder_id, build, warm, and the
//                      id world gave this connection (zone_server_id; a local #reload names it); resume_metrics
//                      (C5-8): world takes the zones' resume.metrics
//   resume.metrics     host -> world (C5-8, common/hailstone/resume_metrics.h), only to a world whose hello said so
//   zone.resync        host -> world, one per running zone after an accepted world.hello (4.4 step 3)
//   zone.reload.result host -> world, exact numbered reload generations and post-run outcome on that zone connection
//   world.resync_done  world -> host, when world's resync wait is over (4.4 step 4); the host refreshes cross-zone
//                      groups and raids from the DB and sends its LFP entries again (4.4 step 6)
//   world.handover     world -> host, before a planned handover's RELEASE_LOCK: the host holds world-bound messages
//                      until the next accepted world.hello, for at most hold_ms (hot-patch-ops.md 8.2 R-W4)
//
// Also the logic both ends run, without sockets, clocks or SQL, for tests/hs_cluster_protocol_test.h: the host's epoch
// record, the handover hold, world's resync wait and clock vote, and the handover's decision and order.

#include "common/json/json.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace hs::cluster {

constexpr uint32_t kMagic      = 0x4c435348; // "HSCL" little-endian
constexpr uint16_t kFormat     = 1;
constexpr size_t   kHeaderSize = 16;
constexpr size_t   kMaxJson    = 1024 * 1024;

namespace op {
constexpr const char* kWorldHello    = "world.hello";
constexpr const char* kZoneResync    = "zone.resync";
constexpr const char* kResyncDone    = "world.resync_done";
constexpr const char* kWorldHandover = "world.handover"; // also hs-control -> world on HsControl, with a reply
constexpr const char* kPlayerActionEpoch = "player.action.epoch"; // W -> H: deadline and leader-epoch validation
constexpr const char* kPlayerInspect = "player.inspect.v1"; // W -> H: bounded live inventory inspection
constexpr const char* kReloadResult = "zone.reload.result"; // H -> W: exact generations and post-run outcome
} // namespace op

// --- The envelope ---

struct Envelope {
	uint16_t    status     = 0;
	uint32_t    request_id = 0;
	std::string json;
};

// The packet's bytes. False (and nothing written) when the JSON is over kMaxJson.
bool Encode(const Envelope& envelope, std::string& out, std::string* error = nullptr);
// A body object to the packet's bytes (Dump, then Encode).
bool EncodeBody(const nlohmann::json& body, std::string& out, std::string* error = nullptr);
// Checks the header, the size (exactly 16 + json_len) and that the JSON is one object with a string "op". False with
// `error` set otherwise; the receiver drops the packet and logs it.
bool Decode(const void* data, size_t size, Envelope& out, nlohmann::json& body, std::string& op, std::string& error);

// --- world.hello ---

struct WorldHello {
	uint64_t    world_epoch    = 0; // 0: world has no epoch yet (hs_counters missing at a first boot)
	std::string holder_id;
	std::string build;
	bool        warm           = false; // W5-4b's warm boot; false until cluster.warm_boot exists
	uint32_t    zone_server_id = 0;     // world's id for this connection (ZoneServer::GetID)
	// C5-8: world takes the zones' resume.metrics reports (common/hailstone/resume_metrics.h). Absent (false) from a
	// world built before C5-8, so a newer zone sends them only to a world that reads them (a hot patch can run zones
	// of a newer build against an older world, which would warn on every report)
	bool        resume_metrics = false;
	// A world built before Logs reload receipts omits this. A newer zone reports the Logs handler only when true.
	bool        logs_reload_receipts = false;
};
nlohmann::json HelloJson(const WorldHello& hello);
bool ParseHello(const nlohmann::json& body, WorldHello& out, std::string& error);

struct ReloadResult {
	uint64_t              world_epoch    = 0;
	uint32_t              zone_server_id = 0;
	uint32_t              type           = 0;
	bool                  succeeded      = false;
	std::vector<uint64_t> generations;
};
nlohmann::json ReloadResultJson(const ReloadResult& result);
// Validates a receipt against its direct ZoneServer connection and current World epoch.
bool ParseReloadResult(const nlohmann::json& body, uint64_t expected_epoch, uint32_t expected_zone_server_id,
	                   ReloadResult& out, std::string& error);

enum class ReloadState : uint8_t { Pending, Succeeded, Failed, Unknown };
const char* ReloadStateName(ReloadState state);

struct ReloadZoneStatus {
	uint32_t    zone_server_id = 0;
	ReloadState state = ReloadState::Pending;
};

struct ReloadStatus {
	uint64_t                       world_epoch = 0;
	uint64_t                       generation = 0;
	uint32_t                       type = 0;
	bool                           world_succeeded = true;
	uint64_t                       started_ms = 0;
	uint64_t                       timeout_ms = 0;
	std::map<uint32_t, ReloadZoneStatus> zones;
};

class ReloadBook {
public:
	static constexpr uint64_t kReceiptTimeoutMs = 30000;
	static constexpr size_t kMaxEntries = 128;

	// Starts one numbered reload result. Reporting peers start Pending; peers that cannot speak this protocol start Unknown.
	bool Begin(uint64_t world_epoch, uint64_t generation, uint32_t type, bool world_succeeded,
	           const std::vector<uint32_t>& reporting_peers, const std::vector<uint32_t>& untracked_peers, uint64_t now_ms);
	// Accepts only an expected peer's result for this epoch, generation and type. Duplicate results are ignored;
	// a timed-out receipt may still resolve an unknown status while its generation remains in the bounded book.
	bool Report(uint64_t world_epoch, uint32_t zone_server_id, uint32_t type, uint64_t generation, bool succeeded);
	void Gone(uint32_t zone_server_id);
	std::optional<ReloadStatus> Status(uint64_t generation, uint64_t now_ms);
	nlohmann::json StatusJson(uint64_t generation, uint64_t now_ms);

private:
	std::map<uint64_t, ReloadStatus> entries_;
};

// The highest world epoch a host has seen, for the whole process (every zone's world link of a host shares it). Seeded
// at start from hs_counters.world_epoch (3.5), so a restarted host refuses a lower world too.
class EpochRecord {
public:
	struct Verdict {
		bool        accept  = false;
		bool        raised  = false; // the record moved up to this epoch
		uint64_t    highest = 0;     // the record after the call
		std::string reason;          // why refused
	};
	// Raises the record to `epoch` (never lowers it).
	void Seed(uint64_t epoch);
	// A world.hello's epoch: refused when below the record, or 0 once the record is above 0; otherwise accepted and the
	// record raised to it. Safe from several threads.
	Verdict Offer(uint64_t epoch);
	uint64_t Highest() const { return m_highest.load(); }

private:
	std::atomic<uint64_t> m_highest{0};
};

// The process's record (zone hosts).
EpochRecord& ProcessEpochRecord();

// The SQL a host reads its seed with (player schema): one row, one column, or none before W5-2's migration.
std::string ReadWorldEpochSql();

// --- world.handover on the host: the hold (hot-patch-ops.md 8.2 R-W4) ---

constexpr uint64_t kHandoverHoldMs = 10000;            // the longest a host holds world-bound messages
constexpr size_t   kHoldMaxBytes   = 4 * 1024 * 1024;  // and the most it keeps; a message past this is dropped

class HandoverHold {
public:
	struct Held {
		uint16_t    opcode = 0;
		std::string data;
	};
	enum class Add { Held, Full, NotHolding };

	// world.handover arrived: hold from now until Release, at most hold_ms (capped at kHandoverHoldMs; 0 gives the cap).
	// A second handover during a hold keeps what is held and moves the deadline.
	void Begin(uint64_t now_ms, uint64_t hold_ms);
	bool Holding() const { return m_holding; }
	// A world-bound message while holding. Full: over kHoldMaxBytes, the caller drops it (counted in Dropped).
	Add Hold(uint16_t opcode, const void* data, size_t size);
	// The next world.hello was accepted: the held messages in the order they came, and the hold ends.
	std::vector<Held> Release();
	// Past the deadline: the held messages are dropped and the hold ends. Returns how many were dropped (0 when not
	// holding or not yet due).
	size_t Expire(uint64_t now_ms);

	size_t Count() const { return m_held.size(); }
	size_t Bytes() const { return m_bytes; }
	size_t Dropped() const { return m_dropped; } // refused as Full during this hold

private:
	bool              m_holding  = false;
	uint64_t          m_deadline = 0;
	size_t            m_bytes    = 0;
	size_t            m_dropped  = 0;
	std::vector<Held> m_held;
};

nlohmann::json HandoverJson(uint64_t world_epoch, const std::string& holder_id, uint64_t hold_ms);
// The hold time a host takes from a world.handover (a missing or bad field gives kHandoverHoldMs).
uint64_t HandoverHoldMs(const nlohmann::json& body);

// --- zone.resync (4.4 step 3) ---

struct EqClock {
	uint8_t  hour     = 0;
	uint8_t  minute   = 0;
	uint8_t  day      = 0;
	uint8_t  month    = 0;
	uint32_t year     = 0;
	int64_t  realtime = 0; // start_realtime, unix seconds
	bool operator==(const EqClock& o) const
	{
		return hour == o.hour && minute == o.minute && day == o.day && month == o.month && year == o.year &&
			realtime == o.realtime;
	}
	bool operator!=(const EqClock& o) const { return !(*this == o); }
};

struct ResyncPlayer {
	uint32_t char_id    = 0;
	uint32_t account_id = 0;
	uint32_t lsid       = 0;
	uint32_t group_id   = 0;
	uint32_t raid_id    = 0;
	uint32_t guild_id   = 0;
	bool     trader     = false;
	bool     buyer      = false;
	bool     lfp        = false;
	uint8_t  afk        = 0;
};

// A group or raid with members in the reporting zone.
struct ResyncParty {
	uint32_t              id             = 0;
	uint32_t              leader_char_id = 0; // 0 when the leader is not in this zone
	std::string           leader_name;
	std::vector<uint32_t> members;            // char ids in this zone
};

constexpr size_t kMaxResyncPlayers  = 4000;
constexpr size_t kMaxResyncParties  = 4000;
constexpr size_t kMaxGroupMembers   = 6;
constexpr size_t kMaxRaidMembers    = 72;

struct ZoneResync {
	uint32_t                  zone_id        = 0;
	uint32_t                  instance_id    = 0;
	std::string               holder_id;
	uint64_t                  holder_epoch   = 0;
	uint64_t                  world_epoch    = 0; // the hello this answers
	uint32_t                  zone_server_id = 0; // the id the zone had before this hello (logged)
	std::optional<EqClock>    eq_clock;           // none while the zone has no time yet
	std::vector<ResyncPlayer> players;
	std::vector<ResyncParty>  groups;
	std::vector<ResyncParty>  raids;
	uint32_t                  group_id_next  = 0; // logged; the DB counter is authoritative (W5-2)
	uint32_t                  group_id_last  = 0;
	// W5-4b: the optional world -> zone ops this zone's build takes (world sends client.intent only to a zone that
	// lists it; a zone built before W5-4b sends no "takes", and world then writes those character changes itself)
	std::vector<std::string>  takes;
};
constexpr size_t kMaxResyncTakes = 32;
nlohmann::json ResyncJson(const ZoneResync& resync);
bool ParseResync(const nlohmann::json& body, ZoneResync& out, std::string& error);

struct ResyncDone {
	uint64_t world_epoch    = 0;
	uint32_t zone_server_id = 0;
	bool     clock_adopted  = false; // world took the zones' clock
};
nlohmann::json ResyncDoneJson(const ResyncDone& done);
bool ParseResyncDone(const nlohmann::json& body, ResyncDone& out, std::string& error);

// --- World: the resync wait (4.4 step 4) ---

struct WaitTiming {
	uint64_t min_ms = 3000;  // reconnecting zones get this long to show up, even when every known zone answered
	uint64_t max_ms = 10000; // the wait ends here whoever is missing
};

// From world's first main-loop pass as leader. The zones world should hear from are, until zone-hosts.md's
// hs_zone_placement exists (H5-7), the zone servers connected now that run a zone. W5-4b adds the grace period.
class ResyncWait {
public:
	explicit ResyncWait(WaitTiming timing = {}) : m_timing(timing) {}
	void Start(uint64_t now_ms);
	bool Started() const { return m_started; }
	bool Over() const { return m_over; }
	// A zone server's zone.resync arrived.
	void Resynced(uint32_t zone_server_id);
	// A zone server went away.
	void Gone(uint32_t zone_server_id);
	bool HasResynced(uint32_t zone_server_id) const { return m_resynced.count(zone_server_id) != 0; }
	const std::set<uint32_t>& ResyncedSet() const { return m_resynced; }
	// The zone servers of `expected` that have not resynced.
	std::vector<uint32_t> Missing(const std::vector<uint32_t>& expected) const;
	// True once the wait should end: max_ms passed, or min_ms passed and nobody of `expected` is missing.
	bool Due(uint64_t now_ms, const std::vector<uint32_t>& expected) const;
	void Finish() { m_over = true; }

private:
	WaitTiming         m_timing;
	bool               m_started = false;
	bool               m_over    = false;
	uint64_t           m_start   = 0;
	std::set<uint32_t> m_resynced;
};

// The zones' clocks (4.4 step 5): world adopts the one most zones reported (they all got it from the old world). A tie
// goes to the clock reported first. One vote per zone (VoteKey: zone and instance), so a zone that reconnects during
// the wait under a new zone server id is not counted twice. A zone whose time is localized sends no clock.
class ClockVote {
public:
	static uint64_t VoteKey(uint32_t zone_id, uint32_t instance_id)
	{
		return (static_cast<uint64_t>(zone_id) << 32) | instance_id;
	}
	// False (not counted) when `key` has voted already.
	bool Add(uint64_t key, const EqClock& clock);
	std::optional<EqClock> Winner() const;
	size_t Votes() const { return m_votes; }
	// How many different clocks were reported: above 1, some zones run a clock world did not adopt.
	size_t Distinct() const { return m_counts.size(); }

private:
	std::vector<std::pair<EqClock, size_t>> m_counts; // in order of first report
	std::set<uint64_t>                      m_keys;
	size_t                                  m_votes = 0;
};

// The guild members to mark online again (4.4 step 4): the reported players with a guild, ascending, distinct.
std::vector<uint32_t> GuildOnlineIds(const std::vector<ZoneResync>& resyncs);
// UPDATE guild_members SET online = 1 for those ids whose row is 0. Empty for no ids.
std::string GuildOnlineSql(const std::vector<uint32_t>& char_ids);

// --- World: world.handover (hs-control -> world, with a reply; world -> hosts) ---

constexpr int64_t kStandbyFreshMs = 5000; // a standby's row heartbeated within this is ready (R-W2)

struct StandbyRow {
	std::string holder_id;
	int64_t     age_ms = 0; // NOW(3) - heartbeat_at, by the DB clock
};
// The standby world rows other than `self` with their heartbeat age.
std::string StandbySql(const std::string& self);

struct HandoverRequest {
	bool        force = false; // no standby needed (a single world under a supervisor that restarts it)
	std::string admin;         // who asked, for the log
	std::string source;
};
bool ParseHandoverRequest(const nlohmann::json& body, HandoverRequest& out, std::string& error);

struct HandoverDecision {
	bool        ok = false;
	std::string reason;  // refused: why
	std::string standby; // the ready standby, if any
};
// `standbys` nullopt: the query failed. Refused when this world does not lead, a handover is running already, or no
// standby heartbeated within kStandbyFreshMs (unless forced).
HandoverDecision DecideHandover(
	bool leader,
	bool already,
	const std::optional<std::vector<StandbyRow>>& standbys,
	const HandoverRequest& request
);

// The handover's steps in their order (RunHandover). World implements them; the tests record them.
class HandoverSteps {
public:
	virtual ~HandoverSteps() = default;
	// Refused: the reply only, nothing else happens.
	virtual void Refuse(const std::string& reason) = 0;
	// world.handover to every zone server; returns how many. World keeps running (it still holds the lock) so that
	// what a zone sent before it read world.handover is handled, not lost.
	virtual size_t SendToHosts(const nlohmann::json& body) = 0;
	// From here on world's main loop does nothing, and zone and hs-control messages are dropped.
	virtual void StopProcessing() = 0;
	// The last writes as leader: the EQ time, the player event logs queued so far (written now, not at their timer).
	virtual void SaveState() = 0;
	// Runs `fn` after `ms` on world's event loop (time for the sockets to send and receive what was queued).
	virtual void After(uint64_t ms, std::function<void()> fn) = 0;
	// RELEASE_LOCK and the hs_holders row's role to 0 (WorldLeader::Stop).
	virtual void ReleaseLock() = 0;
	// The reply "done": the lock is released and the process is exiting.
	virtual void ReplyDone(size_t hosts) = 0;
	virtual void Exit(int code) = 0;
};

// The hosts' world.handover is on the wire and every host has read it (it holds from then on) before world stops
// taking their messages; a zone reads world's socket between frames, so this covers the latency plus a frame.
constexpr uint64_t kHandoverFlushMs = 250;
constexpr uint64_t kReplyFlushMs    = 100; // the reply is on the wire before the exit

// Refused: Refuse. Otherwise SendToHosts, then after kHandoverFlushMs StopProcessing, SaveState, ReleaseLock and
// ReplyDone, then after kReplyFlushMs Exit(0).
void RunHandover(HandoverSteps& steps, const HandoverDecision& decision, const nlohmann::json& host_message);

} // namespace hs::cluster

#endif // HS_COMMON_CLUSTER_H
