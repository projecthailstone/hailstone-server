/*
	The RoF2 Find window's location lists and the Zone Guide (Hailstone parity, group find-misc).

	Flow (Hailstone client src/net/game_connection_path.cpp:32-71, docs/protocol/rof2-packets.md "Find"):
	  0x2a92 FindLocationInit    (C->Z, empty) -> 0x2956 FindLocationCatalog, from the find_locations table
	  0x6d6e FindConnectionsInit (C->Z, empty) -> 0x6a68 FindZoneConnections, from the zone's zone points and
	                                              its zone-line doors
	  A selected row comes back as OP_FindPersonRequest of kind 2 (a catalog id), 6 (a door id) or 7 (a point),
	  answered with the usual OP_FindPersonReply path (Client::HandleFindLocationRequest).
	  0x4ad2 ZoneGuideData (Z->C at zone entry): the zlib-compressed zone list with each zone's exits, from the
	  zone, zone_points and doors tables, filtered by the server's expansion and content flags.
*/
#include "common/compression.h"
#include "common/content/world_content_service.h"
#include "common/eq_packet.h"
#include "common/repositories/criteria/content_filter_criteria.h"
#include "common/rulesys.h"
#include "common/serialize_buffer.h"
#include "common/strings.h"
#include "common/zone_store.h"
#include "zone/client.h"
#include "zone/doors.h"
#include "zone/entity.h"
#include "zone/zone.h"
#include "zone/zonedb.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "zone/zone_globals.h"

