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

#include "common/database/content_reads.h"
#include "common/eq_packet_structs.h"
#include "common/hs_cluster.h"
#include "common/hs_live_ops.h"
#include "common/hs_content_invalidate.h"
#include "common/hs_world_warm.h"
#include "common/hs_zone_routing.h"
#include "common/net/servertalk_client_connection.h"
#include "common/server_reload_types.h"
#include "zone/zone_event_scheduler.h"
#include "zone/zone_paused_queue.h"

#include <deque>
#include <utility>
#include <vector>

class ServerPacket;
class EQApplicationPacket;
class Client;
class Group;

class WorldServer {
public:
	WorldServer();
	~WorldServer();

	void Process();
	void Connect();
	void Disconnect(); // closes the connection (the zone's teardown, before the event loop goes)
	bool SendPacket(ServerPacket* pack);
	std::string GetIP() const;
	uint16 GetPort() const;
	bool Connected() const;

	void HandleMessage(uint16 opcode, const EQ::Net::Packet &p);

	// A world message that arrived while the zone was frozen (docs/server/zone-hosts.md 4.3, slice H5-4b)
	struct PausedMessage {
		uint16               opcode = 0;
		std::vector<uint8_t> data;
	};
	// The zone loop's phase 5 after a resume: the messages held while frozen, in order of arrival. The number handled.
	size_t ReplayPaused();
	// A move takes the held messages to forward them to the new owner (zone-state.md 7.3, S5-17)
	std::deque<PausedMessage> TakePaused() { return m_paused.Take(); }
	size_t PausedCount() const { return m_paused.Size(); }
	// A world message the move's source held and forwarded (zone-state.md 7.3, S5-17): handled as world's own, past the
	// target's gate
	void HandleForwarded(uint16 opcode, const std::string &bytes);
	// The request id the last zone.owner went with (S5-17 waits for world's answer to it)
	uint32 LastOwnerRequest() const { return m_owner_request; }
	size_t PausedDropped() const { return m_paused.Dropped(); }

	bool SendChannelMessage(Client* from, const char* to, uint8 chan_num, uint32 guilddbid, uint8 language, uint8 lang_skill, const char* message); // plain text, never a format
	bool SendEmoteMessage(const char* to, uint32 to_guilddbid, uint32 type, const char* message, ...);
	bool SendEmoteMessage(const char* to, uint32 to_guilddbid, int16 to_minstatus, uint32 type, const char* message, ...);
	bool SendVoiceMacro(Client* From, uint32 Type, char* Target, uint32 MacroNumber, uint32 GroupOrRaidID = 0);
	void SetZoneData(uint32 iZoneID, uint32 iInstanceID = 0);
	// C5-8: the zone unloads (Zone::Shutdown): world drops its resume metrics report (op resume.metrics, unloaded)
	void SendResumeMetricsUnloaded();
	bool RezzPlayer(EQApplicationPacket* rpack, uint32 rezzexp, uint32 dbid, uint16 opcode);
	bool IsOOCMuted() const { return(oocmuted); }

	uint32 NextGroupID();

	void SetLaunchedName(const char *n) { m_launchedName = n; }
	void SetLauncherName(const char *n) { m_launcherName = n; }
	void SendReloadTasks(uint8 reload_type, uint32 task_id = 0);
	void UpdateLFP(uint32 LeaderID, uint8 Action, uint8 MatchFilter, uint32 FromLevel, uint32 ToLevel, uint32 Classes, const char *Comments,
				GroupLFPMemberEntry *LFPMembers);
	void UpdateLFP(uint32 LeaderID, GroupLFPMemberEntry *LFPMembers);
	void StopLFP(uint32 LeaderID);
	void HandleLFGMatches(ServerPacket *pack);
	void HandleLFPMatches(ServerPacket *pack);

	void RequestTellQueue(const char *who);
	void QueueReload(ServerReload::Request r);
	// announce false: no "X reloaded for <zone>" GM line (a content invalidation's reloads; world sends one line per
	// publish instead).
	void ProcessReload(const ServerReload::Request &request, bool announce = true);
private:
	virtual void OnConnected();
	bool m_pending_who_update = false;

	std::string m_launchedName;
	std::string m_launcherName;

	bool oocmuted;

	uint32 cur_groupid;
	uint32 last_groupid;
	// hailstorm (W5-2): when the zone last asked world for group ids (or connected, which world answers with a range);
	// Process asks again from this while it has none or few left (hs::counters::GroupIdRetryDue).
	uint32 m_groupid_request_ms = 0;
	void RequestGroupIDs();

	std::unique_ptr<EQ::Net::ServertalkClient> m_connection;
	// H5-4b: world messages held while the zone is frozen (bounded: a freeze may last)
	hs::zone_thread::PausedQueue<PausedMessage> m_paused{
		hs::zone_thread::kMaxPausedWorldMessages, hs::zone_thread::kMaxPausedWorldBytes
	};
	std::unique_ptr<EQ::Timer> m_keepalive;

	ZoneEventScheduler *m_zone_scheduler;

	// server reload queue
	std::mutex                           m_reload_mutex   = {};
	std::map<int, ServerReload::Request> m_reload_queue   = {};

