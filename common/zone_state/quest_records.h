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

// The quest manager's timers as records (docs/server/zone-state.md 3.9, 5.2 section 18; slice S5-7). The quest
// manager (zone/questmgr.h, one per zone thread) keys its timers and paused timers by the owner's entity uid, so a
// timer names its owner the way every saved field does (rule 1). The structs here are plain data: QuestManager fills
// them and applies them back (zone/zone_state_quest.cpp); this file turns them into records and back, and decides
// which live mob a saved owner is, and knows no zone code.
//
// Section 18 holds:
// - kind 1 (quest_owner), uid = the owner's entity uid: the owner's entity id, its character id (a player) or
//   encounter name (an encounter), its running timers in the order they fire, and its paused timers in order.
// - kind 2 (quest_signals), uid = kQuestSignalsUid: the queued signal timers (eq.signal with a delay), in list order.
// A running timer is saved whole (rule 2: remaining ms against the clock of the moment); a paused one is its frozen
// remaining ms.

#include "common/timer.h"
#include "common/types.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"

#include <map>
#include <string>
#include <vector>

namespace hs::zone_state {

class StateBuilder;

using QuestTimerState = Timer::SavedState;

struct QuestTimerRecord {
	std::string     name;
	QuestTimerState timer;
	bool operator==(const QuestTimerRecord &) const = default;
};

struct QuestPausedRecord {
	std::string name;
	uint32      remaining_ms = 0;
	bool operator==(const QuestPausedRecord &) const = default;
};

struct QuestOwnerRecord {
	uint16      entity_id = 0;
	uint32      character_id = 0; // a player's, else 0
	std::string encounter;        // an encounter's name, else empty
	std::vector<QuestTimerRecord>  timers; // in the order the quest manager checks them
	std::vector<QuestPausedRecord> paused; // in the order they were paused
	bool operator==(const QuestOwnerRecord &) const = default;
};

struct QuestSignalRecord {
	int32           npc_id = 0; // the NPC type id signalled
	int32           signal_id = 0;
	QuestTimerState timer;
	bool operator==(const QuestSignalRecord &) const = default;
};

struct QuestState {
	std::map<uint64, QuestOwnerRecord> owners;  // by the owner's entity uid
	std::vector<QuestSignalRecord>     signals; // in list order

	bool operator==(const QuestState &) const = default;
};

inline constexpr uint64 kQuestSignalsUid = ContentUid(kKindQuestSignals, 0);

// One record's fields. Exposed for tests.
Fields EncodeQuestOwner(const QuestOwnerRecord &r);
Fields EncodeQuestSignals(const std::vector<QuestSignalRecord> &signals);

// Adds section 18 to `builder`: one record per owner with a running or paused timer, and the signal record when a
// signal is queued.
void AddQuest(StateBuilder &builder, const QuestState &state);

// Reads section 18 of a parsed blob. A record kind this build does not know is skipped and named in `skipped`. False on
// a malformed record: a field of the wrong wire type, a timer without its timer record, an owner uid with the content
// bit, a signal record at another uid.
bool ReadQuest(const Blob &blob, QuestState &out, std::vector<std::string> &skipped, std::string &error);

// ---------------------------------------------------------------------------------------------------------------------
// Which live mob a saved owner is, at a load (zone/zone_state_quest.cpp runs this on the zone's mobs and encounters).

struct QuestOwnerLive {
	uint64      uid = 0;
	uint16      entity_id = 0;
	uint32      character_id = 0; // a player's, else 0
	std::string encounter;        // an encounter's name, else empty
	bool        has_timers = false; // holds running or paused quest timers now
	// What it holds is kept when the state names it not: the state does not carry this kind of owner yet, so a
	// missing record does not mean "no timers". Set for every mob that is not an encounter or an NPC the entity load
	// carries (ZoneAccess::CarriedNpc): players until S5-16; pets, swarm pets, bots, mercs and horses until S5-5;
	// auras until S5-6; an NPC with no type or on its way out.
	bool        keep_unnamed = false;
};

enum class QuestOwnerBy : uint8 { kUid, kCharacter, kEncounter };

struct QuestOwnerPlan {
	struct Pair {
		uint64       record_uid = 0;
		size_t       live = 0;
		QuestOwnerBy by = QuestOwnerBy::kUid;
	};
	std::vector<Pair>   pairs;   // in record uid order
	std::vector<uint64> dropped; // record uids no live mob is (their timers are dropped, with a note)
	std::vector<size_t> cleared; // live owners with timers the state does not name: their timers go (the state had none)
	std::vector<size_t> kept;    // live owners with timers the state does not name, kept (keep_unnamed)
};

// A record pairs with the live mob of the same uid first (the same boot's state, or an NPC the entity load gave its
// saved uid); then a player's record with the player of that character id; then an encounter's with the encounter of
// that name (a new boot gives both new uids). Each pass runs over every record before the next, so a uid match is
// never taken by another record's weaker match; a live mob pairs at most once.
QuestOwnerPlan PlanQuestOwners(const std::vector<QuestOwnerLive> &live, const std::map<uint64, QuestOwnerRecord> &records);

// What a load does to the quest manager's running and paused timer lists (QuestManager::ApplyZoneState), on plain
// data, in this order:
//  1. a running timer is keyed by its mob's uid now (the entity load may have given a live NPC its saved uid); one
//     whose mob is gone (`running_mob_uid` 0) goes;
//  2. a paused timer whose key no live owner holds now goes (an NPC re-keyed by the entity load, whose record decides
//     its timers, or a mob already gone: nothing could resume it);
//  3. each live owner's has_timers is worked out from what is left, and the owners are paired (PlanQuestOwners);
//  4. the running and paused timers of every paired or cleared owner go: the caller then adds each paired record's
//     timers under its live owner's uid (owners[pair.live].uid).
struct QuestListsPlan {
	QuestOwnerPlan       owners;
	std::vector<uint64>  running_key; // per running timer: its key from now on, 0 = it goes
	std::vector<uint8>   keep_paused; // per paused timer: 1 = it stays (under its key)
};

// `owners`: every mob and encounter here after the entity load (has_timers is ignored: worked out here).
// `running_mob_uid`: per running timer in list order, its mob's uid now (0 = no mob). `paused_key`: per paused timer in
// list order, the uid it is filed under.
QuestListsPlan PlanQuestLists(std::vector<QuestOwnerLive> owners, const std::vector<uint64> &running_mob_uid,
	const std::vector<uint64> &paused_key, const std::map<uint64, QuestOwnerRecord> &records);

} // namespace hs::zone_state
