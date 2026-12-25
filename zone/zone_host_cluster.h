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

// The zone host's side of H's ops (docs/server/zone-hosts.md 6.1; slices H5-5c and H5-6; ops and fields in
// common/hs_host_protocol.h). The host thread owns it: the links' threads (zone/host_world_link.h) hand it what world
// and hs-control sent, the driver's report hook hands it the zone threads' reports, and it answers through a send hook
// per peer. No socket, clock or log here, so tests drive it with a Driver of stand-in zones.
//
// Two peers (H5-6): world on the HsCluster link (HSCL), and hs-control on the ZoneHost link of its port 3011 (THSC).
// Both send the same requests; each request is answered on the link it came on. The zone events and metrics go to
// every peer that took the host: world after an accepted world.hello, hs-control as soon as the link is up (the host
// says hello to it at once: hs-control has no epoch to check). Drain, undrain and shutdown are the host's, whoever
// asked.
//
//   world.hello   the epoch is checked against the process's record (common/hs_cluster.h EpochRecord): accepted,
//                 the host says `hello` (its block, caps and zones); refused, the link is not used (every request
//                 refused world_refused) until a newer world's hello
//   zone.start    DecideStart (draining, exists, full, no_port), then Driver::Start; answered at the zone thread's
//                 started (ok, port) or boot_failed (failed boot_failed) report. start_from is refused (unsupported):
//                 loading from state is the move designs' (S5-17, S5-20)
//   zone.stop     Stop{kind}; answered when the thread has ended, or refused (its done report) at once
//   zone.pause, zone.hold, zone.resume, zone.abort   H5-4b's commands; answered with the done report
//   host.drain, host.undrain, host.shutdown, host.log_level
//   reports       zone.started, zone.stopped, zone.boot_failed, zone.held, zone.unpaused (any resume: kind is the
//                 reason), and the watchdog's zone.stuck and zone.db_stall
//   Tick          metrics every kMetricsEveryMs while world accepted the host

#include "common/hs_cluster.h"
#include "common/hs_host_protocol.h"
#include "common/hs_zone_watch.h"
#include "zone/zone_host.h"
#include "zone/position.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>

namespace hs::zonehost {

inline constexpr uint64_t kMetricsEveryMs = 5000;

// The two links a host keeps (zone-hosts.md 6.1)
enum class Peer : uint8_t { World = 0, Control = 1 };
inline constexpr size_t kPeers = 2;
const char *PeerName(Peer p); // "World", "hs-control"

// What the host says of itself in hello (the block and the cap come from the driver)
struct ClusterIdentity {
	std::string host;
	std::string machine;
	std::string build;
	uint32_t    pid            = 0;
	std::string address;
	std::string local_address;
	uint32_t    max_busy_zones = 2; // zone_host.defaults.max_busy_zones (reported; counted with H5-7's weights)
	std::string node;               // HS_NODE_ID: hs-node's id ("" when started by hand)
	std::string process;            // HS_NODE_NAME: hs-node's name for the host (zonehost-<n>)
	bool        isolation = false;  // H5-7: zone_host.hosts.<n>.isolation (said in hello)
	uint32_t    drain_deadline_s = 900; // H5-7: zone_host.defaults.drain_deadline_seconds (a drain that gives none)
	std::string release;                // H5-8: the release folder the host runs from ("" a build folder)
};

class ClusterOps {
public:
	using SendFn     = std::function<void(const nlohmann::json &body, uint32_t request_id, hs::hosts::Status status)>;
	using LogFn      = std::function<void(bool warning, const std::string &line)>;
	// host.log_level: false with why when the category or level is not one the process has
	using LogLevelFn = std::function<bool(const std::string &category, int level, std::string &why)>;
	// host.shutdown{kind}: the default (no hook) refuses new starts and stops every zone with that kind
	using ShutdownFn = std::function<void(zone_thread::StopKind kind)>;
	// the process's numbers for metrics (rss_kb, private_kb, threads); none: zeros
	using StatsFn    = std::function<void(hs::hosts::HostMetrics &m)>;
	// H5-7: a drain's warning to the players of one zone (an Exec on its thread); none: logged only
	using WarnFn     = std::function<void(const ZoneSpec &zone, const std::string &text)>;
	using LivePositionsFn = std::function<std::string(bool include_combat, bool include_health, std::optional<uint32_t> since)>;
	using LiveMapGeometryFn = std::function<std::string(uint32_t first_triangle, uint32_t triangle_count)>;
	using LiveMapPickFn = std::function<std::string(const glm::vec3 &from, const glm::vec3 &to)>;
	using LiveInspectFn = std::function<std::string(uint32_t id, uint8_t kind, uint32_t token, const std::string &name)>;
	using LiveActionFn = std::function<std::string(uint32_t id, uint8_t kind, uint32_t token, const std::string &name, const std::string &action, const glm::vec3 &position)>;
	using LiveLootEditFn = std::function<std::string(uint32_t id, uint8_t kind, uint32_t token, const std::string &name,
	                                                const std::string &edit_json)>;
	using ZoneOccupiedFn = std::function<bool()>; // evaluated on the zone's owner thread
	using ZoneRetentionKeepFn = std::function<bool(uint32_t)>; // renews the dynamic-base lease on its owner thread
	using ZoneRetentionRemainingFn = std::function<uint32_t()>; // lease time left; zero means inactive

