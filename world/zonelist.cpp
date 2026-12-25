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
#include "zonelist.h"

#include <algorithm>

#include "common/content/world_content_service.h"
#include "common/event_sub.h"
#include "common/events/player_event_logs.h"
#include "common/hs_counters.h"
#include "common/hs_reload_generation.h"
#include "common/hs_zone_owner.h"
#include "common/json/json.h"
#include "common/misc_functions.h"
#include "common/patches/patches.h"
#include "common/random.h"
#include "common/repositories/buyer_repository.h"
#include "common/repositories/trader_repository.h"
#include "common/servertalk.h"
#include "common/skill_caps.h"
#include "common/strings.h"
#include "common/zone_store.h"
#include "world/clientlist.h"
#include "world/dynamic_zone_manager.h"
#include "world/queryserv.h"
#include "world/shared_task_manager.h"
#include "world/ucs.h"
#include "world/web_interface.h"
#include "world/world_boot.h"
#include "world/world_cluster.h"
#include "world/world_config.h"
#include "world/worlddb.h"
#include "world/zoneserver.h"
#include "world/zone_host_link.h"

extern uint32 numzones;
volatile bool UCSServerAvailable_ = false;
void CatchSignal(int sig_num);

ZSList::ZSList()
{
	NextID = 1;
	memset(pLockedZones, 0, sizeof(pLockedZones));

	m_tick = std::make_unique<EQ::Timer>(5000, true, std::bind(&ZSList::OnTick, this, std::placeholders::_1));
}

ZSList::~ZSList() {
}

void ZSList::ShowUpTime(WorldTCPConnection* con, const char* adminname) {
	uint32 ms = Timer::GetCurrentTime();
	std::string time_string = Strings::MillisecondsToTime(ms);
	con->SendEmoteMessage(
		adminname,
		0,
		AccountStatus::Player,
		Chat::White,
		fmt::format(
			"Worldserver Uptime | {}",
			time_string
		).c_str()
	);
}

void ZSList::Add(ZoneServer* zoneserver) {
	zone_server_list.emplace_back(std::unique_ptr<ZoneServer>(zoneserver));
	// hailstorm (W5-3, world-ha.md 3.6): world.hello is the first message on every zone connection
	WorldCluster::SendHello(zoneserver);
	zoneserver->SendGroupIDs();
}

void ZSList::Remove(const std::string &uuid)
{
	auto iter = zone_server_list.begin();
	while (iter != zone_server_list.end()) {
		if ((*iter)->GetUUID().compare(uuid) == 0) {
			auto port = (*iter)->GetCPort();
			WorldCluster::ZoneGone((*iter)->GetID());
			if (!WorldCluster::HandoverBegan()) { // W5-3: after a handover the new leader owns the bazaar rows
				(*iter)->CheckToClearTraderAndBuyerTables();
			}

			const auto id = (*iter)->GetID();
			zone_server_list.erase(iter);
			// hailstorm (S5-14): after the erase, so a zone.owner_changed is not sent to the server that left
			for (const auto& change : m_routing.Unregister(id)) {
				OwnerChanged(change);
			}

			if (port != 0 && std::find(m_ports_free.begin(), m_ports_free.end(), port) == m_ports_free.end()) {
				m_ports_free.push_back(port);
			}
			return;
		}
		iter++;
	}
}

void ZSList::KillAll() {
	auto iterator = zone_server_list.begin();
	while (iterator != zone_server_list.end()) {
		(*iterator)->Disconnect();
		iterator = zone_server_list.erase(iterator);
	}
	m_routing = hs::zone_routing::Registry{}; // hailstorm (S5-14)
}

void ZSList::Process() {

	if (shutdowntimer && shutdowntimer->Check()) {
		LogInfo("Shutdown timer has expired. Telling all zones to shut down and exiting. (fake sigint)");
		auto pack2 = new ServerPacket;
		pack2->opcode = ServerOP_ShutdownAll;
		pack2->size = 0;
		SendPacket(pack2);
		safe_delete(pack2);
		Process();
		CatchSignal(2);
	}

	if (reminder && reminder->Check() && shutdowntimer) {
		SendEmoteMessage(
			0,
			0,
			AccountStatus::Player,
			Chat::System,
			fmt::format(
				"[SYSTEM] World will be shutting down in {} minutes.",
				((shutdowntimer->GetRemainingTime() / 1000) / 60)
			).c_str()
		);
	}

	WorldZoneHosts::Process(); // hailstorm (H5-5c): boots in progress on zone hosts kept 30 s

	if (!m_queued_reloads.empty()) {
		m_queued_reloads_mutex.lock();
		for (auto &type : m_queued_reloads) {
			LogInfo("Sending reload of type [{}] to zones", ServerReload::GetName(type));
			SendServerReload(type, nullptr);
		}
		m_queued_reloads.clear();
		m_queued_reloads_mutex.unlock();
	}
}

bool ZSList::SendPacket(ServerPacket* pack) {
	auto iterator = zone_server_list.begin();
	while (iterator != zone_server_list.end()) {
		(*iterator)->SendPacket(pack);
		iterator++;
	}
	return true;
}