	// ServerOP_HsContentInvalidate (docs/server/management.md slice M4a): every packet merged into one pending
	// invalidation under m_reload_mutex, run once at the next Process.
	hs::content::invalidate::Invalidate  m_pending_invalidate = {};
	uint32                               m_pending_invalidate_packets = 0;
	// D5-13 (hot-patch-ops.md 12.7): with content reads from a replica, the pending invalidation is held here until
	// the replica has the publish's GTID position (or the wait times out and it runs on the primary)
	hs::content::invalidate::Invalidate  m_held_invalidate = {};
	uint32                               m_held_invalidate_packets = 0;
	bool                                 m_held_invalidate_new_incomplete = false; // since the gate's last Check
	hs::db::content_reads::RereadGate    m_reread_gate;
	void QueueInvalidate(const EQ::Net::Packet &p);
public:
	// a decoded invalidation (a numbered one from world, or a reload generation catch-up, D5-8)
	void QueueInvalidate(const hs::content::invalidate::Invalidate &in);
private:
	void RunInvalidate(const hs::content::invalidate::Invalidate &invalidate, uint32 packets);
public:
	ZoneEventScheduler *GetScheduler() const;
	void SetScheduler(ZoneEventScheduler *scheduler);
	void SendReload(ServerReload::Type type, bool is_global = true, const std::string& gm_name = {});

	// The HsCluster link (docs/server/world-ha.md 3.5, 3.6, 4.4; slice W5-3; common/hs_cluster.h).
	// At start: hs_counters.world_epoch into the process's epoch record.
	static void SeedWorldEpoch();
	// World's id for this connection, from its world.hello (0 before one): a local #reload names it.
	uint32 ZoneServerId() const { return m_zone_server_id; }
	// Zone::Bootup is done: a zone loaded after this connection's world.hello sends its zone.resync now.
	void OnZoneBooted();

	// Zone routing (slice S5-14, common/hs_zone_routing.h): this zone's owner claim to world (zone.owner, with a
	// request id for world's answer). Nothing sends it on its own before S5-13: until then every zone registers at
	// epoch 0 with its SetZone, and the newest registration wins. False when no zone is loaded.
	bool SendZoneOwner(uint64_t epoch, hs::zone_routing::Role role);
	// World's last word on this zone's routing (its zone.owner answer or a zone.owner_changed), for #zonestate owner.
	const std::string &RoutingStatus() const { return m_routing_status; }

	// W5-4b (world-ha.md 5.6): world's character writes for a login from character select (client.intent), applied by
	// the zone-in right after the lease. Nothing when none came for that character and session.
	std::optional<hs::warm::ClientIntents> TakeIntents(uint32 character_id, uint64_t session_id);

private:
	void HandleCluster(const EQ::Net::Packet &p);
	void SendResync(uint64_t world_epoch, uint32 previous_id);
	void RefreshAfterResync();
	static void ReapplyGroupRoles(Group *g, const std::string &tank, const std::string &assist, const std::string &puller);
	void SendCluster(const nlohmann::json &body);
	void SendNow(ServerPacket *pack); // never held: this connection's registration, who list and resync
	// C5-8 (client-resume.md 18): the resume metrics report (HsCluster op resume.metrics), from Process: after a
	// change, at most every hs::resume::kMetricsIntervalMs, at least every kMetricsHeartbeatMs, and once after each
	// accepted world.hello; only to a world whose hello said resume_metrics
	void SendResumeMetrics();
	bool     m_world_takes_resume_metrics = false; // the last accepted world.hello's resume_metrics
	bool     m_world_takes_logs_reload_receipts = false; // the last accepted world.hello's Logs receipt capability
	bool     m_resume_metrics_sent    = false; // sent since this connection's hello (or since the zone unloaded)
	uint64_t m_resume_metrics_last_ms = 0;     // when (ClusterNowMs), for the heartbeat
	uint64_t m_resume_metrics_changes = 0;     // Metrics::changes when it was
	uint64_t m_resume_metrics_next_ms = 0;     // not before (ClusterNowMs)
	int      m_resume_metrics_ruleset_id = -1; // force a report when this zone thread changes ruleset

	hs::cluster::HandoverHold m_hold;                 // world.handover until the next accepted world.hello
	bool                      m_bypass_hold   = false;
	bool                      m_flush_hold    = false; // the hello came: send what is held after the who list
	bool                      m_world_refused = false; // this connection's world.hello was refused
	uint32                    m_zone_server_id = 0;
	std::optional<uint64_t>   m_hello_epoch;          // this connection's accepted world.hello
	hs::live::RecentActions m_recent_player_actions; // dedupe by leader epoch and action serial
	bool                      m_resync_sent   = false; // zone.resync sent for it
	uint32                    m_owner_request = 0;     // the last zone.owner's request id (S5-14)
	bool                      m_forwarding    = false; // HandleForwarded runs (S5-17: past the move's gate)
	std::string               m_routing_status;        // S5-14, RoutingStatus
	hs::warm::IntentBook      m_intents;               // W5-4b, TakeIntents
};