namespace {

// Client limits (src/net/zone_guide_packets.cpp:13-14): at most 4096 Find rows, zone ids 1..767 and at
// most 767 zones in the guide, a 4 MiB inflated guide.
constexpr size_t kMaxFindRows   = 4096;
constexpr uint32 kMaxGuideZone  = 767;
constexpr size_t kMaxGuideBytes = 4u << 20;
constexpr size_t kMaxFindText   = 255; // the client cuts name and description to 255

constexpr uint32 kFindKindLocation = 2; // client src/game/player_path.h:33 ZoneConnection (a catalog row)
constexpr uint32 kFindKindSwitch   = 6; // :37 Switch, the door id
constexpr uint32 kFindKindPoint    = 7; // :38 Point

struct FindLocationRow {
	uint32      id = 0;
	std::string name;
	std::string description;
	glm::vec3   position{0.0f};
};

// The current zone's catalog, loaded on the first request.
struct FindLocationCache {
	bool                         loaded = false;
	uint32                       zone_id = 0;
	uint16                       version = 0;
	std::vector<FindLocationRow> rows;
};
thread_local FindLocationCache s_find_locations;

const std::vector<FindLocationRow> &LoadFindLocations()
{
	if (
		s_find_locations.loaded &&
		s_find_locations.zone_id == zone->GetZoneID() &&
		s_find_locations.version == zone->GetInstanceVersion()
	) {
		return s_find_locations.rows;
	}

	s_find_locations = {};
	s_find_locations.loaded  = true;
	s_find_locations.zone_id = zone->GetZoneID();
	s_find_locations.version = zone->GetInstanceVersion();

	const auto query = fmt::format(
		"SELECT `id`, `name`, `description`, `x`, `y`, `z` FROM `find_locations` "
		"WHERE `zone` = '{}' AND (`version` = {} OR `version` = -1) AND `id` BETWEEN 1 AND 65535 {} "
		"ORDER BY `sort_order`, `id` LIMIT {}",
		Strings::Escape(zone->GetShortName()),
		zone->GetInstanceVersion(),
		ContentFilterCriteria::apply(),
		kMaxFindRows
	);
	auto results = content_db.QueryDatabase(query);
	if (!results.Success()) {
		return s_find_locations.rows;
	}

	std::set<uint32> seen;
	for (auto row : results) {
		FindLocationRow r;
		r.id = Strings::ToUnsignedInt(row[0]);
		if (!seen.insert(r.id).second) {
			continue;
		}
		r.name        = row[1] ? row[1] : "";
		r.description = row[2] ? row[2] : "";
		r.name        = r.name.substr(0, kMaxFindText);
		r.description = r.description.substr(0, kMaxFindText);
		r.position    = glm::vec3(Strings::ToFloat(row[3]), Strings::ToFloat(row[4]), Strings::ToFloat(row[5]));
		if (r.name.empty()) {
			continue; // the client skips nameless rows
		}
		s_find_locations.rows.push_back(std::move(r));
	}

	LogInfo("Loaded [{}] Find locations for zone [{}]", s_find_locations.rows.size(), zone->GetShortName());
	return s_find_locations.rows;
}

bool IsFinitePoint(float x, float y, float z)
{
	return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
}

// Zone points without a real location (0, 0 or the 999999 wildcards) cannot be found.
bool IsFindableZonePoint(const ZonePoint *zp)
{
	if (!IsFinitePoint(zp->x, zp->y, zp->z)) {
		return false;
	}
	if (zp->x == 0.0f && zp->y == 0.0f) {
		return false;
	}
	return std::fabs(zp->x) < 999999.0f && std::fabs(zp->y) < 999999.0f;
}

bool IsZoneLineDoor(Doors *d)
{
	return d && d->HasDestinationZone() && !d->IsDestinationZoneSame();
}

std::unique_ptr<EQApplicationPacket> MakePacket(EmuOpcode op, const SerializeBuffer &buf)
{
	auto outapp = std::make_unique<EQApplicationPacket>(op, static_cast<uint32>(buf.size()));
	if (buf.size()) {
		memcpy(outapp->pBuffer, buf.buffer(), buf.size());
	}
	return outapp;
}

// The compressed guide, rebuilt when the content settings change.
struct ZoneGuideCache {
	bool                       built = false;
	int                        expansion = 0;
	std::string                flags;
	uint32                     inflated_size = 0;
	std::vector<unsigned char> compressed;
};
thread_local ZoneGuideCache s_zone_guide;

bool ZonePassesContent(const ZoneRepository::Zone &z)
{
	ContentFlags f;
	f.min_expansion          = z.min_expansion;
	f.max_expansion          = z.max_expansion;
	f.content_flags          = z.content_flags;
	f.content_flags_disabled = z.content_flags_disabled;
	if (!WorldContentService::Instance()->DoesPassContentFiltering(f)) {
		return false;
	}

	// The zoning expansion check (zone/zoning.cpp, Client::Handle_OP_ZoneChange).
	const int current = WorldContentService::Instance()->GetCurrentExpansion();
	if (current >= Expansion::Classic && z.expansion > current && !z.bypass_expansion_check) {
		return false;
	}

	return true;
}

void BuildZoneGuide()
{
	const int   expansion = WorldContentService::Instance()->GetCurrentExpansion();
	const auto  flags     = fmt::format(
		"{}|{}",
		Strings::Join(WorldContentService::Instance()->GetContentFlagsEnabled(), ","),
		Strings::Join(WorldContentService::Instance()->GetContentFlagsDisabled(), ",")
	);
	if (s_zone_guide.built && s_zone_guide.expansion == expansion && s_zone_guide.flags == flags) {
		return;
	}

	s_zone_guide           = {};
	s_zone_guide.built     = true;
	s_zone_guide.expansion = expansion;
	s_zone_guide.flags     = flags;

	// zone id -> long name (version 0 rows only)
	std::map<uint32, std::string> zones;
	for (const auto &z : ZoneStore::Instance()->GetZones()) {
		if (z.version != 0 || z.zoneidnumber <= 0 || static_cast<uint32>(z.zoneidnumber) > kMaxGuideZone) {
			continue;
		}
		if (!ZonePassesContent(z)) {
			continue;
		}
		zones.emplace(static_cast<uint32>(z.zoneidnumber), z.long_name.substr(0, 1024));
	}

	// zone id -> destinations
	std::map<uint32, std::set<uint32>> exits;
	auto add_exit = [&](uint32 from, uint32 to) {
		if (from != to && zones.contains(from) && zones.contains(to)) {
			exits[from].insert(to);
		}
	};

	auto points = content_db.QueryDatabase(
		fmt::format(
			"SELECT DISTINCT `zone`, `target_zone_id` FROM `zone_points` WHERE `version` IN (0, -1) {}",
			ContentFilterCriteria::apply()
		)
	);
	for (auto row : points) {
		add_exit(ZoneID(row[0] ? row[0] : ""), Strings::ToUnsignedInt(row[1]));
	}

	auto doors = content_db.QueryDatabase(
		fmt::format(
			"SELECT DISTINCT `zone`, `dest_zone` FROM `doors` WHERE `version` IN (0, -1) "
			"AND `dest_zone` != '' AND LOWER(`dest_zone`) != 'none' {}",
			ContentFilterCriteria::apply()
		)
	);
	for (auto row : doors) {
		add_exit(ZoneID(row[0] ? row[0] : ""), ZoneID(row[1] ? row[1] : ""));
	}

	// The body, as the client reads it (src/net/zone_guide_packets.cpp:43-80): three label tables, then
	// the zones. The zone table holds no classifications, zone types or transfer categories, so the label
	// tables are empty and every zone's classification is -1 and its exits' transfer -1.
	SerializeBuffer body(4096);
	body.WriteUInt32(0); // classifications {i32 id, i32 value, counted text}
	body.WriteUInt32(0); // zone types {i32 id, i32 value, counted text}
	body.WriteUInt32(0); // transfers {i32 id, counted text}
	body.WriteUInt32(static_cast<uint32>(zones.size()));
	for (const auto &[id, name] : zones) {
		body.WriteUInt32(id);
		body.WriteLengthString(name);
		body.WriteInt32(-1); // classification
		body.WriteUInt32(0); // min level (not in the zone table: zone.min_level is an entry restriction)
		body.WriteUInt32(0); // max level
		body.WriteUInt32(0); // bit field width
		body.WriteUInt32(0); // u16 bit words
		const auto it = exits.find(id);
		if (it == exits.end()) {
			body.WriteUInt32(0);
			continue;
		}
		body.WriteUInt32(static_cast<uint32>(it->second.size()));
		for (auto to : it->second) {
			body.WriteUInt32(to);
			body.WriteInt32(-1); // transfer category
			body.WriteUInt32(0); // expansion mask: 0 = always; the server filtered by its own settings
		}
	}

	if (body.size() < 16 || body.size() > kMaxGuideBytes) {
		LogError("Zone Guide data is [{}] bytes, not sent", body.size());
		return;
	}

	std::vector<unsigned char> out(EQ::EstimateDeflateBuffer(static_cast<uint32>(body.size())));
	const auto size = EQ::DeflateData(
		reinterpret_cast<const char *>(body.buffer()),
		static_cast<uint32>(body.size()),
		reinterpret_cast<char *>(out.data()),
		static_cast<uint32>(out.size())
	);
	if (!size) {
		LogError("Zone Guide data failed to compress");
		return;
	}
	out.resize(size);

	s_zone_guide.inflated_size = static_cast<uint32>(body.size());
	s_zone_guide.compressed    = std::move(out);

	LogInfo(
		"Built the Zone Guide: [{}] zones, [{}] bytes ([{}] compressed)",
		zones.size(),
		s_zone_guide.inflated_size,
		s_zone_guide.compressed.size()
	);
}

} // namespace

