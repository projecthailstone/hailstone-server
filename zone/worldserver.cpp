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
#include "worldserver.h"
#include "zone/zone_host.h"
#include "zone/map.h"
#include "zone/hs_units.h"
#include "zone/zone_move.h"
#include "zone/reload_generations.h"
#include "common/content_registry.h"
#include "common/hs_reload_generation.h"
#include "zone/addon_host.h"

#include "common/eq_packet_structs.h"
#include "common/events/player_event_logs.h"
#include "common/hs_counters.h"
#include "common/hs_control_protocol.h"
#include "common/reentrant.h"
#include "common/misc_functions.h"
#include "common/patches/patches.h"
#include "common/profanity_manager.h"
#include "common/strings.h"
#include "common/repositories/group_id_repository.h"
#include "common/repositories/guild_tributes_repository.h"
#include "common/repositories/raid_members_repository.h"
#include "common/rulesys.h"
#include "common/say_link.h"
#include "common/server_reload_types.h"
#include "common/servertalk.h"
#include "common/shared_tasks.h"
#include "common/skill_caps.h"
#include "zone/bot_command.h"
#include "zone/client.h"
#include "zone/command.h"
#include "zone/corpse.h"
#include "zone/dialogue_window.h"
#include "zone/dynamic_zone.h"
#include "zone/entity.h"
#include "zone/fellowship.h"
#include "zone/guild_mgr.h"
#include "zone/guild_war.h"
#include "zone/mob.h"
#include "zone/petitions.h"
#include "zone/queryserv.h"
#include "zone/quest_parser_collection.h"
#include "zone/raids.h"
#include "zone/shared_task_zone_messaging.h"
#include "zone/string_ids.h"
#include "zone/titles.h"
#include "zone/trophy_tribute.h"
#include "zone/zone_config.h"
#include "zone/zone.h"
#include "zone/zone_content_feed.h"
#include "zone/hailstone_management.h"
#include "zone/hailstone_session.h"
#include "zone/zone_leases.h"
#include "zone/hailstone_guild_invites.h"
#include "zone/hailstone_zone_links.h"
#include "zone/hailstone_resume_metrics.h"

#include <chrono>
#include <cstdarg>
#include <vector>
#include <cstdio>
#include <cstring>
#include <iostream>

#include "zone/zone_globals.h"
#include "zone/zone_db.h"
#include "zone/host_shared.h"
#include "zone/zone_thread_runner.h"
#include "zone/zone_owner.h"
extern volatile bool          RunLoops;

namespace {
uint64_t ClusterNowMs() // the handover hold's clock (W5-3)
{
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}
} // namespace

void Shutdown();

// QuestParserCollection *parse = 0;

WorldServer::WorldServer()
{
	hs::zone_thread::Check("worldserver"); // built by the zone thread that first uses it (zone-hosts.md 4.1)
	cur_groupid = 0;
	last_groupid = 0;
	oocmuted = false;
}

WorldServer::~WorldServer() {
}

void WorldServer::Process()
{
	// Servertalk invokes OnConnected before clearing
	// m_connecting. Defer client registration until
	// the connection is ready (see also PR #1561).
	if (m_pending_who_update &&
	    m_connection &&
	    m_connection->Handle() &&
	    Connected()) {
		m_pending_who_update = false;

		if (is_zone_loaded) {
			const bool was = m_bypass_hold;
			m_bypass_hold = true; // W5-3: the who list goes ahead of anything held
			entity_list.UpdateWho(true);
			m_bypass_hold = was;
			LogInfo(
				"Refreshed client registrations after World reconnect"
			);
		}
	}

	// hailstorm (W5-3): the handover hold. Released after the new world's hello and who list, dropped at its deadline.
	if (m_flush_hold && !m_pending_who_update && m_connection && m_connection->Handle()) {
		m_flush_hold = false;
		auto held = m_hold.Release();
		for (auto &h : held) {
			ServerPacket pack(h.opcode, static_cast<uint32>(h.data.size()));
			if (!h.data.empty()) {
				memcpy(pack.pBuffer, h.data.data(), h.data.size());
			}
			SendNow(&pack);
		}
		LogInfo("HsCluster: [{}] world-bound messages held over the handover sent to the new world", held.size());
	}
	if (m_hold.Holding()) {
		const auto dropped = m_hold.Dropped();
		if (const auto n = m_hold.Expire(ClusterNowMs()); n || !m_hold.Holding()) {
			LogWarning(
				"HsCluster: no new world within the handover hold; [{}] held world-bound messages dropped{}", n,
				dropped ? fmt::format(" (and [{}] refused while full)", dropped) : std::string()
			);
		}
	}

	SendResumeMetrics(); // C5-8

	hs::reload_gen_z::Tick(); // D5-8: a due catch-up queues the reloads this zone missed

	if (!m_reload_queue.empty()) {
		m_reload_mutex.lock();
		for (auto it = m_reload_queue.begin(); it != m_reload_queue.end(); ) {
			if (it->second.reload_at_unix < std::time(nullptr)) {
				ProcessReload(it->second);
				it = m_reload_queue.erase(it);
				break;
			} else {
				++it;
			}
		}
		m_reload_mutex.unlock();
	}

	// hailstorm (W5-2): world sends no range when the DB gave it none (hs_counters). Ask again from here, so a zone
	// whose range failed at connect (or when running low) gets one before a group needs it.
	if (m_connection && Connected() &&
	    hs::counters::GroupIdRetryDue(cur_groupid, last_groupid, Timer::GetCurrentTime(), m_groupid_request_ms)) {
		LogInfo("Asking world again for group ids (have [{}] to [{}])", cur_groupid, last_groupid);
		RequestGroupIDs();
	}

	// a content invalidation (slice M4a): everything that arrived since the last tick, once
	if (m_pending_invalidate_packets) {
		hs::content::invalidate::Invalidate pending;
		uint32                              packets = 0;
		{
			std::lock_guard<std::mutex> lock(m_reload_mutex);
			std::swap(pending, m_pending_invalidate);
			std::swap(packets, m_pending_invalidate_packets);
		}
		if (packets) {
			m_held_invalidate.Merge(pending);
			m_held_invalidate_packets += packets;
			// a packet of this batch carried no position: the gate reads the primary's again
			m_held_invalidate_new_incomplete = m_held_invalidate_new_incomplete || pending.gtid_incomplete;
		}
	}
	// D5-13 (hot-patch-ops.md 12.7): reading content from a replica, the hold ends once the replica has caught up,
	// and the re-read waits (without stopping the tick) until the replica has the publish's commit, or runs on the
	// primary after content_reads.gtid_wait_ms
	hs::db::content_reads::Tick(content_db, Timer::GetCurrentTime());
	if (m_held_invalidate_packets) {
		namespace cr  = hs::db::content_reads;
		const auto now = Timer::GetCurrentTime();
		const auto how =
			m_reread_gate.Check(content_db, m_held_invalidate.gtid, m_held_invalidate_new_incomplete, now);
		m_held_invalidate_new_incomplete = false;
		if (how != cr::Decision::Wait) {
			hs::content::invalidate::Invalidate run;
			uint32                              packets = 0;
			std::swap(run, m_held_invalidate);
			std::swap(packets, m_held_invalidate_packets);
			{
				std::optional<cr::PrimaryScope> primary;
				if (how == cr::Decision::RunOnPrimary) {
					primary.emplace();
				}
				RunInvalidate(run, packets);
			}
			m_reread_gate.Done(content_db, how, run.version, now);
		}
	}
}

void WorldServer::Connect()
{
	m_connection = std::make_unique<EQ::Net::ServertalkClient>(Config->WorldIP, Config->WorldTCPPort, false, "Zone", Config->SharedKey);
	m_connection->OnConnect([this](EQ::Net::ServertalkClient *client) {
		OnConnected();
	});

	m_connection->OnMessage(std::bind(&WorldServer::HandleMessage, this, std::placeholders::_1, std::placeholders::_2));
}

// The zone's last step before exit (slice ZX): the connection's socket and timers are closed while the event loop
// still exists. This object is a thread_local built before the loop, so it is destroyed after it; closing them
// from its destructor reached into the loop after it was gone.
void WorldServer::Disconnect()
{
	m_keepalive.reset();
	m_connection.reset();
}

bool WorldServer::SendPacket(ServerPacket *pack)
{
	// hailstorm (W5-3, hot-patch-ops.md 8.2 R-W4): after a world.handover, world-bound messages wait for the next world
	if (m_hold.Holding() && !m_bypass_hold) {
		if (m_hold.Hold(pack->opcode, pack->pBuffer, pack->size) == hs::cluster::HandoverHold::Add::Full &&
			m_hold.Dropped() == 1) {
			LogWarning(
				"HsCluster: the handover hold is full ([{}] messages, [{}] bytes); later world-bound messages are dropped",
				m_hold.Count(), m_hold.Bytes()
			);
		}
		return true;
	}
	if (!m_connection) {
		return false;
	}
	m_connection->SendPacket(pack);
	return true;
}

void WorldServer::SendNow(ServerPacket *pack)
{
	m_connection->SendPacket(pack);
}

std::string WorldServer::GetIP() const
{
	return m_connection->Handle()->RemoteIP();
}

uint16 WorldServer::GetPort() const
{
	return m_connection->Handle()->RemotePort();
}

bool WorldServer::Connected() const
{
	return m_connection && m_connection->Connected();
}

void WorldServer::SetZoneData(uint32 iZoneID, uint32 iInstanceID) {
	auto pack = new ServerPacket(ServerOP_SetZone, sizeof(SetZone_Struct));
	SetZone_Struct* szs = (SetZone_Struct*)pack->pBuffer;
	szs->zoneid = iZoneID;
	szs->instanceid = iInstanceID;
	if (zone) {
		szs->staticzone = zone->IsStaticZone();
	}
	SendPacket(pack);
	safe_delete(pack);
}

void WorldServer::OnConnected() {
	ServerPacket* pack;

	// hailstorm (W5-3): a new world. Its world.hello (the first message it sends) is checked anew; the registration
	// below is never held by a handover hold, which only ends once that hello is accepted.
	m_world_refused  = false;
	m_hello_epoch.reset();
	m_resync_sent    = false;
	struct Bypass {
		bool &b;
		bool  was;
		explicit Bypass(bool &f) : b(f), was(f) { b = true; }
		~Bypass() { b = was; }
	} bypass(m_bypass_hold);

	// hailstorm (W5-2): world sends a group id range when it adds this zone; Process retries only if none arrives.
	m_groupid_request_ms = Timer::GetCurrentTime();

	/* Tell the launcher what our information is */
	pack = new ServerPacket(ServerOP_SetLaunchName, sizeof(LaunchName_Struct));
	LaunchName_Struct* ln = (LaunchName_Struct*)pack->pBuffer;
	strn0cpy(ln->launcher_name, m_launcherName.c_str(), 32);
	strn0cpy(ln->zone_name, m_launchedName.c_str(), 16);
	SendPacket(pack);
	safe_delete(pack);

	/* Tell the Worldserver basic information about this zone process */
	pack = new ServerPacket(ServerOP_SetConnectInfo, sizeof(ServerConnectInfo));
	ServerConnectInfo* sci = (ServerConnectInfo*)pack->pBuffer;

	auto config = ZoneConfig::get();
	sci->port = hs::zone_thread::Port();
	// a zone host's entry in hailstorm.json (zone_host.hosts.<NAME>.address, H5-5a) names the address its zones give
	const auto &address = hs::zonehost::AdvertisedAddress().empty() ? config->WorldAddress : hs::zonehost::AdvertisedAddress();
	const auto &local_address = hs::zonehost::AdvertisedLocalAddress().empty() ? config->LocalAddress
	                                                                          : hs::zonehost::AdvertisedLocalAddress();
	if (address.length() > 0) {
		strn0cpy(sci->address, address.c_str(), 250);
	}
	if (local_address.length() > 0) {
		strn0cpy(sci->local_address, local_address.c_str(), 250);
	}

	/* Fetch process ID */
	if (getpid()) {
		sci->process_id = getpid();
	}
	else {
		sci->process_id = 0;
	}

	SendPacket(pack);
	safe_delete(pack);

	if (is_zone_loaded) {
		ZoneOwner::SendClaim(); // S5-13: a new world registers this zone at its epoch (zone.owner before SetZone)
		SetZoneData(zone->GetZoneID(), zone->GetInstanceID());
		m_pending_who_update = true;
		SendEmoteMessage(
			0,
			0,
			Chat::Yellow,
			fmt::format(
				"Zone Connected | {}",
				zone->GetZoneDescription()
			).c_str()
		);
		zone->GetTimeSync();

		// World may have restarted while this zone and
		// its guide sessions remained active. Refresh
		// petition state without releasing checkouts.
		PetitionList::Instance()->ReadDatabase();
	}
	else {
		SetZoneData(0);
	}

	pack = new ServerPacket(ServerOP_LSZoneBoot, sizeof(ZoneBoot_Struct));
	ZoneBoot_Struct* zbs = (ZoneBoot_Struct*)pack->pBuffer;
	strcpy(zbs->compile_time, LAST_MODIFIED);
	SendPacket(pack);
	safe_delete(pack);
}

void WorldServer::HandleForwarded(uint16 opcode, const std::string &bytes)
{
	EQ::Net::StaticPacket p(bytes.empty() ? nullptr : const_cast<char *>(bytes.data()), bytes.size());
	const bool was = m_forwarding;
	m_forwarding   = true;
	HandleMessage(opcode, p);
	m_forwarding = was;
}

/* Zone Process Packets from World */
size_t WorldServer::ReplayPaused()
{
	if (m_paused.Empty()) {
		return 0;
	}
	const size_t n = m_paused.Replay(
		[this](PausedMessage &m) {
			EQ::Net::StaticPacket p(m.data.empty() ? nullptr : m.data.data(), m.data.size());
			HandleMessage(m.opcode, p);
		},
		[] { return hs::zone_thread::Frozen(); }
	);
	if (n) {
		LogInfo("[{}] world messages held during a pause handled after it ([{}] still held)", n, m_paused.Size());
	}
	return n;
}