	// `send`: world's link
	ClusterOps(Driver &driver, ClusterIdentity identity, SendFn send, hs::cluster::EpochRecord &epochs);

	// hs-control's link (H5-6)
	void RememberZone(const ZoneSpec &spec, uint32_t id) { m_zone_ids[spec.Text()] = id; }
	void SetControlSend(SendFn fn);

	void SetLog(LogFn fn) { m_log = std::move(fn); }
	void SetLogLevel(LogLevelFn fn) { m_log_level = std::move(fn); }
	void SetShutdown(ShutdownFn fn) { m_shutdown_fn = std::move(fn); }
	void SetStats(StatsFn fn) { m_stats = std::move(fn); }
	void SetWarn(WarnFn fn) { m_warn = std::move(fn); }
	void SetLivePositions(LivePositionsFn fn) { m_live_positions_fn = std::move(fn); }
	void SetLiveMapGeometry(LiveMapGeometryFn fn) { m_live_map_geometry_fn = std::move(fn); }
	void SetLiveMapPick(LiveMapPickFn fn) { m_live_map_pick_fn = std::move(fn); }
	void SetLiveInspect(LiveInspectFn fn) { m_live_inspect_fn = std::move(fn); }
	void SetLiveAction(LiveActionFn fn) { m_live_action_fn = std::move(fn); }
	void SetLiveLootEdit(LiveLootEditFn fn) { m_live_loot_edit_fn = std::move(fn); }
	void SetZoneOccupied(ZoneOccupiedFn fn) { m_zone_occupied_fn = std::move(fn); }
	void SetZoneRetentionKeep(ZoneRetentionKeepFn fn) { m_zone_retention_keep_fn = std::move(fn); }
	void SetZoneRetentionRemaining(ZoneRetentionRemainingFn fn) { m_zone_retention_remaining_fn = std::move(fn); }
	// S5-19: more fields for the metrics op (the continuous copies' counters)
	void SetExtraMetrics(std::function<void(nlohmann::json &)> fn) { m_extra_metrics = std::move(fn); }

	// A link came up (world: its world.hello is awaited; hs-control: the host's hello goes at once) or went (that
	// peer's requests in flight are forgotten: the peer fails them when the link goes)
	void Connected(Peer peer = Peer::World);
	void Disconnected(Peer peer = Peer::World);
	bool WorldAccepted() const { return State(Peer::World).accepted; }
	bool ControlAccepted() const { return State(Peer::Control).accepted; }
	uint64_t WorldEpoch() const { return m_world_epoch; }

