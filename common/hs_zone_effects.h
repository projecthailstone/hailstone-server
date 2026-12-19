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

// Zone effects (docs/server/zone-state.md 10.1 and 10.3, slice S5-12): hs_zone_effects (player DB) records what a
// committed unit did to zone state, so a zone loaded from a copy that is behind the DB (a crash takeover, S5-20; a
// rollback load, S5-21) can catch up before its first tick: loot taken from a corpse, an object picked up or dropped,
// an NPC that died (always written: world-ha.md R-W3), merchant stock and world container contents changed, and a
// quest's reward given outside a client packet (a reward credit, so the replayed timer or signal does not give it
// twice). Each row is written inside the unit of the action that caused it, on the same connection (R-W1), with the
// zone's state seq at the write (Zone::GetStateSeq); a load applies the rows above its snapshot's seq, in id order.
//
// Columns per kind (one row each):
//   1 corpse_item_taken  entity_uid the NPC corpse's uid, slot the loot entry's equip slot (as u16), character_id the
//                        looter, item_id and charges; an item_id 0 row with `coin` (copper) is the corpse's coin taken
//   2 object_taken       entity_uid the object's uid, slot its hs_ground_items id (0: a ground spawn), item_id,
//                        character_id the picker
//   3 object_dropped     entity_uid the object's uid, slot its hs_ground_items id, item_id, character_id the dropper
//   4 npc_died           entity_uid the NPC's uid, slot its spawn2 id (0 none), coin the corpse's coin (copper), data
//                        EncodeDeath (the corpse's uid, the NPC type, the corpse's loot as rolled, who may loot it,
//                        its look and place, and its decay and unlock timers at the death)
//   5 merchant_stock     entity_uid the merchant NPC's uid (0 unknown), slot the temporary list's merchant id, item_id
//                        and charges as the list has them now (0: the entry is gone)
//   6 grant              entity_uid the source's uid (the NPC whose event ran, 0 for the zone or a player's event),
//                        slot the event key (EventKey), character_id, and what was given: item_id with charges, or coin
//                        (copper), exp, aa_exp
//   7 container_changed  entity_uid the object's uid, slot the object_contents parent id, character_id the user
//
// Retention (world-ha.md R-W2): a zone prunes its rows only below the seq of the oldest full copy its backup keeps
// (DbPrune, S5-19 calls it); world's sweep (every kSweepEverySeconds, in batches) deletes rows older than
// SweepKeepMinutes(ZoneState:CrashWindowMinutes).
// A zone's seq starts above its highest row at every boot (DbMaxSeq), so a row of an earlier process never counts as
// newer than a later snapshot.
//
// The pure parts (the SQL text, the row parser, the death data, the restore plan and the reward credits) are tested in
// tests/zone_effects_test.h; the Db* calls are thin wrappers, tested live against a test schema
// (ZoneEffectsLiveTest, utils/zone_state/smoke/s5_12_zone_effects_db.sh).

#include "common/types.h"
#include "common/zone_state/zone_records.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

class DBcore;

namespace hs::zone_effects {

// The custom migration (numbered at merge): the table in zone-state.md 14.
extern const char* const kCreateSql;
inline constexpr const char* kTable = "hs_zone_effects";

enum class Kind : uint8 {
	CorpseItemTaken  = 1,
	ObjectTaken      = 2,
	ObjectDropped    = 3,
	NpcDied          = 4,
	MerchantStock    = 5,
	Grant            = 6,
	ContainerChanged = 7,
};
inline constexpr uint8 kKindMin = 1;
inline constexpr uint8 kKindMax = 7;
const char* KindName(Kind kind);
bool ValidKind(uint32 kind);

struct Effect {
	uint64      id = 0; // the row's id (0 before the insert)
	uint32      zone_id = 0;
	uint32      instance_id = 0;
	uint64      zone_seq = 0;
	Kind        kind = Kind::CorpseItemTaken;
	uint64      entity_uid = 0;
	uint32      slot = 0;
	uint32      character_id = 0;
	uint32      item_id = 0;
	int32       charges = 0;
	int64       coin = 0;   // copper
	int64       exp = 0;
	int64       aa_exp = 0;
	std::string data;       // kind 4: EncodeDeath