void WorldServer::HandleMessage(uint16 opcode, const EQ::Net::Packet &p)
{
	// hailstorm (W5-3): a world whose world.hello was refused is not listened to until the next connection
	if (m_world_refused) {
		return;
	}
	// hailstorm (zone-hosts.md 4.3, H5-4b): a frozen zone runs no world message. It keeps them, in order, for after
	// the resume (ReplayPaused, the loop's phase 5) or for the new owner (TakePaused). Keepalives are the link's own.
	// S5-17 (zone-state.md 7.2-7.3): world's answers on this zone's routing (zone.owner, zone.owner_changed) are read
	// also while frozen: a move's held source and its target wait for them. A move's target holds world's own
	// messages until the source's forwarded ones are in (the gate); a forwarded message passes it.
	const bool owner_answer = opcode == ServerOP_HsCluster && hs::zone_move_z::IsRoutingAnswer(p);
	if (!owner_answer && opcode != 0 && opcode != ServerOP_KeepAlive && !m_forwarding &&
		hs::zone_move_z::GateWorld(opcode, p)) {
		return;
	}
	if (!owner_answer && opcode != 0 && opcode != ServerOP_KeepAlive && m_paused.ShouldHold(hs::zone_thread::Frozen())) {
		PausedMessage m;
		m.opcode = opcode;
		const auto *bytes = static_cast<const uint8_t *>(p.Data());
		m.data.assign(bytes, bytes + p.Length());
		const size_t size = m.data.size();
		if (!m_paused.Push(std::move(m), size)) {
			// full: a freeze that lasts this long has lost the message (the first and every 1024th are logged)
			if (m_paused.Dropped() % 1024 == 1) {
				LogError(
					"World message [{:#06x}] dropped while the zone is frozen: [{}] held ([{}] bytes), [{}] dropped so far",
					opcode, m_paused.Size(), m_paused.Bytes(), m_paused.Dropped()
				);
			}
		}
		return;
	}
	if (opcode == ServerOP_HsCluster) {
		HandleCluster(p);
		return;
	}

	ServerPacket tpack(opcode, p);
	ServerPacket *pack = &tpack;

	// hailstorm (world-ha.md 6.2, W5-5b): one unit per world message; the characters it writes for join through
	// hs::db::Touch in the save functions
	HS_ACTION_UNIT(unit, "world message", 0);

	switch (opcode) {
	case 0:
	case ServerOP_KeepAlive: {
		break;
	}
	case ServerOP_SetConnectInfo: {
		if (pack->size != sizeof(ServerConnectInfo))
			break;
		ServerConnectInfo* sci = (ServerConnectInfo*)pack->pBuffer;

		if (sci->port == 0) {
			LogError("World did not have a port to assign from this server, the port range was not large enough.");
			Shutdown();
		}
		else {
			LogInfo("World assigned Port [{}] for this zone", sci->port);
			hs::zone_thread::SetPort(sci->port);

			EQEmuLogSys::Instance()->SetDiscordHandler(&Zone::DiscordWebhookMessageHandler);
		}
		break;
	}
	case ServerOP_ChannelMessage: {
		if (!is_zone_loaded)
			break;
		ServerChannelMessage_Struct* scm = (ServerChannelMessage_Struct*)pack->pBuffer;
		if (scm->deliverto[0] == 0) {
			entity_list.ChannelMessageFromWorld(scm->from, scm->to, scm->chan_num, scm->guilddbid, scm->language, scm->lang_skill, scm->message);
		}
		else {
			Client* client = entity_list.GetClientByName(scm->deliverto);
			if (client && client->Connected()) {
				if (scm->chan_num == ChatChannel_TellEcho) {
					if (scm->queued == 1) // tell was queued
						client->Tell_StringID(QUEUED_TELL, scm->to, scm->message);
					else if (scm->queued == 2) // tell queue was full
						client->Tell_StringID(QUEUE_TELL_FULL, scm->to, scm->message);
					else if (scm->queued == 3) // person was offline
						client->MessageString(Chat::EchoTell, TOLD_NOT_ONLINE, scm->to);
					else // normal tell echo "You told Soanso, 'something'"
							// tell echo doesn't use language, so it looks normal to you even if nobody can understand your tells
						client->ChannelMessageSend(scm->from, scm->to, scm->chan_num, Language::CommonTongue, Language::MaxValue, scm->message);
				}
				else if (scm->chan_num == ChatChannel_Tell) {
					client->ChannelMessageSend(scm->from, scm->to, scm->chan_num, scm->language, scm->lang_skill, scm->message);
					if (scm->queued == 0) { // this is not a queued tell
						// if it's a tell, echo back to acknowledge it and make it show on the sender's client
						scm->chan_num = ChatChannel_TellEcho;
						memset(scm->deliverto, 0, sizeof(scm->deliverto));
						strcpy(scm->deliverto, scm->from);
						SendPacket(pack);
					}
				}
				else {
					client->ChannelMessageSend(scm->from, scm->to, scm->chan_num, scm->language, scm->lang_skill, scm->message);
				}
			}
		}
		break;
	}
	case ServerOP_VoiceMacro: {
		if (!is_zone_loaded)
			break;

		ServerVoiceMacro_Struct* svm = (ServerVoiceMacro_Struct*)pack->pBuffer;

		auto outapp = new EQApplicationPacket(OP_VoiceMacroOut, sizeof(VoiceMacroOut_Struct));
		VoiceMacroOut_Struct* vmo = (VoiceMacroOut_Struct*)outapp->pBuffer;

		strcpy(vmo->From, svm->From);
		vmo->Type = svm->Type;
		vmo->Voice = svm->Voice;
		vmo->MacroNumber = svm->MacroNumber;

		switch (svm->Type) {
			case VoiceMacroTell: {
				Client* c = entity_list.GetClientByName(svm->To);
				if (!c)
					break;

				c->QueuePacket(outapp);
				break;
			}

			case VoiceMacroGroup: {
				Group* g = entity_list.GetGroupByID(svm->GroupID);

				if (!g)
					break;

				for (unsigned int i = 0; i < MAX_GROUP_MEMBERS; i++) {
					if (g->members[i] && g->members[i]->IsClient())
						g->members[i]->CastToClient()->QueuePacket(outapp);

				}
				break;
			}

			case VoiceMacroRaid: {
				Raid *r = entity_list.GetRaidByID(svm->RaidID);

				if (!r) {
					break;
				}

				for (const auto& m: r->members) {
					if (m.is_bot) {
						continue;
					}

					if (m.member) {
						m.member->QueuePacket(outapp);
					}
				}

				break;
			}
		}
		safe_delete(outapp);
		break;
	}
	case ServerOP_SpawnCondition: {
		if (pack->size != sizeof(ServerSpawnCondition_Struct))
			break;
		if (!is_zone_loaded)
			break;
		ServerSpawnCondition_Struct* ssc = (ServerSpawnCondition_Struct*)pack->pBuffer;

		zone->spawn_conditions.SetCondition(zone->GetShortName(), zone->GetInstanceID(), ssc->condition_id, ssc->value, true);
		break;
	}
	case ServerOP_SpawnEvent: {
		if (pack->size != sizeof(ServerSpawnEvent_Struct))
			break;
		if (!is_zone_loaded)
			break;
		ServerSpawnEvent_Struct* sse = (ServerSpawnEvent_Struct*)pack->pBuffer;

		zone->spawn_conditions.ReloadEvent(sse->event_id);

		break;
	}
	case ServerOP_AcceptWorldEntrance: {
		if (pack->size != sizeof(WorldToZone_Struct))
			break;
		if (!is_zone_loaded)
			break;
		WorldToZone_Struct* wtz = (WorldToZone_Struct*)pack->pBuffer;

		if (zone->GetMaxClients() != 0 && numclients >= zone->GetMaxClients())
			wtz->response = -1;
		else
			wtz->response = 1;

		SendPacket(pack);
		break;
	}
	case ServerOP_ZoneToZoneRequest: {
		if (pack->size != sizeof(ZoneToZone_Struct))
			break;
		if (!is_zone_loaded)
			break;
		ZoneToZone_Struct* ztz = (ZoneToZone_Struct*)pack->pBuffer;

		LogZoning(
			"ZoneToZone client [{}] guild_id [{}] requested_zone [{}] requested_zone_id [{}] requested_instance_id [{}] current_zone [{}] current_zone_id [{}] current_instance_id [{}] response [{}] admin [{}] ignorerestrictions [{}]",
			ztz->name,
			ztz->guild_id,
			ZoneName(ztz->requested_zone_id),
			ztz->requested_zone_id,
			ztz->requested_instance_id,
			ZoneName(ztz->current_zone_id),
			ztz->current_zone_id,
			ztz->current_instance_id,
			ztz->response,
			ztz->admin,
			ztz->ignorerestrictions
		);

		// the client was rejected by the world server
		// zone was not ready for some reason
		if (ztz->current_zone_id == zone->GetZoneID() && ztz->current_instance_id == zone->GetInstanceID()) {
			// it's a response
			Entity* entity = entity_list.GetClientByName(ztz->name);
			if (entity == 0)
				break;

			EQApplicationPacket *outapp;
			outapp = new EQApplicationPacket(OP_ZoneChange, sizeof(ZoneChange_Struct));
			ZoneChange_Struct* zc2 = (ZoneChange_Struct*)outapp->pBuffer;

			if (ztz->response <= 0) {
				zc2->success = ZoningMessage::ZoneNotReady;
				entity->CastToMob()->SetZone(ztz->current_zone_id, ztz->current_instance_id);
				entity->CastToClient()->SetZoning(false);
				entity->CastToClient()->SetLockSavePosition(false);

				LogZoning("ZoneToZone (ZoneNotReady) client [{}] guild_id [{}] requested_zone [{}] requested_zone_id [{}] requested_instance_id [{}] current_zone [{}] current_zone_id [{}] current_instance_id [{}] response [{}] admin [{}] ignorerestrictions [{}] ",
					ztz->name,
					ztz->guild_id,
					ZoneName(ztz->requested_zone_id),
					ztz->requested_zone_id,
					ztz->requested_instance_id,
					ZoneName(ztz->current_zone_id),
					ztz->current_zone_id,
					ztz->current_instance_id,
					ztz->response,
					ztz->admin,
					ztz->ignorerestrictions
				);
			}
			else {
				entity->CastToClient()->UpdateWho(1);
				strn0cpy(zc2->char_name, entity->CastToMob()->GetName(), 64);
				zc2->zoneID = ztz->requested_zone_id;
				zc2->instanceID = ztz->requested_instance_id;
				zc2->success = 1;

				// This block is necessary to clean up any merc objects owned by a Client. Maybe we should do this for bots, too?
				if (entity->CastToClient()->GetMerc() != nullptr)
				{
					entity->CastToClient()->GetMerc()->ProcessClientZoneChange(entity->CastToClient());
				}

				entity->CastToMob()->SetZone(ztz->requested_zone_id, ztz->requested_instance_id);

				if (ztz->ignorerestrictions == 3)
					entity->CastToClient()->GoToSafeCoords(ztz->requested_zone_id, ztz->requested_instance_id);
			}

			outapp->priority = 6;
			entity->CastToClient()->QueuePacket(outapp);
			safe_delete(outapp);

			switch (ztz->response)
			{
			case -2: {
				entity->CastToClient()->Message(Chat::Red, "You do not own the required locations to enter this zone.");
				break;
			}
			case -1: {
				entity->CastToClient()->Message(Chat::Red, "The zone is currently full, please try again later.");
				break;
			}
			case 0: {
				entity->CastToClient()->Message(Chat::Red, "All zone servers are taken at this time, please try again later.");
				break;
			}
			}
		}
		// the client was accepted by the world server
		else {
			// it's a request
			ztz->response = 0;

			if (zone->GetMaxClients() != 0 && numclients >= zone->GetMaxClients())
				ztz->response = -1;
			else {
				ztz->response = 1;
			}

			SendPacket(pack);
			break;
		}
		break;
	}
	case ServerOP_WhoAllReply: {
		if (!is_zone_loaded)
			break;


		WhoAllReturnStruct* wars = (WhoAllReturnStruct*)pack->pBuffer;
		if (wars && wars->id != 0 && wars->id<0xFFFFFFFF) {
			Client* client = entity_list.GetClientByID(wars->id);
			if (client) {
				if (pack->size == 64)//no results
					client->MessageString(Chat::White, WHOALL_NO_RESULTS);
				else {
					auto outapp = new EQApplicationPacket(OP_WhoAllResponse, pack->size);
					memcpy(outapp->pBuffer, pack->pBuffer, pack->size);
					client->QueuePacket(outapp);
					safe_delete(outapp);
				}
			}
			else {
				LogDebug("[CLIENT] id=[{}], playerineqstring=[{}], playersinzonestring=[{}]. Dumping WhoAllReturnStruct:",
					wars->id, wars->playerineqstring, wars->playersinzonestring);
			}
		}
		else
			LogError("WhoAllReturnStruct: Could not get return struct!");
		break;
	}
	case ServerOP_EmoteMessage: {
		if (!is_zone_loaded)
			break;
		if (pack->size <= sizeof(ServerEmoteMessage_Struct)) {
			LogDebug("ServerOP_EmoteMessage: short packet [{}]", pack->size);
			break;
		}
		// The text is relayed player or quest text (chat copy, quest we/ze, world notices): it is shown as
		// is, never used as a printf format (misc-1). The fields need not end in a NUL.
		pack->pBuffer[pack->size - 1] = '\0';
		ServerEmoteMessage_Struct* sem = (ServerEmoteMessage_Struct*)pack->pBuffer;
		sem->to[sizeof(sem->to) - 1] = '\0';
		if (sem->to[0] != 0) {
			if (strcasecmp(sem->to, zone->GetShortName()) == 0)
				entity_list.MessageStatus(
					sem->guilddbid,
					sem->minstatus,
					sem->type,
					"%s",
					sem->message
				);
			else {
				Client* client = entity_list.GetClientByName(sem->to);
				// minstatus holds for a named recipient too: chat copy sends the GM's status at the time he
				// asked, so a GM who has lost it stops receiving the copy (misc-3).
				if (client && client->Admin() >= sem->minstatus) {
					char* newmessage = 0;
					if (strstr(sem->message, "^") == 0)
						client->Message(sem->type, "%s", sem->message);
					else {
						char* save = nullptr; // hs::StrTok: strtok's state is one per process (zone-hosts.md 3.8)
						for (newmessage = hs::StrTok((char*)sem->message, "^", &save); newmessage != nullptr; newmessage = hs::StrTok(nullptr, "^", &save))
							client->Message(sem->type, "%s", newmessage);
					}
				}
			}
		}
		else {
			char* newmessage = 0;
			if (strstr(sem->message, "^") == 0) {
				entity_list.MessageStatus(
					sem->guilddbid,
					sem->minstatus,
					sem->type,
					"%s",
					sem->message
				);
			} else {
				char* save = nullptr; // hs::StrTok, as above
				for (newmessage = hs::StrTok((char*)sem->message, "^", &save); newmessage != nullptr; newmessage = hs::StrTok(nullptr, "^", &save)) {
					entity_list.MessageStatus(
						sem->guilddbid,
						sem->minstatus,
						sem->type,
						"%s",
						newmessage
					);
				}
			}
		}
		break;
	}
	case ServerOP_Motd: {
		if (pack->size != sizeof(ServerMotd_Struct))
			break;

		ServerMotd_Struct *smotd = (ServerMotd_Struct *)pack->pBuffer;
		SerializeBuffer buf(100);
		buf.WriteString(smotd->motd);

		auto outapp = std::make_unique<EQApplicationPacket>(OP_MOTD, std::move(buf));

		entity_list.QueueClients(0, outapp.get());
		break;
	}
	case ServerOP_ShutdownAll: {
		entity_list.Save();
		Shutdown();
		break;
	}
	case ServerOP_ZoneShutdown: {
		if (pack->size != sizeof(ServerZoneStateChange_Struct)) {
			LogError("Wrong size on ServerOP_ZoneShutdown. Got: [{}] Expected: [{}]", pack->size, sizeof(ServerZoneStateChange_Struct));
			break;
		}

		if (!is_zone_loaded) {
			SetZoneData(0);
		} else {
			SendEmoteMessage(
				0,
				0,
				Chat::Yellow,
				fmt::format(
					"Zone Shutdown | {}",
					zone->GetZoneDescription()
				).c_str()
			);

			auto *s = (ServerZoneStateChange_Struct *) pack->pBuffer;
			LogInfo("Zone shutdown by {}.", s->admin_name);
			zone->Shutdown();
		}
		break;
	}
	case ServerOP_ZoneIncClient: {
		if (pack->size != sizeof(ServerZoneIncomingClient_Struct)) {
			std::cout << "Wrong size on ServerOP_ZoneIncClient. Got: " << pack->size << ", Expected: " << sizeof(ServerZoneIncomingClient_Struct) << std::endl;
			break;
		}
		ServerZoneIncomingClient_Struct* szic = (ServerZoneIncomingClient_Struct*)pack->pBuffer;
		if (is_zone_loaded) {
			SetZoneData(zone->GetZoneID(), zone->GetInstanceID());

			if (szic->zoneid == zone->GetZoneID()) {
				auto client = entity_list.GetClientByLSID(szic->lsid);
				if (client) {
					client->Kick("Dropped by world CLE subsystem");
					client->Save();
				}

				zone->RemoveAuth(szic->lsid);
				zone->AddAuth(szic);
			}
		}
		else {
			if ((Zone::Bootup(szic->zoneid, szic->instanceid))) {
				zone->AddAuth(szic);
			}
		}
		break;
	}
	case ServerOP_DropClient: {
		if (pack->size != sizeof(ServerZoneDropClient_Struct)) {
			break;
		}

		ServerZoneDropClient_Struct* drop = (ServerZoneDropClient_Struct*)pack->pBuffer;
		if (zone) {
			zone->RemoveAuth(drop->lsid);

			auto client = entity_list.GetClientByLSID(drop->lsid);
			if (client) {
				client->Kick("Dropped by world CLE subsystem");
				client->Save();
			}
			else {
				// a lease this process failed to release would block that login: reconcile now (world-ha.md 5.5)
				ZoneLeases::ReconcileSoon();
			}
		}
		break;
	}
	case ServerOP_ZonePlayer: {
		ServerZonePlayer_Struct* szp = (ServerZonePlayer_Struct*)pack->pBuffer;
		auto client = entity_list.GetClientByName(szp->name);
		if (client) {
			if (!strcasecmp(szp->adminname, szp->name)) {
				client->Message(
					Chat::White,
					fmt::format(
						"Zoning to {} ({}).",
						ZoneLongName(
							ZoneID(szp->zone)
						),
						ZoneID(szp->zone)
					).c_str()
				);
			} else if (client->GetAnon() == 1 && client->Admin() > szp->adminrank) {
				break;
			} else {
				std::string name = Strings::ToLower(szp->name);
				name[0] = toupper(name[0]);

				SendEmoteMessage(
					szp->adminname,
					0,
					Chat::White,
					fmt::format(
						"Summoning {} to {:.2f}, {:.2f}, {:.2f} in {} ({}).",
						name,
						szp->x_pos,
						szp->y_pos,
						szp->z_pos,
						ZoneLongName(
							ZoneID(szp->zone)
						),
						ZoneID(szp->zone)
					).c_str()
				);
			}

			if (!szp->instance_id) {
				client->MovePC(ZoneID(szp->zone), szp->instance_id, szp->x_pos, szp->y_pos, szp->z_pos, client->GetHeading(), szp->ignorerestrictions, GMSummon);
			} else {
				if (database.GetInstanceID(client->CharacterID(), ZoneID(szp->zone))) {
					client->RemoveFromInstance(database.GetInstanceID(client->CharacterID(), ZoneID(szp->zone)));
				}

				client->AssignToInstance(szp->instance_id);
				client->MovePC(ZoneID(szp->zone), szp->instance_id, szp->x_pos, szp->y_pos, szp->z_pos, client->GetHeading(), szp->ignorerestrictions, GMSummon);
			}
		}
		break;
	}
	case ServerOP_KickPlayer: {
		ServerKickPlayer_Struct* skp = (ServerKickPlayer_Struct*)pack->pBuffer;
		Client* client;
		if (strlen(skp->name)) {
			client = entity_list.GetClientByName(skp->name);
		} else if (skp->account_id) {
			client = entity_list.GetClientByAccID(skp->account_id);
		}

		if (client) {
			if (skp->adminrank >= client->Admin()) {
				client->WorldKick();
				SendEmoteMessage(
					skp->adminname,
					0,
					Chat::White,
					fmt::format(
						"Remote Kick | {} booted{}.",
						skp->name,
						is_zone_loaded ?
						fmt::format(
							" in {}",
							zone->GetZoneDescription()
						) :
						""
					).c_str()
				);
			} else if (client->GetAnon() != 1) {
				SendEmoteMessage(
					skp->adminname,
					0,
					Chat::White,
					fmt::format(
						"Remote Kick | Your Status Level is not high enough to kick {}.",
						skp->name
					).c_str()
				);
			}
		}
		break;
	}
	case ServerOP_KillPlayer: {
		ServerKillPlayer_Struct* skp = (ServerKillPlayer_Struct*)pack->pBuffer;
		Client* client = entity_list.GetClientByName(skp->target);
		if (client) {
			if (skp->admin >= client->Admin()) {
				client->GMKill();
				SendEmoteMessage(
					skp->gmname,
					0,
					Chat::White,
					fmt::format(
						"Remote Kill | {} killed{}",
						skp->target,
						is_zone_loaded ?
						fmt::format(
							"in {}",
							zone->GetZoneDescription()
						) :
						""
					).c_str()
				);
			} else if (client->GetAnon() != 1) {
				SendEmoteMessage(
					skp->gmname,
					0,
					Chat::White,
					fmt::format(
						"Remote Kill | Your Status Level is not high enough to kill {}",
						skp->target
					).c_str()
				);
			}
		}
		break;
	}
	case ServerOP_OnlineGuildMembersResponse:
	case ServerOP_RefreshGuild:
	case ServerOP_DeleteGuild:
	case ServerOP_GuildCharRefresh:
	case ServerOP_GuildMemberUpdate:
	case ServerOP_GuildPermissionUpdate:
	case ServerOP_GuildRankUpdate:
	case ServerOP_GuildRankNameChange:
	case ServerOP_LFGuildUpdate:
	case ServerOP_GuildMemberLevelUpdate:
	case ServerOP_GuildMemberPublicNote:
	case ServerOP_GuildChannel:
	case ServerOP_GuildURL:
	case ServerOP_GuildMemberRemove:
	case ServerOP_GuildMemberAdd:
	case ServerOP_GuildSendGuildList:
	case ServerOP_GuildMembersList:
	case ServerOP_GuildAchievement:
	{
		guild_mgr.ProcessWorldPacket(pack);
		break;
	}
	case ServerOP_FlagUpdate: {
		Client* client = entity_list.GetClientByAccID(*((uint32*)pack->pBuffer));
		if (client) {
			client->UpdateAdmin();
		}
		break;
	}
	case ServerOP_GMGoto: {
		if (pack->size != sizeof(ServerGMGoto_Struct)) {
			std::cout << "Wrong size on ServerOP_GMGoto. Got: " << pack->size << ", Expected: " << sizeof(ServerGMGoto_Struct) << std::endl;
			break;
		}
		if (!is_zone_loaded)
			break;
		ServerGMGoto_Struct* gmg = (ServerGMGoto_Struct*)pack->pBuffer;
		Client* client = entity_list.GetClientByName(gmg->gotoname);
		if (client) {
			SendEmoteMessage(
				gmg->myname,
				0,
				Chat::Red,
				fmt::format(
					"Summoning you to {} in {} at {:.2f}, {:.2f}, {:.2f}",
					client->GetCleanName(),
					zone->GetZoneDescription(),
					client->GetX(),
					client->GetY(),
					client->GetZ()
				).c_str()
			);
			auto outpack = new ServerPacket(ServerOP_ZonePlayer, sizeof(ServerZonePlayer_Struct));
			ServerZonePlayer_Struct* szp = (ServerZonePlayer_Struct*)outpack->pBuffer;
			strcpy(szp->adminname, gmg->myname);
			strcpy(szp->name, gmg->myname);
			strcpy(szp->zone, zone->GetShortName());
			szp->instance_id = zone->GetInstanceID();
			szp->x_pos = client->GetX();
			szp->y_pos = client->GetY();
			szp->z_pos = client->GetZ();
			SendPacket(outpack);
			safe_delete(outpack);
		}
		else {
			SendEmoteMessage(
				gmg->myname,
				0,
				Chat::Red,
				fmt::format(
					"Error: {} not found.",
					gmg->gotoname
				).c_str()
			);
		}
		break;
	}
	case ServerOP_Uptime: {
		if (pack->size != sizeof(ServerUptime_Struct)) {
			std::cout << "Wrong size on ServerOP_Uptime. Got: " << pack->size << ", Expected: " << sizeof(ServerUptime_Struct) << std::endl;
			break;
		}
		ServerUptime_Struct* sus = (ServerUptime_Struct*)pack->pBuffer;
		uint32 ms = Timer::GetCurrentTime();
		std::string time_string = Strings::MillisecondsToTime(ms);
		SendEmoteMessage(
			sus->adminname,
			0,
			Chat::White,
			fmt::format(
				"Zoneserver {} | Uptime: {}",
				sus->zoneserverid,
				time_string
			).c_str()
		);
		break;
	}
	case ServerOP_WorldUptime: {
		if (pack->size != sizeof(ServerWorldUptime_Struct)) {
			break;
		}

		auto s = (ServerWorldUptime_Struct *) pack->pBuffer;
		s->name[sizeof(s->name) - 1] = '\0';
		Client *c = entity_list.GetClientByName(s->name);
		if (c) {
			auto outapp = std::make_unique<EQApplicationPacket>(OP_Uptime, sizeof(uint32) * 2);
			auto  data   = reinterpret_cast<uint32 *>(outapp->pBuffer);
			data[0] = s->world_seconds;
			data[1] = Timer::GetCurrentTime() / 1000;
			c->QueuePacket(outapp.get());
		}
		break;
	}
        case ServerOP_Petition: {
            if (pack->size != sizeof(
                    ServerPetitionUpdate_Struct)) {
                LogError(
                    "Invalid ServerOP_Petition size [{}]",
                    pack->size
                );
                break;
            }

            const auto *update =
                reinterpret_cast<
                    const ServerPetitionUpdate_Struct *
                >(pack->pBuffer);

            if (update->status == 0 ||
                update->status == 1) {
                PetitionList::Instance()->ReadDatabase();
            }

            break;
        }
	case ServerOP_RezzPlayer: {
		RezzPlayer_Struct* srs = (RezzPlayer_Struct*)pack->pBuffer;
		if (srs->rezzopcode == OP_RezzRequest)
		{
			// The Rezz request has arrived in the zone the player to be rezzed is currently in,
			// so we send the request to their client which will bring up the confirmation box.
			Client* client = entity_list.GetClientByName(srs->rez.your_name);
			if (client)
			{
				if (client->IsRezzPending())
				{
					auto Response = new ServerPacket(ServerOP_RezzPlayerReject,
						strlen(srs->rez.rezzer_name) + 1);

					char *Buffer = (char *)Response->pBuffer;
					sprintf(Buffer, "%s", srs->rez.rezzer_name);
					worldserver.SendPacket(Response);
					safe_delete(Response);
					break;
				}
				//pendingrezexp is the amount of XP on the corpse. Setting it to a value >= 0
				//also serves to inform Client::OPRezzAnswer to expect a packet.
				client->SetPendingRezzData(srs->exp, srs->dbid, srs->rez.spellid, srs->rez.corpse_name);
				LogSpells("[WorldServer::HandleMessage] OP_RezzRequest in zone [{}] for [{}] spellid [{}]",
					zone->GetShortName(), client->GetName(), srs->rez.spellid);
				auto outapp = new EQApplicationPacket(OP_RezzRequest,
					sizeof(Resurrect_Struct));
				memcpy(outapp->pBuffer, &srs->rez, sizeof(Resurrect_Struct));
				client->QueuePacket(outapp);
				safe_delete(outapp);
				break;
			}
		}
		if (srs->rezzopcode == OP_RezzComplete) {
			// We get here when the Rezz complete packet has come back via the world server
			// to the zone that the corpse is in.
			// By corpse DB id first: the name ends in the entity id, which a zone state load may change (S5-6).
			Corpse* corpse = srs->dbid ? entity_list.GetCorpseByDBID(srs->dbid) : nullptr;
			if (!corpse) {
				corpse = entity_list.GetCorpseByName(srs->rez.corpse_name);
			}
			if (corpse && corpse->IsCorpse()) {
				LogSpells("[WorldServer::HandleMessage] OP_RezzComplete received in zone [{}] for corpse [{}]",
					zone->GetShortName(), srs->rez.corpse_name);

				LogSpells("[WorldServer::HandleMessage] Found corpse. Marking corpse as rezzed if needed");
				// I don't know why Rezzed is not set to true in CompleteRezz().
				if (!IsEffectInSpell(srs->rez.spellid, SpellEffect::SummonToCorpse)) {
					corpse->IsRezzed(true);
					corpse->CompleteResurrection();
				}
			}
		}

		break;
	}
	case ServerOP_RezzPlayerReject:
	{
		char *Rezzer = (char *)pack->pBuffer;

		Client* c = entity_list.GetClientByName(Rezzer);

		if (c)
			c->MessageString(Chat::SpellWornOff, REZZ_ALREADY_PENDING);

		break;
	}
	case ServerOP_SyncWorldTime: {
		if (zone != 0 && !zone->is_zone_time_localized) {
			LogInfo("[{}] Received Message SyncWorldTime", __FUNCTION__);

			eqTimeOfDay* newtime = (eqTimeOfDay*)pack->pBuffer;
			zone->zone_time.SetCurrentEQTimeOfDay(newtime->start_eqtime, newtime->start_realtime);
			auto outapp = new EQApplicationPacket(OP_TimeOfDay, sizeof(TimeOfDay_Struct));
			TimeOfDay_Struct* time_of_day = (TimeOfDay_Struct*)outapp->pBuffer;
			zone->zone_time.GetCurrentEQTimeOfDay(time(0), time_of_day);
			entity_list.QueueClients(0, outapp, false);
			safe_delete(outapp);

			char time_message[255];
			time_t current_time = time(nullptr);
			TimeOfDay_Struct eq_time{};
			zone->zone_time.GetCurrentEQTimeOfDay(current_time, &eq_time);

			sprintf(time_message, "EQTime [%02d:%s%d %s]",
				((eq_time.hour - 1) % 12) == 0 ? 12 : ((eq_time.hour - 1) % 12),
				(eq_time.minute < 10) ? "0" : "",
				eq_time.minute,
				(eq_time.hour >= 13) ? "pm" : "am"
				);

			LogInfo("Time Broadcast Packet: {}", time_message);
			zone->SetZoneHasCurrentTime(true);

		}
		if (zone && zone->is_zone_time_localized) {
			LogInfo("Received request to sync time from world, but our time is localized currently");
		}
		break;
	}
	case ServerOP_RefreshCensorship: {
		// the host-shared list (zone-hosts.md 3.10) on the host's connection (H5-3c), once per host (H5-3d)
		if (!hs::host_shared::ProfanityList())
			LogError("Received request to refresh the profanity list..but, the action failed");
		break;
	}
	case ServerOP_ChangeWID: {
		if (pack->size != sizeof(ServerChangeWID_Struct)) {
			std::cout << "Wrong size on ServerChangeWID_Struct. Got: " << pack->size << ", Expected: " << sizeof(ServerChangeWID_Struct) << std::endl;
			break;
		}
		ServerChangeWID_Struct* scw = (ServerChangeWID_Struct*)pack->pBuffer;
		Client* client = entity_list.GetClientByCharID(scw->charid);
		if (client)
			client->SetWID(scw->newwid);
		break;
	}
	case ServerOP_OOCMute: {
		auto o = (ServerOOCMute_Struct *) pack->pBuffer;
		oocmuted = o->is_muted;
		break;
	}
	case ServerOP_Revoke: {
		RevokeStruct* rev = (RevokeStruct*)pack->pBuffer;
		Client* client = entity_list.GetClientByName(rev->name);
		if (client) {
			SendEmoteMessage(
				rev->adminname,
				0,
				Chat::White,
				fmt::format(
					"Zone {} | {} {}.",
					zone->GetZoneDescription(),
					rev->toggle ? "Revoking" : "Unrevoking",
					client->GetCleanName()
				).c_str()
			);
			client->SetRevoked(rev->toggle);
		}
		break;
	}
	case ServerOP_GroupIDReply: {
		ServerGroupIDReply_Struct* ids = (ServerGroupIDReply_Struct*)pack->pBuffer;
		cur_groupid = ids->start;
		last_groupid = ids->end;
		break;
	}
	case ServerOP_GroupLeave: {
		ServerGroupLeave_Struct* gl = (ServerGroupLeave_Struct*)pack->pBuffer;
		if (zone) {
			if (gl->zoneid == zone->GetZoneID() && gl->instance_id == zone->GetInstanceID())
				break;

			entity_list.SendGroupLeave(gl->gid, gl->member_name);
		}
		break;
	}
	case ServerOP_GroupInvite: {
		// A player in another zone invited a player in this zone to join their group.
		if (pack->size != sizeof(GroupInvite_Struct)) {
			break;
		}
		GroupInvite_Struct* gis = (GroupInvite_Struct*)pack->pBuffer;
		gis->invitee_name[sizeof(gis->invitee_name) - 1] = '\0';
		gis->inviter_name[sizeof(gis->inviter_name) - 1] = '\0';

		Mob *Invitee = entity_list.GetMob(gis->invitee_name);

		if (Invitee && Invitee->IsClient() && Invitee->CastToClient()->MercOnlyOrNoGroup() && !Invitee->IsRaidGrouped())
		{
			Invitee->CastToClient()->DeliverGroupInvite(*gis);
		}

		break;
	}
	case ServerOP_GroupFollow: {
		// Player in another zone accepted a group invitation from a player in this zone.
		ServerGroupFollow_Struct* sgfs = (ServerGroupFollow_Struct*)pack->pBuffer;

		Mob* Inviter = entity_list.GetClientByName(sgfs->gf.name1);

		if (Inviter && Inviter->IsClient())
		{
			Group* group = entity_list.GetGroupByClient(Inviter->CastToClient());

			if (!group)
			{
				//Make new group
				group = new Group(Inviter);

				if (!group)
				{
					break;
				}

				entity_list.AddGroup(group);

				if (group->GetID() == 0) {
					Inviter->Message(Chat::Red, "Unable to get new group id. Cannot create group.");
					break;
				}

				group->AddToGroup(Inviter);
				database.SetGroupLeaderName(group->GetID(), Inviter->GetName());
				group->UpdateGroupAAs();

				// SoD and later
				Inviter->CastToClient()->SendGroupCreatePacket();
				Inviter->CastToClient()->SendGroupLeaderChangePacket(Inviter->GetName());
				Inviter->CastToClient()->SendGroupJoinAcknowledge();

				group->GetXTargetAutoMgr()->merge(*Inviter->CastToClient()->GetXTargetAutoMgr());
				Inviter->CastToClient()->GetXTargetAutoMgr()->clear();
				Inviter->CastToClient()->SetXTargetAutoMgr(group->GetXTargetAutoMgr());
			}

			if (!group)
			{
				break;
			}

			auto outapp = new EQApplicationPacket(OP_GroupFollow, sizeof(GroupGeneric_Struct));
			GroupGeneric_Struct *gg = (GroupGeneric_Struct *)outapp->pBuffer;
			strn0cpy(gg->name1, sgfs->gf.name1, sizeof(gg->name1));
			strn0cpy(gg->name2, sgfs->gf.name2, sizeof(gg->name2));
			Inviter->CastToClient()->QueuePacket(outapp);
			safe_delete(outapp);

			if (!group->AddMember(nullptr, sgfs->gf.name2, sgfs->CharacterID))
				break;

			if (Inviter->CastToClient()->IsLFP())
				Inviter->CastToClient()->UpdateLFP();

			auto pack2 = new ServerPacket(ServerOP_GroupJoin, sizeof(ServerGroupJoin_Struct));
			auto gj = (ServerGroupJoin_Struct*)pack2->pBuffer;
			gj->gid = group->GetID();
			gj->zoneid = zone->GetZoneID();
			gj->instance_id = zone->GetInstanceID();
			strn0cpy(gj->member_name, sgfs->gf.name2, sizeof(gj->member_name));
			worldserver.SendPacket(pack2);
			safe_delete(pack2);



			// Send acknowledgement back to the Invitee to let them know we have added them to the group.
			auto pack3 =
				new ServerPacket(ServerOP_GroupFollowAck, sizeof(ServerGroupFollowAck_Struct));
			ServerGroupFollowAck_Struct* sgfas = (ServerGroupFollowAck_Struct*)pack3->pBuffer;
			strn0cpy(sgfas->Name, sgfs->gf.name2, sizeof(sgfas->Name));
			worldserver.SendPacket(pack3);
			safe_delete(pack3);
		}
		break;
	}
	case ServerOP_GroupFollowAck: {
		// The Inviter (in another zone) has successfully added the Invitee (in this zone) to the group.
		ServerGroupFollowAck_Struct* sgfas = (ServerGroupFollowAck_Struct*)pack->pBuffer;

		Client *client = entity_list.GetClientByName(sgfas->Name);

		if (!client) {
			break;
		}

		uint32 groupid = database.GetGroupID(client->GetName());

		Group* group = nullptr;

		if (groupid > 0)
		{
			group = entity_list.GetGroupByID(groupid);

			if (!group)
			{	//nobody from our group is here... start a new group
				group = new Group(groupid);

				if (group->GetID() != 0)
					entity_list.AddGroup(group, groupid);
				else
					safe_delete(group);
			}

			if (group)
				group->UpdatePlayer(client);
			else
			{
				if (client->GetMerc()) {
					Group::RemoveFromGroup(client->GetMerc());
				}

				Group::RemoveFromGroup(client);	//cannot re-establish group, kill it
			}

		}

		if (group)
		{
			if (client->GetMerc())
			{
				client->GetMerc()->MercJoinClientGroup();
			}
			database.RefreshGroupFromDB(client);

			group->SendHPManaEndPacketsTo(client);

			// If the group leader is not set, pull the group leader information from the database.
			if (!group->GetLeader())
			{
				char ln[64];
				char MainTankName[64];
				char AssistName[64];
				char PullerName[64];
				char NPCMarkerName[64];
				char mentoree_name[64];
				int mentor_percent;
				GroupLeadershipAA_Struct GLAA;
				memset(ln, 0, 64);
				database.GetGroupLeadershipInfo(group->GetID(), ln, MainTankName, AssistName, PullerName, NPCMarkerName, mentoree_name, &mentor_percent, &GLAA);
				Client *lc = entity_list.GetClientByName(ln);
				if (lc)
					group->SetLeader(lc);

				group->SetMainTank(MainTankName);
				group->SetMainAssist(AssistName);
				group->SetPuller(PullerName);
				group->SetNPCMarker(NPCMarkerName);
				group->SetGroupAAs(&GLAA);
				group->SetGroupMentor(mentor_percent, mentoree_name);
				client->JoinGroupXTargets(group);
			}
		}
		else if (client->GetMerc())
		{
			client->GetMerc()->MercJoinClientGroup();
		}
		break;

	}
	case ServerOP_GroupCancelInvite: {
		if (pack->size != sizeof(GroupCancel_Struct)) {
			break;
		}
		GroupCancel_Struct* sgcs = (GroupCancel_Struct*)pack->pBuffer;
		sgcs->name1[sizeof(sgcs->name1) - 1] = '\0';

		Mob* Inviter = entity_list.GetClientByName(sgcs->name1);

		if (Inviter && Inviter->IsClient())
		{
			auto outapp = new EQApplicationPacket(OP_GroupCancelInvite, sizeof(GroupCancel_Struct));
			memcpy(outapp->pBuffer, sgcs, sizeof(GroupCancel_Struct));
			Inviter->CastToClient()->QueuePacket(outapp);
			safe_delete(outapp);
		}
		break;
	}
	case ServerOP_GroupJoin: {
		auto gj = (ServerGroupJoin_Struct*)pack->pBuffer;
		if (zone) {
			if (gj->zoneid == zone->GetZoneID() && gj->instance_id == zone->GetInstanceID())
				break;

			Group* g = entity_list.GetGroupByID(gj->gid);
			if (g)
				g->AddMember(gj->member_name);

			entity_list.SendGroupJoin(gj->gid, gj->member_name);
		}
		break;
	}
	case ServerOP_ForceGroupUpdate: {
		ServerForceGroupUpdate_Struct* fgu = (ServerForceGroupUpdate_Struct*)pack->pBuffer;
		if (zone) {
			if (fgu->origZoneID == zone->GetZoneID() && fgu->instance_id == zone->GetInstanceID())
				break;

			entity_list.ForceGroupUpdate(fgu->gid);
		}
		break;
	}
	case ServerOP_IsOwnerOnline: {
		auto o = (ServerIsOwnerOnline_Struct*)pack->pBuffer;
		if (zone) {
			if (o->zone_id != zone->GetZoneID()) {
				break;
			}

			Corpse* c = entity_list.GetCorpseByID(o->corpse_id);
			if (c && o->online) {
				c->SetOwnerOnline(true);
			} else if (c) {
				c->SetOwnerOnline(false);
			}
		}
		break;
	}
	case ServerOP_OOZGroupMessage: {
		ServerGroupChannelMessage_Struct* gcm = (ServerGroupChannelMessage_Struct*)pack->pBuffer;
		if (zone) {
			if (gcm->zoneid == zone->GetZoneID() && gcm->instanceid == zone->GetInstanceID())
				break;

			entity_list.GroupMessage(gcm->groupid, gcm->from, gcm->message);
		}
		break;
	}
	case ServerOP_DisbandGroup: {
		ServerDisbandGroup_Struct* sd = (ServerDisbandGroup_Struct*)pack->pBuffer;
		if (zone) {
			if (sd->zoneid == zone->GetZoneID() && sd->instance_id == zone->GetInstanceID())
				break;

			Group *g = entity_list.GetGroupByID(sd->groupid);
			if (g)
				g->DisbandGroup();
		}
		break;
	}
	case ServerOP_RaidAdd: {
		auto rga = (ServerRaidGeneralAction_Struct*)pack->pBuffer;
		if (zone) {
			if (rga->zoneid == zone->GetZoneID() && rga->instance_id == zone->GetInstanceID())
				break;

			Raid *r = entity_list.GetRaidByID(rga->rid);
			if (r) {
				r->LearnMembers();
				r->VerifyRaid();
				r->SendRaidAddAll(rga->playername);
			}
		}
		break;
	}
	case ServerOP_RaidRemove: {
		auto rga = (ServerRaidGeneralAction_Struct*)pack->pBuffer;
		if (zone) {
			if (rga->zoneid == zone->GetZoneID() && rga->instance_id == zone->GetInstanceID())
				break;

			Raid *r = entity_list.GetRaidByID(rga->rid);
			if (r) {
				r->SendRaidRemoveAll(rga->playername);
				Client *rem = entity_list.GetClientByName(rga->playername);
				if (rem) {
					rem->LeaveRaidXTargets(r);
					r->SendRaidDisband(rem);
				}
				r->LearnMembers();
				r->VerifyRaid();
			}
		}
		break;
	}
	case ServerOP_RaidDisband: {
		auto rga = (ServerRaidGeneralAction_Struct*)pack->pBuffer;
		if (zone) {
			if (rga->zoneid == zone->GetZoneID() && rga->instance_id == zone->GetInstanceID())
				break;

			Raid *r = entity_list.GetRaidByID(rga->rid);
			if (r) {
				r->SendRaidDisbandAll();
				r->LearnMembers();
				r->VerifyRaid();
			}
		}
		break;
	}
	case ServerOP_RaidLockFlag: {
		auto rga = (ServerRaidGeneralAction_Struct*)pack->pBuffer;
		if (zone) {
			if (rga->zoneid == zone->GetZoneID() && rga->instance_id == zone->GetInstanceID())
				break;

			Raid *r = entity_list.GetRaidByID(rga->rid);
			if (r) {
				r->GetRaidDetails(); //update our details
				if (rga->gid)
					r->SendRaidLock();
				else
					r->SendRaidUnlock();
			}
		}
		break;
	}
	case ServerOP_RaidChangeGroup: {
		auto rga = (ServerRaidGeneralAction_Struct*)pack->pBuffer;
		if (zone) {
			if (rga->zoneid == zone->GetZoneID() && rga->instance_id == zone->GetInstanceID())
				break;

			Raid *r = entity_list.GetRaidByID(rga->rid);
			if (r) {
				r->LearnMembers();
				r->VerifyRaid();
				Client *c = entity_list.GetClientByName(rga->playername);
				if (c) {
					r->SendRaidDisband(c);
					r->SendRaidRemoveAll(rga->playername);
					r->SendRaidCreate(c);
					r->SendMakeLeaderPacketTo(r->leadername, c);
					r->SendBulkRaid(c);
					r->SendRaidAddAll(rga->playername);
					if (r->IsLocked()) { r->SendRaidLockTo(c); }
				}
				else {
					r->SendRaidRemoveAll(rga->playername);
					r->SendRaidAddAll(rga->playername);
				}
			}
		}
		break;
	}
	case ServerOP_UpdateGroup: {
		auto rga = (ServerRaidGeneralAction_Struct*)pack->pBuffer;
		if (zone) {
			if (rga->zoneid == zone->GetZoneID() && rga->instance_id == zone->GetInstanceID())
				break;

			Raid *r = entity_list.GetRaidByID(rga->rid);
			if (r) {
				r->GroupUpdate(rga->gid, false);
			}
		}
		break;
	}
	case ServerOP_RaidGroupLeader: {
		auto rga = (ServerRaidGeneralAction_Struct*)pack->pBuffer;
		if (zone) {
			if (rga->zoneid == zone->GetZoneID() && rga->instance_id == zone->GetInstanceID())
				break;
		}
		break;
	}
	case ServerOP_RaidLeader: {
		auto rga = (ServerRaidGeneralAction_Struct*)pack->pBuffer;
		if (zone) {
			if (rga->zoneid == zone->GetZoneID() && rga->instance_id == zone->GetInstanceID())
				break;

			Raid *r = entity_list.GetRaidByID(rga->rid);
			if (r) {
				Client *c = entity_list.GetClientByName(rga->playername);
				strn0cpy(r->leadername, rga->playername, 64);
				if (c) {
					r->SetLeader(c);
				}
				r->LearnMembers();
				r->VerifyRaid();
				r->SendMakeLeaderPacket(rga->playername);
			}
		}
		break;
	}
	case ServerOP_DetailsChange: {
		auto rga = (ServerRaidGeneralAction_Struct*)pack->pBuffer;
		if (zone) {
			if (rga->zoneid == zone->GetZoneID() && rga->instance_id == zone->GetInstanceID())
				break;

			Raid *r = entity_list.GetRaidByID(rga->rid);
			if (r) {
				r->GetRaidDetails();
				r->LearnMembers();
				r->VerifyRaid();
			}
		}
		break;
	}
	case ServerOP_RaidGroupDisband: {
		auto rga = (ServerRaidGeneralAction_Struct*)pack->pBuffer;
		if (zone) {
			if (rga->zoneid == zone->GetZoneID() && rga->instance_id == zone->GetInstanceID())
				break;

			Client *c = entity_list.GetClientByName(rga->playername);
			if (c)
			{
				auto outapp =
					new EQApplicationPacket(OP_GroupUpdate, sizeof(GroupUpdate_Struct));
				auto gu = (GroupUpdate_Struct*)outapp->pBuffer;
				gu->action = groupActDisband;
				strn0cpy(gu->leadersname, c->GetName(), 64);
				strn0cpy(gu->yourname, c->GetName(), 64);
				c->FastQueuePacket(&outapp);
			}
		}
		break;
	}
	case ServerOP_RaidGroupAdd: {
		auto rga = (ServerRaidGroupAction_Struct*)pack->pBuffer;
		if (zone) {
			Raid *r = entity_list.GetRaidByID(rga->rid);
			if (r) {
				r->LearnMembers();
				r->VerifyRaid();
				auto outapp = new EQApplicationPacket(OP_GroupUpdate, sizeof(GroupJoin_Struct));
				auto gj = (GroupJoin_Struct*)outapp->pBuffer;
				strn0cpy(gj->membername, rga->membername, 64);
				gj->action = groupActJoin;

				for (const auto& m : r->members) {
					if (m.is_bot) {
						continue;
					}

					if (m.member && strcmp(m.member->GetName(), rga->membername) != 0) {
						if ((rga->gid < MAX_RAID_GROUPS) && rga->gid == m.group_number) {
							strn0cpy(gj->yourname, m.member->GetName(), 64);
							m.member->QueuePacket(outapp);
						}
					}
				}
				safe_delete(outapp);
			}
		}
		break;
	}
	case ServerOP_RaidGroupRemove: {
		auto rga = (ServerRaidGroupAction_Struct*)pack->pBuffer;
		if (zone) {
			Raid *r = entity_list.GetRaidByID(rga->rid);
			if (r) {
				r->LearnMembers();
				r->VerifyRaid();
				auto outapp = new EQApplicationPacket(OP_GroupUpdate, sizeof(GroupJoin_Struct));
				auto gj = (GroupJoin_Struct*)outapp->pBuffer;
				strn0cpy(gj->membername, rga->membername, 64);
				gj->action = groupActLeave;

				for (const auto& m : r->members) {
					if (m.is_bot) {
						continue;
					}

					if (m.member && strcmp(m.member->GetName(), rga->membername) != 0) {
						if ((rga->gid < MAX_RAID_GROUPS) && rga->gid == m.group_number) {
							strn0cpy(gj->yourname, m.member->GetName(), 64);
							m.member->QueuePacket(outapp);
						}
					}
				}
				safe_delete(outapp);
			}
		}
		break;
	}
	case ServerOP_RaidGroupSay: {
		auto rmsg = (ServerRaidMessage_Struct*)pack->pBuffer;
		if (zone) {
			Raid *r = entity_list.GetRaidByID(rmsg->rid);
			if (r) {
				for (const auto& m :r->members) {
					if (m.is_bot) {
						continue;
					}

					if (m.member && strcmp(m.member->GetName(), rmsg->from) != 0) {
						if (m.group_number == rmsg->gid) {
							if (m.member->GetFilter(FilterGroupChat) != 0) {
								m.member->ChannelMessageSend(rmsg->from, m.member->GetName(), ChatChannel_Group, rmsg->language, rmsg->lang_skill, rmsg->message);
							}
						}
					}
				}
			}
		}
		break;
	}
	case ServerOP_RaidSay: {
		auto rmsg = (ServerRaidMessage_Struct*)pack->pBuffer;
		if (zone) {
			Raid *r = entity_list.GetRaidByID(rmsg->rid);

			if (r) {
				for (const auto& m :r->members) {
					if (m.is_bot) {
						continue;
					}

					if (m.member) {
						if (strcmp(rmsg->from, m.member->GetName()) != 0) {
							if (!m.is_bot && m.member->GetFilter(FilterGroupChat) != 0) {
								m.member->ChannelMessageSend(rmsg->from, m.member->GetName(), ChatChannel_Raid, rmsg->language, rmsg->lang_skill, rmsg->message);
							}
						}
					}
				}
			}
		}
		break;
	}
	case ServerOP_RaidMOTD: {
		ServerRaidMOTD_Struct *rmotd = (ServerRaidMOTD_Struct *)pack->pBuffer;
		if (!zone)
			break;
		Raid *r = entity_list.GetRaidByID(rmotd->rid);
		if (!r)
			break;
		r->SetRaidMOTD(std::string(rmotd->motd));
		r->SendRaidMOTD();
		break;
	}
	case ServerOP_RaidNote: {
		auto snote = (ServerRaidNote_Struct*)pack->pBuffer;
		if (snote->rid > 0) {
			Raid* r = entity_list.GetRaidByID(snote->rid);
			if (r) {
				r->SendRaidNotes();
			}
		}
		break;
	}
	case ServerOP_SpawnPlayerCorpse: {
		auto   *s = (SpawnPlayerCorpse_Struct *) pack->pBuffer;
		Corpse *c = database.LoadCharacterCorpse(s->player_corpse_id);
		if (c) {
			c->Spawn();
		}
		else {
			LogError("Unable to load player corpse id [{}] for zone [{}]", s->player_corpse_id, zone->GetShortName());
		}

		break;
	}
	case ServerOP_Consent: {
		ServerOP_Consent_Struct* s = (ServerOP_Consent_Struct*)pack->pBuffer;

		bool found_corpse = false;
		for (auto const& it : entity_list.GetCorpseList()) {
			if (it.second->IsPlayerCorpse() && strcmp(it.second->GetOwnerName(), s->ownername) == 0) {
				if (s->consent_type == EQ::consent::Normal) {
					if (s->permission == 1) {
						it.second->AddConsentName(s->grantname);
					}
					else {
						it.second->RemoveConsentName(s->grantname);
					}
				}
				else if (s->consent_type == EQ::consent::Group) {
					it.second->SetConsentGroupID(s->consent_id);
				}
				else if (s->consent_type == EQ::consent::Raid) {
					it.second->SetConsentRaidID(s->consent_id);
				}
				else if (s->consent_type == EQ::consent::Guild) {
					it.second->SetConsentGuildID(s->consent_id);
				}
				found_corpse = true;
			}
		}

		if (found_corpse) {
			// forward the grant/deny message for this zone to both owner and granted
			auto outapp = new ServerPacket(ServerOP_Consent_Response, sizeof(ServerOP_Consent_Struct));
			ServerOP_Consent_Struct* scs = (ServerOP_Consent_Struct*)outapp->pBuffer;
			memcpy(outapp->pBuffer, s, sizeof(ServerOP_Consent_Struct));
			if (zone) {
				strn0cpy(scs->zonename, zone->GetLongName(), sizeof(scs->zonename));
			}
			worldserver.SendPacket(outapp);
			safe_delete(outapp);
		}
		break;
	}
	case ServerOP_Consent_Response: {
		ServerOP_Consent_Struct* s = (ServerOP_Consent_Struct*)pack->pBuffer;
		Client* owner_client = entity_list.GetClientByName(s->ownername);
		Client* grant_client = nullptr;
		if (s->consent_type == EQ::consent::Normal) {
			grant_client = entity_list.GetClientByName(s->grantname);
		}
		if (owner_client || grant_client) {
			auto outapp = new EQApplicationPacket(OP_ConsentResponse, sizeof(ConsentResponse_Struct));
			ConsentResponse_Struct* crs = (ConsentResponse_Struct*)outapp->pBuffer;
			strn0cpy(crs->grantname, s->grantname, sizeof(crs->grantname));
			strn0cpy(crs->ownername, s->ownername, sizeof(crs->ownername));
			crs->permission = s->permission;
			strn0cpy(crs->zonename, s->zonename, sizeof(crs->zonename));
			if (owner_client) {
				owner_client->QueuePacket(outapp); // confirmation message to the owner
			}
			if (grant_client) {
				grant_client->QueuePacket(outapp); // message to the client being granted/denied
			}
			safe_delete(outapp);
		}
		break;
	}
	case ServerOP_LFGMatches: {
		HandleLFGMatches(pack);
		break;
	}
	case ServerOP_LFPMatches: {
		HandleLFPMatches(pack);
		break;
	}
	case ServerOP_UpdateSpawn: {
		if (zone)
		{
			UpdateSpawnTimer_Struct *ust = (UpdateSpawnTimer_Struct*)pack->pBuffer;
			LinkedListIterator<Spawn2*> iterator(zone->spawn2_list);
			iterator.Reset();
			while (iterator.MoreElements())
			{
				if (iterator.GetData()->GetID() == ust->id)
				{
					if (!iterator.GetData()->NPCPointerValid())
					{
						iterator.GetData()->SetTimer(ust->duration);
					}
					break;
				}
				iterator.Advance();
			}
		}
		break;
	}
	case ServerOP_InstanceUpdateTime:
	{
		ServerInstanceUpdateTime_Struct *iut = (ServerInstanceUpdateTime_Struct*)pack->pBuffer;
		if (zone)
		{
			if (zone->GetInstanceID() == iut->instance_id)
			{
				zone->SetInstanceTimer(iut->new_duration);
			}
		}
		break;
	}
	case ServerOP_DepopAllPlayersCorpses:
	{
		ServerDepopAllPlayersCorpses_Struct *sdapcs = (ServerDepopAllPlayersCorpses_Struct *)pack->pBuffer;

		if (zone && !((zone->GetZoneID() == sdapcs->ZoneID) && (zone->GetInstanceID() == sdapcs->InstanceID)))
			entity_list.RemoveAllCorpsesByCharID(sdapcs->CharacterID);

		break;

	}
	case ServerOP_DepopPlayerCorpse:
	{
		ServerDepopPlayerCorpse_Struct *sdpcs = (ServerDepopPlayerCorpse_Struct *)pack->pBuffer;

		if (zone && !((zone->GetZoneID() == sdpcs->ZoneID) && (zone->GetInstanceID() == sdpcs->InstanceID)))
			entity_list.RemoveCorpseByDBID(sdpcs->DBID);

		break;

	}
	case ServerOP_SpawnStatusChange:
	{
		if (zone)
		{
			ServerSpawnStatusChange_Struct *ssc = (ServerSpawnStatusChange_Struct*)pack->pBuffer;
			if (ssc->instance_id != zone->GetInstanceID()) {
				break;
			}

			LinkedListIterator<Spawn2 *> iterator(zone->spawn2_list);
			iterator.Reset();
			Spawn2 *found_spawn = nullptr;
			while (iterator.MoreElements()) {
				Spawn2 *cur = iterator.GetData();
				if (cur->GetID() == ssc->id) {
					found_spawn = cur;
					break;
				}
				iterator.Advance();
			}

			if (found_spawn) {
				if (ssc->new_status == 0) {
					found_spawn->Disable();
				}
				else {
					found_spawn->Enable();
				}
			}
		}
		break;
	}
	case ServerOP_QGlobalUpdate:
	{
		if (pack->size != sizeof(ServerQGlobalUpdate_Struct))
		{
			break;
		}

		if (zone)
		{
			ServerQGlobalUpdate_Struct *qgu = (ServerQGlobalUpdate_Struct*)pack->pBuffer;
			if (qgu->from_zone_id != zone->GetZoneID() || qgu->from_instance_id != zone->GetInstanceID())
			{
				QGlobal temp;
				temp.npc_id = qgu->npc_id;
				temp.char_id = qgu->char_id;
				temp.zone_id = qgu->zone_id;
				temp.expdate = qgu->expdate;
				temp.name.assign(qgu->name);
				temp.value.assign(qgu->value);
				entity_list.UpdateQGlobal(qgu->id, temp);
				zone->UpdateQGlobal(qgu->id, temp);
			}
		}
		break;
	}
	case ServerOP_QGlobalDelete:
	{
		if (pack->size != sizeof(ServerQGlobalDelete_Struct))
		{
			break;
		}

		if (zone)
		{
			ServerQGlobalDelete_Struct *qgd = (ServerQGlobalDelete_Struct*)pack->pBuffer;
			if (qgd->from_zone_id != zone->GetZoneID() || qgd->from_instance_id != zone->GetInstanceID())
			{
				entity_list.DeleteQGlobal(std::string((char*)qgd->name), qgd->npc_id, qgd->char_id, qgd->zone_id);
				zone->DeleteQGlobal(std::string((char*)qgd->name), qgd->npc_id, qgd->char_id, qgd->zone_id);
			}
		}
		break;
	}
	case ServerOP_AdventureRequestAccept:
	{
		ServerAdventureRequestAccept_Struct *ars = (ServerAdventureRequestAccept_Struct*)pack->pBuffer;
		Client *c = entity_list.GetClientByName(ars->leader);
		if (c)
		{
			c->NewAdventure(ars->id, ars->theme, ars->text, ars->member_count, (const char*)(pack->pBuffer + sizeof(ServerAdventureRequestAccept_Struct)));
			c->ClearPendingAdventureRequest();
		}
		break;
	}
	case ServerOP_AdventureRequestDeny:
	{
		ServerAdventureRequestDeny_Struct *ars = (ServerAdventureRequestDeny_Struct*)pack->pBuffer;
		Client *c = entity_list.GetClientByName(ars->leader);
		if (c)
		{
			c->SendAdventureError(ars->reason);
			c->ClearPendingAdventureRequest();
		}
		break;
	}
	case ServerOP_AdventureCreateDeny:
	{
		Client *c = entity_list.GetClientByName((const char*)pack->pBuffer);
		if (c)
		{
			c->ClearPendingAdventureData();
			c->ClearPendingAdventureCreate();
		}
		break;
	}
	case ServerOP_AdventureData:
	{
		Client *c = entity_list.GetClientByName((const char*)pack->pBuffer);
		if (c)
		{
			c->ClearAdventureData();
			auto adv_data = new char[pack->size];
			memcpy(adv_data, pack->pBuffer, pack->size);
			c->SetAdventureData(adv_data);
			c->ClearPendingAdventureData();
			c->ClearPendingAdventureCreate();
			c->SendAdventureDetails();
		}
		break;
	}
	case ServerOP_AdventureDataClear:
	{
		Client *c = entity_list.GetClientByName((const char*)pack->pBuffer);
		if (c)
		{
			if (c->HasAdventureData())
			{
				c->ClearAdventureData();
				c->SendAdventureError("You are not currently assigned to an adventure.");
			}
		}
		break;
	}
	case ServerOP_AdventureClickDoorReply:
	{
		ServerPlayerClickedAdventureDoorReply_Struct *adr = (ServerPlayerClickedAdventureDoorReply_Struct*)pack->pBuffer;
		Client *c = entity_list.GetClientByName(adr->player);
		if (c)
		{
			c->ClearPendingAdventureDoorClick();
			c->MovePC(adr->zone_id, adr->instance_id, adr->x, adr->y, adr->z, adr->h, 0);
		}
		break;
	}
	case ServerOP_AdventureClickDoorError:
	{
		Client *c = entity_list.GetClientByName((const char*)pack->pBuffer);
		if (c)
		{
			c->ClearPendingAdventureDoorClick();
			c->MessageString(Chat::Red, 5141);
		}
		break;
	}
	case ServerOP_AdventureLeaveReply:
	{
		Client *c = entity_list.GetClientByName((const char*)pack->pBuffer);
		if (c)
		{
			c->ClearPendingAdventureLeave();
			c->ClearCurrentAdventure();
		}
		break;
	}
	case ServerOP_AdventureLeaveDeny:
	{
		Client *c = entity_list.GetClientByName((const char*)pack->pBuffer);
		if (c)
		{
			c->ClearPendingAdventureLeave();
			c->Message(Chat::Red, "You cannot leave this adventure at this time.");
		}
		break;
	}
	case ServerOP_AdventureCountUpdate:
	{
		ServerAdventureCountUpdate_Struct *ac = (ServerAdventureCountUpdate_Struct*)pack->pBuffer;
		Client *c = entity_list.GetClientByName(ac->player);
		if (c)
		{
			c->SendAdventureCount(ac->count, ac->total);
		}
		break;
	}
	case ServerOP_AdventureZoneData:
	{
		if (zone)
		{
			safe_delete(zone->adv_data);
			zone->adv_data = new char[pack->size];
			memcpy(zone->adv_data, pack->pBuffer, pack->size);
			ServerZoneAdventureDataReply_Struct* ds = (ServerZoneAdventureDataReply_Struct*)zone->adv_data;
		}
		break;
	}
	case ServerOP_AdventureFinish:
	{
		ServerAdventureFinish_Struct *af = (ServerAdventureFinish_Struct*)pack->pBuffer;
		Client *c = entity_list.GetClientByName(af->player);
		if (c)
		{
			c->AdventureFinish(af->win, af->theme, af->points);
		}
		break;
	}
	case ServerOP_AdventureLeaderboard:
	{
		Client *c = entity_list.GetClientByName((const char*)pack->pBuffer);
		if (c)
		{
			auto outapp = new EQApplicationPacket(OP_AdventureLeaderboardReply,
				sizeof(AdventureLeaderboard_Struct));
			memcpy(outapp->pBuffer, pack->pBuffer + 64, sizeof(AdventureLeaderboard_Struct));
			c->FastQueuePacket(&outapp);
		}
		break;
	}
	case ServerOP_ServerReloadRequest:
	{
		auto o = (ServerReload::Request*) pack->pBuffer;
		QueueReload(*o);
		break;
	}
	case ServerOP_HsReloadGeneration:
	{
		// D5-8 (hot-patch-ops.md 9.2): a global reload with its generation; a duplicate (run already, queued, or held in
		// a loaded state) is dropped
		ServerReload::Request                              r;
		std::optional<hs::content::invalidate::Invalidate> invalidate;
		if (hs::reload_gen_z::OnNumbered(pack->pBuffer, pack->size, r, invalidate)) {
			if (invalidate) {
				QueueInvalidate(*invalidate);
			}
			else {
				QueueReload(r);
			}
		}
		break;
	}
	case ServerOP_CameraShake:
	{
		if (zone)
		{
			ServerCameraShake_Struct *scss = (ServerCameraShake_Struct*)pack->pBuffer;
			entity_list.CameraEffect(scss->duration, scss->intensity);
		}
		break;
	}
	case ServerOP_QueryServGeneric:
	{
		pack->SetReadPosition(8);
		char From[64];
		pack->ReadString(From);

		Client *c = entity_list.GetClientByName(From);

		if (!c)
			return;

		uint32 Type = pack->ReadUInt32();;

		switch (Type)
		{
		case QSG_LFGuild:
		{
			c->HandleLFGuildResponse(pack);
			break;
		}

		default:
			break;
		}

		break;
	}
	case ServerOP_UCSServerStatusReply:
	{
		auto ucsss = (UCSServerStatus_Struct *) pack->pBuffer;
		if (zone) {
			zone->SetUCSServerAvailable((ucsss->available != 0), ucsss->timestamp);
			LogInfo("UCS Server is now [{}]", (ucsss->available == 1 ? "online" : "offline"));

			for (auto &e : entity_list.GetClientList()) {
				e.second->ReconnectUCS();
			}
		}
		break;
	}
	case ServerOP_CZDialogueWindow:
	{
		auto s = (CZDialogueWindow_Struct*) pack->pBuffer;

		if (s->update_type == CZUpdateType_Character) {
			Client* c = entity_list.GetClientByCharID(s->update_identifier);
			if (c) {
				DialogueWindow::Render(c, s->message);
			}
		} else if (s->update_type == CZUpdateType_Group) {
			Group* g = entity_list.GetGroupByID(s->update_identifier);
			if (g) {
				for (const auto& m : g->members) {
					if (m && m->IsClient()) {
						DialogueWindow::Render(m->CastToClient(), s->message);
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Raid) {
			Raid* r = entity_list.GetRaidByID(s->update_identifier);
			if (r) {
				for (const auto& m : r->members) {
					if (m.member && m.member->IsClient()) {
						DialogueWindow::Render(m.member->CastToClient(), s->message);
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Guild) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->IsInGuild(s->update_identifier)) {
					DialogueWindow::Render(c.second, s->message);
				}
			}
		} else if (s->update_type == CZUpdateType_Expedition) {
			for (const auto& c: entity_list.GetClientList()) {
				if (c.second->GetExpedition() && c.second->GetExpedition()->GetID() == s->update_identifier) {
					DialogueWindow::Render(c.second, s->message);
				}
			}
		} else if (s->update_type == CZUpdateType_ClientName) {
			Client* c = entity_list.GetClientByName(s->client_name);
			if (c) {
				DialogueWindow::Render(c, s->message);
			}
		}

		break;
	}
	case ServerOP_CZAchievementStateUpdateWake:
	{
		if (pack->size != sizeof(ServerCharacterID_Struct)) {
			LogError(
				"Received achievement state update wake packet with invalid size [{}]",
				pack->size
			);
			break;
		}

		ServerCharacterID_Struct wake;
		std::memcpy(&wake, pack->pBuffer, sizeof(wake));
		if (auto client = entity_list.GetClientByCharID(wake.char_id)) {
			client->NotifyAchievementStateUpdatePending();
		}
		break;
	}
	case ServerOP_CZLDoNUpdate:
	{
		auto u = (CZLDoNUpdate_Struct*) pack->pBuffer;

		if (u->update_type == CZUpdateType_Character) {
			Client* c = entity_list.GetClientByCharID(u->update_identifier);
			if (c) {
				switch (u->update_subtype) {
					case CZLDoNUpdateSubtype_AddLoss:
						c->UpdateLDoNWinLoss(u->theme_id, false);
						break;
					case CZLDoNUpdateSubtype_AddPoints:
						c->UpdateLDoNPoints(u->theme_id, u->points);
						break;
					case CZLDoNUpdateSubtype_AddWin:
						c->UpdateLDoNWinLoss(u->theme_id, true);
						break;
					case CZLDoNUpdateSubtype_RemoveLoss:
						c->UpdateLDoNWinLoss(u->theme_id, false, true);
						break;
					case CZLDoNUpdateSubtype_RemoveWin:
						c->UpdateLDoNWinLoss(u->theme_id, true, true);
						break;
					default:
						break;
				}
			}
			break;
		} else if (u->update_type == CZUpdateType_Group) {
			Group* g = entity_list.GetGroupByID(u->update_identifier);
			if (g) {
				for (const auto& m : g->members) {
					if (m && m->IsClient()) {
						switch (u->update_subtype) {
							case CZLDoNUpdateSubtype_AddLoss:
								m->CastToClient()->UpdateLDoNWinLoss(u->theme_id, false);
								break;
							case CZLDoNUpdateSubtype_AddPoints:
								m->CastToClient()->UpdateLDoNPoints(u->theme_id, u->points);
								break;
							case CZLDoNUpdateSubtype_AddWin:
								m->CastToClient()->UpdateLDoNWinLoss(u->theme_id, true);
								break;
							case CZLDoNUpdateSubtype_RemoveLoss:
								m->CastToClient()->UpdateLDoNWinLoss(u->theme_id, false, true);
								break;
							case CZLDoNUpdateSubtype_RemoveWin:
								m->CastToClient()->UpdateLDoNWinLoss(u->theme_id, true, true);
								break;
							default:
								break;
						}
					}
				}
			}
		} else if (u->update_type == CZUpdateType_Raid) {
			Raid* r = entity_list.GetRaidByID(u->update_identifier);
			if (r) {
				for (const auto& m : r->members) {
					if (m.member && m.member->IsClient()) {
						switch (u->update_subtype) {
							case CZLDoNUpdateSubtype_AddLoss:
								m.member->UpdateLDoNWinLoss(u->theme_id, false);
								break;
							case CZLDoNUpdateSubtype_AddPoints:
								m.member->UpdateLDoNPoints(u->theme_id, u->points);
								break;
							case CZLDoNUpdateSubtype_AddWin:
								m.member->UpdateLDoNWinLoss(u->theme_id, true);
								break;
							case CZLDoNUpdateSubtype_RemoveLoss:
								m.member->UpdateLDoNWinLoss(u->theme_id, false, true);
								break;
							case CZLDoNUpdateSubtype_RemoveWin:
								m.member->UpdateLDoNWinLoss(u->theme_id, true, true);
								break;
							default:
								break;
						}
					}
				}
			}
		} else if (u->update_type == CZUpdateType_Guild) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->IsInGuild(u->update_identifier)) {
					switch (u->update_subtype) {
						case CZLDoNUpdateSubtype_AddLoss:
							c.second->UpdateLDoNWinLoss(u->theme_id, false);
							break;
						case CZLDoNUpdateSubtype_AddPoints:
							c.second->UpdateLDoNPoints(u->theme_id, u->points);
							break;
						case CZLDoNUpdateSubtype_AddWin:
							c.second->UpdateLDoNWinLoss(u->theme_id, true);
							break;
						case CZLDoNUpdateSubtype_RemoveLoss:
							c.second->UpdateLDoNWinLoss(u->theme_id, false, true);
							break;
						case CZLDoNUpdateSubtype_RemoveWin:
							c.second->UpdateLDoNWinLoss(u->theme_id, true, true);
							break;
						default:
							break;
					}
				}
			}
		} else if (u->update_type == CZUpdateType_Expedition) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->GetExpedition() && c.second->GetExpedition()->GetID() == u->update_identifier) {
					switch (u->update_subtype) {
						case CZLDoNUpdateSubtype_AddLoss:
							c.second->UpdateLDoNWinLoss(u->theme_id, false);
							break;
						case CZLDoNUpdateSubtype_AddPoints:
							c.second->UpdateLDoNPoints(u->theme_id, u->points);
							break;
						case CZLDoNUpdateSubtype_AddWin:
							c.second->UpdateLDoNWinLoss(u->theme_id, true);
							break;
						case CZLDoNUpdateSubtype_RemoveLoss:
							c.second->UpdateLDoNWinLoss(u->theme_id, false, true);
							break;
						case CZLDoNUpdateSubtype_RemoveWin:
							c.second->UpdateLDoNWinLoss(u->theme_id, true, true);
							break;
						default:
							break;
					}
				}
			}
		} else if (u->update_type == CZUpdateType_ClientName) {
			Client* c = entity_list.GetClientByName(u->client_name);
			if (c) {
				switch (u->update_subtype) {
					case CZLDoNUpdateSubtype_AddLoss:
						c->UpdateLDoNWinLoss(u->theme_id, false);
						break;
					case CZLDoNUpdateSubtype_AddPoints:
						c->UpdateLDoNPoints(u->theme_id, u->points);
						break;
					case CZLDoNUpdateSubtype_AddWin:
						c->UpdateLDoNWinLoss(u->theme_id, true);
						break;
					case CZLDoNUpdateSubtype_RemoveLoss:
						c->UpdateLDoNWinLoss(u->theme_id, false, true);
						break;
					case CZLDoNUpdateSubtype_RemoveWin:
						c->UpdateLDoNWinLoss(u->theme_id, true, true);
						break;
					default:
						break;
				}
			}
			break;
		}
		break;
	}
	case ServerOP_CZMarquee:
	{
		auto s = (CZMarquee_Struct*) pack->pBuffer;

		if (s->update_type == CZUpdateType_Character) {
			Client* c = entity_list.GetClientByCharID(s->update_identifier);
			if (c) {
				c->SendMarqueeMessage(s->type, s->priority, s->fade_in, s->fade_out, s->duration, s->message);
			}
		} else if (s->update_type == CZUpdateType_Group) {
			Group* g = entity_list.GetGroupByID(s->update_identifier);
			if (g) {
				for (const auto& m : g->members) {
					if (m && m->IsClient()) {
						m->CastToClient()->SendMarqueeMessage(
							s->type,
							s->priority,
							s->fade_in,
							s->fade_out,
							s->duration,
							s->message
						);
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Raid) {
			Raid* r = entity_list.GetRaidByID(s->update_identifier);
			if (r) {
				for (const auto& m : r->members) {
					if (m.member && m.member->IsClient()) {
						m.member->CastToClient()->SendMarqueeMessage(
							s->type,
							s->priority,
							s->fade_in,
							s->fade_out,
							s->duration,
							s->message
						);
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Guild) {
			for (const auto& c: entity_list.GetClientList()) {
				if (c.second->IsInGuild(s->update_identifier)) {
					c.second->SendMarqueeMessage(
						s->type,
						s->priority,
						s->fade_in,
						s->fade_out,
						s->duration,
						s->message
					);
				}
			}
		} else if (s->update_type == CZUpdateType_Expedition) {
			for (const auto& c: entity_list.GetClientList()) {
				if (c.second->GetExpedition() && c.second->GetExpedition()->GetID() == s->update_identifier) {
					c.second->SendMarqueeMessage(
						s->type,
						s->priority,
						s->fade_in,
						s->fade_out,
						s->duration,
						s->message
					);
				}
			}
		} else if (s->update_type == CZUpdateType_ClientName) {
			Client* c = entity_list.GetClientByName(s->client_name);
			if (c) {
				c->SendMarqueeMessage(s->type, s->priority, s->fade_in, s->fade_out, s->duration, s->message);
			}
		}

		break;
	}
	case ServerOP_CZMessage:
	{
		auto s = (CZMessage_Struct*) pack->pBuffer;

		if (s->update_type == CZUpdateType_Character) {
			Client* c = entity_list.GetClientByCharID(s->update_identifier);
			if (c) {
				c->Message(s->type, "%s", s->message);
			}
		} else if (s->update_type == CZUpdateType_Group) {
			Group* g = entity_list.GetGroupByID(s->update_identifier);
			if (g) {
				for (const auto& m : g->members) {
					if (m && m->IsClient()) {
						m->CastToClient()->Message(s->type, "%s", s->message);
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Raid) {
			Raid* r = entity_list.GetRaidByID(s->update_identifier);
			if (r) {
				for (const auto& m : r->members) {
					if (m.member && m.member->IsClient()) {
						m.member->CastToClient()->Message(s->type, "%s", s->message);
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Guild) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->IsInGuild(s->update_identifier)) {
					c.second->Message(s->type, "%s", s->message);
				}
			}
		} else if (s->update_type == CZUpdateType_Expedition) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->GetExpedition() && c.second->GetExpedition()->GetID() == s->update_identifier) {
					c.second->Message(s->type, "%s", s->message);
				}
			}
		} else if (s->update_type == CZUpdateType_ClientName) {
			Client* c = entity_list.GetClientByName(s->client_name);
			if (c) {
				c->Message(s->type, "%s", s->message);
			}
		}

		break;
	}
	case ServerOP_CZMove:
	{
		auto s = (CZMove_Struct*) pack->pBuffer;

		if (Strings::IsNumber(s->client_name) || Strings::IsNumber(s->zone_short_name)) {
			break;
		}

		if (s->update_type == CZUpdateType_Character) {
			Client* c = entity_list.GetClientByCharID(s->update_identifier);
			if (c) {
				switch (s->update_subtype) {
					case CZMoveUpdateSubtype_MoveZone:
						c->MoveZone(s->zone_short_name.c_str(), s->coordinates);
						break;
					case CZMoveUpdateSubtype_MoveZoneInstance:
						c->MoveZoneInstance(s->instance_id, s->coordinates);
						break;
				}
			}
		} else if (s->update_type == CZUpdateType_Group) {
			Group* g = entity_list.GetGroupByID(s->update_identifier);
			if (g) {
				for (const auto& m : g->members) {
					if (m && m->IsClient()) {
						switch (s->update_subtype) {
							case CZMoveUpdateSubtype_MoveZone:
								m->CastToClient()->MoveZone(s->zone_short_name.c_str(), s->coordinates);
								break;
							case CZMoveUpdateSubtype_MoveZoneInstance:
								m->CastToClient()->MoveZoneInstance(s->instance_id, s->coordinates);
								break;
						}
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Raid) {
			Raid* r = entity_list.GetRaidByID(s->update_identifier);
			if (r) {
				for (const auto& m : r->members) {
					if (m.member && m.member->IsClient()) {
						switch (s->update_subtype) {
							case CZMoveUpdateSubtype_MoveZone:
								m.member->CastToClient()->MoveZone(s->zone_short_name.c_str(), s->coordinates);
								break;
							case CZMoveUpdateSubtype_MoveZoneInstance:
								m.member->CastToClient()->MoveZoneInstance(s->instance_id, s->coordinates);
								break;
						}
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Guild) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->IsInGuild(s->update_identifier)) {
					switch (s->update_subtype) {
						case CZMoveUpdateSubtype_MoveZone:
							c.second->MoveZone(s->zone_short_name.c_str(), s->coordinates);
							break;
						case CZMoveUpdateSubtype_MoveZoneInstance:
							c.second->MoveZoneInstance(s->instance_id, s->coordinates);
							break;
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Expedition) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->GetExpedition() && c.second->GetExpeditionID() == s->update_identifier) {
					switch (s->update_subtype) {
						case CZMoveUpdateSubtype_MoveZone:
							c.second->MoveZone(s->zone_short_name.c_str(), s->coordinates);
							break;
						case CZMoveUpdateSubtype_MoveZoneInstance:
							c.second->MoveZoneInstance(s->instance_id, s->coordinates);
							break;
					}
				}
			}
		} else if (s->update_type == CZUpdateType_ClientName) {
			Client* c = entity_list.GetClientByName(s->client_name.c_str());
			if (c) {
				switch (s->update_subtype) {
					case CZMoveUpdateSubtype_MoveZone:
						c->MoveZone(s->zone_short_name.c_str(), s->coordinates);
						break;
					case CZMoveUpdateSubtype_MoveZoneInstance:
						c->MoveZoneInstance(s->instance_id, s->coordinates);
						break;
				}
			}
		}

		break;
	}
	case ServerOP_CZSetEntityVariable:
	{
		auto s = (CZSetEntityVariable_Struct*) pack->pBuffer;

		if (s->update_type == CZUpdateType_Character) {
			Client* c = entity_list.GetClientByCharID(s->update_identifier);
			if (c) {
				c->SetEntityVariable(s->variable_name, s->variable_value);
			}
		} else if (s->update_type == CZUpdateType_Group) {
			Group* g = entity_list.GetGroupByID(s->update_identifier);
			if (g) {
				for (const auto& m : g->members) {
					if (m && m->IsClient()) {
						m->SetEntityVariable(s->variable_name, s->variable_value);
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Raid) {
			Raid* r = entity_list.GetRaidByID(s->update_identifier);
			if (r) {
				for (const auto& m : r->members) {
					if (m.member && m.member->IsClient()) {
						m.member->CastToClient()->SetEntityVariable(s->variable_name, s->variable_value);
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Guild) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->IsInGuild(s->update_identifier)) {
					c.second->SetEntityVariable(s->variable_name, s->variable_value);
				}
			}
		} else if (s->update_type == CZUpdateType_Expedition) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->GetExpedition() && c.second->GetExpedition()->GetID() == s->update_identifier) {
					c.second->SetEntityVariable(s->variable_name, s->variable_value);
				}
			}
		} else if (s->update_type == CZUpdateType_ClientName) {
			Client* c = entity_list.GetClientByName(s->client_name);
			if (c) {
				c->SetEntityVariable(s->variable_name, s->variable_value);
			}
		} else if (s->update_type == CZUpdateType_NPC) {
			NPC* n = entity_list.GetNPCByNPCTypeID(s->update_identifier);
			if (n) {
				n->SetEntityVariable(s->variable_name, s->variable_value);
			}
		}

		break;
	}
	case ServerOP_HsContentInvalidate:
	{
		QueueInvalidate(p);
		break;
	}
	case ServerOP_HailstoneContentVersion:
	{
		ZoneContentFeed::HandleVersion(pack);
		break;
	}
	case ServerOP_HailstoneContentReply:
	{
		ZoneContentFeed::HandleReply(pack);
		break;
	}
	case ServerOP_HailstoneGuildInvite:
	{
		HailstoneGuildInvites::HandleWorldMessage(pack);
		break;
	}
	case ServerOP_HailstoneManagement:
	{
		HsManagement::HandleWorld(pack);
		break;
	}
	case ServerOP_HailstoneAddon:
	{
#ifdef LUA_EQEMU
		if (pack->size < sizeof(ServerHailstoneAddon_Struct)) {
			break;
		}
		auto s = reinterpret_cast<ServerHailstoneAddon_Struct*>(pack->pBuffer);
		if (s->length > pack->size - sizeof(ServerHailstoneAddon_Struct) || !zone) {
			break;
		}
		s->addon[sizeof(s->addon) - 1]         = 0;
		s->from_zone[sizeof(s->from_zone) - 1] = 0;
		s->to_zone[sizeof(s->to_zone) - 1]     = 0;
		const bool everywhere = std::string(s->to_zone) == "*";
		const bool here       = everywhere || Strings::EqualFold(s->to_zone, zone->GetShortName());
		const bool sender     = s->from_zone_id == zone->GetZoneID() && s->from_instance_id == zone->GetInstanceID();
		if (here && !(everywhere && sender)) {
			if (auto* addons = hs::ZoneAddons()) {
				addons->CrossZoneMessage(s->addon, s->from_zone, std::string_view(s->payload, s->length));
			}
		}
#endif
		break;
	}
	case ServerOP_CZSignal:
	{
		auto s = (CZSignal_Struct*) pack->pBuffer;

		if (s->update_type == CZUpdateType_Character) {
			Client* c = entity_list.GetClientByCharID(s->update_identifier);
			if (c) {
				c->Signal(s->signal_id);
			}
		} else if (s->update_type == CZUpdateType_Group) {
			Group* g = entity_list.GetGroupByID(s->update_identifier);
			if (g) {
				for (const auto& m : g->members) {
					if (m && m->IsClient()) {
						m->CastToClient()->Signal(s->signal_id);
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Raid) {
			Raid* r = entity_list.GetRaidByID(s->update_identifier);
			if (r) {
				for (const auto& m : r->members) {
					if (m.member && m.member->IsClient()) {
						m.member->CastToClient()->Signal(s->signal_id);
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Guild) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->IsInGuild(s->update_identifier)) {
					c.second->Signal(s->signal_id);
				}
			}
		} else if (s->update_type == CZUpdateType_Expedition) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->GetExpedition() && c.second->GetExpedition()->GetID() == s->update_identifier) {
					c.second->Signal(s->signal_id);
				}
			}
		} else if (s->update_type == CZUpdateType_ClientName) {
			Client* c = entity_list.GetClientByName(s->client_name);
			if (c) {
				c->Signal(s->signal_id);
			}
		} else if (s->update_type == CZUpdateType_NPC) {
			NPC* n = entity_list.GetNPCByNPCTypeID(s->update_identifier);
			if (n) {
				n->SignalNPC(s->signal_id);
			}
		}

		break;
	}
	case ServerOP_CZSpell:
	{
		auto s = (CZSpell_Struct*) pack->pBuffer;

		if (s->update_type == CZUpdateType_Character) {
			Client* c = entity_list.GetClientByCharID(s->update_identifier);
			if (c) {
				switch (s->update_subtype) {
					case CZSpellUpdateSubtype_Cast:
						c->ApplySpellBuff(s->spell_id);

						if (RuleB(Zone, AllowCrossZoneSpellsOnBots)) {
							for (const auto& b : entity_list.GetBotListByCharacterID(c->CharacterID())) {
								b->ApplySpellBuff(s->spell_id);

								if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
									if (b->HasPet()) {
										b->GetPet()->ApplySpellBuff(s->spell_id);
									}
								}
							}
						}

						if (RuleB(Zone, AllowCrossZoneSpellsOnMercs)) {
							if (c->GetMerc()) {
								c->GetMerc()->ApplySpellBuff(s->spell_id);
							}
						}

						if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
							if (c->HasPet()) {
								c->GetPet()->ApplySpellBuff(s->spell_id);
							}
						}

						break;
					case CZSpellUpdateSubtype_Remove:
						c->BuffFadeBySpellID(s->spell_id);

						if (RuleB(Zone, AllowCrossZoneSpellsOnBots)) {
							for (const auto& b : entity_list.GetBotListByCharacterID(c->CharacterID())) {
								b->BuffFadeBySpellID(s->spell_id);

								if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
									if (b->HasPet()) {
										b->GetPet()->BuffFadeBySpellID(s->spell_id);
									}
								}
							}
						}

						if (RuleB(Zone, AllowCrossZoneSpellsOnMercs)) {
							if (c->GetMerc()) {
								c->GetMerc()->BuffFadeBySpellID(s->spell_id);
							}
						}

						if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
							if (c->HasPet()) {
								c->GetPet()->BuffFadeBySpellID(s->spell_id);
							}
						}

						break;
				}
			}
		} else if (s->update_type == CZUpdateType_Group) {
			Group* g = entity_list.GetGroupByID(s->update_identifier);
			if (g) {
				for (const auto& m : g->members) {
					if (
						m &&
						(
							m->IsClient() ||
							(m->IsBot() && RuleB(Zone, AllowCrossZoneSpellsOnBots)) ||
							(m->IsMerc() && RuleB(Zone, AllowCrossZoneSpellsOnMercs))
						)
					) {
						switch (s->update_subtype) {
							case CZSpellUpdateSubtype_Cast:
								m->ApplySpellBuff(s->spell_id);

								if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
									if (m->HasPet()) {
										m->GetPet()->ApplySpellBuff(s->spell_id);
									}
								}

								break;
							case CZSpellUpdateSubtype_Remove:
								m->BuffFadeBySpellID(s->spell_id);

								if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
									if (m->HasPet()) {
										m->GetPet()->BuffFadeBySpellID(s->spell_id);
									}
								}

								break;
						}
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Raid) {
			Raid* r = entity_list.GetRaidByID(s->update_identifier);
			if (r) {
				for (const auto& m : r->members) {
					if (
						m.member &&
						(
							m.member->IsClient() ||
							(m.member->IsBot() && RuleB(Zone, AllowCrossZoneSpellsOnBots)) ||
							(m.member->IsMerc() && RuleB(Zone, AllowCrossZoneSpellsOnMercs))
						)
					){
						switch (s->update_subtype) {
							case CZSpellUpdateSubtype_Cast:
								m.member->ApplySpellBuff(s->spell_id);

								if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
									if (m.member->HasPet()) {
										m.member->GetPet()->ApplySpellBuff(s->spell_id);
									}
								}

								break;
							case CZSpellUpdateSubtype_Remove:
								m.member->BuffFadeBySpellID(s->spell_id);

								if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
									if (m.member->HasPet()) {
										m.member->GetPet()->BuffFadeBySpellID(s->spell_id);
									}
								}

								break;
						}
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Guild) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->IsInGuild(s->update_identifier)) {
					switch (s->update_subtype) {
						case CZSpellUpdateSubtype_Cast:
							c.second->ApplySpellBuff(s->spell_id);

							if (RuleB(Zone, AllowCrossZoneSpellsOnBots)) {
								for (const auto& b : entity_list.GetBotListByCharacterID(c.second->CharacterID())) {
									b->ApplySpellBuff(s->spell_id);

									if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
										if (b->HasPet()) {
											b->GetPet()->ApplySpellBuff(s->spell_id);
										}
									}
								}
							}

							if (RuleB(Zone, AllowCrossZoneSpellsOnMercs)) {
								if (c.second->GetMerc()) {
									c.second->GetMerc()->ApplySpellBuff(s->spell_id);
								}
							}

							if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
								if (c.second->HasPet()) {
									c.second->GetPet()->ApplySpellBuff(s->spell_id);
								}
							}

							break;
						case CZSpellUpdateSubtype_Remove:
							c.second->BuffFadeBySpellID(s->spell_id);

							if (RuleB(Zone, AllowCrossZoneSpellsOnBots)) {
								for (const auto& b : entity_list.GetBotListByCharacterID(c.second->CharacterID())) {
									b->BuffFadeBySpellID(s->spell_id);

									if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
										if (b->HasPet()) {
											b->GetPet()->BuffFadeBySpellID(s->spell_id);
										}
									}
								}
							}

							if (RuleB(Zone, AllowCrossZoneSpellsOnMercs)) {
								if (c.second->GetMerc()) {
									c.second->GetMerc()->BuffFadeBySpellID(s->spell_id);
								}
							}

							if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
								if (c.second->HasPet()) {
									c.second->GetPet()->BuffFadeBySpellID(s->spell_id);
								}
							}

							break;
					}
				}
			}
		} else if (s->update_type == CZUpdateType_Expedition) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->GetExpedition() && c.second->GetExpedition()->GetID() == s->update_identifier) {
					switch (s->update_subtype) {
						case CZSpellUpdateSubtype_Cast:
							c.second->ApplySpellBuff(s->spell_id);

							if (RuleB(Zone, AllowCrossZoneSpellsOnBots)) {
								for (const auto& b : entity_list.GetBotListByCharacterID(c.second->CharacterID())) {
									b->ApplySpellBuff(s->spell_id);

									if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
										if (b->HasPet()) {
											b->GetPet()->ApplySpellBuff(s->spell_id);
										}
									}
								}
							}

							if (RuleB(Zone, AllowCrossZoneSpellsOnMercs)) {
								if (c.second->GetMerc()) {
									c.second->GetMerc()->ApplySpellBuff(s->spell_id);
								}
							}

							if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
								if (c.second->HasPet()) {
									c.second->GetPet()->ApplySpellBuff(s->spell_id);
								}
							}

							break;
						case CZSpellUpdateSubtype_Remove:
							c.second->BuffFadeBySpellID(s->spell_id);

							if (RuleB(Zone, AllowCrossZoneSpellsOnBots)) {
								for (const auto& b : entity_list.GetBotListByCharacterID(c.second->CharacterID())) {
									b->BuffFadeBySpellID(s->spell_id);

									if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
										if (b->HasPet()) {
											b->GetPet()->BuffFadeBySpellID(s->spell_id);
										}
									}
								}
							}

							if (RuleB(Zone, AllowCrossZoneSpellsOnMercs)) {
								if (c.second->GetMerc()) {
									c.second->GetMerc()->BuffFadeBySpellID(s->spell_id);
								}
							}

							if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
								if (c.second->HasPet()) {
									c.second->GetPet()->BuffFadeBySpellID(s->spell_id);
								}
							}

							break;
					}
				}
			}
		} else if (s->update_type == CZUpdateType_ClientName) {
			Client* c = entity_list.GetClientByName(s->client_name);
			if (c) {
				switch (s->update_subtype) {
					case CZSpellUpdateSubtype_Cast:
						c->ApplySpellBuff(s->spell_id);

						if (RuleB(Zone, AllowCrossZoneSpellsOnBots)) {
							for (const auto& b : entity_list.GetBotListByCharacterID(c->CharacterID())) {
								b->ApplySpellBuff(s->spell_id);

								if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
									if (b->HasPet()) {
										b->GetPet()->ApplySpellBuff(s->spell_id);
									}
								}
							}
						}

						if (RuleB(Zone, AllowCrossZoneSpellsOnMercs)) {
							if (c->GetMerc()) {
								c->GetMerc()->ApplySpellBuff(s->spell_id);
							}
						}

						if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
							if (c->HasPet()) {
								c->GetPet()->ApplySpellBuff(s->spell_id);
							}
						}

						break;
					case CZSpellUpdateSubtype_Remove:
						c->BuffFadeBySpellID(s->spell_id);

						if (RuleB(Zone, AllowCrossZoneSpellsOnBots)) {
							for (const auto& b : entity_list.GetBotListByCharacterID(c->CharacterID())) {
								b->BuffFadeBySpellID(s->spell_id);

								if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
									if (b->HasPet()) {
										b->GetPet()->BuffFadeBySpellID(s->spell_id);
									}
								}
							}
						}

						if (RuleB(Zone, AllowCrossZoneSpellsOnMercs)) {
							if (c->GetMerc()) {
								c->GetMerc()->BuffFadeBySpellID(s->spell_id);
							}
						}

						if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
							if (c->HasPet()) {
								c->GetPet()->BuffFadeBySpellID(s->spell_id);
							}
						}

						break;
				}
			}
		}
		break;
	}
	case ServerOP_CZTaskUpdate:
	{
		auto u = (CZTaskUpdate_Struct*) pack->pBuffer;

		if (u->update_type == CZUpdateType_Character) {
			Client* c = entity_list.GetClientByCharID(u->update_identifier);
			if (c) {
				switch (u->update_subtype) {
					case CZTaskUpdateSubtype_ActivityReset:
						c->ResetTaskActivity(u->task_identifier, u->task_subidentifier);
						break;
					case CZTaskUpdateSubtype_ActivityUpdate:
						c->UpdateTaskActivity(u->task_identifier, u->task_subidentifier, u->update_count);
						break;
					case CZTaskUpdateSubtype_AssignTask:
						c->AssignTask(u->task_identifier, u->task_subidentifier, u->enforce_level_requirement);
						break;
					case CZTaskUpdateSubtype_DisableTask:
						c->DisableTask(1, reinterpret_cast<int*>(&u->task_identifier));
						break;
					case CZTaskUpdateSubtype_EnableTask:
						c->EnableTask(1, reinterpret_cast<int*>(&u->task_identifier));
						break;
					case CZTaskUpdateSubtype_FailTask:
						c->FailTask(u->task_identifier);
						break;
					case CZTaskUpdateSubtype_RemoveTask:
						c->RemoveTaskByTaskID(u->task_identifier);
						break;
				}
			}
		} else if (u->update_type == CZUpdateType_Group) {
			auto client_group = entity_list.GetGroupByID(u->update_identifier);
			if (client_group) {
				for (int member_index = 0; member_index < MAX_GROUP_MEMBERS; member_index++) {
					if (client_group->members[member_index] && client_group->members[member_index]->IsClient()) {
						auto group_member = client_group->members[member_index]->CastToClient();
						switch (u->update_subtype) {
							case CZTaskUpdateSubtype_ActivityReset:
								group_member->ResetTaskActivity(u->task_identifier, u->task_subidentifier);
								break;
							case CZTaskUpdateSubtype_ActivityUpdate:
								group_member->UpdateTaskActivity(u->task_identifier, u->task_subidentifier, u->update_count);
								break;
							case CZTaskUpdateSubtype_AssignTask:
								group_member->AssignTask(u->task_identifier, u->task_subidentifier, u->enforce_level_requirement);
								break;
							case CZTaskUpdateSubtype_DisableTask:
								group_member->DisableTask(1, reinterpret_cast<int*>(&u->task_identifier));
								break;
							case CZTaskUpdateSubtype_EnableTask:
								group_member->EnableTask(1, reinterpret_cast<int*>(&u->task_identifier));
								break;
							case CZTaskUpdateSubtype_FailTask:
								group_member->FailTask(u->task_identifier);
								break;
							case CZTaskUpdateSubtype_RemoveTask:
								group_member->RemoveTaskByTaskID(u->task_identifier);
								break;
						}
					}
				}
			}
		} else if (u->update_type == CZUpdateType_Raid) {
			Raid* r = entity_list.GetRaidByID(u->update_identifier);
			if (r) {
				for (const auto& m : r->members) {
					if (m.member && m.member->IsClient()) {
						switch (u->update_subtype) {
							case CZTaskUpdateSubtype_ActivityReset:
								m.member->CastToClient()->ResetTaskActivity(u->task_identifier, u->task_subidentifier);
								break;
							case CZTaskUpdateSubtype_ActivityUpdate:
								m.member->CastToClient()->UpdateTaskActivity(u->task_identifier, u->task_subidentifier, u->update_count);
								break;
							case CZTaskUpdateSubtype_AssignTask:
								m.member->CastToClient()->AssignTask(u->task_identifier, u->task_subidentifier, u->enforce_level_requirement);
								break;
							case CZTaskUpdateSubtype_DisableTask:
								m.member->CastToClient()->DisableTask(1, reinterpret_cast<int*>(&u->task_identifier));
								break;
							case CZTaskUpdateSubtype_EnableTask:
								m.member->CastToClient()->EnableTask(1, reinterpret_cast<int*>(&u->task_identifier));
								break;
							case CZTaskUpdateSubtype_FailTask:
								m.member->CastToClient()->FailTask(u->task_identifier);
								break;
							case CZTaskUpdateSubtype_RemoveTask:
								m.member->CastToClient()->RemoveTaskByTaskID(u->task_identifier);
								break;
						}
					}
				}
			}
		} else if (u->update_type == CZUpdateType_Guild) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->IsInGuild(u->update_identifier)) {
					switch (u->update_subtype) {
						case CZTaskUpdateSubtype_ActivityReset:
							c.second->ResetTaskActivity(u->task_identifier, u->task_subidentifier);
							break;
						case CZTaskUpdateSubtype_ActivityUpdate:
							c.second->UpdateTaskActivity(u->task_identifier, u->task_subidentifier, u->update_count);
							break;
						case CZTaskUpdateSubtype_AssignTask:
							c.second->AssignTask(u->task_identifier, u->task_subidentifier, u->enforce_level_requirement);
							break;
						case CZTaskUpdateSubtype_DisableTask:
							c.second->DisableTask(1, reinterpret_cast<int*>(&u->task_identifier));
							break;
						case CZTaskUpdateSubtype_EnableTask:
							c.second->EnableTask(1, reinterpret_cast<int*>(&u->task_identifier));
							break;
						case CZTaskUpdateSubtype_FailTask:
							c.second->FailTask(u->task_identifier);
							break;
						case CZTaskUpdateSubtype_RemoveTask:
							c.second->RemoveTaskByTaskID(u->task_identifier);
							break;
					}
				}
			}
		} else if (u->update_type == CZUpdateType_Expedition) {
			for (const auto& c : entity_list.GetClientList()) {
				if (c.second->GetExpedition() && c.second->GetExpedition()->GetID() == u->update_identifier) {
					switch (u->update_subtype) {
						case CZTaskUpdateSubtype_ActivityReset:
							c.second->ResetTaskActivity(u->task_identifier, u->task_subidentifier);
							break;
						case CZTaskUpdateSubtype_ActivityUpdate:
							c.second->UpdateTaskActivity(u->task_identifier, u->task_subidentifier, u->update_count);
							break;
						case CZTaskUpdateSubtype_AssignTask:
							c.second->AssignTask(u->task_identifier, u->task_subidentifier, u->enforce_level_requirement);
							break;
						case CZTaskUpdateSubtype_DisableTask:
							c.second->DisableTask(1, reinterpret_cast<int*>(&u->task_identifier));
							break;
						case CZTaskUpdateSubtype_EnableTask:
							c.second->EnableTask(1, reinterpret_cast<int*>(&u->task_identifier));
							break;
						case CZTaskUpdateSubtype_FailTask:
							c.second->FailTask(u->task_identifier);
							break;
						case CZTaskUpdateSubtype_RemoveTask:
							c.second->RemoveTaskByTaskID(u->task_identifier);
							break;
					}
				}
			}
		} else if (u->update_type == CZUpdateType_ClientName) {
			Client* c = entity_list.GetClientByName(u->client_name);
			if (c) {
				switch (u->update_subtype) {
					case CZTaskUpdateSubtype_ActivityReset:
						c->ResetTaskActivity(u->task_identifier, u->task_subidentifier);
						break;
					case CZTaskUpdateSubtype_ActivityUpdate:
						c->UpdateTaskActivity(u->task_identifier, u->task_subidentifier, u->update_count);
						break;
					case CZTaskUpdateSubtype_AssignTask:
						c->AssignTask(u->task_identifier, u->task_subidentifier, u->enforce_level_requirement);
						break;
					case CZTaskUpdateSubtype_DisableTask:
						c->DisableTask(1, reinterpret_cast<int*>(&u->task_identifier));
						break;
					case CZTaskUpdateSubtype_EnableTask:
						c->EnableTask(1, reinterpret_cast<int*>(&u->task_identifier));
						break;
					case CZTaskUpdateSubtype_FailTask:
						c->FailTask(u->task_identifier);
						break;
					case CZTaskUpdateSubtype_RemoveTask:
						c->RemoveTaskByTaskID(u->task_identifier);
						break;
				}
			}
		}

		break;
	}
	case ServerOP_WWDialogueWindow:
	{
		auto s = (WWDialogueWindow_Struct*) pack->pBuffer;

		for (const auto& c : entity_list.GetClientList()) {
			if (
				c.second->Admin() >= s->min_status &&
				(c.second->Admin() <= s->max_status || s->max_status == AccountStatus::Player)
			) {
				DialogueWindow::Render(c.second, s->message);
			}
		}

		break;
	}
	case ServerOP_WWLDoNUpdate:
	{
		auto u = (WWLDoNUpdate_Struct*) pack->pBuffer;

		for (const auto& c : entity_list.GetClientList()) {
			if (
				c.second->Admin() >= u->min_status &&
				(c.second->Admin() <= u->max_status || u->max_status == AccountStatus::Player)
			) {
				switch (u->update_type) {
					case WWLDoNUpdateType_AddLoss:
						c.second->UpdateLDoNWinLoss(u->theme_id, false);
						break;
					case WWLDoNUpdateType_AddPoints:
						c.second->UpdateLDoNPoints(u->theme_id, u->points);
						break;
					case WWLDoNUpdateType_AddWin:
						c.second->UpdateLDoNWinLoss(u->theme_id, true);
						break;
					case WWLDoNUpdateType_RemoveLoss:
						c.second->UpdateLDoNWinLoss(u->theme_id, false, true);
						break;
					case WWLDoNUpdateType_RemoveWin:
						c.second->UpdateLDoNWinLoss(u->theme_id, true, true);
						break;
				}
			}
		}

		break;
	}
	case ServerOP_WWMarquee:
	{
		auto s = (WWMarquee_Struct*) pack->pBuffer;
		for (const auto& c : entity_list.GetClientList()) {
			if (
				c.second->Admin() >= s->min_status &&
				(c.second->Admin() <= s->max_status || s->max_status == AccountStatus::Player)
			) {
				c.second->SendMarqueeMessage(s->type, s->priority, s->fade_in, s->fade_out, s->duration, s->message);
			}
		}

		break;
	}
	case ServerOP_WWMessage:
	{
		auto s = (WWMessage_Struct*) pack->pBuffer;

		for (const auto& c : entity_list.GetClientList()) {
			if (
				c.second->Admin() >= s->min_status &&
				(c.second->Admin() <= s->max_status || s->max_status == AccountStatus::Player)
			) {
				c.second->Message(s->type, "%s", s->message);
			}
		}

		break;
	}
	case ServerOP_WWMove:
	{
		auto s = (WWMove_Struct*) pack->pBuffer;

		for (const auto& c : entity_list.GetClientList()) {
			if (
				c.second->Admin() >= s->min_status &&
				(c.second->Admin() <= s->max_status || s->max_status == AccountStatus::Player)
			) {
				switch (s->update_type) {
					case WWMoveUpdateType_MoveZone:
						c.second->MoveZone(s->zone_short_name);
						break;
					case WWMoveUpdateType_MoveZoneInstance:
						c.second->MoveZoneInstance(s->instance_id);
						break;
				}
			}
		}

		break;
	}
	case ServerOP_WWSetEntityVariable:
	{
		auto s = (WWSetEntityVariable_Struct*) pack->pBuffer;

		if (s->update_type == WWSetEntityVariableUpdateType_Character) {
			for (const auto& c : entity_list.GetClientList()) {
				if (
					c.second->Admin() >= s->min_status &&
					(c.second->Admin() <= s->max_status || s->max_status == AccountStatus::Player)
				) {
					c.second->SetEntityVariable(s->variable_name, s->variable_value);
				}
			}
		} else if (s->update_type == WWSetEntityVariableUpdateType_NPC) {
			for (const auto& n : entity_list.GetNPCList()) {
				n.second->SetEntityVariable(s->variable_name, s->variable_value);
			}
		}

		break;
	}
	case ServerOP_WWSignal:
	{
		auto s = (WWSignal_Struct*) pack->pBuffer;

		if (s->update_type == WWSignalUpdateType_Character) {
			for (const auto& c : entity_list.GetClientList()) {
				if (
					c.second->Admin() >= s->min_status &&
					(c.second->Admin() <= s->max_status || s->max_status == AccountStatus::Player)
				) {
					c.second->Signal(s->signal_id);
				}
			}
		} else if (s->update_type == WWSignalUpdateType_NPC) {
			for (const auto& n : entity_list.GetNPCList()) {
				n.second->SignalNPC(s->signal_id);
			}
		}
		break;
	}
	case ServerOP_WWSpell: {
		auto s = (WWSpell_Struct *) pack->pBuffer;

		for (const auto& c : entity_list.GetClientList()) {
			if (
				c.second->Admin() >= s->min_status &&
				(c.second->Admin() <= s->max_status || s->max_status == AccountStatus::Player)
			) {
				if (s->update_type == WWSpellUpdateType_Cast) {
					c.second->ApplySpellBuff(s->spell_id);

					if (RuleB(Zone, AllowCrossZoneSpellsOnBots)) {
						for (const auto& b : entity_list.GetBotListByCharacterID(c.second->CharacterID())) {
							b->ApplySpellBuff(s->spell_id);

							if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
								if (b->HasPet()) {
									b->GetPet()->ApplySpellBuff(s->spell_id);
								}
							}
						}
					}

					if (RuleB(Zone, AllowCrossZoneSpellsOnMercs)) {
						if (c.second->GetMerc()) {
							c.second->GetMerc()->ApplySpellBuff(s->spell_id);
						}
					}

					if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
						if (c.second->HasPet()) {
							c.second->GetPet()->ApplySpellBuff(s->spell_id);
						}
					}
				} else if (s->update_type == WWSpellUpdateType_Remove) {
					c.second->BuffFadeBySpellID(s->spell_id);

					if (RuleB(Zone, AllowCrossZoneSpellsOnBots)) {
						for (const auto& b : entity_list.GetBotListByCharacterID(c.second->CharacterID())) {
							b->BuffFadeBySpellID(s->spell_id);

							if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
								if (b->HasPet()) {
									b->GetPet()->BuffFadeBySpellID(s->spell_id);
								}
							}
						}
					}

					if (RuleB(Zone, AllowCrossZoneSpellsOnMercs)) {
						if (c.second->GetMerc()) {
							c.second->GetMerc()->BuffFadeBySpellID(s->spell_id);
						}
					}

					if (RuleB(Zone, AllowCrossZoneSpellsOnPets)) {
						if (c.second->HasPet()) {
							c.second->GetPet()->BuffFadeBySpellID(s->spell_id);
						}
					}
				}
			}
		}
		break;
	}
	case ServerOP_HousingGuildRelay:
	{
		// [parity:housing-guild] guild war / peace offers and results, guild neighborhood notices
		GuildWar::HandleRelay(pack);
		break;
	}
	case ServerOP_FellowshipUpdate:
	{
		if (pack->size == sizeof(ServerFellowshipUpdate_Struct)) {
			auto u = (ServerFellowshipUpdate_Struct*) pack->pBuffer;
			Fellowships::ApplyRemoteUpdate(u->fellowship_id, u->character_ids, u->character_count);
		}
		break;
	}
	case ServerOP_WWTaskUpdate:
	{
		auto u = (WWTaskUpdate_Struct*) pack->pBuffer;

		for (const auto& c : entity_list.GetClientList()) {
			if (
				c.second->Admin() >= u->min_status &&
				(c.second->Admin() <= u->max_status || u->max_status == AccountStatus::Player)
			) {
				switch (u->update_type) {
					case WWTaskUpdateType_ActivityReset:
						c.second->ResetTaskActivity(u->task_identifier, u->task_subidentifier);
						break;
					case WWTaskUpdateType_ActivityUpdate:
						c.second->UpdateTaskActivity(u->task_identifier, u->task_subidentifier, u->update_count);
						break;
					case WWTaskUpdateType_AssignTask:
						c.second->AssignTask(u->task_identifier, u->task_subidentifier, u->enforce_level_requirement);
						break;
					case WWTaskUpdateType_DisableTask:
						c.second->DisableTask(1, reinterpret_cast<int*>(&u->task_identifier));
						break;
					case WWTaskUpdateType_EnableTask:
						c.second->EnableTask(1, reinterpret_cast<int*>(&u->task_identifier));
						break;
					case WWTaskUpdateType_FailTask:
						c.second->FailTask(u->task_identifier);
						break;
					case WWTaskUpdateType_RemoveTask:
						c.second->RemoveTaskByTaskID(u->task_identifier);
						break;
				}
			}
		}
		break;
	}
	case ServerOP_UpdateSchedulerEvents: {
		LogScheduler("Received signal from world to update");
		if (GetScheduler()) {
			m_zone_scheduler->LoadScheduledEvents();
		}

		break;
	}
	case ServerOP_HotReloadQuests:
	{
		if (!zone) {
			break;
		}

		auto *hot_reload_quests = (HotReloadQuestsStruct *) pack->pBuffer;

		LogHotReloadDetail(
			"Receiving request [HotReloadQuests] | request_zone [{}] current_zone [{}]",
			hot_reload_quests->zone_short_name,
			zone->GetShortName()
		);

		std::string request_zone_short_name = hot_reload_quests->zone_short_name;
		std::string local_zone_short_name   = zone->GetShortName();
		bool can_reload_global_script = (request_zone_short_name == "all" && RuleB(HotReload, QuestsAutoReloadGlobalScripts));

		if (request_zone_short_name == local_zone_short_name || can_reload_global_script) {
			zone->SetQuestHotReloadQueued(true);
		} else if (request_zone_short_name == "all") {
			std::string reload_quest_saylink = Saylink::Silent("#reload quest", "Locally");
			std::string reload_world_saylink = Saylink::Silent("#reload world 1", "Globally");
			for (const auto& [client_id, client] : entity_list.GetClientList()) {
				if (client->Admin() < AccountStatus::ApprenticeGuide) {
					continue;
				}

				client->Message(Chat::Yellow, fmt::format(
					"A quest, plugin, or global script has changed. Reload: [{}] [{}]",
					reload_quest_saylink,
					reload_world_saylink
				).c_str());
			}
		}
		break;
	}
	case ServerOP_ChangeSharedMem:
	{
		// Live reload of items and spells is disabled: reloading unmapped the data that ItemInstance::m_item and
		// spell pointers still point into (use-after-free), and the shared memory files are rewritten in place.
		// The versioned content registry replaces it. Restart the server to pick up item or spell changes.
		LogWarning("Ignoring ServerOP_ChangeSharedMem: live item and spell reload is disabled");
		break;
	}
	case ServerOP_CZClientMessageString:
	{
		auto s = reinterpret_cast<CZClientMessageString_Struct*>(pack->pBuffer);

		Client* c = entity_list.GetClientByName(s->client_name);
		if (c) {
			c->MessageString(s);
		}

		break;
	}
	case ServerOP_DzCreated:
	case ServerOP_DzDeleted:
	case ServerOP_DzAddPlayer:
	case ServerOP_DzMakeLeader:
	case ServerOP_DzAddRemoveMember:
	case ServerOP_DzSwapMembers:
	case ServerOP_DzRemoveAllMembers:
	case ServerOP_DzDurationUpdate:
	case ServerOP_DzGetMemberStatuses:
	case ServerOP_DzGetBulkMemberStatuses:
	case ServerOP_DzSetCompass:
	case ServerOP_DzSetSafeReturn:
	case ServerOP_DzSetZoneIn:
	case ServerOP_DzSetSwitchID:
	case ServerOP_DzUpdateMemberStatus:
	case ServerOP_DzLeaderChanged:
	case ServerOP_DzExpireWarning:
	case ServerOP_DzMovePC:
	case ServerOP_DzLock:
	case ServerOP_DzReplayOnJoin:
	case ServerOP_DzLockout:
	case ServerOP_DzLockoutDuration:
	case ServerOP_DzCharacterLockout:
	{
		DynamicZone::HandleWorldMessage(pack);
		break;
	}
	case ServerOP_SharedTaskAcceptNewTask:
	case ServerOP_SharedTaskUpdate:
	case ServerOP_SharedTaskQuit:
	case ServerOP_SharedTaskMemberlist:
	case ServerOP_SharedTaskMemberChange:
	case ServerOP_SharedTaskInvitePlayer:
	case ServerOP_SharedTaskPurgeAllCommand:
	case ServerOP_SharedTaskFailed:
	case ServerOP_SharedTaskMonsterRelay:
	{
		SharedTaskZoneMessaging::HandleWorldMessage(pack);
		break;
	}
	case ServerOP_GuildTrophyTribute: {
		TrophyTribute::HandleWorldMessage(pack);
		break;
	}
	case ServerOP_GuildTributeUpdate: {
		GuildTributeUpdate* in = (GuildTributeUpdate*)pack->pBuffer;

		auto guild = guild_mgr.GetGuildByGuildID(in->guild_id);
		if (guild) {
			guild->tribute.favor          = in->favor;
			guild->tribute.id_1           = in->tribute_id_1;
			guild->tribute.id_2           = in->tribute_id_2;
			guild->tribute.id_1_tier      = in->tribute_id_1_tier;
			guild->tribute.id_2_tier      = in->tribute_id_2_tier;
			guild->tribute.time_remaining = in->time_remaining;
			guild->tribute.enabled        = in->enabled;
		}
		EQApplicationPacket* outapp = new EQApplicationPacket(OP_GuildSendActiveTributes, sizeof(GuildTributeSendActive_Struct));
		GuildTributeSendActive_Struct* out = (GuildTributeSendActive_Struct*)outapp->pBuffer;

		out->not_used          = in->guild_id;
		out->guild_favor       = in->favor;
		out->tribute_enabled   = in->enabled;
		out->tribute_timer     = in->time_remaining;
		out->tribute_id_1      = in->tribute_id_1;
		out->tribute_id_2      = in->tribute_id_2;
		out->tribute_id_1_tier = in->tribute_id_1_tier;
		out->tribute_id_2_tier = in->tribute_id_2_tier;

		entity_list.QueueClientsGuild(outapp, in->guild_id);
		safe_delete(outapp);
		break;
	}
	case ServerOP_GuildTributeActivate: {
		GuildTributeUpdate* in = (GuildTributeUpdate*)pack->pBuffer;

		auto guild = guild_mgr.GetGuildByGuildID(in->guild_id);
		if (guild) {
			guild->tribute.favor = in->favor;
			guild->tribute.id_1 = in->tribute_id_1;
			guild->tribute.id_2 = in->tribute_id_2;
			guild->tribute.id_1_tier = in->tribute_id_1_tier;
			guild->tribute.id_2_tier = in->tribute_id_2_tier;
			guild->tribute.time_remaining = in->time_remaining;
			guild->tribute.enabled = in->enabled;
		}

		EQApplicationPacket* outapp = new EQApplicationPacket(OP_GuildTributeToggleReply, sizeof(GuildTributeSendActive_Struct));
		GuildTributeSendActive_Struct* out = (GuildTributeSendActive_Struct*)outapp->pBuffer;

		out->not_used = in->guild_id;
		out->guild_favor = in->favor;
		out->tribute_enabled = in->enabled;
		out->tribute_timer = in->time_remaining;
		out->tribute_id_1 = in->tribute_id_1;
		out->tribute_id_2 = in->tribute_id_2;
		out->tribute_id_1_tier = in->tribute_id_1_tier;
		out->tribute_id_2_tier = in->tribute_id_2_tier;

		entity_list.QueueClientsGuild(outapp, in->guild_id);
		safe_delete(outapp);

		for (auto& c : entity_list.GetClientList()) {
			if (c.second->IsInGuild(in->guild_id)) {
				c.second->DoGuildTributeUpdate();
			}
		}
		break;
	}
	case ServerOP_GuildTributeUpdateDonations: {
		auto in     = (GuildTributeUpdate *) pack->pBuffer;
		auto outapp = new EQApplicationPacket(OP_GuildOptInOut, sizeof(GuildTributeOptInOutReply_Struct));
		auto data   = (GuildTributeOptInOutReply_Struct *) outapp->pBuffer;

		data->guild_id              = in->guild_id;
		data->no_donations          = in->member_favor;
		data->tribute_toggle        = in->member_enabled ? true : false;
		data->tribute_trophy_toggle = TrophyTribute::GetMemberGuildOptIn(in->player_name);
		data->time                  = in->member_time;
		data->command               = 1;
		strn0cpy(data->player_name, in->player_name, sizeof(data->player_name));

		entity_list.QueueClientsGuild(outapp, in->guild_id);
		safe_delete(outapp);

		outapp = new EQApplicationPacket(OP_GuildTributeToggleReply, sizeof(GuildTributeSendActive_Struct));
		auto out = (GuildTributeSendActive_Struct *) outapp->pBuffer;

		auto guild = guild_mgr.GetGuildByGuildID(in->guild_id);
		if (!guild) {
			safe_delete(outapp)
			return;
		}

		out->not_used          = in->guild_id;
		out->guild_favor       = guild->tribute.favor;
		out->tribute_enabled   = guild->tribute.enabled;
		out->tribute_timer     = guild->tribute.time_remaining;
		out->tribute_id_1      = guild->tribute.id_1;
		out->tribute_id_2      = guild->tribute.id_2;
		out->tribute_id_1_tier = guild->tribute.id_1_tier;
		out->tribute_id_2_tier = guild->tribute.id_2_tier;

		entity_list.QueueClientsGuild(outapp, in->guild_id);
		safe_delete(outapp)

		break;
	}
	case ServerOP_GuildTributeOptInToggle:
	{
		GuildTributeMemberToggle* in = (GuildTributeMemberToggle*)pack->pBuffer;

		EQApplicationPacket* outapp = new EQApplicationPacket(OP_GuildOptInOut, sizeof(GuildTributeOptInOutReply_Struct));
		GuildTributeOptInOutReply_Struct* data = (GuildTributeOptInOutReply_Struct*)outapp->pBuffer;

		data->guild_id = in->guild_id;
		strn0cpy(data->player_name, in->player_name, sizeof(data->player_name));
		data->no_donations = in->no_donations;
		data->tribute_toggle = in->tribute_toggle ? true : false;
		data->tribute_trophy_toggle = TrophyTribute::GetMemberGuildOptIn(in->char_id);
		data->time = in->member_last_donated;
		data->command = in->command;

		entity_list.QueueClientsGuild(outapp, in->guild_id);
		safe_delete(outapp);

		auto guild = guild_mgr.GetGuildByGuildID(in->guild_id);
		auto client = entity_list.GetClientByCharID(in->char_id);
		if (guild && client) {
			client->SetGuildTributeOptIn(in->tribute_toggle ? true : false);

			EQApplicationPacket* outapp = new EQApplicationPacket(OP_GuildTributeToggleReply, sizeof(GuildTributeSendActive_Struct));
			GuildTributeSendActive_Struct* out = (GuildTributeSendActive_Struct*)outapp->pBuffer;

			out->not_used = in->guild_id;
			out->guild_favor = guild->tribute.favor;
			out->tribute_enabled = guild->tribute.enabled;
			out->tribute_timer = guild->tribute.time_remaining;
			out->tribute_id_1 = guild->tribute.id_1;
			out->tribute_id_2 = guild->tribute.id_2;
			out->tribute_id_1_tier = guild->tribute.id_1_tier;
			out->tribute_id_2_tier = guild->tribute.id_2_tier;
			client->QueuePacket(outapp);
			safe_delete(outapp);
			//send deactivate and then activate

			client->DoGuildTributeUpdate();
		}

		break;
	}
	case ServerOP_GuildTributeFavAndTimer:
	{
		GuildTributeFavorTimer_Struct* in = (GuildTributeFavorTimer_Struct*)pack->pBuffer;

		auto guild = guild_mgr.GetGuildByGuildID(in->guild_id);
		if (guild) {
			guild->tribute.favor = in->guild_favor;
			guild->tribute.time_remaining = in->tribute_timer;

			auto outapp = new EQApplicationPacket(OP_GuildTributeFavorAndTimer, sizeof(GuildTributeFavorTimer_Struct));
			GuildTributeFavorTimer_Struct* gtsa = (GuildTributeFavorTimer_Struct*)outapp->pBuffer;

			gtsa->guild_id = in->guild_id;
			gtsa->guild_favor = guild->tribute.favor;
			gtsa->tribute_timer = guild->tribute.time_remaining;
			gtsa->trophy_timer = in->trophy_timer;

			entity_list.QueueClientsGuild(outapp, in->guild_id);
			safe_delete(outapp);
		}
		break;
	}
	case ServerOP_RequestGuildActiveTributes:
	{
		GuildTributeUpdate* in = (GuildTributeUpdate*)pack->pBuffer;
		auto guild = guild_mgr.GetGuildByGuildID(in->guild_id);

		if (guild) {
			auto outapp = new EQApplicationPacket(OP_GuildSendActiveTributes, sizeof(GuildTributeSendActive_Struct));
			GuildTributeSendActive_Struct* gtsa = (GuildTributeSendActive_Struct*)outapp->pBuffer;

			guild->tribute.enabled = in->enabled;
			guild->tribute.favor = in->favor;
			guild->tribute.id_1 = in->tribute_id_1;
			guild->tribute.id_2 = in->tribute_id_2;
			guild->tribute.id_1_tier = in->tribute_id_1_tier;
			guild->tribute.id_2_tier = in->tribute_id_2_tier;
			guild->tribute.time_remaining = in->time_remaining;

			gtsa->guild_favor = guild->tribute.favor;
			gtsa->tribute_timer = guild->tribute.time_remaining;
			gtsa->tribute_enabled = guild->tribute.enabled;
			gtsa->tribute_id_1 = guild->tribute.id_1;
			gtsa->tribute_id_1_tier = guild->tribute.id_1_tier;
			gtsa->tribute_id_2 = guild->tribute.id_2;
			gtsa->tribute_id_2_tier = guild->tribute.id_2_tier;

			entity_list.QueueClientsGuild(outapp, in->guild_id);
			safe_delete(outapp);
		}
		break;
	}
	case ServerOP_RequestGuildFavorAndTimer:
	{
		GuildTributeFavorTimer_Struct* in = (GuildTributeFavorTimer_Struct*)pack->pBuffer;

		auto guild = guild_mgr.GetGuildByGuildID(in->guild_id);
		if (guild) {
			guild->tribute.favor = in->guild_favor;
			guild->tribute.time_remaining = in->tribute_timer;

			auto outapp = new EQApplicationPacket(OP_GuildTributeFavorAndTimer, sizeof(GuildTributeFavorTimer_Struct));
			GuildTributeFavorTimer_Struct* gtsa = (GuildTributeFavorTimer_Struct*)outapp->pBuffer;

			gtsa->guild_id = in->guild_id;
			gtsa->guild_favor = guild->tribute.favor;
			gtsa->tribute_timer = guild->tribute.time_remaining;
			gtsa->trophy_timer = in->trophy_timer;

			entity_list.QueueClientsGuild(outapp, in->guild_id);
			safe_delete(outapp);
		}
		break;
	}
		case ServerOP_ParcelDelivery: {
			auto in = (Parcel_Struct *) pack->pBuffer;

			if (strlen(in->send_to) == 0) {
				LogError(
					"ServerOP_ParcelDelivery pack received with incorrect character_name of {}.",
					in->send_to
				);
				return;
			}

			for (auto const &c: entity_list.GetClientList()) {
				if (strcasecmp(c.second->GetCleanName(), in->send_to) == 0) {
					c.second->MessageString(
						Chat::Yellow,
						PARCEL_DELIVERY_ARRIVED
					);
					c.second->SendParcelStatus();
					if (c.second->GetEngagedWithParcelMerchant()) {
						c.second->SendParcel(*in);
					}
					return;
				}
			}

			break;
		}
		case ServerOP_ParcelPrune: {
			for (auto const &c: entity_list.GetClientList()) {
				if (c.second->GetEngagedWithParcelMerchant()) {
					c.second->Message(
						Chat::Red,
						"Parcel data has been updated.  Please re-open the Merchant Window."
					);
					c.second->SetEngagedWithParcelMerchant(false);
					c.second->DoParcelCancel();

					auto out = new EQApplicationPacket(OP_ShopEndConfirm);
					c.second->QueuePacket(out);
					safe_delete(out);
					return;
				}
			}
			break;
		}
		case ServerOP_TraderMessaging: {
			auto            in = (TraderMessaging_Struct *) pack->pBuffer;
			for (auto const &c: entity_list.GetClientList()) {
				auto outapp           = new EQApplicationPacket(OP_BecomeTrader, sizeof(BecomeTrader_Struct));
				auto out              = (BecomeTrader_Struct *) outapp->pBuffer;

				out->entity_id        = in->entity_id;
				out->zone_id          = in->zone_id;
				out->zone_instance_id = in->instance_id;
				out->trader_id        = in->trader_id;
				strn0cpy(out->trader_name, in->trader_name, sizeof(out->trader_name));

				switch (in->action) {
					case TraderOn: {
						out->action = AddTraderToBazaarWindow;
						if (c.second->GetTraderCount() <
							EQ::constants::Lookup()->BazaarTraderLimit) {
							if (RuleB(Bazaar, UseAlternateBazaarSearch)) {
								if (out->zone_id == Zones::BAZAAR &&
									out->zone_instance_id == c.second->GetInstanceID()) {
									c.second->IncrementTraderCount();
									c.second->QueuePacket(outapp, true, Mob::CLIENT_CONNECTED);
								}
							}
							else {
								c.second->IncrementTraderCount();
								c.second->QueuePacket(outapp, true, Mob::CLIENT_CONNECTED);
							}
						}
						break;
					}
					case TraderOff: {
						out->action = RemoveTraderFromBazaarWindow;
						if (c.second->GetTraderCount() <=
							EQ::constants::Lookup()->BazaarTraderLimit) {
							if (RuleB(Bazaar, UseAlternateBazaarSearch)) {
								if (out->zone_id == Zones::BAZAAR &&
									out->zone_instance_id == c.second->GetInstanceID()) {
									c.second->DecrementTraderCount();
									c.second->QueuePacket(outapp, true, Mob::CLIENT_CONNECTED);
								}
							}
							else {
								c.second->DecrementTraderCount();
								c.second->QueuePacket(outapp, true, Mob::CLIENT_CONNECTED);
							}
						}
						break;
					}
					default: {
						out->action = 0;
						c.second->QueuePacket(outapp, true, Mob::CLIENT_CONNECTED);
					}
				}

				safe_delete(outapp);
				if (zone && zone->GetZoneID() == Zones::BAZAAR && in->instance_id == zone->GetInstanceID()) {
					if (in->action == TraderOn) {
						c.second->SendBecomeTrader(TraderOn, in->entity_id);
					}
					else {
						c.second->SendBecomeTrader(TraderOff, in->entity_id);
					}
				}
			}
			break;
		}
		case ServerOP_BazaarPurchase: {
			auto in        = (BazaarPurchaseMessaging_Struct *) pack->pBuffer;
			auto trader_pc = entity_list.GetClientByCharID(in->trader_buy_struct.trader_id);
			if (!trader_pc) {
				LogTrading("Request trader_id <red>[{}] could not be found in zone_id <red>[{}]",
						   in->trader_buy_struct.trader_id,
						   zone->GetZoneID()
				);
				return;
			}

			if (trader_pc->IsThereACustomer()) {
				auto customer = entity_list.GetClientByID(trader_pc->GetCustomerID());
				if (customer) {
					customer->CancelTraderTradeWindow();
				}
			}

			auto item_sn = Strings::ToUnsignedBigInt(in->trader_buy_struct.serial_number);
			auto outapp  = std::make_unique<EQApplicationPacket>(OP_Trader, static_cast<uint32>(sizeof(TraderBuy_Struct)));
			auto data    = (TraderBuy_Struct *) outapp->pBuffer;

			memcpy(data, &in->trader_buy_struct, sizeof(TraderBuy_Struct));

			TraderRepository::UpdateActiveTransaction(database, in->id, false);

			auto item = trader_pc->FindTraderItemBySerialNumber(item_sn);

			if (item && PlayerEventLogs::Instance()->IsEventEnabled(PlayerEvent::TRADER_SELL)) {
				auto e = PlayerEvent::TraderSellEvent{
					.item_id              = item ? item->GetID() : 0,
					.augment_1_id         = item->GetAugmentItemID(0),
					.augment_2_id         = item->GetAugmentItemID(1),
					.augment_3_id         = item->GetAugmentItemID(2),
					.augment_4_id         = item->GetAugmentItemID(3),
					.augment_5_id         = item->GetAugmentItemID(4),
					.augment_6_id         = item->GetAugmentItemID(5),
					.item_name            = in->trader_buy_struct.item_name,
					.buyer_id             = in->buyer_id,
					.buyer_name           = in->trader_buy_struct.buyer_name,
					.price                = in->trader_buy_struct.price,
					.quantity             = in->trader_buy_struct.quantity,
					.charges              = item ? item->IsStackable() ? 1 : item->GetCharges() : 0,
					.total_cost           = (in->trader_buy_struct.price * in->trader_buy_struct.quantity),
					.player_money_balance = trader_pc->GetCarriedMoney(),
				};
				RecordPlayerEventLogWithClient(trader_pc, PlayerEvent::TRADER_SELL, e);
			}

			trader_pc->RemoveItemBySerialNumber(item_sn, in->trader_buy_struct.quantity);
			trader_pc->AddMoneyToPP(in->trader_buy_struct.price * in->trader_buy_struct.quantity, true);
			trader_pc->QueuePacket(outapp.get());

			break;
		}
		case ServerOP_BuyerMessaging: {
			auto in = (BuyerMessaging_Struct *) pack->pBuffer;

			switch (in->action) {
				case Barter_AddToBarterWindow: {
					auto outapp = std::make_unique<EQApplicationPacket>(
						OP_Barter,
						static_cast<uint32>(sizeof(BuyerAddBuyertoBarterWindow_Struct))
					);
					auto emu    = (BuyerAddBuyertoBarterWindow_Struct *) outapp->pBuffer;

					emu->action          = Barter_AddToBarterWindow;
					emu->buyer_entity_id = in->buyer_entity_id;
					emu->buyer_id        = in->buyer_id;
					emu->zone_id         = in->zone_id;
					strn0cpy(emu->buyer_name, in->buyer_name, sizeof(emu->buyer_name));

					entity_list.QueueClients(nullptr, outapp.get());

					break;
				}
				case Barter_RemoveFromBarterWindow: {
					auto outapp = std::make_unique<EQApplicationPacket>(
						OP_Barter,
						static_cast<uint32>(sizeof(BuyerRemoveBuyerFromBarterWindow_Struct))
					);
					auto emu    = (BuyerRemoveBuyerFromBarterWindow_Struct *) outapp->pBuffer;

					emu->action   = Barter_RemoveFromBarterWindow;
					emu->buyer_id = in->buyer_id;

					entity_list.QueueClients(nullptr, outapp.get());

					break;
				}
				case Barter_FailedTransaction: {
					auto seller = entity_list.GetClientByID(in->seller_entity_id);
					auto buyer  = entity_list.GetClientByID(in->buyer_entity_id);
					if (seller && !Strings::EqualFold(seller->GetCleanName(), in->seller_name)) seller = nullptr;
					if (buyer && !Strings::EqualFold(buyer->GetCleanName(), in->buyer_name)) buyer = nullptr;

					BuyerLineSellItem_Struct sell_line{};
					sell_line.item_id         = in->buy_item_id;
					sell_line.item_quantity   = in->buy_item_qty;
					sell_line.item_cost       = in->buy_item_cost;
					sell_line.seller_name     = in->seller_name;
					sell_line.buyer_name      = in->buyer_name;
					sell_line.seller_quantity = in->seller_quantity;
					sell_line.slot            = in->slot;
					sell_line.purchase_method = in->purchase_method;
					strn0cpy(sell_line.item_name, in->item_name, sizeof(sell_line.item_name));

					uint64 total_cost = (uint64) sell_line.item_cost * (uint64) sell_line.seller_quantity;

					switch (in->sub_action) {
						case Barter_FailedBeforeBuyerMutation: {
							if (seller) {
								seller->Message(Chat::Red, "Barter could not start. Your inventory and currency were not changed.");
								seller->SendBarterBuyerClientMessage(
									sell_line, Barter_SellerTransactionComplete, Barter_Failure, Barter_Failure
								);
							}
							if (buyer) {
								buyer->Message(Chat::Red, "Barter could not start. Your inventory and currency were not changed.");
								buyer->SendBarterBuyerClientMessage(
									sell_line, Barter_BuyerTransactionComplete, Barter_Failure, Barter_Failure
								);
							}
							break;
						}
						case Barter_FailedBuyerChecks:
						case Barter_FailedSellerChecks:
						case Barter_FailedAfterBuyerMutation:
						case Barter_SellerCouldNotBeFound: {
							// These results can arrive after the buyer zone has changed inventory
							// or currency, including from a mixed-version peer. Without exact
							// mutation receipts, refunding or removing by item ID can mint money
							// or destroy a pre-existing stack. Reconcile manually until barter
							// has a durable transaction journal.
							LogError(
								"Barter failure requires manual reconciliation (sub-action [{}], buyer entity [{}], buyer character [{}], "
								"seller entity [{}], seller character [{}], item [{}], quantity [{}], cost [{}])",
								in->sub_action,
								in->buyer_entity_id,
								buyer ? buyer->CharacterID() : 0,
								in->seller_entity_id,
								seller ? seller->CharacterID() : 0,
								in->buy_item_id,
								in->seller_quantity,
								total_cost
							);
							if (seller) {
								seller->Message(
									Chat::Red,
									"Barter did not complete cleanly. Do not retry until an administrator verifies both players' inventory and currency."
								);
								seller->SendBarterBuyerClientMessage(
									sell_line,
									Barter_SellerTransactionComplete,
									Barter_Failure,
									Barter_Failure
								);
							}
							if (buyer) {
								buyer->Message(
									Chat::Red,
									"Barter did not complete cleanly. Do not retry until an administrator verifies both players' inventory and currency."
								);
								buyer->SendBarterBuyerClientMessage(
									sell_line,
									Barter_BuyerTransactionComplete,
									Barter_Failure,
									Barter_Failure
								);
							}
							break;
						}
						default: {
							if (seller) {
								seller->SendBarterBuyerClientMessage(
									sell_line,
									Barter_SellerTransactionComplete,
									Barter_Failure,
									Barter_Failure
								);
							}

							if (buyer) {
								buyer->SendBarterBuyerClientMessage(
									sell_line,
									Barter_BuyerTransactionComplete,
									Barter_Failure,
									Barter_Failure
								);
							}
						}
					}
					break;
				}
				case Barter_SellItem: {
					auto buyer = entity_list.GetClientByID(in->buyer_entity_id);
					if (!buyer || !Strings::EqualFold(buyer->GetCleanName(), in->buyer_name)) {
						in->action     = Barter_FailedTransaction;
						in->sub_action = Barter_BuyerCouldNotBeFound;
						worldserver.SendPacket(pack);
						return;
					}
					if (buyer->IsThereACustomer()) {
						auto customer = entity_list.GetClientByID(buyer->GetCustomerID());
						if (customer) {
							customer->CancelBuyerTradeWindow();
						}
					}

					BuyerLineSellItem_Struct sell_line{};
					sell_line.item_id         = in->buy_item_id;
					sell_line.item_quantity   = in->buy_item_qty;
					sell_line.item_cost       = in->buy_item_cost;
					sell_line.seller_name     = in->seller_name;
					sell_line.buyer_name      = in->buyer_name;
					sell_line.buyer_entity_id = in->buyer_entity_id;
					sell_line.seller_quantity = in->seller_quantity;
					sell_line.slot            = in->slot;
					strn0cpy(sell_line.item_name, in->item_name, sizeof(sell_line.item_name));

					if (!buyer->DoBarterBuyerChecks(sell_line)) {
						in->action     = Barter_FailedTransaction;
						in->sub_action = Barter_FailedBeforeBuyerMutation;
						worldserver.SendPacket(pack);
						break;
					}

					BuyerLineSellItem_Struct blis{};
					blis.enabled         = 1;
					blis.item_toggle     = 1;
					blis.item_cost       = in->buy_item_cost;
					blis.item_id         = in->buy_item_id;
					blis.item_quantity   = in->buy_item_qty;
					blis.item_icon       = in->buy_item_icon;
					blis.slot            = in->slot;
					blis.seller_quantity = in->seller_quantity;
					blis.buyer_entity_id = in->buyer_entity_id;
					strn0cpy(blis.item_name, in->item_name, sizeof(blis.item_name));

					uint64 total_cost = (uint64) sell_line.item_cost * (uint64) sell_line.seller_quantity;
					std::unique_ptr<EQ::ItemInstance> inst(database.CreateItem(in->buy_item_id, in->seller_quantity));
					if (!inst) {
						LogError(
							"Barter refused before buyer mutation: item instance creation failed (buyer [{}], seller [{}], item [{}])",
							buyer->CharacterID(), in->seller_entity_id, in->buy_item_id
						);
						in->action     = Barter_FailedTransaction;
						in->sub_action = Barter_FailedBeforeBuyerMutation;
						worldserver.SendPacket(pack);
						break;
					}

					if (inst->IsStackable()) {
						if (!buyer->PutItemInInventoryWithStacking(inst.get())) {
							buyer->Message(Chat::Red, "Error putting item in your inventory.");
							in->action     = Barter_FailedTransaction;
							in->sub_action = Barter_FailedAfterBuyerMutation;
							worldserver.SendPacket(pack);
							break;
						}
					}
					else {
						for (int i = 1; i <= sell_line.seller_quantity; i++) {
							inst->SetCharges(1);
							if (!buyer->PutItemInInventoryWithStacking(inst.get())) {
								buyer->Message(Chat::Red, "Error putting item in your inventory.");
								in->action     = Barter_FailedTransaction;
								in->sub_action = Barter_FailedAfterBuyerMutation;
								worldserver.SendPacket(pack);
								goto exit_loop;
							}
						}
					}

					if (!buyer->TakeMoneyFromPP(total_cost, false)) {
						in->action     = Barter_FailedTransaction;
						in->sub_action = Barter_FailedAfterBuyerMutation;
						worldserver.SendPacket(pack);
						break;
					}

					buyer->SendWindowUpdatesToSellerAndBuyer(blis);
					buyer->SendBarterBuyerClientMessage(
						sell_line,
						Barter_BuyerTransactionComplete,
						Barter_Success,
						Barter_Success
					);

					if (PlayerEventLogs::Instance()->IsEventEnabled(PlayerEvent::BARTER_TRANSACTION)) {
						PlayerEvent::BarterTransaction e{};
						e.status        = "Successful Barter Transaction";
						e.item_id       = sell_line.item_id;
						e.item_quantity = sell_line.seller_quantity;
						e.item_name     = sell_line.item_name;
						e.trade_items   = sell_line.trade_items;
						for (auto &i: e.trade_items) {
							i *= sell_line.seller_quantity;
						}
						e.total_cost  = (uint64) sell_line.item_cost * (uint64) in->seller_quantity;
						e.buyer_name  = sell_line.buyer_name;
						e.seller_name = sell_line.seller_name;
						e.buyer_id    = buyer->CharacterID(); // hailstorm (D5-14): the logging side
						RecordPlayerEventLogWithClient(buyer, PlayerEvent::BARTER_TRANSACTION, e);
					}

					in->action = Barter_BuyerTransactionComplete;
					worldserver.SendPacket(pack);

					exit_loop:
					break;
				}
				case Barter_BuyerTransactionComplete: {
					auto seller = entity_list.GetClientByID(in->seller_entity_id);
					if (!seller || !Strings::EqualFold(seller->GetCleanName(), in->seller_name)) {
						in->action     = Barter_FailedTransaction;
						in->sub_action = Barter_SellerCouldNotBeFound;
						worldserver.SendPacket(pack);
						return;
					}

					BuyerLineSellItem_Struct sell_line{};
					sell_line.item_id         = in->buy_item_id;
					sell_line.item_quantity   = in->buy_item_qty;
					sell_line.item_cost       = in->buy_item_cost;
					sell_line.seller_name     = in->seller_name;
					sell_line.buyer_name      = in->buyer_name;
					sell_line.seller_quantity = in->seller_quantity;
					sell_line.slot            = in->slot;
					strn0cpy(sell_line.item_name, in->item_name, sizeof(sell_line.item_name));

					if (!seller->DoBarterSellerChecks(sell_line)) {
						in->action     = Barter_FailedTransaction;
						in->sub_action = Barter_FailedAfterBuyerMutation;
						worldserver.SendPacket(pack);
						return;
					}

					uint64 total_cost = (uint64) sell_line.item_cost * (uint64) sell_line.seller_quantity;
					seller->RemoveItem(in->buy_item_id, in->seller_quantity);
					seller->AddMoneyToPP(total_cost, false);
					seller->SendBarterBuyerClientMessage(
						sell_line,
						Barter_SellerTransactionComplete,
						Barter_Success,
						Barter_Success
					);

					if (PlayerEventLogs::Instance()->IsEventEnabled(PlayerEvent::BARTER_TRANSACTION)) {
						PlayerEvent::BarterTransaction e{};
						e.status        = "Successful Barter Transaction";
						e.item_id       = sell_line.item_id;
						e.item_quantity = sell_line.seller_quantity;
						e.item_name     = sell_line.item_name;
						e.trade_items   = sell_line.trade_items;
						for (auto &i: e.trade_items) {
							i *= sell_line.seller_quantity;
						}
						e.total_cost  = (uint64) sell_line.item_cost * (uint64) in->seller_quantity;
						e.buyer_name  = sell_line.buyer_name;
						e.seller_name = sell_line.seller_name;
						e.seller_id    = seller->CharacterID(); // hailstorm (D5-14): the logging side
						RecordPlayerEventLogWithClient(seller, PlayerEvent::BARTER_TRANSACTION, e);
					}

					break;
				}
			}
		}
		default: {
			LogInfo("Unknown ZS Opcode [{}] size [{}]", (int) pack->opcode, pack->size);
			break;
		}
	}
}

