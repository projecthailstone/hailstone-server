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

// Ground items (docs/server/zone-state.md 10.2, slice S5-11): an item a player drops is a row in hs_ground_items
// (player DB) while it lies on the ground, so it survives a zone restart (and, with S5-20, a takeover) until it
// decays. The row is written in the unit that takes the item out of the inventory, deleted in the unit that puts it
// into one (a pickup), and deleted when the item decays or a quest or GM removes it. A zone loads its zone's rows at
// boot. Everything is behind ZoneState:PersistGroundItems (false: nothing is written or read, as before).
//
// Every time in the table is the DB server's clock (NOW(3)): decay_at is set at the drop from the object's decay
// timer, and a load asks the DB how many ms are left, so a row read on another host decays at the same moment.
//
// The pure parts (the item format, the SQL text) are tested in tests/ground_items_test.h; the Db* calls are the thin
// wrappers the zone uses, tested live against a test schema (GroundItemsLiveTest, utils/zone_state/smoke/
// s5_11_ground_items_db.sh).

#include "common/types.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

class DBcore;
class SharedDatabase;
namespace EQ { class ItemInstance; }

namespace hs::ground_items {

// The custom migration (numbered at merge): the table in zone-state.md 14.
extern const char* const kCreateSql;
inline constexpr const char* kTable = "hs_ground_items";

// ---- the item format (item_data) -----------------------------------------------------------------------------------
//
// One byte, the format (1), then zone-state record fields (common/zone_state/format.h Fields, tags in ascending
// order, defaults left out). Tags of format 1 (never reused, never retyped):
//   1 item_id varint   2 charges sint   3 color varint   4 attuned varint   5 custom_data bytes
//   6 ornament_icon varint   7 ornament_idfile varint   8 ornament_hero_model varint
//   9-14 augment ids of sockets 0-5 varint   15 serial number sint   16 slot (inside its bag) varint
//   17 contents nested (kind 1, each an item without the format byte)
// Evolving item progress stays in character_evolving_items, keyed by the item's serial number (kept here); recast
// timestamps are the picker's (Object::HandleClick reads them at pickup), so neither is in the format.

inline constexpr uint8 kItemFormat     = 1;
inline constexpr int   kMaxItemDepth   = 3;  // a bag in a bag in a bag; deeper contents are refused
inline constexpr size_t kMaxItemBytes  = 60000; // the column is a BLOB (65535)

struct ItemData {
	uint32                 item_id = 0;
	int32                  charges = 0; // -1: unlimited
	uint32                 color = 0;
	bool                   attuned = false;
	std::string            custom_data;
	uint32                 ornament_icon = 0;
	uint32                 ornament_idfile = 0;
	uint32                 ornament_hero_model = 0;
	std::array<uint32, 6>  augments{};
	int32                  serial = 0;
	uint8                  slot = 0; // its slot in the bag above it (0 for the top item)
	std::vector<ItemData>  contents; // ascending slot

	bool operator==(const ItemData &) const = default;
};

// The bytes of item_data; empty when the item is nested deeper than kMaxItemDepth or the bytes exceed kMaxItemBytes.
std::string EncodeItem(const ItemData &item);
// False with a reason on an unknown format, malformed fields, a missing item id, contents out of slot order or too
// deep.
bool DecodeItem(std::string_view bytes, ItemData &out, std::string &error);

// The instance as data (its bag contents included).
ItemData FromInstance(const EQ::ItemInstance &inst);
// A new instance from data, through the item table (null, with a reason, when an item id, the top one or one inside,
// is not in this build's items: the row is then left alone, and decays in the DB). Contents whose item is unknown
// are left out with a reason in `error`, and the instance is still made.
EQ::ItemInstance *ToInstance(SharedDatabase &db, const ItemData &item, std::string &error);

// ---- rows and SQL --------------------------------------------------------------------------------------------------

struct Drop {
	uint32      zone_id = 0;
	uint32      instance_id = 0;
	uint64      uid = 0; // the object's entity uid (zone-state.md 4)
	double      x = 0.0;
	double      y = 0.0;
	double      z = 0.0;
	double      heading = 0.0;
	uint32      item_id = 0;
	std::string item_data; // EncodeItem
	uint32      dropped_by = 0; // character id, 0 none
	uint32      decay_ms = 0; // from now (the DB's NOW(3)) to the decay
};

struct Row {
	uint32      id = 0;
	uint64      uid = 0;
	double      x = 0.0;
	double      y = 0.0;
	double      z = 0.0;
	double      heading = 0.0;
	uint32      item_id = 0;
	std::string item_data;
	uint32      dropped_by = 0;
	uint32      decay_ms = 0; // left, by the DB's clock at the read (at least 1)