	bool operator==(const Effect &) const = default;
};

// ---- kind 4's data ---------------------------------------------------------------------------------------------------
//
// A format byte (1), then zone-state record fields (common/zone_state/format.h Fields; tags never reused or retyped):
//   1 corpse_uid varint   2 npc_type_id varint   3 loot nested (kind 1 each, the NPC loot item tags of
//   common/zone_state/schema.h, as the corpse records write them)
//   4 looters bytes (common/zone_state/corpse_records.h PackLooters: who may loot until the unlock timer fires)
//   5 placed bool (tags 6-19 hold the corpse's look and place: a load makes the corpse from them, also when the NPC
//   is not in its copy)   6 name bytes (Corpse::corpse_name)   7 x 8 y 9 z 10 heading float   11 race 12 gender
//   13 class 14 deity 15 level 16 texture 17 helm_texture varint   18 size float   19 use_model varint
//   20 died_at_ms varint (the wall clock, Unix ms: a takeover runs in another process, maybe on another host)
//   21 decay_ms 22 unlock_ms varint (the corpse's decay and unlock timers left at the death; kTimerOff: off)

inline constexpr uint8  kDeathFormat = 1;
inline constexpr uint32 kTimerOff    = 0xFFFFFFFF; // Timer::GetRemainingTime of a disabled timer

struct DeathData {
	uint64                                         corpse_uid = 0; // 0: the NPC left no corpse
	uint32                                         npc_type_id = 0;
	std::vector<hs::zone_state::NpcLootItemRecord> loot;           // the corpse's loot as rolled, in its list order
	std::vector<uint32>                            looters;        // Corpse::m_allowed_looters, trailing 0s cut
	// The corpse's look and place at the death (placed false: not recorded; the load then makes the corpse from the
	// NPC of its copy, where the copy has it, or not at all).
	bool        placed = false;
	std::string name;
	float       x = 0.0f;
	float       y = 0.0f;
	float       z = 0.0f;
	float       heading = 0.0f;
	uint32      race = 0;
	uint32      gender = 0;
	uint32      class_id = 0;
	uint32      deity = 0;
	uint32      level = 0;
	uint32      texture = 0;
	uint32      helm_texture = 0;
	float       size = 0.0f;
	uint32      use_model = 0;
	uint64      died_at_ms = 0; // 0: not recorded (the load keeps the new corpse's own timers)
	uint32      decay_ms = 0;
	uint32      unlock_ms = 0;

	bool operator==(const DeathData &) const = default;
};
std::string EncodeDeath(const DeathData &d);
// False with a reason on an unknown format or malformed fields.
bool DecodeDeath(std::string_view bytes, DeathData &out, std::string &error);

// What a corpse made again from a kind 4 row at `now_ms` (Unix ms) gets: its decay and unlock timers run on from the
// death (the time between the death and the load counts), and its looters stay only while the unlock timer has not
// fired (the corpse's own Process clears them when it does).
struct CorpseTimes {
	bool   known = false;        // died_at_ms recorded: the rest applies; false: keep the new corpse's own timers
	bool   decayed = false;      // the corpse would be gone by now: not made
	uint32 decay_left_ms = 0;    // kTimerOff: off
	uint32 unlock_left_ms = 0;   // kTimerOff: off (the looters stay)
	bool   keep_looters = true;
};
CorpseTimes CorpseTimesAt(const DeathData &d, uint64 now_ms);

// ---- reward credits (10.3) -------------------------------------------------------------------------------------------

// The event key of a grant's source event: FNV-1a (32 bits) of "<event id>:<name>", where the name is the timer's or
// the signal's (empty for other events, whose data names entity ids that a load changes).
uint32 EventKey(uint32 event_id, std::string_view name);

// One grant: what a unit not opened by a client packet gave a player.
struct Grant {
	uint64 source_uid = 0;
	uint32 event_key = 0;
	uint32 character_id = 0;
	uint32 item_id = 0;
	int32  charges = 0;
	int64  coin = 0;
	int64  exp = 0;
	int64  aa_exp = 0;