bool WorldServer::SendChannelMessage(Client* from, const char* to, uint8 chan_num, uint32 guilddbid, uint8 language, uint8 lang_skill, const char* message) {
	if (!worldserver.Connected()) {
		return false;
	}

	// Player chat text is copied as-is, never used as a format (audit).
	if (!message) {
		message = "";
	}
	auto length = strlen(message) + 1;
	char* buffer = new char[length];
	memcpy(buffer, message, length);

	auto pack = new ServerPacket(ServerOP_ChannelMessage, sizeof(ServerChannelMessage_Struct) + length);
	ServerChannelMessage_Struct* scm = (ServerChannelMessage_Struct*)pack->pBuffer;

	if (from == 0) {
		strcpy(scm->from, "ZServer");
		scm->fromadmin = AccountStatus::Player;
	}
	else {
		strcpy(scm->from, from->GetName());
		scm->fromadmin = from->Admin();
	}
	if (to == 0) {
		scm->to[0] = 0;
		scm->deliverto[0] = '\0';
	}
	else {
		strn0cpy(scm->to, to, sizeof(scm->to));
		strn0cpy(scm->deliverto, to, sizeof(scm->deliverto));
	}
	scm->noreply = false;
	scm->chan_num = chan_num;
	scm->guilddbid = guilddbid;
	scm->language = language;
	scm->lang_skill = lang_skill;
	scm->queued = 0;
	strcpy(scm->message, buffer);

	bool ret = SendPacket(pack);
	safe_delete(pack);
	safe_delete_array(buffer);
	return ret;
}

