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

// Corpses and short-lived entities as records (docs/server/zone-state.md 3.4, 3.5, 5.2 sections 9 and 12; slice
// S5-6): NPC corpses with their loot, coin, decay and unlock timers, who may loot, the looter in progress and the uid of
// the NPC that died; the runtime fields of player corpses (the player DB holds their items, coin and place); beacons
// (the centre of a rain spell); auras with their owner, timers and the mobs they cast on; encounters (the C++ entity,
// by name: the Lua side is S5-9's). The structs are plain data: zone/zone_state_corpses.cpp fills them from the live
// zone and puts them back; this file turns them into records and back and knows no zone code.
//
// Every record's uid is its entity's uid. A writer that speaks for these entities writes section 9 even when empty and
// section 12 at minor 2 or more, so a reader tells "none" from "not known to the writer" (a state from before S5-6),
// which leaves the loading zone's corpses, beacons, auras and encounters alone. Other mobs are MobRefs (npc_ai_records.h).
// Timers follow rule 2 (remaining ms, Settled when past due).

#include "common/types.h"
#include "common/zone_state/format.h"
#include "common/zone_state/npc_ai_records.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace hs::zone_state {

constexpr size_t kCorpseLooterSlots = 72; // MAX_LOOTERS (zone/corpse.h); checked in zone/zone_state_corpses.cpp

// Who may loot a corpse (Corpse::m_allowed_looters): character ids by slot, 0 for an empty slot. Carried as the slots
// up to the last one in use.
using LooterSlots = std::vector<uint32>;
std::string PackLooters(const LooterSlots &slots); // varints, trailing empty slots cut
bool UnpackLooters(std::string_view in, LooterSlots &out, std::string &error);

// ---------------------------------------------------------------------------------------------------------------------
// Section 9 kind 1: an NPC corpse. Its loot, coin and look are its own (the NPC is gone), so all of it is carried.

struct NpcCorpseRecord {
	uint16      entity_id = 0;
	uint32      npc_type_id = 0;
	uint64      npc_uid = 0;    // the uid of the NPC that died (zone-state.md 3.4; hs_zone_effects kind 4 names it)
	std::string name;           // Corpse::corpse_name: the NPC's name at its death (the entity name is made from it)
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
	std::vector<NpcLootItemRecord>     loot_items; // in the corpse's list order
	uint32      copper = 0;
	uint32      silver = 0;
	uint32      gold = 0;
	uint32      platinum = 0;
	TimerState  decay_timer;    // the corpse goes when it fires
	TimerState  unlock_timer;   // m_corpse_delay_timer: until it fires only the looters below may loot
	LooterSlots looters;
	bool        locked = false; // #corpse lock
	int32       player_kill_item = 0;
	MobRef      looter;         // a player looting it now (none: nobody)
	uint32      loot_request_type = 0; // LootRequestType of that looter's request
	std::map<std::string, std::string> entity_variables;

	bool operator==(const NpcCorpseRecord &) const = default;
};

// Section 9 kind 2: a player corpse's runtime fields. Its items, coin, place and rez experience are the player DB's
// (character_corpses); a load finds the corpse the zone loaded from the DB by its corpse DB id and puts these in.
struct PlayerCorpseRecord {
	uint16      entity_id = 0;
	uint32      corpse_db_id = 0;
	uint32      character_id = 0;
	TimerState  decay_timer;
	TimerState  rez_timer;       // m_corpse_rezzable_timer
	TimerState  graveyard_timer;
	TimerState  unlock_timer;
	LooterSlots looters;
	bool        locked = false;
	MobRef      looter;
	uint32      loot_request_type = 0;
	bool        rezzed = false;
	uint32      remaining_rez_ms = 0; // m_remaining_rez_time
	bool        owner_online = false;
	uint32      consent_group_id = 0;
	uint32      consent_raid_id = 0;
	uint32      consent_guild_id = 0;
	std::vector<std::string> consent_names; // in the corpse's order