	// A message from a peer, its envelope decoded
	void OnMessage(const std::string &op, const nlohmann::json &body, uint32_t request_id, uint64_t now_ms,
	               Peer peer = Peer::World);
	// The driver's report hook
	void OnReport(const ZoneReport &r);
	// The watchdog's check (zone.stuck, zone.db_stall go to world; the others are the host's log only)
	void OnWatchdog(const hs::watchdog::Event &e);
	// Metrics when due (each peer on its own 5 s), and a drain's deadline (H5-7): its warnings to the players at 5 and
	// 1 minutes before, then every zone still here stops with Stop{shutdown} (each player is saved and zones back in
	// on another host)
	void Tick(uint64_t now_ms);

	bool     Accepting() const { return m_accepting; }
	uint32_t DrainDeadlineS() const { return m_drain_deadline_s; }
	// The seconds left of the drain's deadline (0: none)
	uint32_t DrainLeftS(uint64_t now_ms) const;
	bool     DrainDeadlinePassed() const { return m_drain_deadline_done; }
	bool     ShutdownAsked() const { return m_shutdown_asked; }

	hs::hosts::HostHello   Hello() const;
	hs::hosts::HostMetrics Metrics() const;

	// requests waiting for a zone thread's report (tests)
	size_t Pending() const
	{
		return m_starts.size() + m_stops.size() + m_commands.size() + m_live_pending.size() + m_control_pending.size() +
		       m_control_stop_execs.size() + m_control_stops.size();
	}

private:
	struct Waiting {
		uint32_t    request_id = 0;
		std::string op;
		ZoneSpec    spec;
		Peer        peer = Peer::World;
	};
	struct LiveWaiting {
		Waiting                             waiting;
		uint64_t                           deadline_ms = 0;
		std::shared_ptr<std::atomic_bool> cancelled;
		bool                               replied = false;
	};
	struct PeerState {
		SendFn   send;
		bool     connected       = false;
		bool     accepted        = false;
		uint64_t next_beat_ms = 0;
		uint64_t next_metrics_ms = 0;
	};

	PeerState       &State(Peer p) { return m_peers[static_cast<size_t>(p)]; }
	const PeerState &State(Peer p) const { return m_peers[static_cast<size_t>(p)]; }

	void Send(Peer peer, const nlohmann::json &body, uint32_t request_id = 0,
	          hs::hosts::Status status = hs::hosts::Status::Ok);
	void Answer(Peer peer, const std::string &op, uint32_t request_id, hs::hosts::Status status,
	            const std::string &reason, const std::string &message, const ZoneSpec *spec = nullptr,
	            uint16_t port = 0, nlohmann::json data = nullptr);
	void Answer(const Waiting &w, hs::hosts::Status status, const std::string &reason, const std::string &message,
	            const ZoneSpec *spec = nullptr, uint16_t port = 0, nlohmann::json data = nullptr);
	void Event(const nlohmann::json &body);
	void Note(bool warning, const std::string &line);

	// the zone a command names: by short name and instance, or by the zone id a zone.start gave
	bool Resolve(const std::string &zone, uint32_t zone_id, uint32_t instance_id, ZoneSpec &out) const;
	uint32_t ZoneIdOf(const ZoneSpec &spec) const;
	hs::hosts::HostZone ZoneOf(const ZoneInfo &z) const;