bool ZSList::SendPacket(uint32 ZoneID, ServerPacket* pack) {
	// hailstorm (S5-14): the owner of the zone's base instance, else (as before) the first routable server of the zone
	ZoneServer* zs = Route(ZoneID, 0);
	if (!zs) {
		for (auto& z : zone_server_list) {
			if (z->GetZoneID() == ZoneID && m_routing.IsRoutable(z->GetID())) {
				zs = z.get();
				break;
			}
		}
	}
	if (!zs) {
		return false;
	}
	zs->SendPacket(pack);
	return true;
}

bool ZSList::SendPacket(uint32 ZoneID, uint16 instanceID, ServerPacket* pack) {
	// hailstorm (S5-14): to the owner
	ZoneServer* zs = instanceID != 0 ? FindByInstanceID(instanceID) : FindByZoneID(ZoneID);
	if (!zs) {
		return false;
	}
	zs->SendPacket(pack);
	return true;
}

bool ZSList::SendPacketToOwners(ServerPacket* pack)
{
	for (auto& z : zone_server_list) {
		if (m_routing.IsRoutable(z->GetID())) {
			z->SendPacket(pack);
		}
	}
	return true;
}

ZoneServer* ZSList::FindByName(const char* zonename) {
	// hailstorm (S5-14): a routable server first (the owner, or one not registered yet), then any
	ZoneServer* any = nullptr;
	for (auto& z : zone_server_list) {
		if (strcasecmp(z->GetZoneName(), zonename) == 0) {
			if (m_routing.IsRoutable(z->GetID())) {
				return z.get();
			}
			if (!any) {
				any = z.get();
			}
		}
	}
	return any;
}

ZoneServer* ZSList::FindByID(uint32 ZoneID) {
	auto iterator = zone_server_list.begin();
	while (iterator != zone_server_list.end()) {
		if ((*iterator)->GetID() == ZoneID) {
			ZoneServer* tmp = (*iterator).get();
			return tmp;
		}
		iterator++;
	}
	return 0;
}

ZoneServer* ZSList::FindByZoneID(uint32 ZoneID) {
	return Route(ZoneID, 0); // hailstorm (S5-14)
}

ZoneServer* ZSList::Route(uint32 zone_id, uint32 instance_id)
{
	if (const auto owner = m_routing.Owner({zone_id, instance_id})) {
		if (auto zs = FindByID(owner)) {
			return zs;
		}
	}
	// no owner: a zone server booting the zone (TriggerBootup set its ids; it registers at its SetZone)
	for (auto& z : zone_server_list) {
		if (z->GetZoneID() == zone_id && z->GetInstanceID() == instance_id && !m_routing.Find(z->GetID())) {
			return z.get();
		}
	}
	return nullptr;
}

hs::zone_routing::Outcome ZSList::RegisterZone(ZoneServer* zs)
{
	namespace zr = hs::zone_routing;
	auto claim = zs->CurrentClaim();
	// S5-13: the zone's epoch in hs_zone_owner, once per zone in world's life, before its first registration: after a
	// world restart an older owner that registers first is stale, not the owner
	if (const zr::Key key{claim.zone_id, claim.instance_id}; claim.zone_id && !m_routing.Seeded(key)) {
		uint64      epoch = 0;
		auto        r     = database.QueryDatabase(hs::zone_owner::ReadSql(key.zone_id, key.instance_id));
		if (!r.Success()) {
			// not seeded: the next registration of the zone reads it again (a seed is once per zone in world's life,
			// so a seed of 0 after one failed read would lose 16.10's point for good)
			LogWarning(
				"ZoneRouting: zone [{}] ({}) instance [{}]: hs_zone_owner could not be read ({}); routed by the claims "
				"alone until a later registration reads it", ZoneName(key.zone_id, true), key.zone_id, key.instance_id,
				r.ErrorMessage()
			);
		}
		else {
			if (r.RowCount() > 0) {
				auto row = r.begin();
				epoch    = row[0] ? Strings::ToUnsignedBigInt(row[0]) : 0;
			}
			if (epoch) {
				LogInfo(
					"ZoneRouting: zone [{}] ({}) instance [{}] is at epoch [{}] in hs_zone_owner: older claims are stale",
					ZoneName(key.zone_id, true), key.zone_id, key.instance_id, epoch
				);
			}
			for (const auto& change : m_routing.SeedHighest(key, epoch)) {
				OwnerChanged(change);
			}
		}
	}
	// 16.10 (S5-13): with the fence on (Hailstorm:UnitMode 2 or more) a zone that holds no epoch never becomes the
	// owner by adopting the zone's epoch (such a zone does not boot at 2 or more; this covers a rule mismatch). Below
	// 2 an unclaimed registration (a zone whose take failed) still adopts it, as before S5-13: no fence is on there.
	const bool adopt = RuleI(Hailstorm, UnitMode) < 2;
	if (!claim.claimed && claim.zone_id && !adopt) {
		LogWarning(
			"ZoneRouting: zone server [{}] registered for zone [{}] ({}) instance [{}] with no epoch claim: it does not "
			"adopt the zone's epoch (Hailstorm:UnitMode 2 or more)", zs->GetID(), ZoneName(claim.zone_id, true),
			claim.zone_id, claim.instance_id
		);
	}
	auto out   = claim.claimed ?
		m_routing.Register(zs->GetID(), {claim.zone_id, claim.instance_id}, claim.epoch, claim.role) :
		m_routing.RegisterUnclaimed(zs->GetID(), {claim.zone_id, claim.instance_id}, adopt);
	if (const auto r = m_routing.Find(zs->GetID())) {
		claim.epoch = r->epoch; // an unclaimed registration's epoch is the registry's choice
		claim.role  = r->role;
	}
	if (out.state == zr::State::Owner) {
		LogInfo(
			"ZoneRouting: zone server [{}] owns zone [{}] ({}) instance [{}] at epoch [{}]", zs->GetID(),
			ZoneName(claim.zone_id, true), claim.zone_id, claim.instance_id, claim.epoch
		);
	} else {
		LogInfo(
			"ZoneRouting: zone server [{}] registered for zone [{}] ({}) instance [{}] as [{}] at epoch [{}], not routed "
			"to: {}", zs->GetID(), ZoneName(claim.zone_id, true), claim.zone_id, claim.instance_id,
			zr::StateName(out.state), claim.epoch, out.reason
		);
	}
	for (const auto& change : out.changes) {
		OwnerChanged(change);
	}
	return out;
}