// 0x2a92 (C->Z, empty): client src/net/game_connection_path.cpp:39, the first use of Find's list in a zone.
void Client::Handle_OP_FindLocationInit(const EQApplicationPacket *app)
{
	SendFindLocationCatalog();
}

// 0x6d6e (C->Z, empty): client src/net/game_connection_path.cpp:40, right after 0x2a92.
void Client::Handle_OP_FindConnectionsInit(const EQApplicationPacket *app)
{
	SendFindZoneConnections();
}

// 0x2956 FindLocationCatalog (Z->C): u32 count, then {u32 id, NUL name, NUL description}
// (client src/net/zone_guide_packets.cpp:92 decode_find_location_catalog).
void Client::SendFindLocationCatalog()
{
	if (!zone) {
		return;
	}

	SerializeBuffer buf(256);
	if (!RuleB(FindLocation, FindWindowEnabled)) {
		buf.WriteUInt32(0);
		QueuePacket(MakePacket(OP_FindLocationCatalog, buf).get());
		return;
	}

	const auto &rows = LoadFindLocations();
	buf.WriteUInt32(static_cast<uint32>(rows.size()));
	for (const auto &r : rows) {
		buf.WriteUInt32(r.id);
		buf.WriteString(r.name);
		buf.WriteString(r.description);
	}

	QueuePacket(MakePacket(OP_FindLocationCatalog, buf).get());
}

