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

// ServerOP_HsContentInvalidate (0x47B3, world -> zones; docs/server/management.md "Zone invalidation", slice M4a):
// what an hs-control publish changed outside the content feed, so each zone reloads it at its next tick. It carries
// ids, and the zone merges every packet into one pending invalidation (never replaces it, as the by-type reload queue
// would), then runs it once with no per-type GM line. Little-endian:
//
//   0   u32 magic            0x49435348 ("HSCI")
//   4   u16 format           1
//   6   u16 flags            bit 0: reload quests; bit 1: reset quest timers; bit 2: repop the zone last (world sets it
//                             only in the packets for the zone servers running a zone the publish repops)
//   8   u32 version          the content version this brings the zone to
//   12  u64 reload_mask      bit t: run ServerReload::Type t (only the types ReloadAllowed accepts)
//   20  u32 npc_type_count   at most 65,536
//   24  u32 spawn_group_count at most 65,536
//   28  npc_type_count x u32, then spawn_group_count x u32
//
// A packet whose size is not 28 + 4 * (npc_type_count + spawn_group_count), or whose magic, format or counts are
// wrong, is dropped and logged. Pure code, shared by world (encode) and zone (decode and merge), and unit tested
// (tests/hs_content_invalidate_test.h).
//
// Format 2 (slice D5-13, hot-patch-ops.md 12.7) adds the publish's GTID position after the ids, so a zone reading
// content from a replica waits until the replica has it:
//
//   ...  u16 gtid_length      at most hs::db::gtid::kMaxText
//   ...  gtid_length bytes    the position ("0-1-4711"; common/database/gtid_pos.h)
//
// World writes format 2 only when there is a position (hs-control's content.published "gtid") and only to zones whose
// link negotiated servertalk kGtidServertalk or later (SERVERTALK_VERSION 2 came with it); a packet without one is
// byte for byte format 1. A reader of format 2 or later reads the fields it knows and ignores bytes after them
// (later formats only add at the end). A position that does not parse is dropped (the zone then reads the primary's).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace hs::content::invalidate {

constexpr uint32_t kMagic      = 0x49435348; // "HSCI" little-endian
constexpr uint16_t kFormat     = 1; // without a GTID position
constexpr uint16_t kFormatGtid = 2; // with one (D5-13)
// The servertalk version (SERVERTALK_VERSION) from which a zone reads format 2. World sends format 2 only on links
// that negotiated at least this, format 1 (no position) on older ones: a zone built before D5-13 drops format 2.
constexpr int kGtidServertalk = 2;
constexpr size_t   kHeaderSize = 28;
constexpr uint32_t kMaxIds     = 65536; // per list

constexpr uint16_t kFlagQuests      = 1u << 0;
constexpr uint16_t kFlagResetTimers = 1u << 1;
constexpr uint16_t kFlagRepop       = 1u << 2;
constexpr uint16_t kKnownFlags      = kFlagQuests | kFlagResetTimers | kFlagRepop;

struct Invalidate {
	uint16_t           flags       = 0;
	uint32_t           version     = 0;
	uint64_t           reload_mask = 0;
	std::set<uint32_t> npc_types;
	std::set<uint32_t> spawn_groups;
	std::string        gtid; // the publish's GTID position, "" when none (format 1)
	bool               gtid_incomplete = false; // not sent: a packet merged in carried no position (D5-13)

	// Nothing for a zone to do (the version and the position alone are no work).
	bool Empty() const;
	// Another packet on top of this one: ids united, mask and flags OR'd, version the higher, positions merged
	// (hs::db::gtid::Merge); a packet without a position marks the result gtid_incomplete.
	void Merge(const Invalidate& other);
};

// The packet's bytes: format 1, or format 2 when `gtid` is set. False (nothing written) when a list is over kMaxIds,
// the mask holds a type ReloadAllowed refuses, or the position does not parse.
bool Encode(const Invalidate& in, std::string& out, std::string* error = nullptr);
// False with `error` set when the packet is malformed (see above); the caller drops and logs it. Unknown flag bits and
// mask bits of types this build refuses are dropped from `out` (logged by the caller through Describe), not refused:
// world may be newer.
bool Decode(const void* data, size_t size, Invalidate& out, std::string& error);

// --- The reload types a publish may ask for ---
//
// Only the ServerReload::Types that re-read content tables in a zone and nothing else: Achievements, AlternateCurrencies,
// BlockedSpells, Doors, DzTemplates, Factions, GroundSpawns, LevelEXPMods, Loot, Merchants, NPCEmotes, NPCSpells,
// Objects, StaticZoneData, Tasks, Titles, Traps, VeteranRewards, ZonePoints. Not quests (the flags), not the types
// the content feed carries (base data, skill caps, zone data), and nothing operational (rules, opcodes, logs,
// commands, repops).
bool ReloadAllowed(int type);
// The type for a name: the enum's identifier ("NPCSpells") or its display name ("NPC Spells"), any case, spaces and
// underscores ignored. Nothing when unknown or not allowed.
std::optional<int> ReloadTypeByName(std::string_view name);
// The enum identifier of an allowed type ("NPCSpells"); "" otherwise.
std::string ReloadName(int type);
// "Loot, Merchants" for a mask; "none" for 0.
std::string ReloadNames(uint64_t mask);
// The mask's bits as types, ascending.
std::vector<int> ReloadTypes(uint64_t mask);
// The reloads a zone runs for a mask, ascending: the allowed types only, and StaticZoneData, Doors, GroundSpawns and
// Objects (all one Zone::ReloadStaticData, which despawns and respawns every door, object and ground spawn) as one
// StaticZoneData.
std::vector<int> RunTypes(uint64_t mask);

// The query a zone re-reads one spawn group's entries with (SpawnGroupList::ReloadSpawnGroups): the boot load's
// (ZoneDatabase::LoadSpawnGroups) for one group, so npc_types.spawn_limit is the entry's limit, entries of an NPC
// type that does not exist are left out, and `content_filter` (ContentFilterCriteria::apply("spawnentry")) applies.
// Columns: spawngroupID, npcid, chance, condition_value_filter, sl, min_time, max_time.
std::string SpawnEntriesQuery(uint32_t spawn_group_id, std::string_view content_filter);

// One line for the logs: "version 118, reloads [Loot], 3 NPC types, 1 spawn group, quests, repop, gtid 0-1-4711".
std::string Describe(const Invalidate& in);

} // namespace hs::content::invalidate