bool WorldServer::SendEmoteMessage(const char* to, uint32 to_guilddbid, uint32 type, const char* message, ...) {
	va_list argptr;
	char buffer[4096] = { 0 };

	va_start(argptr, message);
	vsnprintf(buffer, sizeof(buffer) - 1, message, argptr);
	va_end(argptr);

	return SendEmoteMessage(
		to,
		to_guilddbid,
		AccountStatus::Player,
		type,
		buffer
	);
}

bool WorldServer::SendEmoteMessage(const char* to, uint32 to_guilddbid, int16 to_minstatus, uint32 type, const char* message, ...) {
	va_list argptr;
	char buffer[4096] = { 0 };

	va_start(argptr, message);
	vsnprintf(buffer, sizeof(buffer) - 1, message, argptr);
	va_end(argptr);

	if (!Connected() && to == 0) {
		entity_list.MessageStatus(
			to_guilddbid,
			to_minstatus,
			type,
			"%s",
			buffer
		);
		return false;
	}

	auto pack = new ServerPacket(ServerOP_EmoteMessage, sizeof(ServerEmoteMessage_Struct) + strlen(buffer) + 1);
	ServerEmoteMessage_Struct* sem = (ServerEmoteMessage_Struct*)pack->pBuffer;
	sem->type = type;
	if (to != 0)
		strcpy(sem->to, to);
	sem->guilddbid = to_guilddbid;
	sem->minstatus = to_minstatus;
	strcpy(sem->message, buffer);

	bool ret = SendPacket(pack);
	safe_delete(pack);
	return ret;
}