void ZSList::UnregisterZone(ZoneServer* zs)
{
	if (!m_routing.Find(zs->GetID())) {
		return;
	}
	LogInfo("ZoneRouting: zone server [{}] runs no zone now", zs->GetID());
	for (const auto& change : m_routing.Unregister(zs->GetID())) {
		OwnerChanged(change);
	}
}

void ZSList::OwnerChanged(const hs::zone_routing::Change& change)
{
	namespace zr = hs::zone_routing;
	LogInfo(
		"ZoneRouting: owner changed: zone [{}] ({}) instance [{}] owner [{}] -> [{}] epoch [{}]: {}",
		ZoneName(change.key.zone_id, true), change.key.zone_id, change.key.instance_id, change.previous, change.owner,
		change.epoch, change.reason
	);
	if (!change.owner) {
		LogWarning(
			"ZoneRouting: zone [{}] instance [{}] has no owner now: zone-ins boot it again, messages for it are not routed",
			change.key.zone_id, change.key.instance_id
		);
	}
	// every zone server registered for the zone, and the previous owner if it is still here (it may run another zone)
	const auto body = zr::OwnerChangedJson(change);
	bool       sent_previous = false;
	for (const auto& r : m_routing.ForKey(change.key)) {
		if (auto z = FindByID(r.server_id)) {
			WorldCluster::SendBody(z, body);
			sent_previous = sent_previous || r.server_id == change.previous;
		}
	}
	if (change.previous && !sent_previous) {
		if (auto z = FindByID(change.previous)) {
			WorldCluster::SendBody(z, body);
		}
	}
}

ZoneServer* ZSList::RouteFrom(ZoneServer* zs)
{
	if (!zs) {
		return zs;
	}
	const auto id = m_routing.RouteFrom(zs->GetID());
	if (id == zs->GetID()) {
		return zs;
	}
	auto owner = FindByID(id);
	return owner ? owner : zs;
}

bool ZSList::IsRoutable(const ZoneServer* zs) const
{
	return zs && m_routing.IsRoutable(zs->GetID());
}

ZoneServer* ZSList::FindByPort(uint16 port) {
	auto iterator = zone_server_list.begin();
	while (iterator != zone_server_list.end()) {
		if ((*iterator)->GetCPort() == port) {
			ZoneServer* tmp = (*iterator).get();
			return tmp;
		}
		iterator++;
	}
	return 0;
}

ZoneServer* ZSList::FindByInstanceID(uint32 InstanceID)
{
	// hailstorm (S5-14): the instance's owner, else a server booting it (not registered yet); instance 0 as before,
	// among the routable servers
	if (const auto owner = m_routing.OwnerOfInstance(InstanceID)) {
		if (auto zs = FindByID(owner)) {
			return zs;
		}
	}
	for (auto& z : zone_server_list) {
		if (z->GetInstanceID() == InstanceID &&
			(InstanceID == 0 ? m_routing.IsRoutable(z->GetID()) : !m_routing.Find(z->GetID()))) {
			return z.get();
		}
	}
	return nullptr;
}

bool ZSList::SetLockedZone(uint16 iZoneID, bool iLock) {
	for (auto &zone : pLockedZones) {
		if (iLock) {
			if (zone == 0) {
				zone = iZoneID;
				return true;
			}
		}
		else {
			if (zone == iZoneID) {
				zone = 0;
				return true;
			}
		}
	}
	return false;
}

void ZSList::Init()
{
	const WorldConfig* Config = WorldConfig::get();
	for (uint16 i = Config->ZonePortLow; i <= Config->ZonePortHigh; ++i) {
		m_ports_free.push_back(i);
	}
}

bool ZSList::IsZoneLocked(uint16 iZoneID) {
	for (auto &zone : pLockedZones) {
		if (zone == iZoneID)
			return true;
	}
	return false;
}

