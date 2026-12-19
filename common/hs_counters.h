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

// Named counters in the player DB (docs/server/world-ha.md 2.2, 3.5 and 4.4 step 2; slice W5-2): hs_counters, one
// row per name. Values only move up (the group id counter wraps like stock world, below), so a range or an epoch
// handed out by one world is never handed out again by a later world, or by a second world at the same time.
//
//   group_id      group and raid ids. World takes them kGroupIdBlock at a time for each zone
//                 (ServerOP_GroupIDReply); raids draw from the same ranges (zone/entity.cpp AddRaid).
//   world_epoch   +1 by each world leader once it holds GET_LOCK('hs_world_leader') (W5-1b).
//   holder_epoch  +1 at each holder process start (W5-1b, W5-4a).
//
// One statement takes a value: UPDATE ... SET value = LAST_INSERT_ID(<new>) WHERE name = ?. The row lock makes it
// atomic across connections and processes, and the new value comes back as the statement's insert id on the same
// connection, so no second query (and no other thread's insert in between) is involved.
//
// The pure parts (SQL text, the range from a taken value, the seed, the wrap) are tested in
// tests/hs_counters_test.h, with MemoryStore standing in for the table; DbStore is the thin wrapper over the SQL.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

class DBcore;

namespace hs::counters {

inline constexpr std::string_view kGroupId     = "group_id";
inline constexpr std::string_view kWorldEpoch  = "world_epoch";
inline constexpr std::string_view kHolderEpoch = "holder_epoch";

// Group ids handed to a zone at a time (stock world/zonelist.cpp handed out 1000).
inline constexpr uint32_t kGroupIdBlock = 1000;

// The largest value the group id counter may reach: 2^31 - 1. Group ids are uint32 in the code, but group_leaders.gid,
// raid_members.raidid and raid_details.raidid are signed 32-bit columns, and this counter, unlike stock world's,
// never starts again at 1 on a world restart, so it must wrap before an id stops fitting them. (It also keeps the
// value inside the 32-bit insert id that DBcore returns, MySQLRequestResult::LastInsertedID.)
inline constexpr uint64_t kGroupIdMax = 0x7FFFFFFFull;

// The migration (custom version 16): the table and its three rows. group_id is seeded with SeedSql's value; the two
// epochs start at 0, so the first world leader is epoch 1.
extern const char* const kCreateSql;

// The group id counter's value after taking `block` ids from `value`. Past kGroupIdMax it wraps to 1 + block (the
// range [1, block]), as stock world did on overflow (stock at 2^32; here at 2^31, see kGroupIdMax). GroupIdTakeSql
// computes the same in SQL.
uint64_t NextGroupIdValue(uint64_t value, uint32_t block = kGroupIdBlock);

// UPDATE hs_counters SET value = LAST_INSERT_ID(...) WHERE name = 'group_id': takes `block` group ids, wrapping as
// NextGroupIdValue does.
std::string GroupIdTakeSql(uint32_t block = kGroupIdBlock);

// UPDATE hs_counters SET value = LAST_INSERT_ID(value + 1) WHERE name = NAME (world_epoch, holder_epoch).
std::string IncrementSql(std::string_view name);

// The group id seed from the live tables: one past the highest id in group_id, group_leaders, raid_members and
// raid_details. Run at every world start before the boot clears (INSERT ... ON DUPLICATE KEY UPDATE
// value = GREATEST(value, seed)), so the counter never sits at or below an id still in those tables, even after a
// stock world or a hand edit used ids the counter did not hand out.
std::string SeedGroupIdSql();

// INSERT IGNORE of the two epoch rows at 0: run with the seed, so a row deleted by hand comes back.
std::string SeedEpochsSql();

// The value SeedGroupIdSql computes, for the tests: max(max ids) + 1, at least 1.
uint64_t GroupIdSeed(uint64_t max_group_id, uint64_t max_group_leader, uint64_t max_raid_member, uint64_t max_raid_detail);

// A range of group ids, both ends included. start 0 means none.
struct Range {
	uint32_t start = 0;
	uint32_t end   = 0;
	bool Valid() const { return start != 0 && end >= start; }
};

// The range a take returned: [taken - block, taken - 1]. Invalid when `taken` cannot be a value the take produces
// (below 1 + block, or above kGroupIdMax).
Range RangeFromTaken(uint64_t taken, uint32_t block = kGroupIdBlock);

// Where the counters live. Each call is one atomic step on the store.
class Store {
public:
	virtual ~Store() = default;
	// Takes `block` group ids; returns the counter's new value, or nothing (DB error, row missing).
	virtual std::optional<uint64_t> TakeGroupIds(uint32_t block) = 0;
	// Adds one to NAME; returns the new value, or nothing.
	virtual std::optional<uint64_t> Increment(std::string_view name) = 0;
	// Makes missing rows and raises group_id to at least the seed from the live tables. False on a DB error.
	virtual bool Seed() = 0;
};

// The hs_counters table through DBcore (world's `database`).
class DbStore : public Store {
public:
	explicit DbStore(DBcore& db) : m_db(db) {}
	std::optional<uint64_t> TakeGroupIds(uint32_t block) override;
	std::optional<uint64_t> Increment(std::string_view name) override;
	bool Seed() override;

private:
	DBcore& m_db;
};

// An in-memory table for the tests. Several allocators sharing one MemoryStore are several worlds sharing one DB.
class MemoryStore : public Store {
public:
	std::map<std::string, uint64_t, std::less<>> rows;
	// What SeedGroupIdSql would read from the live tables.
	uint64_t max_group_id = 0, max_group_leader = 0, max_raid_member = 0, max_raid_detail = 0;
	bool fail = false; // every call fails, as on a DB error

	std::optional<uint64_t> TakeGroupIds(uint32_t block) override;
	std::optional<uint64_t> Increment(std::string_view name) override;
	bool Seed() override;
};

// Hands out group id ranges from a store. A missing row is made (seeded) once and the take retried. A failed take
// gives an invalid range: world then sends the zone nothing, and the zone asks again with its next group.
Range TakeGroupIdRange(Store& store, uint32_t block = kGroupIdBlock);

// Adds one to an epoch counter, seeding a missing row once and retrying. Nothing on failure. (W5-1b and W5-4a use it.)
std::optional<uint64_t> NextEpoch(Store& store, std::string_view name);

// Zone side (zone/worldserver.cpp). A zone asks world for a new range (ServerOP_GroupIDReq) when it has none left or
// is running low (cur > last - kGroupIdLowWater, stock's rule). World answers nothing when the DB gave it no range, so
// the zone also asks again from its process tick, at most every kGroupIdRetryMs, while it is in that state: a range
// that failed at connect is retried before the first group needs it, not by that group (which would be lost).
inline constexpr uint32_t kGroupIdLowWater = 995;
inline constexpr uint32_t kGroupIdRetryMs  = 5000;

// True when [cur, last) has no ids left, or few enough that the zone should ask for more.
bool GroupIdsWanted(uint32_t cur, uint32_t last);

// True when the zone should send ServerOP_GroupIDReq from its tick: ids are wanted and the last request (or the
// connect, which world answers with a range on its own) was at least `retry_ms` ago. Millisecond clocks may wrap.
bool GroupIdRetryDue(uint32_t cur, uint32_t last, uint32_t now_ms, uint32_t last_request_ms,
	uint32_t retry_ms = kGroupIdRetryMs);

} // namespace hs::counters