	bool operator==(const Row &) const = default;
};

// The statements (pure; the blob goes in as a hex literal, so nothing needs escaping).
std::string InsertSql(const Drop &d);
std::string DeleteSql(uint32 id);
std::string SetUidSql(uint32 id, uint64 uid);
// Takes the row lock of a pickup before anything else happens (SELECT ... FOR UPDATE: inside a unit the lock is held
// to the unit's end, so no other owner of the zone deletes the row between the check and the delete).
std::string LockSql(uint32 id);
// The rows of one zone and instance that have not decayed, in id order (the order they were dropped).
std::string LoadSql(uint32 zone_id, uint32 instance_id);
// Deletes one zone and instance's decayed rows.
std::string PurgeSql(uint32 zone_id, uint32 instance_id);
// Deletes every row of these instances (all zones; instance 0 is never named). Run where an instance id is made or
// deleted (Database::GetUnusedInstanceID, CreateInstance, DeleteInstance, PurgeExpiredInstances): an instance's items
// end with it, and a reused id never shows an earlier instance's items. Empty when no id is given.
std::string ForgetInstancesSql(const std::vector<uint32> &instance_ids);
// world's sweep: rows decayed for more than a day (a zone or instance that never boots again, a rule turned off),
// at most `limit` per run.
std::string SweepSql(uint32 limit);

// Hex of bytes (upper case) and back; FromHex is false on an odd length or a non-hex digit.
std::string ToHex(std::string_view bytes);
bool FromHex(std::string_view hex, std::string &out);

// One row of LoadSql's result, from its columns as text (null columns as nullptr). False on a malformed column.
bool ParseRow(const char *const *columns, size_t count, Row &out);

// ---- the calls the zone makes (on the zone's connection, inside whatever unit is open) ------------------------------

// The new row's id, or 0 when the insert failed (the item then lies on the ground as before, unpersisted).
uint32 DbInsert(DBcore &db, const Drop &d);

enum class Taken : uint8 {
	Deleted, // the row was there and is gone now: the caller may hand the item out
	Gone,    // no such row (picked up, decayed or removed by another owner of the zone): the item is not handed out
	Error,   // the statement failed (the unit fails with it when the error is a unit error)
};
// LockSql: Deleted here means the row is there (and locked, inside a unit); nothing is deleted yet.
Taken DbLock(DBcore &db, uint32 id);
Taken DbDelete(DBcore &db, uint32 id);
bool DbSetUid(DBcore &db, uint32 id, uint64 uid);
// The zone's rows (after deleting its decayed ones). False with a reason when a statement failed.
bool DbLoad(DBcore &db, uint32 zone_id, uint32 instance_id, std::vector<Row> &out, std::string &error);
// ForgetInstancesSql; false when it failed (it logs through DBcore).
bool DbForgetInstances(DBcore &db, const std::vector<uint32> &instance_ids);
// SweepSql; the rows deleted, -1 on a failure.
int64 DbSweep(DBcore &db, uint32 limit = 10000);

} // namespace hs::ground_items