	bool operator==(const Grant &) const = default;
};
// The kind 6 row of a grant (zone, instance and seq are the caller's).
Effect GrantEffect(const Grant &g);
Grant GrantOf(const Effect &e);

// The credits a load arms from kind 6 rows above its snapshot's seq. A grant that matches one (same source, event key,
// character and the same thing given) is skipped and the credit used up; credits expire after
// ZoneState:ReplayCreditSeconds. Not thread safe: one per zone thread.
class CreditBook {
public:
	// Adds a credit per kind 6 row; returns how many. `now_ms` and `lifetime_ms` on any steady clock.
	size_t Arm(const std::vector<Effect> &rows, uint64 now_ms, uint64 lifetime_ms);
	// True when a live credit matches: it is used up and the grant must be skipped.
	bool Take(const Grant &g, uint64 now_ms);
	// Drops the expired credits; returns how many.
	size_t Expire(uint64 now_ms);
	size_t size() const { return credits_.size(); }
	bool empty() const { return credits_.empty(); }
	void Clear() { credits_.clear(); }

private:
	struct Credit {
		Grant  grant;
		uint64 expires_ms = 0;
	};
	std::deque<Credit> credits_;
};

// What a zone thread knows when a grant happens (zone/zone_effects.cpp keeps one per zone thread): whether a client
// packet is being handled (Client::HandlePacket) and which quest or add-on event runs (the innermost), and the credits
// a load armed. Decide says what the grant is.
class GrantContext {
public:
	struct Source {
		bool   on = false;
		uint64 uid = 0;
		uint32 key = 0;
	};
	void EnterPacket() { ++packet_depth_; }
	void LeavePacket() { --packet_depth_; }
	// The event's source uid, and its key (EventKey of the event id and `name`: the timer's or signal's name, empty for
	// other events). Returns the source it replaces, for LeaveSource.
	Source EnterSource(uint64 source_uid, uint32 event_id, std::string_view name);
	void LeaveSource(const Source &previous) { source_ = previous; }

	enum class Decision : uint8 {
		NotAGrant, // no event runs, or a client packet is being handled: no row, hand it out
		Write,     // a grant: write its kind 6 row (`g` now names the source and event key) and hand it out
		Skip,      // a credit of the load matched it: the player already has it, do not hand it out again
	};
	// `g`: the character and what is given; the source and event key are filled in.
	Decision Decide(Grant &g, uint64 now_ms);