bool WorldServer::SendVoiceMacro(Client* From, uint32 Type, char* Target, uint32 MacroNumber, uint32 GroupOrRaidID) {

	if (!worldserver.Connected() || !From)
		return false;

	auto pack = new ServerPacket(ServerOP_VoiceMacro, sizeof(ServerVoiceMacro_Struct));

	ServerVoiceMacro_Struct* svm = (ServerVoiceMacro_Struct*)pack->pBuffer;

	strcpy(svm->From, From->GetName());

	switch (Type) {

	case VoiceMacroTell:
		strcpy(svm->To, Target);
		break;

	case VoiceMacroGroup:
		svm->GroupID = GroupOrRaidID;
		break;

	case VoiceMacroRaid:
		svm->RaidID = GroupOrRaidID;
		break;
	}

	svm->Type = Type;

	uint16 player_race = GetPlayerRaceValue(From->GetRace());

	if (player_race == Race::Doug) {
		player_race = From->GetBaseRace();
	}

	svm->Voice = (player_race * 2) + From->GetGender();

	svm->MacroNumber = MacroNumber;

	bool Ret = SendPacket(pack);

	safe_delete(pack);

	return Ret;
}

bool WorldServer::RezzPlayer(EQApplicationPacket* rpack, uint32 rezzexp, uint32 dbid, uint16 opcode)
{
	LogSpells("rezzexp is [{}] (0 is normal for RezzComplete", rezzexp);
	auto pack = new ServerPacket(ServerOP_RezzPlayer, sizeof(RezzPlayer_Struct));
	RezzPlayer_Struct* sem = (RezzPlayer_Struct*)pack->pBuffer;
	sem->rezzopcode = opcode;
	sem->rez = *(Resurrect_Struct*)rpack->pBuffer;
	sem->exp = rezzexp;
	sem->dbid = dbid;
	bool ret = SendPacket(pack);
	if (ret)
		LogSpells("Sending player rezz packet to world spellid:[{}]", sem->rez.spellid);
	else
		LogSpells("NOT Sending player rezz packet to world");

	safe_delete(pack);
	return ret;
}