	bool operator==(const PlayerCorpseRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Section 12 kind 2: a beacon, the invisible centre of a rain spell (zone/beacon.h).

constexpr int32 kBeaconNoSpell = 0xFFFF;  // Beacon::Beacon: spell_id UINT16_MAX
constexpr int32 kBeaconMaxTargets = 4;    // Beacon::Beacon

struct BeaconRecord {
	uint16     entity_id = 0;
	float      x = 0.0f;
	float      y = 0.0f;
	float      z = 0.0f;
	float      heading = 0.0f;
	TimerState remove_timer;     // the beacon goes when it fires (disabled: a permanent beacon)
	int32      spell_id = kBeaconNoSpell;
	int32      resist_adjust = 0;
	int32      iterations = 0;   // waves of the spell left
	TimerState spell_timer;      // the next wave
	int32      max_targets = kBeaconMaxTargets;
	MobRef     caster;

	bool operator==(const BeaconRecord &) const = default;
};

// Section 12 kind 3: an aura (zone/aura.h): an NPC its owner's spell made, kept in the owner's aura or trap list. Its
// type, distance, movement and how it pulses come from the auras content row of its aura spell and are made again
// from it; the record carries what play changed.
struct AuraStateRecord {
	uint16      entity_id = 0;
	int32       aura_spell_id = 0; // Aura::aura_id: the spell that made it (the auras row)
	int32       spell_id = 0;      // the spell it casts
	MobRef      owner;
	bool        trap = false;      // in the owner's trap list (not its aura list)
	float       x = 0.0f;
	float       y = 0.0f;
	float       z = 0.0f;
	float       heading = 0.0f;
	TimerState  remove_timer;
	TimerState  cast_timer;
	std::vector<MobRef> casted_on; // the mobs it cast on, ascending entity id (a buff it cast fades when it goes)
	std::string name;              // the entity name the clients know
	int32       icon = 0;          // the icon in the owner's aura window

	bool operator==(const AuraStateRecord &) const = default;
};

// Section 12 kind 6: an encounter (zone/encounter.h), the entity quest scripts register encounter events on. Carried
// by name; its Lua side (registrations, the script's state) is S5-9's.
struct EncounterRecord {
	uint16      entity_id = 0;
	std::string name;

	bool operator==(const EncounterRecord &) const = default;
};

struct ShortLivedState {
	bool has_corpses = false;     // section 9 present: the writer spoke for corpses
	bool has_short_lived = false; // section 12 at minor 2 or more: the writer spoke for beacons, auras, encounters
	std::map<uint64, NpcCorpseRecord>    npc_corpses;    // by entity uid
	std::map<uint64, PlayerCorpseRecord> player_corpses; // by entity uid
	std::map<uint64, BeaconRecord>       beacons;        // by entity uid
	std::map<uint64, AuraStateRecord>    auras;          // by entity uid
	std::map<uint64, EncounterRecord>    encounters;     // by entity uid

	bool operator==(const ShortLivedState &) const = default;
};

// The section 12 minor from which a state speaks for beacons, auras and encounters.
constexpr uint8 kTrapsMinorShortLived = 2;

// Whether a section 12 record kind is one of this file's (ReadZoneLevel leaves them to ReadShortLived).
bool IsShortLivedKind(uint32 kind);

Fields EncodeNpcCorpse(const NpcCorpseRecord &r);
Fields EncodePlayerCorpse(const PlayerCorpseRecord &r);
Fields EncodeBeacon(const BeaconRecord &r);
Fields EncodeAura(const AuraStateRecord &r);
Fields EncodeEncounter(const EncounterRecord &r);

// Adds every record (sections 9 and 12) and states both sections.
void AddShortLived(StateBuilder &builder, const ShortLivedState &state);

// Reads section 9 and section 12's kinds 2, 3 and 6. An unknown kind in section 9 is skipped and named in `skipped`.
// False on a malformed record or a uid twice.
bool ReadShortLived(const Blob &blob, ShortLivedState &out, std::vector<std::string> &skipped, std::string &error);

// ---------------------------------------------------------------------------------------------------------------------
// Pairing a state's entities with a running zone's for a load in place (zone/zone_state_corpses.cpp), free of zone
// code so the tests run the zone's rules: the same uid first (a load of this boot's own state), then the same key in
// entity id order on both sides (NPC corpses: NPC type and name; beacons: spell; auras: owner and aura spell;
// encounters: name). A key of "" pairs by uid only. Live entities left over are in `remove`, records left over in
// `create`.
struct ShortLivedLive {
	uint64      uid = 0;
	uint16      entity_id = 0;
	std::string key;
};
struct ShortLivedSaved {
	uint64      uid = 0;
	uint16      entity_id = 0;
	std::string key;
};
struct ShortLivedPairing {
	std::vector<std::pair<size_t, uint64>> pairs;  // live index, record uid
	std::vector<size_t>                    remove; // live indexes, ascending
	std::vector<uint64>                    create; // record uids, ascending
};
ShortLivedPairing PairShortLived(const std::vector<ShortLivedLive> &live, const std::vector<ShortLivedSaved> &saved);

// The pairing keys.
std::string NpcCorpseKey(uint32 npc_type_id, const std::string &name);
std::string BeaconKey(int32 spell_id);
// An aura's owner as the load resolves it before the entities are re-keyed: the owner's entity id here (0: none).
std::string AuraKey(uint16 owner_entity_id, int32 aura_spell_id);
std::string EncounterKey(const std::string &name);

// An NPC loot item's fields (the S5-3 NPC loot item tags) and back; shared with hs_zone_effects' kind 4 data (S5-12).
Fields LootItemFields(const NpcLootItemRecord &i);
NpcLootItemRecord LootItemOf(const FieldView &e);

} // namespace hs::zone_state