	CreditBook &credits() { return credits_; }
	const Source &source() const { return source_; }
	int packet_depth() const { return packet_depth_; }

private:
	int        packet_depth_ = 0;
	Source     source_;
	CreditBook credits_;
};

// ---- the restore plan (10.1, 9.4, 11.3) ------------------------------------------------------------------------------

// What a load does with the rows above its snapshot's seq, in id order. A kind 4 death carries its corpse's loot with
// the kind 1 rows for that corpse uid already taken out (and its coin when a coin row took it), so those kind 1 rows
// are not steps of their own. A merchant's and a container's reloads are done once each (at the place of the last row).
struct Step {
	Kind      kind = Kind::CorpseItemTaken;
	Effect    row;
	DeathData death; // kind 4
	int64     corpse_coin = 0; // kind 4: the coin the corpse is made with
};
struct RestorePlan {
	std::vector<Step>        steps;
	std::vector<Effect>      credits;  // kind 6 rows, for CreditBook::Arm
	std::vector<std::string> notes;    // rows skipped (malformed data, an unknown kind)
	uint64                   max_seq = 0; // the highest zone_seq seen (the zone's seq continues above it)
};
RestorePlan PlanRestore(std::vector<Effect> rows, uint64 snapshot_seq);

// ---- rows and SQL ----------------------------------------------------------------------------------------------------

// The statements (pure; data goes in as a hex literal).
std::string InsertSql(const Effect &e);
// Rows of one zone and instance with zone_seq above `above_seq`, in id order, data as hex.
std::string LoadSql(uint32 zone_id, uint32 instance_id, uint64 above_seq);
std::string MaxSeqSql(uint32 zone_id, uint32 instance_id);
// Deletes one zone and instance's rows below `below_seq` (at most `limit`).
std::string PruneSql(uint32 zone_id, uint32 instance_id, uint64 below_seq, uint32 limit);
// world's sweep: rows older than `keep_minutes` by the DB's clock, at most `limit` per statement.
std::string SweepSql(uint32 keep_minutes, uint32 limit);

// world's sweep runs every kSweepEverySeconds; each run deletes in batches of kSweepBatch rows while a batch deletes the
// full batch (it has not caught up), at most kSweepMaxBatches batches and kSweepBudgetMs of the world loop's time.
inline constexpr uint32 kSweepEverySeconds = 60;
inline constexpr uint32 kSweepBatch        = 5000;
inline constexpr uint32 kSweepMaxBatches   = 20;
inline constexpr uint64 kSweepBudgetMs     = 250;
// Runs `batch` (one statement deleting at most `limit` rows; returns the rows deleted, -1 on a failure) again while
// it deletes the full limit, `max_batches` times at most and while `elapsed_ms()` is below `budget_ms`. Returns the
// rows deleted, -1 when a batch failed and none were.
int64 SweepBatches(const std::function<int64()> &batch, uint32 limit, uint32 max_batches, uint64 budget_ms,
	const std::function<uint64()> &elapsed_ms);

// How long world's sweep keeps rows: the crash window plus the age of the oldest full copy a backup keeps (30 minutes,
// zone-state.md 8.1) plus a margin of five, so the rollback load always finds the rows back to its copy (R-W2).
inline constexpr uint32 kOldestFullMinutes = 30;
inline constexpr uint32 kSweepMarginMinutes = 5;
uint32 SweepKeepMinutes(uint32 crash_window_minutes);

// One row of LoadSql's result, from its columns as text (null columns as nullptr). False on a malformed column.
bool ParseRow(const char *const *columns, size_t count, Effect &out);

// ---- the calls the zone makes (on the zone's connection, inside whatever unit is open) ------------------------------

// Inserts the row and makes the zone a participant of the open unit (zone-state.md 9.2: the zone-epoch fence, S5-13).
// False when the insert failed (it logs through DBcore; inside a unit a unit error fails the unit with it).
bool DbWrite(DBcore &db, const Effect &e);
// The rows above `above_seq` (zone_id and instance_id filled in). False with a reason when the statement failed;
// malformed rows are left out with a reason in `error`, the call still succeeds.
bool DbLoad(DBcore &db, uint32 zone_id, uint32 instance_id, uint64 above_seq, std::vector<Effect> &out,
	std::string &error);
// The highest zone_seq of the zone's rows (0: none). False when the statement failed.
bool DbMaxSeq(DBcore &db, uint32 zone_id, uint32 instance_id, uint64 &out);
// PruneSql; the rows deleted, -1 on a failure.
int64 DbPrune(DBcore &db, uint32 zone_id, uint32 instance_id, uint64 below_seq, uint32 limit = 10000);
// SweepSql in batches (SweepBatches with the kSweep* numbers); the rows deleted, -1 on a failure.
int64 DbSweep(DBcore &db, uint32 keep_minutes, uint32 limit = kSweepBatch, uint32 max_batches = kSweepMaxBatches,
	uint64 budget_ms = kSweepBudgetMs);

} // namespace hs::zone_effects