void ZSList::ListLockedZones(const char* to, WorldTCPConnection* connection) {
	int zone_count = 0;
	for (const auto& zone_id : pLockedZones) {
		if (zone_id) {
			int zone_number = (zone_count + 1);
			connection->SendEmoteMessageRaw(
				to,
				0,
				AccountStatus::Player,
				Chat::White,
				fmt::format(
					"Zone {} | Name: {} ({}) ID: {}",
					zone_number,
					ZoneLongName(zone_id),
					ZoneName(zone_id),
					zone_id
				).c_str()
			);
			zone_count++;
		}
	}

	std::string zone_message = (
		zone_count ?
		fmt::format("{} Zones are locked.", zone_count) :
		"There are no zones locked."
	);
	connection->SendEmoteMessage(
		to,
		0,
		AccountStatus::Player,
		Chat::White,
		zone_message.c_str()
	);
}

void ZSList::SendZoneStatus(const char* to, int16 admin, WorldTCPConnection* connection) {
	char locked[4];
	if (WorldConfig::get()->Locked == true) {
		strcpy(locked, "Yes");
	}
	else {
		strcpy(locked, "No");
	}

	auto out = fmt::memory_buffer();

	if (connection->IsConsole()) {
		fmt::format_to(std::back_inserter(out), "World Locked: {}\r\n", locked);
	}
	else {
		fmt::format_to(std::back_inserter(out), "World Locked: {}^", locked);
	}
	if (connection->IsConsole()) {
		fmt::format_to(std::back_inserter(out), "Zoneservers online:\r\n");
	}
	else {
		fmt::format_to(std::back_inserter(out), "Zoneservers online:^");
	}

	int v = 0, w = 0, x = 0, y = 0, z = 0;
	char is_static_string[2] = { 0, 0 }, zone_data_string[64];
	memset(zone_data_string, 0, sizeof(zone_data_string));

	ZoneServer* zone_server_data = 0;

	auto iterator = zone_server_list.begin();
	while (iterator != zone_server_list.end()) {
		zone_server_data = (*iterator).get();
		auto addr = zone_server_data->GetIP();

		if (zone_server_data->IsStaticZone()) {
			z++;
		}
		else if (zone_server_data->GetZoneID() != 0) {
			w++;
		}
		else if (zone_server_data->GetZoneID() == 0 && !zone_server_data->IsBootingUp()) {
			v++;
		}

		if (zone_server_data->IsStaticZone())
			is_static_string[0] = 'S';
		else
			is_static_string[0] = 'D';

		if (admin >= AccountStatus::GMLeadAdmin) {
			if (zone_server_data->GetZoneID()) {
				// hailstorm (S5-14): the routing state when the zone has more than one registration or a real epoch
				std::string routing;
				if (const auto r = m_routing.Find(zone_server_data->GetID())) {
					if (r->epoch != 0 || m_routing.ForKey(r->key).size() > 1) {
						routing = fmt::format(" {}@{}", hs::zone_routing::StateName(r->state), r->epoch);
					}
				}
				snprintf(zone_data_string, sizeof(zone_data_string), "%s (%i)%s", zone_server_data->GetZoneName(), zone_server_data->GetZoneID(), routing.c_str());
			}
			else if (zone_server_data->IsBootingUp()) {
				strcpy(zone_data_string, "...");
			}
			else {
				zone_data_string[0] = 0;
			}

			fmt::format_to(std::back_inserter(out),
				"#{:<3} :: {} :: {}:{:<5} :: {:2} :: {}:{} :: {} :: ({})",
				zone_server_data->GetID(),
				is_static_string,
				addr.c_str(),
				zone_server_data->GetPort(),
				zone_server_data->NumPlayers(),
				zone_server_data->GetCAddress(),
				zone_server_data->GetCPort(),
				zone_data_string,
				zone_server_data->GetZoneOSProcessID()
				);

			if (out.size() >= 3584) {
				connection->SendEmoteMessageRaw(
					to,
					0,
					AccountStatus::Player,
					Chat::NPCQuestSay,
					out.data()
				);
				out.clear();
			}
			else {
				if (connection->IsConsole())
					fmt::format_to(std::back_inserter(out), "\r\n");
				else
					fmt::format_to(std::back_inserter(out), "^");
			}
			x++;
		}
		else if (zone_server_data->GetZoneID() != 0) {
			if (zone_server_data->GetZoneID())
				strcpy(zone_data_string, zone_server_data->GetZoneName());
			else
				zone_data_string[0] = 0;
			fmt::format_to(std::back_inserter(out), "  #{} {}  {}", zone_server_data->GetID(), is_static_string, zone_data_string);
			if (out.size() >= 3584) {
				connection->SendEmoteMessageRaw(
					to,
					0,
					AccountStatus::Player,
					Chat::NPCQuestSay,
					out.data()
				);
				out.clear();
			}
			else {
				if (connection->IsConsole()) {
					fmt::format_to(std::back_inserter(out), "\r\n");
				}
				else {
					fmt::format_to(std::back_inserter(out), "^");
				}
			}
			x++;
		}
		y++;
		iterator++;
	}

	if (connection->IsConsole()) {
		fmt::format_to(std::back_inserter(out), "{} servers listed. {} servers online.\r\n", x, y);
	}
	else {
		fmt::format_to(std::back_inserter(out), "{} servers listed. {} servers online.^", x, y);
	}

	fmt::format_to(std::back_inserter(out), "{} zones are static zones, {} zones are booted zones, {} zones available.", z, w, v);

	// hailstorm (H5-5c, zone-hosts.md 6.2): the zone hosts' free slots beside the idle processes
	const auto hosts = WorldZoneHosts::StatusLines();
	for (const auto& h : hosts) {
		fmt::format_to(std::back_inserter(out), "{}{}", connection->IsConsole() ? "\r\n" : "^", h);
	}
	if (!hosts.empty()) {
		fmt::format_to(std::back_inserter(out), "{}{} zone hosts.", connection->IsConsole() ? "\r\n" : "^", hosts.size());
	}

	connection->SendEmoteMessageRaw(
		to,
		0,
		AccountStatus::Player,
		Chat::NPCQuestSay,
		out.data()
	);
}