void WorldServer::SendReloadTasks(uint8 reload_type, uint32 task_id) {
	SendReload(ServerReload::Type::Tasks);
}

void WorldServer::RequestGroupIDs() {
	auto pack = new ServerPacket(ServerOP_GroupIDReq);
	SendPacket(pack);
	safe_delete(pack);
	m_groupid_request_ms = Timer::GetCurrentTime();
}

uint32 WorldServer::NextGroupID() {
	//this system wastes a lot of potential group IDs (~5%), but
	//if you are creating 2 billion groups in 1 run of the emu,
	//something else is wrong...
	if (cur_groupid >= last_groupid) {
		//this is an error... This means that 50 groups were created before
		//1 packet could make the zone->world->zone trip... so let it error.
		LogError("Ran out of group IDs before the server sent us more");
		// hailstorm (W5-2): ask again now. World sends nothing when the DB gave it no range (hs_counters); Process
		// also retries every few seconds, so this is rarely the first ask.
		RequestGroupIDs();
		return(0);
	}
	if (hs::counters::GroupIdsWanted(cur_groupid, last_groupid)) {
		//running low, request more (stock's cur_groupid > last_groupid - 995)
		RequestGroupIDs();
	}
	printf("Handing out new group id %d\n", cur_groupid);
	return(cur_groupid++);
}

void WorldServer::UpdateLFP(uint32 LeaderID, uint8 Action, uint8 MatchFilter, uint32 FromLevel, uint32 ToLevel, uint32 Classes,
	const char *Comments, GroupLFPMemberEntry *LFPMembers) {

	auto pack = new ServerPacket(ServerOP_LFPUpdate, sizeof(ServerLFPUpdate_Struct));
	ServerLFPUpdate_Struct* sus = (ServerLFPUpdate_Struct*)pack->pBuffer;

	sus->LeaderID = LeaderID;
	sus->Action = Action;
	sus->MatchFilter = MatchFilter;
	sus->FromLevel = FromLevel;
	sus->ToLevel = ToLevel;
	sus->Classes = Classes;
	strcpy(sus->Comments, Comments);
	memcpy(sus->Members, LFPMembers, sizeof(sus->Members));
	SendPacket(pack);
	safe_delete(pack);

}

void WorldServer::UpdateLFP(uint32 LeaderID, GroupLFPMemberEntry *LFPMembers) {

	UpdateLFP(LeaderID, LFPMemberUpdate, 0, 0, 0, 0, "", LFPMembers);
}

void WorldServer::StopLFP(uint32 LeaderID) {

	GroupLFPMemberEntry LFPMembers[MAX_GROUP_MEMBERS];
	UpdateLFP(LeaderID, LFPOff, 0, 0, 0, 0, "", LFPMembers);
}

void WorldServer::HandleLFGMatches(ServerPacket *pack) {

	char *Buffer = (char *)pack->pBuffer;

	int PacketLength = 4;

	int Entries = (pack->size - 4) / sizeof(ServerLFGMatchesResponse_Struct);

	uint32 EntityID = VARSTRUCT_DECODE_TYPE(uint32, Buffer);

	Client* client = entity_list.GetClientByID(EntityID);

	if (client) {
		ServerLFGMatchesResponse_Struct* smrs = (ServerLFGMatchesResponse_Struct*)Buffer;

		for (int i = 0; i<Entries; i++) {
			PacketLength = PacketLength + 12 + strlen(smrs->Name) + strlen(smrs->Comments);
			smrs++;
		}

		auto outapp = new EQApplicationPacket(OP_LFGGetMatchesResponse, PacketLength);

		smrs = (ServerLFGMatchesResponse_Struct*)Buffer;

		char *OutBuffer = (char *)outapp->pBuffer;

		VARSTRUCT_ENCODE_TYPE(uint32, OutBuffer, 0x00074af); // Unknown

		for (int i = 0; i<Entries; i++) {
			VARSTRUCT_ENCODE_STRING(OutBuffer, smrs->Comments);
			VARSTRUCT_ENCODE_STRING(OutBuffer, smrs->Name);
			VARSTRUCT_ENCODE_TYPE(uint16, OutBuffer, smrs->Class_);
			VARSTRUCT_ENCODE_TYPE(uint16, OutBuffer, smrs->Level);
			VARSTRUCT_ENCODE_TYPE(uint16, OutBuffer, smrs->Zone);
			VARSTRUCT_ENCODE_TYPE(uint16, OutBuffer, smrs->GuildID);
			VARSTRUCT_ENCODE_TYPE(uint16, OutBuffer, smrs->Anon);
			smrs++;
		}
		client->QueuePacket(outapp);
		safe_delete(outapp);
	}
}

void WorldServer::HandleLFPMatches(ServerPacket *pack) {

	char *Buffer = (char *)pack->pBuffer;

	int PacketLength = 4;

	int Entries = (pack->size - 4) / sizeof(ServerLFPMatchesResponse_Struct);

	uint32 EntityID = VARSTRUCT_DECODE_TYPE(uint32, Buffer);

	ServerLFPMatchesResponse_Struct* smrs = (ServerLFPMatchesResponse_Struct*)Buffer;

	Client* client = entity_list.GetClientByID(EntityID);

	if (client) {
		for (int i = 0; i<Entries; i++) {
			PacketLength += strlen(smrs->Comments) + 11;
			for (unsigned int j = 0; j<MAX_GROUP_MEMBERS; j++) {

				if (smrs->Members[j].Name[0] != '\0')
					PacketLength += strlen(smrs->Members[j].Name) + 9;
			}
			smrs++;
		}
		auto outapp = new EQApplicationPacket(OP_LFPGetMatchesResponse, PacketLength);

		smrs = (ServerLFPMatchesResponse_Struct*)Buffer;

		char *OutBuffer = (char *)outapp->pBuffer;

		VARSTRUCT_ENCODE_TYPE(uint32, OutBuffer, 0x00074af); // Unknown

		for (int i = 0; i<Entries; i++) {

			int MemberCount = 0;

			for (unsigned int j = 0; j<MAX_GROUP_MEMBERS; j++)
				if (smrs->Members[j].Name[0] != '\0')
					MemberCount++;

			VARSTRUCT_ENCODE_STRING(OutBuffer, smrs->Comments);
			VARSTRUCT_ENCODE_TYPE(uint16, OutBuffer, smrs->FromLevel);
			VARSTRUCT_ENCODE_TYPE(uint16, OutBuffer, smrs->ToLevel);
			VARSTRUCT_ENCODE_TYPE(uint32, OutBuffer, smrs->Classes);
			VARSTRUCT_ENCODE_TYPE(uint16, OutBuffer, MemberCount);

			for (unsigned int j = 0; j<MAX_GROUP_MEMBERS; j++) {
				if (smrs->Members[j].Name[0] != '\0') {
					VARSTRUCT_ENCODE_STRING(OutBuffer, smrs->Members[j].Name);
					VARSTRUCT_ENCODE_TYPE(uint16, OutBuffer, smrs->Members[j].Class);
					VARSTRUCT_ENCODE_TYPE(uint16, OutBuffer, smrs->Members[j].Level);
					VARSTRUCT_ENCODE_TYPE(uint16, OutBuffer, smrs->Members[j].Zone);
					VARSTRUCT_ENCODE_TYPE(uint16, OutBuffer, smrs->Members[j].GuildID);
				}
			}
			smrs++;
		}
		client->QueuePacket(outapp);
		safe_delete(outapp);
	}
}

void WorldServer::RequestTellQueue(const char *who)
{
	if (!who)
		return;

	auto pack = new ServerPacket(ServerOP_RequestTellQueue, sizeof(ServerRequestTellQueue_Struct));
	ServerRequestTellQueue_Struct* rtq = (ServerRequestTellQueue_Struct*)pack->pBuffer;

	strn0cpy(rtq->name, who, sizeof(rtq->name));

	SendPacket(pack);
	safe_delete(pack);
	return;
}

ZoneEventScheduler *WorldServer::GetScheduler() const
{
	return m_zone_scheduler;
}

void WorldServer::SetScheduler(ZoneEventScheduler *scheduler)
{
	WorldServer::m_zone_scheduler = scheduler;
}

void WorldServer::SendReload(ServerReload::Type type, bool is_global, const std::string& gm_name)
{
	thread_local static auto pack = ServerPacket(ServerOP_ServerReloadRequest, sizeof(ServerReload::Request));
	auto reload = (ServerReload::Request*) pack.pBuffer;
	*reload = ServerReload::Request{};
	reload->type = type;
	reload->zone_server_id = 0;
	strn0cpy(reload->gm_name, gm_name.c_str(), sizeof(reload->gm_name));
	if (!is_global && zone && zone->IsLoaded()) {
		// hailstorm (W5-3): the id this world gave the connection in its world.hello. The zone's own copy comes from
		// ServerOP_ZoneBootup only, so after a world restart it named a zone server the new world does not have.
		reload->zone_server_id = m_zone_server_id ? m_zone_server_id : zone->GetZoneServerId();
	}

	SendPacket(&pack);
}

void WorldServer::QueueReload(ServerReload::Request r)
{
	m_reload_mutex.lock();
	int64_t reload_at = r.reload_at_unix - std::time(nullptr);

	LogInfo(
		"Queuing reload for [{}] ({}) to reload in [{}]",
		ServerReload::GetName(r.type),
		r.type,
		reload_at > 0 ? Strings::SecondsToTime(reload_at) : "Now"
	);

	m_reload_queue[r.type] = r;
	m_reload_mutex.unlock();
}

void WorldServer::QueueInvalidate(const EQ::Net::Packet &p)
{
	hs::content::invalidate::Invalidate in;
	std::string                         error;
	if (!hs::content::invalidate::Decode(p.Data(), p.Length(), in, error)) {
		LogWarning("Content invalidation dropped: {}", error);
		return;
	}
	QueueInvalidate(in);
}

void WorldServer::QueueInvalidate(const hs::content::invalidate::Invalidate &in)
{
	LogInfo("Content invalidation queued: {}", hs::content::invalidate::Describe(in));

	std::lock_guard<std::mutex> lock(m_reload_mutex);
	m_pending_invalidate.Merge(in);
	++m_pending_invalidate_packets;
}

// What an hs-control publish changed outside the content feed (docs/server/management.md "Zone invalidation"):
// the reload types without their per-type GM line (the four static-data types as one ReloadStaticData), the NPC
// types retired from the cache (live NPCs keep pointing at theirs; new spawns read the new row), the spawn groups
// this zone holds re-read (the next respawn uses them), quests, and last the repop when world asked this zone for one,
// so the NPCs it spawns roll the new loot and read the new rows. World sends the GMs one line per publish.
void WorldServer::RunInvalidate(const hs::content::invalidate::Invalidate &in, uint32 packets)
{
	namespace inv = hs::content::invalidate;

	hs::reload_gen_z::OnProcessed(hs::reload_gen::kContentInvalidate); // D5-8: the numbered invalidations merged here

	if (!zone || !zone->IsLoaded()) {
		// nothing loaded to go stale: a zone booted later reads everything fresh
		LogInfo("Content invalidation: {} ({} packets): no zone loaded, nothing to reload", inv::Describe(in), packets);
		return;
	}

	for (const auto type : inv::RunTypes(in.reload_mask)) {
		ServerReload::Request r;
		r.type                 = type;
		r.requires_zone_booted = true;
		ProcessReload(r, false);
	}

	const size_t retired = zone->RetireNPCTypes(in.npc_types);
	const auto   groups  = zone->spawn_group_list.ReloadSpawnGroups(in.spawn_groups);

	if (in.flags & (inv::kFlagQuests | inv::kFlagResetTimers)) {
		ServerReload::Request r;
		r.type = (in.flags & inv::kFlagResetTimers) ? ServerReload::Type::QuestsTimerReset : ServerReload::Type::Quests;
		ProcessReload(r, false);
	}

	if (in.flags & inv::kFlagRepop) {
		entity_list.ClearAreas();
		zone->Repop();
	}

	LogInfo(
		"Content invalidation ran for [{}]: {} ({} packet{} merged); NPC types retired [{}] of [{}], spawn groups re-read "
		"[{}] of [{}] (dropped [{}], kept on a failed read [{}]){}",
		zone->GetShortName(),
		inv::Describe(in),
		packets,
		packets == 1 ? "" : "s",
		retired,
		in.npc_types.size(),
		groups.reread,
		in.spawn_groups.size(),
		groups.dropped,
		groups.failed,
		(in.flags & inv::kFlagRepop) ? "; repopped" : ""
	);
}

void WorldServer::ProcessReload(const ServerReload::Request& request, bool announce)
{
	LogInfo(
		"Reloading [{}] ({}) zone booted required [{}]",
		ServerReload::GetName(request.type),
		request.type,
		request.requires_zone_booted
	);

	if (request.requires_zone_booted) {
		if (!zone || (zone && !zone->IsLoaded())) {
			LogInfo("Zone not booted, skipping reload for [{}] ({})", ServerReload::GetName(request.type), request.type);
			return;
		}
	}

	const bool staged_reload = request.type == ServerReload::Type::Achievements ||
	                           request.type == ServerReload::Type::Tasks;
	const bool can_announce_reload = announce && zone && zone->IsLoaded();
	bool reload_succeeded = true;
	uint32 achievement_client_failures = 0;

	// Staged reloads can fail validation without replacing the live data.
	// Wait for the transactional reload result before announcing success.
	if (!staged_reload && can_announce_reload) {
		zone->SendReloadMessage(ServerReload::GetName(request.type));
	}

	switch (request.type) {
		case ServerReload::Type::Achievements:
			reload_succeeded =
				entity_list.ReloadAchievements(achievement_client_failures);
			break;

		case ServerReload::Type::AAData:
			// AAs are live content since slice R5 (content-registry.md 9.3): #content apply changes them in every
			// zone between ticks. Nothing reloads them here (GetTypes no longer offers the type).
			LogInfo("Reload of AA data ignored: AAs change with #content apply");
			reload_succeeded = false;
			break;

		case ServerReload::Type::Opcodes:
			// host-shared tables read by every zone thread: refused while other zone threads run (H5-3d)
			{
				std::string why;
				reload_succeeded = hs::host_shared::Opcodes(&why);
				if (!reload_succeeded && can_announce_reload) {
					SendEmoteMessage(0, 0, AccountStatus::GMAdmin, Chat::Yellow, "%s",
						fmt::format("Opcodes not reloaded in {}: {}", zone->GetZoneDescription(), why).c_str());
				}
			}
			break;

		case ServerReload::Type::AlternateCurrencies:
			zone->LoadAlternateCurrencies();
			break;

		case ServerReload::Type::BaseData:
			zone->ReloadBaseData();
			break;

		case ServerReload::Type::BlockedSpells:
			zone->LoadZoneBlockedSpells();
			break;

		case ServerReload::Type::Commands:
			// this zone thread's own tables (class V, zone-hosts.md 3.10, H5-3d)
			command_init();
			if (RuleB(Bots, Enabled) && database.DoesTableExist("bot_command_settings")) {
				bot_command_init();
			}
			break;

		case ServerReload::Type::ContentFlags:
			WorldContentService::Instance()->SetExpansionContext()->ReloadContentFlags();
			break;

		case ServerReload::Type::DzTemplates:
			zone->LoadDynamicZoneTemplates();
			break;

		case ServerReload::Type::Factions:
			content_db.LoadFactionData();
			zone->ReloadNPCFactions();
			zone->ReloadFactionAssociations();
			break;

		case ServerReload::Type::LevelEXPMods:
			zone->LoadLevelEXPMods();
			break;

		case ServerReload::Type::Logs:
			hs::host_shared::LogSettings(); // host-shared, once per host (zone-hosts.md 3.10, H5-3d)
			break;

		case ServerReload::Type::Loot:
			zone->ReloadLootTables();
			break;

		case ServerReload::Type::Maps:
			zone->ReloadMaps();
			break;

		case ServerReload::Type::Merchants:
			entity_list.ReloadMerchants();
			break;

		case ServerReload::Type::NPCEmotes:
			zone->LoadNPCEmotes(&zone->npc_emote_list);
			break;

		case ServerReload::Type::NPCSpells:
			content_db.ClearNPCSpells();
			content_db.ClearBotSpells(); // shared list headers, separately cached entries and misses
			if (RuleB(Bots, Enabled)) {
				database.botdb.MapCommandedSpellTypeMinLevels();
				for (const auto& [id, bot] : entity_list.GetBotList()) {
					if (!bot->ReloadPublishedSpells()) {
						LogError("Could not refresh active bot spell list for entity [{}]", id);
					}
				}
			}
			for (auto &e: entity_list.GetNPCList()) {
				e.second->ReloadSpells();
			}
			break;

		case ServerReload::Type::Rules:
		{
			bool rules_loaded = false;
			if (zone) {
				rules_loaded = zone->ReloadRules(database);
			} else {
				std::string process_rule_set = "default";
				if (!database.GetVariable("RuleSet", process_rule_set) || process_rule_set.empty()) {
					process_rule_set = "default";
				}
				rules_loaded = RuleManager::Instance()->LoadRules(&database, process_rule_set, true);
			}
			reload_succeeded = rules_loaded;
			if (!rules_loaded) {
				if (zone) LogError("Rules reload failed for zone [{}]", zone->GetShortName());
				else LogError("Process rules reload failed while the zone was not loaded");
				break;
			}
			HsSession::SendAll(); // World:HailstoneGroupVitals is in the session's flags
			// W5-5b/W5-5d: units turned on by this reload get the zone connection's options now, not at the next boot
			if (hs::zone_db::ApplyUnitOptions(RuleI(Hailstorm, UnitMode))) {
				const auto& o = database.GetOptions();
				LogInfo("[units] Hailstorm:UnitMode [{}] after the rules reload: the zone connection takes [{}] s read and "
				        "write timeouts, down hold [{}] ms (a begun unit defers the reconnect to the next tick boundary)",
				        RuleI(Hailstorm, UnitMode), o.read_timeout_s, o.down_hold_ms);
			}
			// DBT review: the host's sessions follow a mode that crosses 2 at run time too (zone threads use them for
			// keepalives and log writes; without a read timeout a ping on a cut session would hold the zone for good)
			if (hs::zone_db::ApplyHostOptions(RuleI(Hailstorm, UnitMode))) {
				LogInfo("[units] Hailstorm:UnitMode [{}] after the rules reload: the host connections take {}",
				        RuleI(Hailstorm, UnitMode), RuleI(Hailstorm, UnitMode) >= 2 ?
				        fmt::format("the strict DB timeouts (read and write [{}] s, down hold [{}] ms)",
				                    DBcoreOptions::kStrictReadS, DBcoreOptions::kStrictDownHoldMs) :
				        std::string("the library's default DB timeouts again"));
			}
			break;
		}

		case ServerReload::Type::SkillCaps:
			SkillCaps::Instance()->ReloadSkillCaps();
			break;

		case ServerReload::Type::DataBucketsCache:
			DataBucket::ClearCache();
			break;

		case ServerReload::Type::StaticZoneData:
		case ServerReload::Type::Doors:
		case ServerReload::Type::GroundSpawns:
		case ServerReload::Type::Objects:
			zone->ReloadStaticData();
			break;

		case ServerReload::Type::Tasks:
			if (RuleB(TaskSystem, EnableTaskSystem)) {
				reload_succeeded = TaskManager::Instance()->ReloadTasks();
			}
			break;

		case ServerReload::Type::Quests:
			entity_list.ClearAreas();
			parse->ReloadQuests(false);
			break;

		case ServerReload::Type::QuestsTimerReset:
			entity_list.ClearAreas();
			parse->ReloadQuests(true);
			break;

		case ServerReload::Type::Titles:
			title_manager.LoadTitles();
			break;

		case ServerReload::Type::Traps:
			entity_list.UpdateAllTraps(true, true);
			break;

		case ServerReload::Type::Variables:
			database.LoadVariables();
			break;

		case ServerReload::Type::VeteranRewards:
			zone->LoadVeteranRewards();
			break;

		case ServerReload::Type::WorldRepop:
			parse->ReloadQuests();
			if (zone && zone->IsLoaded()) {
				entity_list.ClearAreas();
				zone->Repop();
			}
			break;

		case ServerReload::Type::WorldWithRespawn:
			parse->ReloadQuests();
			if (zone && zone->IsLoaded()) {
				entity_list.ClearAreas();
				zone->Repop();
				zone->ClearSpawnTimers();
			}
			break;

		case ServerReload::Type::ZonePoints:
			content_db.LoadStaticZonePoints(&zone->zone_point_list, zone->GetShortName(), zone->GetInstanceVersion());
			break;

		case ServerReload::Type::ZoneData:
			ZoneStore::Instance()->LoadZones(content_db);
			zone->LoadZoneCFG(zone->GetShortName(), zone->GetInstanceVersion());
			break;

		default:
			break;
	}

	// D5-8: a failed run is reportable but must remain pending in the generation tracker until a later successful run.
	// AAData and refused opcodes have no later successful run, so they settle or the tracker's floor stops for good.
	const bool settled = reload_succeeded || request.type == ServerReload::Type::AAData ||
		request.type == ServerReload::Type::Opcodes;
	const auto covered_generations = hs::reload_gen_z::OnProcessed(request.type, settled);
	if (!covered_generations.empty()) {
		std::string generations;
		for (const auto generation : covered_generations) {
			if (!generations.empty()) generations += ',';
			generations += std::to_string(generation);
		}
		LogInfo("Reload generation coverage for [{}]: [{}], outcome [{}], generations [{}]",
			ServerReload::GetName(request.type), covered_generations.size(), reload_succeeded ? "success" : "failure",
			generations);
		// only a world that asked for receipts in world.hello understands them
		const bool reports_reload = m_world_takes_logs_reload_receipts &&
			(request.type == ServerReload::Type::Rules || request.type == ServerReload::Type::Logs);
		if (reports_reload && m_hello_epoch && m_zone_server_id) {
			hs::cluster::ReloadResult result;
			result.world_epoch = *m_hello_epoch;
			result.zone_server_id = m_zone_server_id;
			result.type = static_cast<uint32>(request.type);
			result.succeeded = reload_succeeded;
			result.generations = covered_generations;
			SendCluster(hs::cluster::ReloadResultJson(result));
		}
	}

	// The map's zone links follow this zone's flags, rules, zone points and zone table: rebuilt from what was just
	// read (zone/hailstone_zone_links.h), and pushed to the clients that asked if they changed.
	switch (request.type) {
		case ServerReload::Type::ContentFlags:
		case ServerReload::Type::Rules:
		case ServerReload::Type::ZonePoints:
		case ServerReload::Type::ZoneData:
			HsZoneLinks::MarkStale();
			break;
		default:
			break;
	}

	if (reload_succeeded) {
		if (staged_reload && can_announce_reload) {
			zone->SendReloadMessage(ServerReload::GetName(request.type));
			if (achievement_client_failures) {
				const auto warning = fmt::format(
					"Achievements reloaded for {}, but {} loaded client(s) could not "
					"rebuild state; those clients must zone, reconnect, or run the "
					"reload again.",
					zone->GetZoneDescription(),
					achievement_client_failures
				);
				SendEmoteMessage(
					0,
					0,
					AccountStatus::GMAdmin,
					Chat::Yellow,
					"%s",
					warning.c_str()
				);
			}
		}

		LogInfo("Reloaded [{}] ({})", ServerReload::GetName(request.type), request.type);
	} else {
		if (staged_reload && can_announce_reload) {
			const auto failure = fmt::format(
				"{} reload failed for {}; existing content remains active.",
				ServerReload::GetName(request.type), zone->GetZoneDescription()
			);
			SendEmoteMessage(
				0,
				0,
				AccountStatus::GMAdmin,
				Chat::Red,
				"%s",
				failure.c_str()
			);
		}
		LogError(
			"Failed to reload [{}] ({}); existing data remains active",
			ServerReload::GetName(request.type),
			request.type
		);
	}
}

