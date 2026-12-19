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

// Pets, swarm pets, bots, mercenaries and bot heal rotations as records (docs/server/zone-state.md 3.3, 5.2 section
// 5 kinds 2-6; slice S5-5). The structs here are plain data: zone/zone_state_companions.cpp fills them from the live
// zone and applies them back; this file turns them into records and back, and holds the pure matching rules a load in
// place uses, so the unit tests run the same code the zone does.
//
// - A pet (kind 2) and a swarm pet (kind 3) are NPCs: each carries S5-3's NPC core as one nested kind-1 record (against
//   the pet's own type data, NpcRecord::type_hash), and their buffs, hate lists and AI are S5-4's sections 6-8 under
//   the same uid. A pet adds its owner, pet type, power, spell, orders and flags; a swarm pet its owner, target and the
//   time it has left.
// - A bot (kind 4) and a merc (kind 5) are the player's: their items and stats are in the player DB, so the record is
//   a small core (vitals, place, appearance, entity variables) plus what only the zone knows: bot flags, the bot's
//   spell and discipline timers (bot_timers) and its spells' next casts, a merc's spell timers and next casts. Their
//   buffs, hate and AI are sections 6-8 too.
// - A heal rotation (kind 6) is the bots' shared HealRotation: members, targets, settings and its clock values.
//
// Process-clock values are "remaining ms" or "age ms" (rule 2): a deadline already passed is left out (it means the
// same as no deadline), so a state at rest does not change between two saves.

#include "common/types.h"
#include "common/zone_state/format.h"
#include "common/zone_state/npc_ai_records.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace hs::zone_state {

// Who owns a pet (Mob::ownerid). Player-side owners keep their pets across a restart through the player DB (a client's
// pet is remade from character_pet_info at zone-in, a bot's by the bot); an NPC's pet lives only in the zone.
enum class OwnerKind : uint32 { kNpc = 0, kClient = 1, kBot = 2, kMerc = 3 };

constexpr uint32 kPetTypeCharmed = 3;   // PetType::Charmed (common/emu_constants.h); checked in the zone code
constexpr uint32 kPetTypeNone    = 255; // PetType::None

// ---------------------------------------------------------------------------------------------------------------------
// Section 5 kind 2: a pet.

struct PetRecord {
	NpcRecord core;                 // nested kind 1 (tag 1): S5-3's NPC record of the pet
	MobRef    owner;
	OwnerKind owner_kind = OwnerKind::kNpc;
	uint32    pet_type = kPetTypeNone; // Mob::type_of_pet; Charmed: an NPC of the zone charmed by its owner
	int32     pet_power = 0;
	int32     spell_id = 0;         // NPC::pet_spell_id: the spell that made it (MakePoweredPet's pet type)
	uint32    pet_order = 0;        // Mob::m_pet_order (PetOrder::Follow 0)
	uint32    previous_pet_order = 0;
	bool      taunting = false;
	bool      held = false;
	bool      gheld = false;
	bool      nocast = false;
	bool      focused = false;
	bool      pet_stop = false;
	bool      pet_regroup = false;
	MobRef    target_lock;          // Mob::pet_targetlock_id