void ZSList::SendChannelMessage(const char* from, const char* to, uint8 chan_num, uint8 language, const char* message, ...) {
	if (!message)
		return;
	va_list argptr;
	char buffer[1024];

	va_start(argptr, message);
	vsnprintf(buffer, sizeof(buffer), message, argptr);
	va_end(argptr);

	SendChannelMessageRaw(from, to, chan_num, language, buffer);
}

void ZSList::SendChannelMessageRaw(const char* from, const char* to, uint8 chan_num, uint8 language, const char* message) {
	if (!message)
		return;
	auto pack = new ServerPacket;

	pack->opcode = ServerOP_ChannelMessage;
	pack->size = sizeof(ServerChannelMessage_Struct) + strlen(message) + 1;
	pack->pBuffer = new uchar[pack->size];
	memset(pack->pBuffer, 0, pack->size);
	ServerChannelMessage_Struct* scm = (ServerChannelMessage_Struct*)pack->pBuffer;
	if (from == 0) {
		strcpy(scm->from, "WServer");
		scm->noreply = true;
	}
	else if (from[0] == 0) {
		strcpy(scm->from, "WServer");
		scm->noreply = true;
	}
	else
		strcpy(scm->from, from);
	if (to != 0) {
		strcpy((char *)scm->to, to);
		strcpy((char *)scm->deliverto, to);
	}
	else {
		scm->to[0] = 0;
		scm->deliverto[0] = 0;
	}

	scm->language = language;
	scm->lang_skill = 100;
	scm->chan_num = chan_num;
	strcpy(&scm->message[0], message);

	SendPacketToOwners(pack); // hailstorm (S5-14)
	delete pack;
}


void ZSList::SendEmoteMessage(const char* to, uint32 to_guilddbid, int16 to_minstatus, uint32 type, const char* message, ...) {
	if (!message)
		return;
	va_list argptr;
	char buffer[1024];

	va_start(argptr, message);
	vsnprintf(buffer, sizeof(buffer), message, argptr);
	va_end(argptr);

	SendEmoteMessageRaw(to, to_guilddbid, to_minstatus, type, buffer);
}

void ZSList::SendEmoteMessageRaw(
	const char *to,
	uint32 to_guilddbid,
	int16 to_minstatus,
	uint32 type,
	const char *message
)
{
	if (!message) {
		return;
	}
	auto pack = new ServerPacket;

	pack->opcode  = ServerOP_EmoteMessage;
	pack->size    = sizeof(ServerEmoteMessage_Struct) + strlen(message) + 1;
	pack->pBuffer = new uchar[pack->size];
	memset(pack->pBuffer, 0, pack->size);
	ServerEmoteMessage_Struct *sem = (ServerEmoteMessage_Struct *) pack->pBuffer;

	if (to) {
		strcpy((char *) sem->to, to);
	}
	else {
		sem->to[0] = 0;
	}

	sem->guilddbid = to_guilddbid;
	sem->minstatus = to_minstatus;
	sem->type      = type;
	strcpy(&sem->message[0], message);
	char tempto[64] = {0};
	if (to) {
		strn0cpy(tempto, to, 64);
	}

	if (tempto[0] == 0) {
		if (to_guilddbid > 0) {
			SendPacketToZonesWithGuild(to_guilddbid, pack);
		}
		else if (to_minstatus > 0) {
			SendPacketToZonesWithGMs(pack);
		} else {
			SendPacketToOwners(pack); // hailstorm (S5-14)
		}
	}
	else {
		ZoneServer *zs = FindByName(to);
		if (zs) {
			zs->SendPacket(pack);
		}
		else if (to_guilddbid > 0) {
			SendPacketToZonesWithGuild(to_guilddbid, pack);
		}
		else if (to_minstatus > 0) {
			SendPacketToZonesWithGMs(pack);
		}
		else {
			SendPacketToOwners(pack); // hailstorm (S5-14)
		}
	}
	delete pack;
}

void ZSList::SendTimeSync() {
	auto pack = new ServerPacket(ServerOP_SyncWorldTime, sizeof(eqTimeOfDay));
	eqTimeOfDay* tod = (eqTimeOfDay*)pack->pBuffer;
	tod->start_eqtime = worldclock.getStartEQTime();
	tod->start_realtime = worldclock.getStartRealTime();
	SendPacket(pack);
	delete pack;
}

// hailstorm (W5-2, docs/server/world-ha.md 4.4 step 2): the ranges come from hs_counters in the player DB, not an
// in-memory counter that started at 1 in every world, so a restarted world never hands out a range again.
bool ZSList::NextGroupIDs(uint32 &start, uint32 &end) {
	hs::counters::DbStore store(database);
	const auto r = hs::counters::TakeGroupIdRange(store);
	start = r.start;
	end   = r.end;
	return r.Valid();
}