// 0x6a68 FindZoneConnections (Z->C): u32 count, then 32-byte rows {u32 kind, u32 switch id, u32,
// u32 destination zone id, u32 display suffix, f32 y, x, z} (client src/net/zone_guide_packets.cpp:111).
// Kind 6 finds a zone-line door by its id, kind 7 a zone point by its location.
void Client::SendFindZoneConnections()
{
	if (!zone) {
		return;
	}

	struct Row {
		uint32    kind;
		uint32    switch_id;
		uint32    destination;
		glm::vec3 point;
	};
	std::vector<Row> rows;

	if (RuleB(FindLocation, FindWindowEnabled)) {
		const uint32 mask = ClientVersionBit();

		for (const auto &[id, d] : entity_list.GetDoorsList()) {
			if (rows.size() >= kMaxFindRows) {
				break;
			}
			if (!IsZoneLineDoor(d) || !(d->GetClientVersionMask() & mask) || d->GetDoorID() == 0) {
				continue;
			}
			const uint32 to = ZoneID(d->GetDestinationZoneName());
			if (!to || to == zone->GetZoneID()) {
				continue;
			}
			const auto &p = d->GetPosition();
			rows.push_back({kFindKindSwitch, d->GetDoorID(), to, glm::vec3(p.x, p.y, p.z)});
		}

		LinkedListIterator<ZonePoint *> it(zone->zone_point_list);
		it.Reset();
		while (it.MoreElements() && rows.size() < kMaxFindRows) {
			ZonePoint *zp = it.GetData();
			it.Advance();
			if (!(zp->client_version_mask & mask) || zp->is_virtual || !IsFindableZonePoint(zp)) {
				continue;
			}
			if (!zp->target_zone_id || zp->target_zone_id == zone->GetZoneID()) {
				continue;
			}
			rows.push_back({kFindKindPoint, 0, zp->target_zone_id, glm::vec3(zp->x, zp->y, zp->z)});
		}

		// Doors first by id, then points, each sorted by destination; the suffix numbers the
		// connections to one zone when there are several (the client shows "<zone> - <n>").
		std::stable_sort(
			rows.begin(), rows.end(), [](const Row &a, const Row &b) {
				return a.destination < b.destination;
			}
		);
	}

	std::map<uint32, uint32> per_destination;
	for (const auto &r : rows) {
		++per_destination[r.destination];
	}

	SerializeBuffer buf(4 + rows.size() * 32);
	buf.WriteUInt32(static_cast<uint32>(rows.size()));
	std::map<uint32, uint32> numbered;
	for (const auto &r : rows) {
		buf.WriteUInt32(r.kind);
		buf.WriteUInt32(r.switch_id);
		buf.WriteUInt32(0);
		buf.WriteUInt32(r.destination);
		buf.WriteUInt32(per_destination[r.destination] > 1 ? ++numbered[r.destination] : 0);
		buf.WriteFloat(r.point.y); // FindPerson_Point order
		buf.WriteFloat(r.point.x);
		buf.WriteFloat(r.point.z);
	}

	QueuePacket(MakePacket(OP_FindZoneConnections, buf).get());
}

// OP_FindPersonRequest kinds 2, 6 and 7 (client src/net/game_connection_path.cpp:480 find_server_location,
// :477 the expedition switch find). Returns false for the other kinds, which the caller handles.
bool Client::HandleFindLocationRequest(uint32 kind, uint32 id, const FindPerson_Point &point)
{
	switch (kind) {
		case kFindKindLocation: {
			id &= 0xffff;
			if (!zone || !RuleB(FindLocation, FindWindowEnabled)) {
				SendPath(nullptr);
				return true;
			}
			for (const auto &r : LoadFindLocations()) {
				if (r.id == id) {
					SendPathToPosition(r.position, 6.0f);
					return true;
				}
			}
			SendPath(nullptr);
			return true;
		}
		case kFindKindSwitch: {
			// The client sends the low 16 bits of the door id; any door this client sees.
			Doors *d = entity_list.GetDoorsByDoorID(id & 0xffff);
			if (!d || !(d->GetClientVersionMask() & ClientVersionBit())) {
				SendPath(nullptr);
				return true;
			}
			const auto &p = d->GetPosition();
			SendPathToPosition(glm::vec3(p.x, p.y, p.z), 6.0f);
			return true;
		}
		case kFindKindPoint: {
			if (!IsFinitePoint(point.x, point.y, point.z) ||
				std::fabs(point.x) >= 999999.0f || std::fabs(point.y) >= 999999.0f || std::fabs(point.z) >= 999999.0f) {
				SendPath(nullptr);
				return true;
			}
			SendPathToPosition(glm::vec3(point.x, point.y, point.z), 6.0f);
			return true;
		}
		default:
			return false;
	}
}

// 0x4ad2 ZoneGuideData (Z->C): u32 inflated size, then the zlib stream (client
// src/net/zone_guide_packets.cpp:129). The client takes it while entering a zone or in one.
void Client::SendZoneGuideData()
{
	if (!RuleB(FindLocation, ZoneGuideEnabled)) {
		return;
	}

	BuildZoneGuide();
	if (s_zone_guide.compressed.empty()) {
		return;
	}

	auto outapp = std::make_unique<EQApplicationPacket>(
		OP_ZoneGuideData,
		static_cast<uint32>(4 + s_zone_guide.compressed.size())
	);
	memcpy(outapp->pBuffer, &s_zone_guide.inflated_size, sizeof(uint32));
	memcpy(outapp->pBuffer + 4, s_zone_guide.compressed.data(), s_zone_guide.compressed.size());
	QueuePacket(outapp.get());
}

// The zone-in packets of this group's features (called from Client::CompleteConnect).
void Client::SendZoneInParityData()
{
	SendZoneGuideData();
	SendInventoryItemNotices();
	SendFirstUseCatalog();
}