	bool charmed() const { return pet_type == kPetTypeCharmed; }
	// A pet of a client, bot or merc that is not charmed: the player brings it back, the load updates it in place.
	bool player_side() const { return owner_kind != OwnerKind::kNpc && !charmed(); }
	bool operator==(const PetRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Section 5 kind 3: a swarm pet (NPC::swarmInfoPtr).

struct SwarmPetRecord {
	NpcRecord  core;
	MobRef     owner;                          // SwarmPet::owner_id
	MobRef     target;                         // SwarmPet::target (a target-locked swarm pet)
	TimerState duration = DisabledTimer(0);    // SwarmPet::duration: when it goes
	TimerState swarm_timer = DisabledTimer(100); // NPC::swarm_timer: polls the duration (NPC::NPC: 100, disabled)
	MobRef     target_lock;                    // Mob::pet_targetlock_id

	bool operator==(const SwarmPetRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Bots and mercs: the small core both carry.

struct CompanionCore {
	uint16      entity_id = 0;
	std::string name;
	float       x = 0.0f;
	float       y = 0.0f;
	float       z = 0.0f;
	float       heading = 0.0f;
	int64       hp = 0;
	int64       mana = 0;
	int64       endurance = 0;
	uint32      appearance = 0; // EmuAppearance, eaStanding 0
	std::map<std::string, std::string> entity_variables;

	bool operator==(const CompanionCore &) const = default;
};

// A spell's next cast (Bot::AIBot_spells[index].time_cancast, Merc::merc_spells[index].time_cancast), with the spell
// id so a load into a list that differs puts it on the same spell or not at all. Only deadlines still ahead.
struct CompanionSpellRecord {
	uint32 index = 0;
	int32  spell_id = 0;
	int32  remaining_ms = 0;

	bool operator==(const CompanionSpellRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Section 5 kind 4: a bot.

// Bot::bot_timers: a spell's recast, a discipline's reuse or an item's reuse, while still ahead.
struct BotTimerRecord {
	uint32 timer_id = 0;
	int32  remaining_ms = 0;
	uint32 recast_ms = 0;
	bool   is_spell = false;
	bool   is_disc = false;
	int32  spell_id = 0;
	bool   is_item = false;
	uint32 item_id = 0;

	bool operator==(const BotTimerRecord &) const = default;
};

struct BotRecord {
	uint32        bot_id = 0;
	uint32        owner_character_id = 0;
	CompanionCore core;
	bool          guard = false;
	bool          hold = false;
	bool          attack = false;
	bool          pull = false;
	bool          pulling = false;
	bool          returning = false;
	bool          pause_ai = false;
	std::vector<BotTimerRecord>       timers; // in the bot's list order
	std::vector<CompanionSpellRecord> spells; // ascending index

	bool operator==(const BotRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Section 5 kind 5: a merc.

// Merc::timers (by timer id): a spell's or discipline's shared recast timer, while still ahead.
struct MercTimerRecord {
	uint32 timer_id = 0;
	uint32 type = 0; // 1 spell, 2 discipline
	int32  spell_id = 0;
	int32  remaining_ms = 0;

	bool operator==(const MercTimerRecord &) const = default;
};

struct MercRecord {
	uint32        merc_id = 0;
	uint32        owner_character_id = 0;
	CompanionCore core;
	std::vector<CompanionSpellRecord> spells; // ascending index
	std::vector<MercTimerRecord>      timers; // ascending timer id

	bool operator==(const MercRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Section 5 kind 6: a bot heal rotation (zone/heal_rotation.h). Members by bot id, targets as mob references.

constexpr uint32 kHealRotationArmorTypes = 5; // ARMOR_TYPE_COUNT (zone/heal_rotation.h); checked in the zone code

struct HealRotationRatio {
	uint32 armor_type = 0;
	float  safe = 0.0f;
	float  critical = 0.0f;

	bool operator==(const HealRotationRatio &) const = default;
};

struct HealRotationRecord {
	std::vector<uint32> members; // bot ids, the member pool's order (the first is the record's key)
	std::vector<uint32> cycle;   // bot ids, the casting cycle's order
	std::vector<MobRef> targets; // the target pool's order
	MobRef hot_target;
	uint32 interval_ms = 5000;   // CASTING_CYCLE_DEFAULT_INTERVAL
	bool   fast_heals = false;
	bool   adaptive_targeting = false;
	bool   casting_override = false;
	bool   casting_target_poke = true;
	bool   active_heal_target = false;
	bool   active = false;
	bool   hot_active = false;
	bool   consumed = false;
	uint32 creation_age_ms = 0;
	uint32 last_heal_age_ms = 0;
	int32  next_cast_ms = 0;     // remaining; 0 when ready (passed)
	int32  next_poke_ms = 0;
	uint32 stats_begin_age_ms = 0;
	std::vector<HealRotationRatio> ratios; // every armor type, ascending

	bool operator==(const HealRotationRecord &) const = default;
};

inline uint64 HealRotationUid(uint32 first_member_bot_id) { return ContentUid(kKindHealRotation, first_member_bot_id); }

// ---------------------------------------------------------------------------------------------------------------------
// The whole section-5 companion state, by uid.

struct CompanionState {
	std::map<uint64, PetRecord>          pets;
	std::map<uint64, SwarmPetRecord>     swarm_pets;
	std::map<uint64, BotRecord>          bots;
	std::map<uint64, MercRecord>         mercs;
	std::map<uint64, HealRotationRecord> heal_rotations;

	bool empty() const
	{
		return pets.empty() && swarm_pets.empty() && bots.empty() && mercs.empty() && heal_rotations.empty();
	}
	bool operator==(const CompanionState &) const = default;
};

Fields EncodePet(const PetRecord &r);
Fields EncodeSwarmPet(const SwarmPetRecord &r);
Fields EncodeBot(const BotRecord &r);
Fields EncodeMerc(const MercRecord &r);
Fields EncodeHealRotation(const HealRotationRecord &r);

// Adds the records of section 5 kinds 2-6.
void AddCompanions(StateBuilder &builder, const CompanionState &state);

// Reads section 5 kinds 2-6 of a parsed blob (kind 1 is ReadZoneLevel's). False on a malformed record, a heal
// rotation whose uid is not its first member's, or a bot or merc id twice.
bool ReadCompanions(const Blob &blob, CompanionState &out, std::string &error);

// ---------------------------------------------------------------------------------------------------------------------
// Pairing a state's companions with a running zone's for a load in place (zone/zone_state_companions.cpp). Pure, so
// the unit tests run the same rules.
//
// Bots by bot id and mercs by merc id: a live one the state does not have stays (its owner spawned it), and a record
// with no live bot or merc is not made (its owner spawns it from the player DB), with a note. Swarm pets by uid: a load
// of this boot's own state; anything else is made from its record (a restart lost them) or removed (the state had
// none). Pets: by uid first; then a pet record to the pet its owner here has (the owner found by the state's
// references: a client by character id, a bot or merc by its saved uid, which the load gave it first, an NPC by the
// uid the NPC load gave it); a player-side pet the state does not have stays, an NPC-side one goes; a record whose
// owner is here with no pet is made.
struct CompanionLive {
	uint64 uid = 0;
	uint32 kind = 0;          // kKindPet or kKindSwarmPet
	uint64 owner_uid = 0;     // the owner's uid here (after the load gave the owner its saved uid), 0: none
	bool   player_side = false; // a pet of a client, bot or merc, not charmed (stays when the state lacks it)
};
struct CompanionMatch {
	std::vector<std::pair<size_t, uint64>> pairs;  // live index, record uid
	std::vector<size_t>                    remove; // live indexes (not player-side), ascending
	std::vector<size_t>                    keep;   // live player-side pets the state lacks, ascending
	std::vector<uint64>                    create; // record uids, ascending
};
// `owner_here`: a record's owner as found in the loading zone, by the uid it has there now (0: not found). Called for
// pet records only.
CompanionMatch MatchCompanions(const std::vector<CompanionLive> &live, const CompanionState &state,
	const std::map<uint64, uint64> &owner_here);

// Which records an NPC in the NPC list is carried as: an S5-3 NPC (kind 1), an S5-5 pet or swarm pet (kind 2 or 3), or
// neither. Never both: an NPC with swarm info or an owner is a companion even when its owner is gone (a swarm pet a load
// could not tie to its owner), so a section never holds one uid twice. ZoneAccess::CarriedNpc and CompanionNpc
// (zone/zone_state.cpp, zone/zone_state_companions.cpp) fill the facts from the live NPC.
struct CarryFacts {
	bool usable      = false; // has an entity id, is not depopping or queued for its corpse
	bool excluded    = false; // a bot, merc, aura or horse (not in the NPC section, nor a pet record)
	bool type_data   = false; // has NPC type data (its own copy or the content's)
	bool npc_type_id = false; // its NPC type id is not 0
	bool pet         = false; // Mob::IsPet
	bool owner       = false; // an owner id
	bool swarm_info  = false; // NPC::GetSwarmInfo
	bool swarm_owner = false; // a swarm owner id
};
enum class CarryClass : uint32 { kNone = 0, kNpc = 1, kCompanion = 2 };
CarryClass ClassifyCarried(const CarryFacts &f);

// Bots or mercs by their id: (live index, record uid) pairs, records with no live one, live ones the state lacks.
struct IdMatch {
	std::vector<std::pair<size_t, uint64>> pairs;
	std::vector<uint64>                    missing; // record uids
	std::vector<size_t>                    extra;   // live indexes
};
IdMatch MatchById(const std::vector<uint32> &live_ids, const std::map<uint64, uint32> &record_ids);

} // namespace hs::zone_state