void ZSList::SOPZoneBootup(const char* adminname, const char* zonename, bool iMakeStatic) {
	const auto tell = [this, adminname](const std::string& text) {
		SendEmoteMessageRaw(adminname, 0, AccountStatus::Player, Chat::White, text.c_str());
	};
	const uint32 zoneid = ZoneID(zonename);
	if (!zoneid) {
		tell(fmt::format("Error: SOP_ZoneBootup: Zone '{}' not found in 'zone' table.", zonename));
		return;
	}
	if (ZoneServer* zs2 = FindByName(zonename)) {
		tell(fmt::format(
			"Error: SOP_ZoneBootup: Zone '{}' already being hosted by Zoneserver ID {}.", zonename, zs2->GetID()
		));
		return;
	}
	if (const auto host_boot = WorldZoneHosts::BootInProgress(zoneid, 0)) {
		tell(fmt::format("Error: SOP_ZoneBootup: Zone '{}' is already booting on a zone host (boot {:#x}).", zonename,
		                 host_boot));
		return;
	}
	if (!WorldZoneHosts::Boot(zoneid, 0, hs::hosts::StartReason::GmBoot, iMakeStatic, adminname ? adminname : "")) {
		tell(fmt::format("Error: SOP_ZoneBootup: no zone host could take '{}'.", zonename));
	}
}

uint16 ZSList::GetAvailableZonePort()
{
	if (m_ports_free.empty()) {
		return 0;
	}

	auto first = m_ports_free.front();
	m_ports_free.pop_front();
	return first;
}

void ZSList::ClaimZonePort(uint16 port)
{
	m_ports_free.erase(std::remove(m_ports_free.begin(), m_ports_free.end(), port), m_ports_free.end());
}

uint32 ZSList::TriggerBootup(uint32 iZoneID, uint32 iInstanceID) {
	// hailstorm (S5-14): the owner, or a server booting the zone, before requesting a new host boot
	if (auto running = iInstanceID > 0 ? FindByInstanceID(iInstanceID) : FindByZoneID(iZoneID)) {
		return running->GetID();
	}
	// Boot coalesces concurrent requests and refuses when no eligible host has a slot.
	return WorldZoneHosts::Boot(iZoneID, iInstanceID, hs::hosts::StartReason::Boot, false);
}

void ZSList::SendLSZones() {
	auto iterator = zone_server_list.begin();
	while (iterator != zone_server_list.end()) {
		ZoneServer* zs = (*iterator).get();
		zs->LSBootUpdate(zs->GetZoneID(), true);
		iterator++;
	}
}

int ZSList::GetZoneCount() {
	return(zone_server_list.size());
}

void ZSList::GetZoneIDList(std::vector<uint32> &zones) {
	auto iterator = zone_server_list.begin();
	while (iterator != zone_server_list.end()) {
		ZoneServer* zs = (*iterator).get();
		zones.push_back(zs->GetID());
		iterator++;
	}
}

void ZSList::UpdateUCSServerAvailable(bool ucss_available) {
	UCSServerAvailable_ = ucss_available;
	auto outapp = new ServerPacket(ServerOP_UCSServerStatusReply, sizeof(UCSServerStatus_Struct));
	auto ucsss = (UCSServerStatus_Struct*)outapp->pBuffer;
	ucsss->available = (ucss_available ? 1 : 0);
	ucsss->timestamp = Timer::GetCurrentTime();
	SendPacket(outapp);
	safe_delete(outapp);
}

void ZSList::WorldShutDown(uint32 time, uint32 interval)
{
	if (time > 0) {
		SendEmoteMessage(
			0,
			0,
			AccountStatus::Player,
			Chat::System,
			fmt::format(
				"[SYSTEM] World will be shutting down in {} minutes.",
				(time / 60)
			).c_str()
		);

		time *= 1000;
		interval *= 1000;
		if (interval < 5000) { interval = 5000; }

		shutdowntimer->SetTimer(time);
		reminder->SetTimer(interval - 1000);
		reminder->SetAtTrigger(interval);
		shutdowntimer->Start();
		reminder->Start();
	}
	else {
		SendEmoteMessage(
			0,
			0,
			AccountStatus::Player,
			Chat::Yellow,
			"[SYSTEM] World is shutting down."
		);
		auto pack = new ServerPacket;
		pack->opcode = ServerOP_ShutdownAll;
		pack->size = 0;
		SendPacket(pack);
		safe_delete(pack);
		Process();
		CatchSignal(2);
	}
}

void ZSList::DropClient(uint32 lsid, ZoneServer *ignore_zoneserver) {
	ServerPacket packet(ServerOP_DropClient, sizeof(ServerZoneDropClient_Struct));
	auto drop = (ServerZoneDropClient_Struct*)packet.pBuffer;
	drop->lsid = lsid;

	for (auto &zs : zone_server_list) {
		if (zs.get() != ignore_zoneserver) {
			zs->SendPacket(&packet);
		}
	}
}