// --- The HsCluster link (docs/server/world-ha.md 3.5, 3.6, 4.4; slice W5-3) ---

void WorldServer::SeedWorldEpoch()
{
	auto r = database.QueryDatabase(hs::cluster::ReadWorldEpochSql());
	if (!r.Success()) {
		LogWarning("HsCluster: hs_counters.world_epoch could not be read; the first world.hello sets the record");
		return;
	}
	uint64_t epoch = 0;
	for (auto row : r) {
		epoch = row[0] ? std::strtoull(row[0], nullptr, 10) : 0;
	}
	hs::cluster::ProcessEpochRecord().Seed(epoch);
	LogInfo("HsCluster: world epoch record seeded at [{}]", hs::cluster::ProcessEpochRecord().Highest());
}

void WorldServer::SendResumeMetrics()
{
	if (!m_hello_epoch || m_world_refused || !m_world_takes_resume_metrics || !is_zone_loaded || !m_connection ||
		!m_connection->Handle() || m_hold.Holding()) {
		return;
	}
	const uint64_t now = ClusterNowMs();
	if (now < m_resume_metrics_next_ms) {
		return;
	}
	const auto &m = HsResumeMetrics::Get();
	const int ruleset_id = RuleManager::Instance()->GetActiveRulesetID();
	if (m_resume_metrics_sent && m.changes == m_resume_metrics_changes &&
		ruleset_id == m_resume_metrics_ruleset_id &&
		now < m_resume_metrics_last_ms + hs::resume::kMetricsHeartbeatMs) {
		return; // nothing new, and the last report is recent (the heartbeat keeps world's age meaning "fresh")
	}
	m_resume_metrics_sent    = true;
	m_resume_metrics_changes = m.changes;
	m_resume_metrics_ruleset_id = ruleset_id;
	m_resume_metrics_last_ms = now;
	m_resume_metrics_next_ms = now + hs::resume::kMetricsIntervalMs;
	SendCluster(HsResumeMetrics::ReportJson());
}

void WorldServer::SendResumeMetricsUnloaded()
{
	// the next zone booted on this thread reports once at once, with counters from its own boot
	m_resume_metrics_sent    = false;
	m_resume_metrics_changes = 0;
	m_resume_metrics_ruleset_id = -1;
	m_resume_metrics_next_ms = 0;
	if (!m_hello_epoch || m_world_refused || !m_world_takes_resume_metrics || !m_connection ||
		!m_connection->Handle()) {
		return; // a world that connects later has no report of this zone
	}
	SendCluster(hs::resume::UnloadedReportJson());
}

void WorldServer::SendCluster(const nlohmann::json &body)
{
	std::string bytes, error;
	if (!hs::cluster::EncodeBody(body, bytes, &error)) {
		LogError("HsCluster: [{}] not sent: {}", body.value("op", std::string("?")), error);
		return;
	}
	ServerPacket pack(ServerOP_HsCluster, static_cast<uint32>(bytes.size()));
	memcpy(pack.pBuffer, bytes.data(), bytes.size());
	SendNow(&pack);
}

void WorldServer::HandleCluster(const EQ::Net::Packet &p)
{
	namespace cl = hs::cluster;
	cl::Envelope   envelope;
	nlohmann::json body;
	std::string    op, error;
	if (!cl::Decode(p.Data(), p.Length(), envelope, body, op, error)) {
		LogWarning("HsCluster: a message from world was dropped: {}", error);
		return;
	}

	if (op == "player.inspect") {
		auto read_u32 = [&](const char* key, uint32& value) {
			auto it = body.find(key);
			if (it == body.end() || !it->is_number_integer()) return false;
			if (it->is_number_unsigned()) {
				auto n = it->get<uint64>();
				if (n > UINT32_MAX) return false;
				value = static_cast<uint32>(n);
				return true;
			}
			auto n = it->get<int64>();
			if (n < 0 || static_cast<uint64>(n) > UINT32_MAX) return false;
			value = static_cast<uint32>(n);
			return true;
		};
		auto read_u64 = [&](const char* key, uint64& value) {
			auto it = body.find(key);
			if (it == body.end() || !it->is_number_integer()) return false;
			if (it->is_number_unsigned()) { value = it->get<uint64>(); return true; }
			auto n = it->get<int64>();
			if (n < 0) return false;
			value = static_cast<uint64>(n);
			return true;
		};
		hs::live::Target t{};
		uint32 serial = 0;
		uint64 session = 0, deadline_ms = 0, world_epoch = 0;
		const bool serial_valid = body.is_object() && read_u32("serial", serial) && serial != 0;
		const bool epoch_valid = serial_valid && read_u64("world_epoch", world_epoch) && world_epoch != 0 &&
			m_hello_epoch && *m_hello_epoch != 0 && world_epoch == *m_hello_epoch;
		const auto now_ms = static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::system_clock::now().time_since_epoch()).count());
		const bool replayed = epoch_valid && m_recent_player_actions.Seen(world_epoch, serial, now_ms);
		const bool parsed = serial_valid && epoch_valid && !replayed && read_u64("deadline_ms", deadline_ms) &&
			read_u32("account_id", t.account_id) && read_u32("id", t.character) && read_u32("zone", t.zone) &&
			read_u32("instance", t.instance) && read_u32("server", t.server) && read_u64("session", session);
		t.session = session;
		const bool fresh = hs::live::FreshDeadline(deadline_ms, now_ms);
		auto* c = parsed && zone ? entity_list.GetClientByCharID(t.character) : nullptr;
		const bool current = parsed && fresh && c && c->Connected() && !c->Admin() && t.Complete() &&
			t.Matches({c->AccountID(), c->CharacterID(), zone->GetZoneID(), zone->GetInstanceID(), m_zone_server_id, c->HailstoneSession()});
		nlohmann::json result = {{"status", current ? "ok" : "stale"}, {"kind", 1}, {"truncated", false},
			{"cursor_locked", false},
			{"possessions_mask", "0"},
			{"coin", {{"platinum", 0}, {"gold", 0}, {"silver", 0}, {"copper", 0}}}, {"items", nlohmann::json::array()}};
		const bool remembered = current && m_recent_player_actions.Remember(world_epoch, serial, deadline_ms, now_ms);
		if (current && !remembered) result["status"] = "busy";
		if (remembered) {
			result["cursor_locked"] = c->GetInv().CursorSize() > 1;
			result["possessions_mask"] = std::to_string(c->GetInv().GetLookup()->PossessionsBitmask);
			result["coin"] = {{"platinum", c->GetPlatinum()}, {"gold", c->GetGold()},
				{"silver", c->GetSilver()}, {"copper", c->GetCopper()}};
			std::function<void(const EQ::ItemInstance*, int, int, int)> add_item;
			add_item = [&](const EQ::ItemInstance* item, int slot, int bag_slot, int parent_index) {
				if (!item || result["items"].size() >= hs::live::kPlayerInspectMaxItems) {
					result["truncated"] = true;
					return;
				}
				const auto* data = item->GetItem();
				if (!data) return;
				nlohmann::json augments = nlohmann::json::array();
				for (uint8 i = 0; i < EQ::invaug::SOCKET_COUNT; ++i) augments.push_back(item->GetAugmentItemID(i));
				const int index = static_cast<int>(result["items"].size());
				result["items"].push_back({{"index", index}, {"slot", slot}, {"bag_slot", bag_slot}, {"parent_index", parent_index},
					{"item_id", data->ID}, {"name", hs::audit::CleanText(data->Name)}, {"icon", data->Icon},
					{"charges", item->GetCharges()}, {"attuned", item->IsAttuned()}, {"tint", item->GetColor()}, {"bag_slots", data->BagSlots},
					{"augments", std::move(augments)}});
				if (data->BagSlots) {
					for (uint8 i = 0; i < data->BagSlots; ++i) {
						if (const auto* child = item->GetItem(i)) add_item(child, slot, i, index);
					}
				}
			};
			c->GetInv().ForEachTopLevel([&](int16 slot, EQ::ItemInstance* item) {
				if (slot == EQ::invslot::slotCursor || slot == INVALID_INDEX ||
				    EQ::ValueWithin(slot, EQ::invslot::EQUIPMENT_BEGIN, EQ::invslot::EQUIPMENT_END) ||
				    EQ::ValueWithin(slot, EQ::invslot::GENERAL_BEGIN, EQ::invslot::GENERAL_END)) {
					if (slot == INVALID_INDEX || !hs::live::PlayerInventorySlotEnabled(
						static_cast<uint32_t>(slot), c->GetInv().GetLookup()->PossessionsBitmask)) return;
					add_item(item, slot, -1, -1);
				}
			});
			while (result.dump().size() > hs::live::kPlayerInspectMaxBytes && !result["items"].empty()) {
				result["items"].erase(result["items"].end() - 1);
				result["truncated"] = true;
			}
			if (result.dump().size() > hs::live::kPlayerInspectMaxBytes) {
				result["status"] = "too_large";
				result["coin"] = {{"platinum", 0}, {"gold", 0}, {"silver", 0}, {"copper", 0}};
				result["items"] = nlohmann::json::array();
			}
		}
		if (epoch_valid && !replayed) {
			SendCluster({{"op", "player.inspect.result"}, {"world_epoch", world_epoch}, {"serial", serial}, {"result", result}});
		}
		return;
	}
	if (op == "player.action") {
		auto read_u32 = [&](const char* key, uint32& value) {
			auto it = body.find(key);
			if (it == body.end() || !it->is_number_integer()) return false;
			if (it->is_number_unsigned()) {
				auto n = it->get<uint64>();
				if (n > UINT32_MAX) return false;
				value = static_cast<uint32>(n);
				return true;
			}
			auto n = it->get<int64>();
			if (n < 0 || static_cast<uint64>(n) > UINT32_MAX) return false;
			value = static_cast<uint32>(n);
			return true;
		};
		auto read_u64 = [&](const char* key, uint64& value) {
			auto it = body.find(key);
			if (it == body.end() || !it->is_number_integer()) return false;
			if (it->is_number_unsigned()) { value = it->get<uint64>(); return true; }
			auto n = it->get<int64>();
			if (n < 0) return false;
			value = static_cast<uint64>(n);
			return true;
		};
		hs::live::Target t{};
		uint32 serial = 0;
		uint64 session = 0, deadline_ms = 0, world_epoch = 0;
		const bool serial_valid = body.is_object() && read_u32("serial", serial) && serial != 0;
		const bool epoch_valid = serial_valid && read_u64("world_epoch", world_epoch) && world_epoch != 0 &&
			m_hello_epoch && *m_hello_epoch != 0 && world_epoch == *m_hello_epoch;
		const auto now_ms = static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::system_clock::now().time_since_epoch()).count());
		const bool replayed = epoch_valid && m_recent_player_actions.Seen(world_epoch, serial, now_ms);
		const bool parsed = serial_valid && epoch_valid && !replayed && read_u64("deadline_ms", deadline_ms) &&
			read_u32("account_id", t.account_id) && read_u32("id", t.character) &&
			read_u32("zone", t.zone) && read_u32("instance", t.instance) && read_u32("server", t.server) &&
			read_u64("session", session);
		const bool fresh = hs::live::FreshDeadline(deadline_ms, now_ms);
		t.session = session;
		auto action_it = body.find("action");
		auto message_it = body.find("message");
		const std::string action = action_it != body.end() && action_it->is_string() ? action_it->get<std::string>() : "";
		const std::string message = message_it != body.end() && message_it->is_string() ? message_it->get<std::string>() : "";
		float teleport_x = 0.0f, teleport_y = 0.0f, teleport_z = 0.0f;
		bool teleport_position_valid = true;
		if (action == "teleport" || action == "summon") {
			auto position_it = body.find("position");
			if (position_it != body.end() && position_it->is_object() && position_it->size() == 3) {
				auto read_position = [&](const char* key, float& out) {
					auto it = position_it->find(key);
					if (it == position_it->end() || !it->is_number()) return false;
					double value = it->get<double>();
					if (!hs::live::FinitePositionComponent(value)) return false;
					out = static_cast<float>(value);
					return true;
				};
				if (!read_position("x", teleport_x) || !read_position("y", teleport_y) ||
				    !read_position("z", teleport_z)) teleport_position_valid = false;
			} else teleport_position_valid = false;
		}
		bool valid_message = true;
		if (action == "message") {
			std::string reason;
			valid_message = message_it != body.end() && message_it->is_string() && hs::live::ValidPlayerMessage(message, reason);
		}
		const bool valid_ban_reason = action != "ban" ||
			(message_it != body.end() && message_it->is_string() &&
			 hs::live::ValidPlayerBanReason(message));
		uint32_t from_slot = 0, to_slot = 0, expected_from_item_id = 0, expected_to_item_id = 0;
		auto read_object_u32 = [](const nlohmann::json& object, const char* name, uint32 max, uint32& value) {
			auto field = object.find(name);
			if (field == object.end() || !field->is_number_integer()) return false;
			if (field->is_number_unsigned()) {
				const auto number = field->get<uint64>();
				if (!hs::live::ValidPlayerUnsignedField(number, max)) return false;
				value = static_cast<uint32>(number);
				return true;
			}
			const auto number = field->get<int64>();
			if (number < 0 || !hs::live::ValidPlayerUnsignedField(static_cast<uint64>(number), max)) return false;
			value = static_cast<uint32>(number);
			return true;
		};
		const auto move_it = body.find("inventory_move");
		const bool move_shape = action == "move_item" && move_it != body.end() && move_it->is_object() && move_it->size() == 4 &&
			read_object_u32(*move_it, "from_slot", INT16_MAX, from_slot) &&
			read_object_u32(*move_it, "to_slot", INT16_MAX, to_slot) &&
			read_object_u32(*move_it, "expected_from_item_id", UINT32_MAX, expected_from_item_id) && expected_from_item_id != 0 &&
			read_object_u32(*move_it, "expected_to_item_id", UINT32_MAX, expected_to_item_id);
		const auto remove_it = body.find("inventory_remove");
		uint32_t remove_slot = 0, expected_item_id = 0;
		bool force_empty = false;
		const bool remove_shape = action == "remove_item" && remove_it != body.end() && remove_it->is_object() && remove_it->size() == 3 &&
			read_object_u32(*remove_it, "slot", INT16_MAX, remove_slot) &&
			read_object_u32(*remove_it, "expected_item_id", UINT32_MAX, expected_item_id) && expected_item_id != 0 &&
			remove_it->contains("force_empty") && remove_it->at("force_empty").is_boolean();
		const auto coin_it = body.find("inventory_coin");
		uint32_t coin_platinum = 0, coin_gold = 0, coin_silver = 0, coin_copper = 0;
		auto read_coin = [&](const char* key, uint32_t& value) {
			auto it = coin_it->find(key);
			if (it == coin_it->end() || !it->is_number_integer()) return false;
			if (it->is_number_unsigned()) {
				const auto number = it->get<uint64>();
				if (number > hs::live::kPlayerCoinDenominationMax) return false;
				value = static_cast<uint32_t>(number);
				return true;
			}
			const auto number = it->get<int64>();
			if (number < 0 || static_cast<uint64>(number) > hs::live::kPlayerCoinDenominationMax) return false;
			value = static_cast<uint32_t>(number);
			return true;
		};
		const bool coin_shape = action == "set_coin" && coin_it != body.end() && coin_it->is_object() && coin_it->size() == 4 &&
			read_coin("platinum", coin_platinum) && read_coin("gold", coin_gold) &&
			read_coin("silver", coin_silver) && read_coin("copper", coin_copper);
		const auto item_it = body.find("inventory_item");
		uint32_t item_slot = 0, item_expected_id = 0, item_id = 0, item_color = 0, item_augment_count = 0;
		int32_t item_charges = 0;
		bool item_charges_present = false;
		bool item_shape = (action == "set_item" || action == "update_item") &&
			item_it != body.end() && item_it->is_object() &&
			read_object_u32(*item_it, "slot", INT16_MAX, item_slot) &&
			read_object_u32(*item_it, "expected_item_id", UINT32_MAX, item_expected_id) &&
			(action != "set_item" || read_object_u32(*item_it, "item_id", UINT32_MAX, item_id));
		if (item_shape) {
			for (auto field = item_it->begin(); field != item_it->end(); ++field) {
				if (field.key() != "slot" && field.key() != "expected_item_id" && field.key() != "item_id" &&
					field.key() != "charges" && field.key() != "attuned" && field.key() != "color" && field.key() != "augments") item_shape = false;
			}
			if (action == "update_item" && item_it->contains("item_id")) item_shape = false;
			if (item_it->contains("charges")) {
				const auto& value = item_it->at("charges");
				if (!value.is_number_integer() || value.get<int64_t>() < INT32_MIN || value.get<int64_t>() > INT32_MAX) item_shape = false;
				else { item_charges = static_cast<int32_t>(value.get<int64_t>()); item_charges_present = true; }
			}
			if (item_it->contains("attuned") && !item_it->at("attuned").is_boolean()) item_shape = false;
			if (item_it->contains("color") && !read_object_u32(*item_it, "color", UINT32_MAX, item_color)) item_shape = false;
			if (item_it->contains("augments")) {
				const auto& augments = item_it->at("augments");
				if (!augments.is_array() || augments.size() > hs::live::kPlayerInventoryAugmentSlots) item_shape = false;
				else {
					item_augment_count = static_cast<uint32_t>(augments.size());
					for (const auto& augment : augments) {
						if (!augment.is_number_integer() || augment.get<int64_t>() < 0 || augment.get<uint64_t>() > UINT32_MAX) item_shape = false;
					}
				}
			}
			item_shape = item_shape && (action == "set_item"
				? hs::live::ValidPlayerInventorySet(item_slot, item_id, item_charges_present, item_charges, item_augment_count)
				: hs::live::ValidPlayerInventoryUpdate(item_slot, item_expected_id, item_charges_present, item_charges, item_augment_count));
		}
		if (remove_shape) {
			force_empty = remove_it->at("force_empty").get<bool>();
		}
		auto* c = parsed && zone ? entity_list.GetClientByCharID(t.character) : nullptr;
		bool ok = parsed && fresh && c && c->Connected() && !c->Admin() && t.Complete() &&
			t.Matches({c->AccountID(), c->CharacterID(), zone->GetZoneID(),
			zone->GetInstanceID(), m_zone_server_id, c->HailstoneSession()});
		std::string result_message = ok ? "Applied" : "Player session unavailable or changed.";
		bool result_outcome_unknown = false;
		if ((action == "teleport" || action == "summon") && !teleport_position_valid) {
			ok = false;
			result_message = "Invalid teleport position.";
		}
		if (ok && (action == "heal" || action == "kill" || action == "teleport" || action == "summon" || action == "ban" ||
			action == "move_item" || action == "remove_item" || action == "set_coin" || action == "set_item" || action == "update_item") &&
			!RuleB(Zone, EnableHailstoneLiveActions)) {
			ok = false;
			result_message = "Live actions are disabled in this zone.";
		}
		if (ok && (action == "teleport" || action == "summon")) {
			if (!zone->zonemap) {
				ok = false;
				result_message = "Zone map is unavailable.";
			} else {
				glm::vec3 requested(teleport_x, teleport_y, teleport_z), ground;
				const float ground_z = zone->zonemap->FindGround(requested, &ground);
				if (!std::isfinite(ground_z) || ground_z == BEST_Z_INVALID || std::abs(ground_z - teleport_z) > 20.0f) {
					ok = false;
					result_message = "Teleport destination is not safe.";
				} else {
					teleport_z = ground_z;
				}
			}
		}
		const bool supported_action = action == "kick" || action == "heal" || action == "kill" || action == "teleport" || action == "summon" ||
			(action == "move_item" && move_shape &&
			 hs::live::ValidPlayerInventoryMoveRequest(from_slot, to_slot, expected_from_item_id, expected_to_item_id) &&
			 hs::live::PlayerInventorySlotEnabled(from_slot, c ? c->GetInv().GetLookup()->PossessionsBitmask : 0) &&
			 hs::live::PlayerInventorySlotEnabled(to_slot, c ? c->GetInv().GetLookup()->PossessionsBitmask : 0)) ||
			(action == "remove_item" && remove_shape && hs::live::ValidPlayerInventoryRemove(remove_slot, expected_item_id) &&
			 hs::live::PlayerInventorySlotEnabled(remove_slot, c ? c->GetInv().GetLookup()->PossessionsBitmask : 0)) ||
			(action == "set_coin" && coin_shape && hs::live::ValidPlayerCoin(coin_platinum, coin_gold, coin_silver, coin_copper)) ||
			((action == "set_item" || action == "update_item") && item_shape &&
			 hs::live::PlayerInventorySlotEnabled(item_slot, c ? c->GetInv().GetLookup()->PossessionsBitmask : 0)) ||
			(action == "ban" && valid_ban_reason) ||
			(action == "message" && valid_message);
		if (ok && !supported_action) {
			ok = false;
			result_message = action == "ban" ? "Invalid ban reason." : action == "move_item" ? "Inventory move request is invalid." :
				action == "remove_item" ? "Inventory removal request is invalid." :
				(action == "set_item" || action == "update_item") ? "Inventory item request is invalid." : "Unsupported player action.";
		}
		if (ok && !m_recent_player_actions.Remember(world_epoch, serial, deadline_ms, now_ms)) {
			ok = false;
			result_message = "Action request expired or was already handled.";
		}
		if (ok) {
			// HandleCluster runs before the world message's unit: open one here so these writes are all-or-nothing
			// and fenced like any other character write (world-ha.md 6.2-6.4).
			hs::save::FinalScope unit(database, "player.action", c->CharacterID(), hs::UnitsOn());
			if (action == "kick") c->Kick("Removed by a game administrator");
			else if (action == "heal") c->RestoreHealth();
			else if (action == "kill") {
				// A real death, as #kill: GMKill only tells the client to draw itself dead. A quest may refuse it.
				if (!c->Death(c, 0, SPELL_UNKNOWN, EQ::skills::SkillHandtoHand)) {
					ok = false;
					result_message = "The character could not be killed: already dead, still loading or prevented by a quest.";
				}
			}
			// As #goto: MovePC has the client make the move and confirm it, where GMMove left a player where they were.
			else if (action == "teleport" || action == "summon")
				c->MovePC(zone->GetZoneID(), zone->GetInstanceID(), teleport_x, teleport_y, teleport_z, c->GetHeading());
			else if (action == "move_item") {
				// Public slots (equipment, carried, cursor, 251-350 bag children) map to EQEmu's native slots.
				const int16 native_from_slot = static_cast<int16>(hs::live::PlayerInventoryNativeSlot(from_slot));
				const int16 native_to_slot = static_cast<int16>(hs::live::PlayerInventoryNativeSlot(to_slot));
				auto item_id_at = [c](int16 native_slot) -> uint32_t {
					const auto* item = c->GetInv().GetItem(native_slot);
					return item && item->GetItem() ? item->GetItem()->ID : 0;
				};
				// The hands as they would be after the whole move.
				auto item_after = [c, native_from_slot, native_to_slot](int16 native_slot) -> const EQ::ItemInstance* {
					if (native_slot == native_from_slot) return c->GetInv().GetItem(native_to_slot);
					if (native_slot == native_to_slot) return c->GetInv().GetItem(native_from_slot);
					return c->GetInv().GetItem(native_slot);
				};
				auto hand_after = [&item_after](int16 native_slot) {
					hs::live::PlayerInventoryHandItem hand;
					const auto* item = item_after(native_slot);
					if (item && item->GetItem()) {
						hand.present = true;
						hand.weapon = item->IsWeapon();
						hand.two_hander = item->GetItem()->IsType2HWeapon();
					}
					return hand;
				};
				// May the instance in `inst` land in the public slot `dest`? Both sides of a swap are checked.
				auto placeable = [c, &hand_after](uint32_t dest, int16 native_dest, const EQ::ItemInstance* inst) {
					if (!inst || !inst->GetItem()) return true;
					hs::live::PlayerInventoryMoveItem moved_item{inst->IsClassBag() || inst->GetItem()->BagSlots > 0, inst->GetItem()->Size};
					hs::live::PlayerInventoryMoveParent parent;
					const bool bag_child = hs::live::PlayerInventoryBagParentSlot(dest) != UINT32_MAX;
					const EQ::ItemInstance* bag = bag_child ? c->GetInv().GetItem(EQ::InventoryProfile::CalcSlotId(native_dest)) : nullptr;
					if (bag && bag->GetItem()) {
						parent.present = true;
						parent.is_container = bag->IsClassBag();
						parent.slots = bag->GetItem()->BagSlots;
						parent.capacity = bag->GetItem()->BagSize;
					}
					if (!hs::live::PlayerInventoryPlacementAllowed(dest, moved_item, parent)) return false;
					// quivers, bandoliers and other restricted containers, as live set checks them
					if (bag_child && !EQ::InventoryProfile::CanItemFitInContainer(inst->GetItem(), bag->GetItem())) return false;
					if (native_dest > EQ::invslot::EQUIPMENT_END) return true;
					// Checked before SwapItem, which attunes the item before it can refuse it.
					const auto deity = inst->GetItem()->Deity;
					return inst->IsEquipable(c->GetBaseRace(), c->GetBaseClass()) && inst->IsEquipable(native_dest) &&
						inst->GetItemRequiredLevel(true) <= c->GetLevel() &&
						(!deity || !c->GetDeity() || (Deity::GetBitmask(c->GetDeity()) & deity)) &&
						hs::live::PlayerInventoryEquipmentAllowed(dest,
							inst->GetItem()->ItemType == EQ::item::ItemTypeAugmentation,
							hand_after(EQ::invslot::slotPrimary), hand_after(EQ::invslot::slotSecondary),
							c->CanThisClassDualWield());
				};
				if (!hs::live::PlayerInventoryMoveMatches(
					item_id_at(native_from_slot), item_id_at(native_to_slot), expected_from_item_id, expected_to_item_id) ||
					!hs::live::PlayerInventoryMoveCursorQueueAllowed(from_slot, to_slot, static_cast<size_t>(c->GetInv().CursorSize())) ||
					c->IsTrader() || (c->trade && c->trade->state != TradeNone)) {
					ok = false;
					result_message = "Inventory changed or stale; refresh before moving items.";
				}
				else if ((from_slot == EQ::invslot::slotCursor && c->GetInv().GetItem(native_from_slot) &&
					c->GetInv().GetItem(native_from_slot)->IsClassBag()) || // cursor bags carry their own contents; refuse like removal
					!placeable(to_slot, native_to_slot, c->GetInv().GetItem(native_from_slot)) ||
					!placeable(from_slot, native_from_slot, c->GetInv().GetItem(native_to_slot))) {
					ok = false;
					result_message = "Inventory move is incompatible with the selected slots.";
				}
				else {
					MoveItem_Struct move{};
					move.from_slot = native_from_slot;
					move.to_slot = native_to_slot;
					move.number_in_stack = 0;
					if (!database.TransactionBeginStrict().Success()) {
						c->SwapItemResync(&move, false);
						ok = false;
						result_message = "Inventory move could not start; refresh before retrying.";
					}
					else {
						c->BeginAchievementInventoryTransaction();
						const bool moved = c->SwapItem(&move);
						const bool failed = database.TransactionStrictFailed();
						bool committed = false;
						// SwapItem can delete items in memory and then refuse, so anything short of a clean commit is
						// rolled back and the player reloads from the database.
						if (moved && !failed) committed = database.TransactionCommitStrict().Success();
						else database.TransactionRollbackStrict();
						c->EndAchievementInventoryTransaction(committed);
						if (committed) {
							c->SwapItemResync(&move, false);
							const auto material = EQ::InventoryProfile::CalcMaterialFromSlot(native_from_slot);
							if (material != EQ::textures::materialInvalid) c->SendWearChange(material);
						}
						else {
							LogError("Disconnecting [{}] after an unresolved operator inventory transaction", c->GetCleanName());
							c->Disconnect();
							ok = false;
							result_outcome_unknown = true;
							result_message = "Inventory move outcome unknown; inspect before retrying.";
						}
					}
				}
			}
			else if (action == "remove_item") {
				auto item_id_at = [c](uint32_t slot) -> uint32_t {
					const auto* item = c->GetInv().GetItem(static_cast<int16>(hs::live::PlayerInventoryNativeSlot(slot)));
					return item && item->GetItem() ? item->GetItem()->ID : 0;
				};
				const int16 native_remove_slot = static_cast<int16>(hs::live::PlayerInventoryNativeSlot(remove_slot));
				bool bag_child_valid = true;
				if (remove_slot >= hs::live::kPlayerInventoryGeneralBagSlotBegin && remove_slot <= hs::live::kPlayerInventoryGeneralBagSlotEnd) {
					const auto* parent = c->GetInv().GetItem(EQ::InventoryProfile::CalcSlotId(native_remove_slot));
					bag_child_valid = parent && parent->GetItem() && parent->IsClassBag() &&
						hs::live::PlayerInventoryBagChildEnabled(remove_slot, parent->GetItem()->BagSlots);
				}
				if (!bag_child_valid || !hs::live::PlayerInventoryRemoveMatches(item_id_at(remove_slot), expected_item_id) ||
					(remove_slot == EQ::invslot::slotCursor &&
						(c->GetInv().CursorSize() > 1 || (c->GetInv().GetItem(EQ::invslot::slotCursor) &&
						 c->GetInv().GetItem(EQ::invslot::slotCursor)->IsClassBag())))) {
					ok = false;
					result_message = "Inventory changed or stale; refresh before removing items.";
				}
				else if (auto* item = c->GetInv().GetItem(native_remove_slot); item && item->GetItem() && item->GetItem()->IsClassBag() && !force_empty && [&item]() {
					for (uint8 bag_slot = EQ::invbag::SLOT_BEGIN; bag_slot < EQ::invbag::SLOT_COUNT; ++bag_slot) {
						if (item->GetItem(bag_slot)) return true;
					}
					return false;
				}()) {
					ok = false;
					result_message = "Bag contains items; confirm removal of contents.";
				}
				else {
					MoveItem_Struct resync{};
					resync.from_slot = native_remove_slot;
					resync.to_slot = native_remove_slot;
					if (!database.TransactionBeginStrict().Success()) {
						c->SwapItemResync(&resync, false);
						ok = false;
						result_message = "Inventory removal could not start; refresh before retrying.";
					}
					else {
						c->BeginAchievementInventoryTransaction();
						c->DeleteItemInInventory(native_remove_slot, 0, false);
						const bool removed = item_id_at(remove_slot) == 0;
						const bool failed = database.TransactionStrictFailed();
						bool committed = false;
						bool commit_failed = false;
						if (!failed && removed) {
							committed = database.TransactionCommitStrict().Success();
							commit_failed = !committed;
						}
						else database.TransactionRollbackStrict();
						c->EndAchievementInventoryTransaction(committed);
						if (committed) {
							c->SwapItemResync(&resync, false);
							result_message = "Inventory item removed.";
						}
						else if (failed || commit_failed) {
							LogError("Disconnecting [{}] after an unresolved operator inventory removal", c->GetCleanName());
							c->Disconnect();
							ok = false;
							result_outcome_unknown = true;
							result_message = "Inventory removal outcome unknown; inspect before retrying.";
						}
						else {
							c->SwapItemResync(&resync, false);
							ok = false;
							result_message = "Inventory removal was refused; inspect before retrying.";
						}
					}
				}
			}
			else if (action == "set_item" || action == "update_item") {
				const int16 slot = static_cast<int16>(hs::live::PlayerInventoryNativeSlot(item_slot));
				auto* current = c->GetInv().GetItem(slot);
				const uint32_t actual_item_id = current && current->GetItem() ? current->GetID() : 0;
				const uint32_t expected_item_id = action == "set_item" ? item_expected_id : item_expected_id;
				if (!hs::live::PlayerInventorySetMatches(actual_item_id, expected_item_id) ||
					(action == "update_item" && actual_item_id == 0) ||
					(slot == EQ::invslot::slotCursor && c->GetInv().CursorSize() > 1)) {
					ok = false;
					result_message = "Inventory changed or stale; refresh before editing items.";
				}
				else {
					const bool bag_child = item_slot >= hs::live::kPlayerInventoryGeneralBagSlotBegin &&
						item_slot <= hs::live::kPlayerInventoryGeneralBagSlotEnd;
					const bool cursor_slot = slot == EQ::invslot::slotCursor;
					const auto* item_data = action == "set_item" ? database.GetItem(item_id) : current->GetItem();
					bool compatible = item_data != nullptr;
					// a retired item is never newly handed out (content-registry.md 6.5); one already held stays editable
					if (compatible && action == "set_item" && hs::content::Now().ItemRetired(item_id)) compatible = false;
					if (compatible && item_charges_present && !hs::live::ValidPlayerInventoryItemCharges(
						item_data->Stackable, item_data->StackSize, item_data->MaxCharges, item_charges)) compatible = false;
					if (compatible && cursor_slot && (item_data->BagSlots > 0 || (current && current->IsClassBag()))) compatible = false;
					if (compatible && bag_child) {
						const int16 parent_slot = EQ::InventoryProfile::CalcSlotId(slot);
						const auto* bag = c->GetInv().GetItem(parent_slot);
						compatible = bag && bag->GetItem() && bag->IsClassBag() && item_data->BagSlots == 0 &&
							hs::live::PlayerInventoryBagChildEnabled(item_slot, bag->GetItem()->BagSlots) &&
							item_data->Size <= bag->GetItem()->BagSize &&
							(action != "set_item" || EQ::InventoryProfile::CanItemFitInContainer(item_data, bag->GetItem()));
					}
					else if (compatible && slot <= EQ::invslot::EQUIPMENT_END) {
						EQ::ItemInstance slot_probe(item_data);
						compatible = slot_probe.IsEquipable(c->GetBaseRace(), c->GetClass()) && slot_probe.IsEquipable(slot);
					}
					if (compatible && action == "set_item" && current && current->IsClassBag()) {
						for (uint8 bag_slot = EQ::invbag::SLOT_BEGIN; bag_slot < EQ::invbag::SLOT_COUNT; ++bag_slot) {
							if (current->GetItem(bag_slot)) { compatible = false; break; }
						}
					}
					std::unique_ptr<EQ::ItemInstance> replacement;
					if (compatible && action == "set_item") {
						const int32 initial_charges = item_charges_present ? item_charges :
							hs::live::DefaultPlayerInventoryItemCharges(item_data->Stackable, item_data->MaxCharges);
						compatible = hs::live::ValidPlayerInventoryItemCharges(
							item_data->Stackable, item_data->StackSize, item_data->MaxCharges, initial_charges);
						if (compatible) {
							replacement.reset(database.CreateItem(item_id, static_cast<int16>(initial_charges)));
							compatible = replacement && replacement->GetItem();
						}
						if (compatible && item_it->contains("attuned")) replacement->SetAttuned(item_it->at("attuned").get<bool>());
						if (compatible && item_it->contains("color")) replacement->SetColor(item_color);
					}
					else if (compatible) replacement.reset(current->Clone());
					if (compatible && action == "update_item") {
						if (item_charges_present) replacement->SetCharges(static_cast<int16>(item_charges));
						if (item_it->contains("attuned")) replacement->SetAttuned(item_it->at("attuned").get<bool>());
						if (item_it->contains("color")) replacement->SetColor(item_color);
					}
					if (compatible && item_it->contains("augments")) {
						for (uint8 augment_slot = 0; augment_slot < EQ::invaug::SOCKET_COUNT; ++augment_slot) replacement->DeleteAugment(augment_slot);
						const auto& augments = item_it->at("augments");
						for (uint8 augment_slot = 0; augment_slot < augments.size(); ++augment_slot) {
							const uint32_t augment_id = augments[augment_slot].get<uint32_t>();
							if (!augment_id) continue;
							const auto* held = current ? current->GetAugment(augment_slot) : nullptr;
							if (hs::content::Now().ItemRetired(augment_id) &&
								(action == "set_item" || !held || held->GetID() != augment_id)) {
								compatible = false;
								break;
							}
							std::unique_ptr<EQ::ItemInstance> augment(database.CreateItem(augment_id));
							if (!augment || !augment->GetItem() ||
								!replacement->IsAugmentSlotAvailable(augment->GetAugmentType(), augment_slot) ||
								!replacement->AvailableWearSlot(augment->GetItem()->Slots)) {
								compatible = false;
								break;
							}
							replacement->PutAugment(augment_slot, *augment);
						}
					}
					if (compatible && replacement && (action == "set_item" || item_it->contains("augments"))) {
						std::vector<const EQ::ItemData*> candidate_items{replacement->GetItem()};
						for (uint8 augment_slot = 0; augment_slot < EQ::invaug::SOCKET_COUNT; ++augment_slot) {
							if (const auto* augment = replacement->GetAugment(augment_slot)) {
								candidate_items.push_back(augment->GetItem());
							}
						}
						for (size_t i = 0; compatible && i < candidate_items.size(); ++i) {
							if (!candidate_items[i]) { compatible = false; break; }
							if (action == "set_item" || i > 0) {
								compatible = !c->CheckLoreConflict(candidate_items[i], slot);
							}
							for (size_t j = 0; compatible && j < i; ++j) {
								compatible = !EQ::ItemData::CheckLoreConflict(candidate_items[i], candidate_items[j]);
							}
						}
					}
					if (compatible) replacement->UpdateOrnamentationInfo();
					if (!compatible || !replacement) {
						ok = false;
						result_message = "Inventory item is incompatible with the destination slot.";
					}
					else {
						std::unique_ptr<EQ::ItemInstance> restore(current ? current->Clone() : nullptr);
						if (!database.TransactionBeginStrict().Success()) {
							ok = false;
							result_message = "Inventory item edit could not start; refresh before retrying.";
						}
						else {
							c->BeginAchievementInventoryTransaction();
							const int16 placed_slot = c->GetInv().PutItem(slot, *replacement);
							bool saved = placed_slot == slot;
							if (saved && cursor_slot) {
								auto cursor_begin = c->GetInv().cursor_cbegin(), cursor_end = c->GetInv().cursor_cend();
								saved = database.SaveCursor(c->CharacterID(), cursor_begin, cursor_end);
							}
							else if (saved) saved = database.SaveInventory(c->CharacterID(), c->GetInv().GetItem(slot), slot);
							c->UpdateAchievementForOwnItem(item_id);
							const bool failed = database.TransactionStrictFailed();
							bool committed = false;
							if (saved && !failed) committed = database.TransactionCommitStrict().Success();
							else database.TransactionRollbackStrict();
							c->EndAchievementInventoryTransaction(committed);
							if (committed) {
								c->CalcBonuses();
								if (cursor_slot) c->SendCursorBuffer();
								else c->SendItemPacket(slot, c->GetInv().GetItem(slot), ItemPacketTrade);
								result_message = "Inventory item updated.";
							}
							else if (failed || (saved && !committed)) {
								LogError("Disconnecting [{}] after an unresolved operator inventory item edit", c->GetCleanName());
								c->Disconnect();
								ok = false;
								result_outcome_unknown = true;
								result_message = "Inventory item edit outcome unknown; inspect before retrying.";
							}
							else {
								if (restore) c->GetInv().PutItem(slot, *restore);
								else c->GetInv().DeleteItem(slot);
								ok = false;
								result_message = "Inventory item edit was refused; inspect before retrying.";
							}
						}
					}
				}
			}
			else if (action == "set_coin") {
				auto& profile = c->GetPP();
				struct CurrencySnapshot {
					int32 copper, silver, gold, platinum;
					int32 copper_bank, silver_bank, gold_bank, platinum_bank;
					int32 copper_cursor, silver_cursor, gold_cursor, platinum_cursor;
				};
				const CurrencySnapshot before{profile.copper, profile.silver, profile.gold, profile.platinum,
					profile.copper_bank, profile.silver_bank, profile.gold_bank, profile.platinum_bank,
					profile.copper_cursor, profile.silver_cursor, profile.gold_cursor, profile.platinum_cursor};
				auto restore = [&profile, &before]() {
					profile.copper = before.copper; profile.silver = before.silver; profile.gold = before.gold; profile.platinum = before.platinum;
					profile.copper_bank = before.copper_bank; profile.silver_bank = before.silver_bank;
					profile.gold_bank = before.gold_bank; profile.platinum_bank = before.platinum_bank;
					profile.copper_cursor = before.copper_cursor; profile.silver_cursor = before.silver_cursor;
					profile.gold_cursor = before.gold_cursor; profile.platinum_cursor = before.platinum_cursor;
				};
				if (!database.TransactionBeginStrict().Success()) {
					ok = false;
					result_message = "Player coin transaction could not start; refresh before retrying.";
				}
				else {
					profile.platinum = coin_platinum;
					profile.gold = coin_gold;
					profile.silver = coin_silver;
					profile.copper = coin_copper;
					const bool saved = c->SaveCurrency();
					const bool failed = database.TransactionStrictFailed();
					bool committed = false;
					if (saved && !failed) committed = database.TransactionCommitStrict().Success();
					else database.TransactionRollbackStrict();
					if (committed) {
						c->SendMoneyUpdate();
						result_message = "Player coin updated.";
					}
					else if (failed || (saved && !committed)) {
						LogError("Disconnecting [{}] after an unresolved operator coin update", c->GetCleanName());
						c->Disconnect();
						ok = false;
						result_outcome_unknown = true;
						result_message = "Player coin update outcome unknown; inspect before retrying.";
					}
					else {
						restore();
						c->SendMoneyUpdate();
						ok = false;
						result_message = "Player coin was not changed; refresh before retrying.";
					}
				}
			}
			else if (action == "ban") {
					auto ban_result = database.QueryDatabase(fmt::format(
						"UPDATE account a SET status=-2, ban_reason='hs-control moderation: {}' "
					"WHERE a.id={} AND a.status=0 AND NOT EXISTS "
						"(SELECT 1 FROM hs_admin_accounts h WHERE h.game_account_id=a.id)",
						Strings::Escape(message), c->AccountID()));
				if (!ban_result.Success() || ban_result.RowsAffected() != 1) {
					ok = false;
					result_message = "Account changed or is protected.";
				} else {
					ServerPacket flag_update(ServerOP_FlagUpdate, sizeof(ServerFlagUpdate_Struct));
					auto* update = reinterpret_cast<ServerFlagUpdate_Struct*>(flag_update.pBuffer);
					update->account_id = c->AccountID();
					update->admin = -2;
					worldserver.SendPacket(&flag_update);
					c->WorldKick();
				}
			}
			else c->Message(Chat::Yellow, "[GM] %s", message.c_str());
			const auto outcome = unit.Close();
			if (outcome.started && outcome.failed) {
				// the writes were rolled back: what this zone holds in memory no longer matches, so drop the client
				ok = false;
				result_message = "The change could not be saved; the player was disconnected.";
				c->Disconnect();
			}
		}
		if (epoch_valid && !replayed) {
			SendCluster({{"op", "player.result"}, {"world_epoch", world_epoch}, {"serial", serial},
				{"ok", ok}, {"outcome_unknown", result_outcome_unknown}, {"message", result_message}});
		}
		return;
	}
	if (op == cl::op::kWorldHello) {
		cl::WorldHello hello;
		if (!cl::ParseHello(body, hello, error)) {
			LogWarning("HsCluster: world.hello dropped: {}", error);
			return;
		}
		const auto verdict = cl::ProcessEpochRecord().Offer(hello.world_epoch);
		if (!verdict.accept) {
			LogError(
				"HsCluster: world [{}] build [{}] refused: {}; closing the link, trying again in [{}] s",
				hello.holder_id, hello.build, verdict.reason, hs::peer::kRefusedRetryMs / 1000
			);
			m_world_refused = true;
			m_connection->Close(hs::peer::kRefusedRetryMs);
			return;
		}
		const auto previous = m_zone_server_id;
		m_zone_server_id    = hello.zone_server_id;
		if (is_zone_loaded && m_zone_server_id) {
			zone->SetZoneServerId(m_zone_server_id);
		}
		LogInfo(
			"HsCluster: world.hello from [{}] world_epoch [{}]{} build [{}] zone server id [{}]{}",
			hello.holder_id, hello.world_epoch, verdict.raised ? " (new)" : "", hello.build, m_zone_server_id,
			previous && previous != m_zone_server_id ? fmt::format(" (was [{}])", previous) : std::string()
		);
		if (m_hold.Holding()) {
			m_flush_hold = true; // sent from Process, after the who list
		}
		m_hello_epoch = hello.world_epoch;
		m_recent_player_actions.Clear();
		m_resync_sent = false;
		m_world_takes_resume_metrics = hello.resume_metrics; // C5-8: a world before C5-8 does not take them
		m_world_takes_logs_reload_receipts = hello.logs_reload_receipts; // a world before D5-8 does not take Logs receipts
		m_resume_metrics_sent        = false; // C5-8: a new world keeps no report; send the counters again
		m_resume_metrics_next_ms     = 0;
		m_resume_metrics_ruleset_id  = -1;
		if (is_zone_loaded) {
			SendResync(hello.world_epoch, previous);
		}
		hs::reload_gen_z::OnWorldHello(); // D5-8: reloads world sent while this link was down
		return;
	}

	if (op == cl::op::kResyncDone) {
		cl::ResyncDone done;
		if (!cl::ParseResyncDone(body, done, error)) {
			LogWarning("HsCluster: world.resync_done dropped: {}", error);
			return;
		}
		if (done.zone_server_id) {
			m_zone_server_id = done.zone_server_id;
			if (is_zone_loaded) {
				zone->SetZoneServerId(m_zone_server_id);
			}
		}
		LogInfo(
			"HsCluster: world.resync_done (world_epoch [{}], zone server id [{}], clock {})", done.world_epoch,
			done.zone_server_id, done.clock_adopted ? "adopted from the zones" : "unchanged"
		);
		RefreshAfterResync();
		return;
	}

	if (op == cl::op::kWorldHandover) {
		const auto hold_ms = cl::HandoverHoldMs(body);
		m_hold.Begin(ClusterNowMs(), hold_ms);
		LogInfo(
			"HsCluster: world.handover from [{}] world_epoch [{}]: holding world-bound messages for up to [{}] ms",
			body.value("holder_id", std::string("?")), body.value("world_epoch", uint64_t{0}), hold_ms
		);
		return;
	}

	if (op == hs::zone_routing::op::kZoneOwner) {
		namespace zr = hs::zone_routing;
		zr::OwnerReply reply;
		if (!zr::ParseOwnerReply(body, reply, error)) {
			LogWarning("ZoneRouting: world's zone.owner answer dropped: {}", error);
			return;
		}
		m_routing_status = fmt::format(
			"{} (request {}): {} owner [{}] epoch [{}]{}", reply.accepted ? "accepted" : "not the owner",
			envelope.request_id, zr::StateName(reply.state), reply.owner, reply.epoch,
			reply.reason.empty() ? std::string() : ": " + reply.reason
		);
		LogInfo("ZoneRouting: world answered zone.owner: {}", m_routing_status);
		hs::zone_move_z::OnOwnerAnswer(envelope.request_id, reply.accepted);
		return;
	}

	if (op == hs::zone_routing::op::kOwnerChanged) {
		namespace zr = hs::zone_routing;
		zr::Change change;
		if (!zr::ParseOwnerChanged(body, change, error)) {
			LogWarning("ZoneRouting: zone.owner_changed dropped: {}", error);
			return;
		}
		const bool mine = change.owner != 0 && change.owner == m_zone_server_id;
		m_routing_status = fmt::format(
			"owner changed: zone [{}] instance [{}] owner [{}] -> [{}] epoch [{}]: this zone server [{}] {}: {}",
			change.key.zone_id, change.key.instance_id, change.previous, change.owner, change.epoch, m_zone_server_id,
			mine ? "is the owner" : "is not the owner", change.reason
		);
		LogInfo("ZoneRouting: {}", m_routing_status);
		hs::zone_move_z::OnOwnerChanged(mine);
		return;
	}

	if (op == hs::warm::op::kClientIntent) {
		hs::warm::ClientIntents c;
		if (!hs::warm::ParseIntents(body, c, error)) {
			LogWarning("Leases: client.intent dropped: {}", error);
			return;
		}
		LogInfo("Leases: [{}] intents for character [{}] session [{:016x}] kept for its zone-in", c.intents.size(),
			c.character_id, c.session_id);
		m_intents.Put(c, ClusterNowMs());
		return;
	}

	LogWarning("HsCluster: op [{}] from world is not one this zone takes", op);
}