	void OnWorldHello(const nlohmann::json &body);
	void OnZoneStart(Peer peer, const nlohmann::json &body, uint32_t request_id);
	void OnZoneStop(Peer peer, const nlohmann::json &body, uint32_t request_id);
	void OnZoneFreeze(Peer peer, const std::string &op, const nlohmann::json &body, uint32_t request_id);
	void OnZoneLivePositions(Peer peer, const nlohmann::json &body, uint32_t request_id);
	void OnZoneLiveMapGeometry(Peer peer, const nlohmann::json &body, uint32_t request_id);
	void OnZoneLiveMapPick(Peer peer, const nlohmann::json &body, uint32_t request_id);
	void OnZoneLiveInspect(Peer peer, const nlohmann::json &body, uint32_t request_id);
	void OnZoneLiveAction(Peer peer, const nlohmann::json &body, uint32_t request_id);
	void OnZoneLiveLootEdit(Peer peer, const nlohmann::json &body, uint32_t request_id);
	void OnZoneControlStatus(Peer peer, const nlohmann::json &body, uint32_t request_id);
	void OnZoneControlKeep(Peer peer, const nlohmann::json &body, uint32_t request_id, bool play = false);
	void OnZoneControlStop(Peer peer, const nlohmann::json &body, uint32_t request_id);
	void OnHostCommand(Peer peer, const std::string &op, const nlohmann::json &body, uint32_t request_id);
	void DrainTick(uint64_t now_ms);
	void LivePositionsTick(uint64_t now_ms);

	Driver                    &m_driver;
	ClusterIdentity            m_id;
	std::array<PeerState, kPeers> m_peers;
	hs::cluster::EpochRecord  &m_epochs;
	LogFn                      m_log;
	LogLevelFn                 m_log_level;
	ShutdownFn                 m_shutdown_fn;
	StatsFn                    m_stats;
	WarnFn                     m_warn;
	LivePositionsFn            m_live_positions_fn;
	LiveMapGeometryFn          m_live_map_geometry_fn;
	LiveMapPickFn              m_live_map_pick_fn;
	LiveInspectFn              m_live_inspect_fn;
	LiveActionFn               m_live_action_fn;
	LiveLootEditFn             m_live_loot_edit_fn;
	ZoneOccupiedFn             m_zone_occupied_fn;
	ZoneRetentionKeepFn        m_zone_retention_keep_fn;
	ZoneRetentionRemainingFn   m_zone_retention_remaining_fn;
	std::function<void(nlohmann::json &)> m_extra_metrics;

	uint64_t m_world_epoch      = 0;
	bool     m_accepting        = true;
	uint32_t m_drain_deadline_s = 0;
	uint64_t m_drain_deadline_ms = 0;    // monotonic; 0 none
	uint32_t m_drain_warned      = 0;    // the warning points done (hs::placement::NextDrainStep)
	bool     m_drain_deadline_done = false;
	uint64_t m_now_ms            = 0;    // the last clock OnMessage or Tick saw
	bool     m_shutdown_asked   = false;

	std::map<std::string, uint32_t> m_zone_ids; // by spec text: the zone id a zone.start gave
	std::map<std::string, std::string> m_boot_tokens; // World-minted identity for this Runner lifetime
	std::map<std::string, Waiting>  m_starts;   // by spec text: zone.start waiting for started or boot_failed
	std::map<std::string, Waiting>  m_stops;    // by spec text: zone.stop waiting for stopped
	std::map<uint64_t, Waiting>     m_commands; // by command id: a stop's or a freeze op's done report
	std::map<std::pair<std::string, uint64_t>, LiveWaiting> m_live_pending; // by zone spec and Runner Exec id
	std::map<std::string, std::pair<std::string, uint64_t>> m_live_by_zone; // at most one queued/running per zone
	std::map<std::pair<std::string, uint64_t>, LiveWaiting> m_control_pending; // zone-control status Execs
	std::map<std::string, std::pair<std::string, uint64_t>> m_control_by_zone; // one status request per zone
	std::map<std::pair<std::string, uint64_t>, Waiting> m_control_stop_execs; // zone spec and owner-thread Exec id
	std::map<std::string, Waiting> m_control_stops; // wait until the matching runner reports stopped
	std::map<std::string, uint64_t> m_control_stop_deadlines; // bounded operator result wait
	std::set<std::string> m_control_stop_uncertain; // timed-out stop may still run; clear on completion or zone end
};

} // namespace hs::zonehost