void ZSList::OnTick(EQ::Timer *t)
{
	if (!EventSubscriptionWatcher::Get()->IsSubscribed("EQW::ZoneUpdate")) {
		return;
	}

	Json::Value out;
	out["event"] = "EQW::ZoneUpdate";
	out["data"] = Json::Value();

	for (auto &zone : zone_server_list)
	{
		Json::Value outzone;

		outzone["CAddress"] = zone->GetCAddress();
		outzone["CLocalAddress"] = zone->GetCLocalAddress();
		outzone["CompileTime"] = zone->GetCompileTime();
		outzone["CPort"] = zone->GetCPort();
		outzone["ID"] = zone->GetID();
		outzone["InstanceID"] = zone->GetInstanceID();
		outzone["IP"] = zone->GetIP();
		outzone["LaunchedName"] = zone->GetLaunchedName();
		outzone["LaunchName"] = zone->GetLaunchName();
		outzone["Port"] = zone->GetPort();
		outzone["PrevZoneID"] = zone->GetPrevZoneID();
		outzone["UUID"] = zone->GetUUID();
		outzone["ZoneID"] = zone->GetZoneID();
		outzone["ZoneLongName"] = zone->GetZoneLongName();
		outzone["ZoneName"] = zone->GetZoneName();
		outzone["ZoneOSProcessID"] = zone->GetZoneOSProcessID();
		outzone["NumPlayers"] = zone->NumPlayers();
		outzone["BootingUp"] = zone->IsBootingUp();
		outzone["StaticZone"] = zone->IsStaticZone();

		out["data"].append(outzone);
	}

	WebInterfaceList::Instance()->SendEvent(out);
}

const std::list<std::unique_ptr<ZoneServer>> &ZSList::getZoneServerList() const
{
	return zone_server_list;
}

bool ZSList::SendPacketToBootedZones(ServerPacket* pack)
{
	for (auto const& z : zone_server_list) {
		auto r = z.get();
		if (r && r->GetZoneID() > 0) {
			r->SendPacket(pack);
		}
	}

	return true;
}

bool ZSList::SendPacketToZonesWithGuild(uint32 guild_id, ServerPacket* pack)
{
	auto servers = ClientList::Instance()->GetGuildZoneServers(guild_id);
	for (auto const& z : zone_server_list) {
		for (auto const& server_id : servers) {
			if (z->GetID() == server_id && z->GetZoneID() > 0) {
				z->SendPacket(pack);
			}
		}
	}

	return true;
}

bool ZSList::SendPacketToZonesWithGMs(ServerPacket* pack)
{
	auto servers = ClientList::Instance()->GetZoneServersWithGMs();
	for (auto const &z: zone_server_list) {
		for (auto const &server_id: servers) {
			if (z->GetID() == server_id && z->GetZoneID() > 0) {
				z->SendPacket(pack);
			}
		}
	}

	return true;
}

namespace {
hs::reload_gen::Book g_reload_book; // D5-8
} // namespace

uint64 ZSList::NumberReload(hs::reload_gen::Row row)
{
	namespace rg = hs::reload_gen;
	auto m = database.QueryDatabase(rg::kSelectMaxSql);
	if (!m.Success() || m.RowCount() != 1) {
		LogWarning("ReloadGen: hs_reload_generations could not be read: [{}] goes out unnumbered", rg::KindName(row.type));
		return 0;
	}
	auto   max_row   = m.begin();
	uint64 table_max = max_row[0] ? Strings::ToUnsignedBigInt(max_row[0]) : 0;
	for (int attempt = 0; attempt < 3; ++attempt) {
		row.generation = g_reload_book.Next(table_max);
		if (database.QueryDatabase(rg::InsertSql(row)).Success()) {
			g_reload_book.Numbered(row.generation);
			const auto prune = rg::PruneSql(row.generation, WorldConfig::get()->ReloadHistory);
			if (!prune.empty()) {
				database.QueryDatabase(prune);
			}
			return row.generation;
		}
		table_max = row.generation; // taken meanwhile (another world): the next one
	}
	LogWarning("ReloadGen: no reload generation could be written: [{}] goes out unnumbered", rg::KindName(row.type));
	return 0;
}

