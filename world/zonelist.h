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

#include "common/eqtime.h"
#include "common/hs_zone_routing.h"
#include "common/event/timer.h"
#include "common/hs_reload_generation.h"
#include "common/server_reload_types.h"
#include "common/timer.h"
#include "common/types.h"

#include <deque>
#include <memory>
#include <mutex>
#include <vector>

class WorldTCPConnection;
class ServerPacket;
class ZoneServer;

class ZSList
{
public:
	enum { MaxLockedZones = 10 };

	static void ShowUpTime(WorldTCPConnection* con, const char* adminname = 0);

	ZSList();
	~ZSList();

	void Init();
	bool IsZoneLocked(uint16 iZoneID);
	bool SendPacket(ServerPacket *pack);
	bool SendPacket(uint32 zoneid, ServerPacket *pack);
	bool SendPacket(uint32 zoneid, uint16 instanceid, ServerPacket *pack);
	bool SendPacketToZonesWithGuild(uint32 guild_id, ServerPacket *pack);
	bool SendPacketToZonesWithGMs(ServerPacket *pack);
	bool SendPacketToBootedZones(ServerPacket* pack);
	// hailstorm (S5-14): every zone server except non-owner registrations (standbys, shadows, held sources, stale
	// epochs). For cross-zone game traffic; process-wide messages (reloads, shutdown, time) still use SendPacket.
	bool SendPacketToOwners(ServerPacket* pack);
	bool SetLockedZone(uint16 iZoneID, bool iLock);

	EQTime worldclock;

	inline uint32 GetNextID() { return NextID++; }
	int GetZoneCount();

	Timer *reminder;
	Timer *shutdowntimer;

	uint16 GetAvailableZonePort();
	// A zone that names its own port (a static zone, or one that stayed up across a world restart) holds it:
	// take it out of the free list so no other zone is handed the same UDP port.
	void ClaimZonePort(uint16 port);
	uint32 TriggerBootup(uint32 iZoneID, uint32 iInstanceID = 0);

	void Add(ZoneServer *zoneserver);
	void GetZoneIDList(std::vector<uint32> &zones);
	void KillAll();
	void ListLockedZones(const char *to, WorldTCPConnection *connection);
	bool NextGroupIDs(uint32 &start, uint32 &end); // hailstorm: false when the DB gave no range (W5-2)
	void Process();
	void Remove(const std::string &uuid);
	void SendChannelMessage(const char *from, const char *to, uint8 chan_num, uint8 language, const char *message, ...);
	void SendChannelMessageRaw(const char *from, const char *to, uint8 chan_num, uint8 language, const char *message);
	void SendEmoteMessage(const char *to, uint32 to_guilddbid, int16 to_minstatus, uint32 type, const char *message, ...);
	void SendEmoteMessageRaw(const char *to, uint32 to_guilddbid, int16 to_minstatus, uint32 type, const char *message);
	void SendLSZones();
	void SendTimeSync();
	void SendZoneStatus(const char *to, int16 admin, WorldTCPConnection *connection);
	void SOPZoneBootup(const char *adminname, const char *zonename, bool iMakeStatic = false);
	void UpdateUCSServerAvailable(bool ucss_available = true);
	void WorldShutDown(uint32 time, uint32 interval);
	void DropClient(uint32 lsid, ZoneServer *ignore_zoneserver);

	ZoneServer*	FindByPort(uint16 port);
	ZoneServer* FindByID(uint32 ZoneID);
	// hailstorm (S5-14): these three return the zone's owner (docs/server/zone-state.md 13); a zone with no
	// registered owner gives a zone server booting it (set by TriggerBootup, before its SetZone), else nullptr
	ZoneServer* FindByInstanceID(uint32 InstanceID);
	ZoneServer* FindByName(const char* zonename);
	ZoneServer* FindByZoneID(uint32 ZoneID);

	// --- hailstorm (S5-14): world routing per zone owner and epoch (common/hs_zone_routing.h) ---
	// A zone server runs (or is) its zone: SetZone and zone.owner register it with its claim. Logs the outcome and
	// sends zone.owner_changed when the owner moves.
	hs::zone_routing::Outcome RegisterZone(ZoneServer* zs);
	void UnregisterZone(ZoneServer* zs);
	// The zone's owner when `zs` is registered for a zone and is not its owner; otherwise `zs`. ClientListEntry::Server
	// goes through it, so character-targeted messages reach the owner.
	ZoneServer* RouteFrom(ZoneServer* zs);
	bool IsRoutable(const ZoneServer* zs) const;
	const hs::zone_routing::Registry& Routing() const { return m_routing; }

	const std::list<std::unique_ptr<ZoneServer>> &getZoneServerList() const;
	inline uint32_t GetServerListCount() { return zone_server_list.size(); }
	uint64 SendServerReload(ServerReload::Type type, uchar *packet = nullptr, bool *receipt_tracked = nullptr);
	// D5-8 (hot-patch-ops.md 9.2): the next reload generation for `row` (its generation is filled in), its row written
	// in hs_reload_generations (runtime) before the reload goes out, and the rows older than reload.history pruned. 0
	// when the table cannot be written: the reload goes out unnumbered, as before D5-8.
	uint64 NumberReload(hs::reload_gen::Row row);
	std::mutex m_queued_reloads_mutex;
	std::vector<ServerReload::Type> m_queued_reloads = {};

	void QueueServerReload(ServerReload::Type &type);

	static ZSList* Instance()
	{
		static ZSList instance;
		return &instance;
	}

private:
	void OnTick(EQ::Timer *t);
	void OwnerChanged(const hs::zone_routing::Change& change);
	// The owner of the zone, else a zone server booting it that has not registered yet.
	ZoneServer* Route(uint32 zone_id, uint32 instance_id);
	hs::zone_routing::Registry m_routing;
	uint32 NextID;
	uint16	pLockedZones[MaxLockedZones];
	std::deque<uint16> m_ports_free;
	std::unique_ptr<EQ::Timer> m_tick;
	std::unique_ptr<EQ::Timer> m_keepalive;

	std::list<std::unique_ptr<ZoneServer>> zone_server_list;
};