std::optional<hs::warm::ClientIntents> WorldServer::TakeIntents(uint32 character_id, uint64_t session_id)
{
	return m_intents.Take(character_id, session_id);
}

bool WorldServer::SendZoneOwner(uint64_t epoch, hs::zone_routing::Role role)
{
	namespace zr = hs::zone_routing;
	if (!is_zone_loaded || !zone) {
		return false;
	}
	zr::ZoneOwner z;
	z.zone_id     = zone->GetZoneID();
	z.instance_id = zone->GetInstanceID();
	z.epoch       = epoch;
	z.role        = role;
	hs::cluster::Envelope envelope;
	envelope.request_id = ++m_owner_request;
	envelope.json       = hs::control::protocol::Dump(zr::ZoneOwnerJson(z));
	std::string bytes, error;
	if (!hs::cluster::Encode(envelope, bytes, &error)) {
		LogError("ZoneRouting: zone.owner not sent: {}", error);
		return false;
	}
	ServerPacket pack(ServerOP_HsCluster, static_cast<uint32>(bytes.size()));
	memcpy(pack.pBuffer, bytes.data(), bytes.size());
	SendNow(&pack);
	LogInfo(
		"ZoneRouting: zone.owner sent (request {}): zone [{}] instance [{}] epoch [{}] as [{}]", envelope.request_id,
		z.zone_id, z.instance_id, epoch, zr::RoleName(role)
	);
	return true;
}

void WorldServer::SendResync(uint64_t world_epoch, uint32 previous_id)
{
	namespace cl = hs::cluster;
	cl::ZoneResync r;
	r.zone_id        = zone->GetZoneID();
	r.instance_id    = zone->GetInstanceID();
	const auto holder = ZoneLeases::Holder();
	r.holder_id      = holder.holder_id;
	r.holder_epoch   = holder.epoch;
	r.world_epoch    = world_epoch;
	r.zone_server_id = previous_id;
	r.group_id_next  = cur_groupid;
	r.group_id_last  = last_groupid;
	// a localized time (Zone::SetTime without updating world) is this zone's own, not world's: no vote with it
	if (zone->HasCurrentTime() && !zone->is_zone_time_localized) {
		const auto start = zone->zone_time.getStartEQTime();
		cl::EqClock c;
		c.hour     = start.hour;
		c.minute   = start.minute;
		c.day      = start.day;
		c.month    = start.month;
		c.year     = start.year;
		c.realtime = static_cast<int64_t>(zone->zone_time.getStartRealTime());
		r.eq_clock = c;
	}
	for (const auto &[id, c] : entity_list.GetClientList()) {
		if (!c || r.players.size() >= cl::kMaxResyncPlayers) {
			continue;
		}
		cl::ResyncPlayer p;
		p.char_id    = c->CharacterID();
		p.account_id = c->AccountID();
		p.lsid       = c->LSAccountID();
		p.group_id   = c->GetGroup() ? c->GetGroup()->GetID() : 0;
		p.raid_id    = c->GetRaid() ? c->GetRaid()->GetID() : 0;
		p.guild_id   = c->GuildID() == GUILD_NONE ? 0 : c->GuildID();
		p.trader     = c->IsTrader();
		p.buyer      = c->IsBuyer();
		p.lfp        = c->IsLFP();
		p.afk        = c->GetAFK();
		if (p.char_id) {
			r.players.push_back(p);
		}
	}
	for (auto *g : entity_list.GetGroupList()) {
		if (!g || !g->GetID() || r.groups.size() >= cl::kMaxResyncParties) {
			continue;
		}
		cl::ResyncParty party;
		party.id          = g->GetID();
		party.leader_name = g->GetLeaderName();
		if (auto *l = g->GetLeader(); l && l->IsClient()) {
			party.leader_char_id = l->CastToClient()->CharacterID();
		}
		for (auto *m : g->members) {
			if (m && m->IsClient() && party.members.size() < cl::kMaxGroupMembers) {
				party.members.push_back(m->CastToClient()->CharacterID());
			}
		}
		r.groups.push_back(std::move(party));
	}
	for (auto *raid : entity_list.GetRaidList()) {
		if (!raid || !raid->GetID() || r.raids.size() >= cl::kMaxResyncParties) {
			continue;
		}
		cl::ResyncParty party;
		party.id          = raid->GetID();
		party.leader_name = raid->GetLeaderName();
		if (auto *l = raid->GetLeader()) {
			party.leader_char_id = l->CharacterID();
		}
		for (const auto &m : raid->members) {
			if (m.member && !m.is_bot && party.members.size() < cl::kMaxRaidMembers) {
				party.members.push_back(m.member->CharacterID());
			}
		}
		r.raids.push_back(std::move(party));
	}
	r.takes.push_back(hs::warm::op::kClientIntent); // W5-4b: world sends this zone the login's intents
	r.takes.push_back(cl::op::kPlayerActionEpoch); // player.action carries epoch/deadline and this zone enforces both
	r.takes.push_back(cl::op::kPlayerInspect); // bounded player.inspect response is read on the owning zone thread
	SendCluster(cl::ResyncJson(r));
	m_resync_sent = true;
	LogInfo(
		"HsCluster: zone.resync sent: [{}] players [{}] groups [{}] raids{}", r.players.size(), r.groups.size(),
		r.raids.size(), r.eq_clock ? "" : ", no clock yet"
	);
}

void WorldServer::OnZoneBooted()
{
	// a zone loaded after this connection's hello: world counts this zone server among those it waits for, so it
	// hears from it now rather than at the end of its wait (at once if the wait is over; there is nothing to resync)
	if (m_hello_epoch && !m_resync_sent && is_zone_loaded && zone && !m_world_refused) {
		SendResync(*m_hello_epoch, m_zone_server_id);
	}
}

void WorldServer::ReapplyGroupRoles(Group *g, const std::string &tank, const std::string &assist, const std::string &puller)
{
	if (!tank.empty()) {
		g->SetMainTank(tank.c_str());
	}
	if (!assist.empty()) {
		g->SetMainAssist(assist.c_str());
	}
	if (!puller.empty()) {
		g->SetPuller(puller.c_str());
	}
}

// world-ha.md 4.4 step 6: groups and raids with members outside this zone are read again from the DB (members may
// have left or joined elsewhere while world was away), and the LFP entries are sent again (world's list was lost). A
// group or raid with no rows (a cold world boot cleared them; W5-4b's warm boot keeps them) is left as it is in memory.
void WorldServer::RefreshAfterResync()
{
	if (!is_zone_loaded) {
		return;
	}
	size_t groups = 0, raids = 0, kept = 0, lfp = 0;
	for (auto *g : entity_list.GetGroupList()) {
		if (!g || !g->GetID()) {
			continue;
		}
		bool outside = false;
		for (int i = 0; i < MAX_GROUP_MEMBERS; ++i) {
			outside = outside || (g->membername[i][0] != '\0' && !g->members[i]);
		}
		if (!outside) {
			continue;
		}
		if (GroupIdRepository::Count(database, fmt::format("`group_id` = {}", g->GetID())) <= 0) {
			++kept;
			continue;
		}
		// LearnMembers clears every member's role bits; the names stay, so the roles are set again from them (as
		// Client::CompleteConnect does after its LearnMembers)
		const std::string tank = g->GetMainTankName(), assist = g->GetMainAssistName(), puller = g->GetPullerName();
		g->LearnMembers();
		ReapplyGroupRoles(g, tank, assist, puller);
		++groups;
	}
	for (auto *raid : entity_list.GetRaidList()) {
		if (!raid || !raid->GetID()) {
			continue;
		}
		bool outside = false;
		for (const auto &m : raid->members) {
			outside = outside || (m.member_name[0] != '\0' && !m.member);
		}
		if (!outside) {
			continue;
		}
		if (RaidMembersRepository::Count(database, fmt::format("`raidid` = {}", raid->GetID())) <= 0) {
			++kept;
			continue;
		}
		raid->LearnMembers();
		raid->VerifyRaid();
		raid->GetRaidDetails();
		++raids;
	}
	for (const auto &[id, c] : entity_list.GetClientList()) {
		if (c && c->IsLFP()) {
			c->UpdateLFP();
			++lfp;
		}
	}
	LogInfo(
		"HsCluster: after the resync [{}] groups and [{}] raids with members elsewhere read again, [{}] without DB rows "
		"kept as they are, [{}] LFP entries sent again",
		groups, raids, kept, lfp
	);
}