uint64 ZSList::SendServerReload(ServerReload::Type type, uchar *packet, bool *receipt_tracked)
{
	if (receipt_tracked) *receipt_tracked = false;
	static auto pack = ServerPacket(ServerOP_ServerReloadRequest, sizeof(ServerReload::Request));
	auto        r    = (ServerReload::Request *) pack.pBuffer;

	// Copy the packet data if it exists. Otherwise start from a clean request: the packet is static, and a local
	// reload's zone_server_id (a zone's #reload, hs-control's quests.reload for named zones) must not stay behind and
	// narrow every later reload to that one zone server.
	if (packet) {
		memcpy(pack.pBuffer, packet, sizeof(ServerReload::Request));
	}
	else {
		*r = ServerReload::Request{};
	}

	r->type                 = type;
	r->requires_zone_booted = true;

	static const std::unordered_set<ServerReload::Type> no_zone_boot_required = {
		ServerReload::Type::Opcodes,
		ServerReload::Type::Rules,
		ServerReload::Type::ContentFlags,
		ServerReload::Type::Logs,
		ServerReload::Type::Commands,
		ServerReload::Type::DataBucketsCache,
		ServerReload::Type::Quests,
		ServerReload::Type::QuestsTimerReset,
		ServerReload::Type::Achievements,
		ServerReload::Type::WorldRepop,
		ServerReload::Type::WorldWithRespawn
	};

	// Set requires_zone_booted flag before executing reload logic
	if (no_zone_boot_required.contains(type)) {
		r->requires_zone_booted = false;
	}

	// D5-8: every reload is numbered; one for one zone server (a zone's #reload, hsctl quests reload ZONE) names its
	// zone and instance, so that zone finds it after a move and every other zone passes it over. A zone server with
	// no zone loaded gets it unnumbered (nothing there to go stale).
	uint64 generation = 0;
	{
		hs::reload_gen::Row row;
		row.type      = type;
		row.opt_param = r->opt_param;
		row.by        = r->gm_name[0] ? std::string(r->gm_name, strnlen(r->gm_name, sizeof(r->gm_name))) : "world";
		bool numbered = r->zone_server_id == 0;
		if (!numbered) {
			for (auto &z : zone_server_list) {
				if (z->GetID() == r->zone_server_id && z->GetZoneID()) {
					row.zone     = z->GetZoneName();
					row.instance = z->GetInstanceID();
					numbered     = !row.zone.empty();
				}
			}
		}
		if (numbered) {
			generation = NumberReload(row);
		}
		if (r->zone_server_id == 0) {
			LogInfo("Sending reload to all zones for type [{}]{}", ServerReload::GetName(type),
				generation ? fmt::format(" as reload generation [{}]", generation) : std::string(" (unnumbered)"));
		}
		else {
			LogInfo("Sending reload to zone server [{}] ([{}] instance [{}]) for type [{}]{}", r->zone_server_id,
				row.zone, row.instance, ServerReload::GetName(type),
				generation ? fmt::format(" as reload generation [{}]", generation) : std::string(" (unnumbered)"));
		}
	}

	bool world_reload_succeeded = true;
	// reload at the world level
	if (type == ServerReload::Type::Opcodes) {
		ReloadAllPatches();
	} else if (type == ServerReload::Type::Rules) {
		world_reload_succeeded = RuleManager::Instance()->LoadRules(&database, RuleManager::Instance()->GetActiveRuleset(), true);
	} else if (type == ServerReload::Type::SkillCaps) {
		SkillCaps::Instance()->ReloadSkillCaps();
	} else if (type == ServerReload::Type::ContentFlags) {
		WorldContentService::Instance()->SetExpansionContext()->ReloadContentFlags();
	} else if (type == ServerReload::Type::Logs) {
		EQEmuLogSys::Instance()->LoadLogDatabaseSettings();
		PlayerEventLogs::Instance()->ReloadSettings();
		UCSConnection::Instance()->SendPacket(&pack);
		QueryServConnection::Instance()->SendPacket(&pack);
	} else if (type == ServerReload::Type::Tasks) {
		SharedTaskManager::Instance()->LoadTaskData();
	} else if (type == ServerReload::Type::DzTemplates) {
		dynamic_zone_manager.LoadTemplates();
	}

	// Send the packet to all zones with staggered delays
	// to prevent all zones from reloading at the same time
	// and causing a massive spike in CPU usage
	// This is especially important for large servers
	// with many zones
	// we reload 10 zones every second
	if (generation && (type == ServerReload::Type::Rules || type == ServerReload::Type::Logs)) {
		std::vector<uint32> reporting_peers;
		std::vector<uint32> untracked_peers;
		for (const auto& z : zone_server_list) {
			if (r->zone_server_id != 0 && r->zone_server_id != z->GetID()) continue;
			(hs::reload_gen::ReportsReceipt(type, z->PeerServertalk()) ? reporting_peers : untracked_peers)
				.push_back(z->GetID());
		}
		if (receipt_tracked) {
			*receipt_tracked = WorldCluster::TrackReloadDispatch(generation, static_cast<uint32>(type),
				world_reload_succeeded, reporting_peers, untracked_peers);
		} else {
			WorldCluster::TrackReloadDispatch(generation, static_cast<uint32>(type), world_reload_succeeded,
				reporting_peers, untracked_peers);
		}
	}
	int counter = 0;

	for (auto &z: zone_server_list) {
		bool is_local = r->zone_server_id != 0;

		// if the zone reload is local to a specific zone
		if (r->zone_server_id != 0 && r->zone_server_id != z->GetID()) {
			continue;
		}

		// if the reload is local, we don't need to stagger the reloads
		r->reload_at_unix = is_local ? 0 : (std::time(nullptr) + 1) + (counter / 10);
		if (generation && z->PeerServertalk() >= hs::reload_gen::kServertalk) {
			const auto  bytes = hs::reload_gen::Encode(generation, *r);
			ServerPacket numbered(ServerOP_HsReloadGeneration, static_cast<uint32>(bytes.size()));
			memcpy(numbered.pBuffer, bytes.data(), bytes.size());
			z->SendPacket(&numbered);
		}
		else {
			z->SendPacket(&pack);
		}
		++counter;
	}
	return generation;
}

void ZSList::QueueServerReload(ServerReload::Type &type)
{
	m_queued_reloads_mutex.lock();
	m_queued_reloads.emplace_back(type);
	m_queued_reloads_mutex.unlock();
}
