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

// NPC combat and AI state as records (docs/server/zone-state.md 3.2, 5.2 sections 2, 6, 7 and 8; slice S5-4):
// buffs (with their casters and the spell data they were cast with), hate lists (with the character id of a player
// on them) and feign memory, and the AI: target, follow, combat timers, special ability and proc limit timers, AI
// spells' next casts, can-move and don't-buff times, a cast in progress, waypoints, roambox, flee and fear, the
// movement goal. The structs here are plain data: zone/zone_state_npc_ai.cpp fills them from live NPCs and applies
// them back; this file turns them into records and back and knows no zone code.
//
// Every record of sections 6, 7 and 8 has the uid of its mob (S5-3's NPC record in section 5 has the same uid). Each
// is written only when something in it differs from its default (rule 4): an idle NPC with no buffs, hate or AI
// state writes none of the three. The AI record's defaults are an NPC's state once its constructor ran (AI_Init and
// AI_Start included); its timers are compared with the NPC's own idle state on the zone side (IdleAiTimer). A writer
// that states the three sections writes them even when empty, so a reader tells "none" (an empty section) from "not
// known to the writer" (a snapshot from before S5-4: no section), which leaves a loading NPC's own state alone. Another mob is a MobRef: entity id, uid, and the character id when it is a player,
// so a load finds the player again after a restart (another uid, maybe another entity id: a placeholder of S5-15).
// Process-clock values are "remaining ms" or "age ms" (rule 2).

#include "common/types.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace hs::zone_state {

// Another mob as a saved state names it.
struct MobRef {
	uint16 entity_id = 0;
	uint64 uid = 0;
	uint32 character_id = 0; // a player's character id (0: not a player)

	bool empty() const { return entity_id == 0 && uid == 0 && character_id == 0; }
	bool operator==(const MobRef &) const = default;
};

// How a load finds a saved MobRef in the loading zone: the mob with the saved uid (the same process, or a carried mob
// that kept its uid), else the player with the saved character id (a restart, or a placeholder waiting for its
// client), else none. The resolver gives the entity id it found (0: none).
struct MobLookup {
	std::function<uint16(uint64 uid)>          by_uid;
	std::function<uint16(uint32 character_id)> by_character;
};
enum class RefFound : uint8 { kNone, kByUid, kByCharacter };
RefFound ResolveRef(const MobRef &ref, const MobLookup &lookup, uint16 &entity_id);

// ---------------------------------------------------------------------------------------------------------------------
// Section 2: the retired spell records the carried buffs read (content-registry.md 9.2). One record, uid 0, written
// only when some buff reads a retired record. A record is the spell's whole SPDat_Spell_Struct as bytes, with the
// content layout hash it was laid out by (common/content_layout_hash.h): a loader of another layout cannot read it and
// lets the buff read the current record, with a note. A buff names its record by the bytes' hash (Fnv1a64), never by
// its zone-local generation, which means nothing in another process.

struct RetiredSpellRecord {
	int32       spell_id = 0;
	uint64      layout = 0;
	std::string record; // the struct's bytes

	bool operator==(const RetiredSpellRecord &) const = default;
};
uint64 RetiredHash(const std::string &record_bytes); // Fnv1a64, never 0

// ---------------------------------------------------------------------------------------------------------------------
// Section 6: a mob's buffs (kind 1), in slot order, each a nested kind 20.

struct BuffRecord {
	uint32      slot = 0;
	int32       spell_id = 0;
	uint32      caster_level = 0;
	MobRef      caster;      // Buffs_Struct::casterid, with the caster's uid and character id
	std::string caster_name;
	int32       tics_remaining = 0;
	int32       initial_duration = 0;
	uint32      counters = 0;
	uint32      hit_number = 0;
	uint32      melee_rune = 0;
	uint32      magic_rune = 0;
	uint32      dot_rune = 0;
	int32       caston_x = 0;
	int32       caston_y = 0;
	int32       caston_z = 0;
	int32       extra_di_chance = 0;
	int32       root_break_chance = 0;
	uint32      instrument_mod = 0;
	int32       virus_spread_time = 0;
	bool        persistent = false;
	bool        client = false; // the caster is a player
	uint64      retired_hash = 0; // the retired record (section 2) the buff reads; 0: the current record

	bool operator==(const BuffRecord &) const = default;
};

namespace timer_default {
TimerState MobTic(); // Mob: tic_timer(6000)
} // namespace timer_default

struct BuffsRecord {
	std::vector<BuffRecord> buffs;                          // ascending slot
	TimerState              tic_timer = timer_default::MobTic(); // the buff tic's phase (only carried with buffs)

	bool operator==(const BuffsRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Section 7: a mob's hate list (kind 1), in list order (the order the AI walks it), each a nested kind 20, and its
// feign memory (character ids).

struct HateEntryRecord {
	MobRef who;
	int64  damage = 0;
	int64  hate = 0;
	bool   frenzy = false;
	int32  oor_count = 0;
	uint32 age_ms = 0; // since struct_HateList::last_modified

	bool operator==(const HateEntryRecord &) const = default;
};

struct HateRecord {
	std::vector<HateEntryRecord> entries;
	std::set<uint32>             feign_memory; // character ids

	bool empty() const { return entries.empty() && feign_memory.empty(); }
	bool operator==(const HateRecord &) const = default;
};

// The hate list a load puts in: each entry whose mob is found (ResolveRef), in the saved order, under the entity id
// found; an entry found twice (two refs to one mob) is kept once, the first. `dropped` names the entries not found.
struct HateLoadEntry {
	uint16          entity_id = 0;
	RefFound        found = RefFound::kNone;
	HateEntryRecord entry;
};
std::vector<HateLoadEntry> PlanHateList(const HateRecord &saved, const MobLookup &lookup,
	std::vector<HateEntryRecord> &dropped);

// ---------------------------------------------------------------------------------------------------------------------
// Section 8: a mob's AI and combat state (kind 1).

// The timers of a mob carried by id (nested kind 20), each written only when it differs from the NPC's idle state
// (zone side: the state a constructed NPC settles into, with its own attack delay; a timer only checked in a fight is
// idle once due). Periodic housekeeping timers whose phase means nothing to play (the AI think, movement, target
// check, scan and signal checks, regen, the enrage poll, the client update timers) are not carried: the loading mob
// keeps its own (zone-state.md 16.4).
enum AiTimerId : uint32 {
	kAiTimerAttack          = 1,
	kAiTimerAttackDw        = 2,
	kAiTimerRanged          = 3,
	kAiTimerSpellEnd        = 4, // a cast in progress finishes when it fires (with AiRecord::cast)
	kAiTimerStunned         = 5,
	kAiTimerSpun            = 6,
	kAiTimerForget          = 7, // feign memory
	kAiTimerViral           = 8,
	kAiTimerWalking         = 9, // AI_walking_timer: the pause at a waypoint (only while the AI runs)
	kAiTimerNpcAttacked     = 10, // combat event expiry
	kAiTimerNpcMonkAttack   = 11,
	kAiTimerNpcClassAttack  = 12,
	kAiTimerNpcKnightAttack = 13,
	kAiTimerNpcEnraged      = 14, // reserved: not carried (AiTimerCarried)
	kAiTimerAaRampage       = 15,
	kAiTimerAaWarcry        = 16,
	kAiTimerLast            = 16,
};
// The baseline a carried timer's fields are encoded against (a field equal to it is left out). Whether a timer is
// carried at all is the zone's call: it is left out when it equals the NPC's idle state (zone/zone_state_npc_ai.cpp
// IdleAiTimer), which for the attack timers depends on the NPC's attack delay and haste.
TimerState AiTimerDefault(uint32 id);
const char *AiTimerName(uint32 id);
// kAiTimerNpcEnraged is not carried (a 1 s poll whose phase means nothing to play; the loading NPC keeps its own): its
// id stays reserved and a record holding it is read and ignored.
bool AiTimerCarried(uint32 id);

// A timer as a state carries it. A non-accurate timer past due fires once at its next check however late it is (Check
// restarts it from now), so every overdue remaining_ms is the same state: it is carried as -1. Without this, a timer
// only checked in a fight (attacked_timer, the class attack timers) would write a new remaining_ms every save.
// Accurate timers catch up period by period, so their lateness is kept.
TimerState Settled(const TimerState &t);

// A proc limit timer with its spell (Mob::focusproclimit_*, spell_, ranged_, def_proclimit_*), written while its spell
// id is set.
struct ProcLimitRecord {
	uint32     kind = 0; // 0 focus, 1 spell, 2 ranged, 3 defensive
	uint32     index = 0;
	int32      spell_id = 0;
	TimerState timer = DisabledTimer(0);

	bool operator==(const ProcLimitRecord &) const = default;
};

// An AI spell's next cast (NPC::AIspells[index].time_cancast), with its spell id so a load into an NPC whose list
// differs puts it on the same spell or not at all.
struct AiSpellRecord {
	uint32 index = 0;
	int32  spell_id = 0;
	int32  remaining_ms = 0;

	bool operator==(const AiSpellRecord &) const = default;
};
// AI spell next casts a little in the past are still carried: the AI adds up to 2 s of jitter (mob_ai.cpp), so a
// deadline less than this long ago can still hold a cast back. Older ones are carried as none.
constexpr int32 kAiSpellPastMs = 2000;

// A cast in progress (Mob::casting_spell_*); the spell end timer is kAiTimerSpellEnd.
struct CastRecord {
	int32  spell_id = 0;
	MobRef target;
	uint32 slot = 0;
	int32  mana = 0;
	uint32 inventory_slot = 0;
	uint32 timer_id = 0;
	uint32 timer_duration = 0;
	int32  resist_adjust = 0;
	uint32 aa_id = 0;
	uint32 recast_adjust = 0;
	bool   checks = false;
	float  x = 0.0f; // m_SpellLocation: where the cast began (moving away interrupts it)
	float  y = 0.0f;
	float  z = 0.0f;
	uint32 ai_index = 0; // NPC::casting_spell_AIindex while it names this spell in the NPC's list, else kCastNotAiSpell

	bool operator==(const CastRecord &) const = default;
};
// A cast that is not one of the NPC's AI spells (a quest's cast; the game's index is then its list size or stale).
// A load sets the index only when the NPC's list has the cast's spell at it, so the recast delay of the end of the cast
// never lands on another spell.
constexpr uint32 kCastNotAiSpell = 0xFF;

struct NavGoal {
	double x = 0.0;
	double y = 0.0;
	double z = 0.0;
	double heading = 0.0;
	bool operator==(const NavGoal &) const = default;
};

struct AiRecord {
	MobRef target;
	std::map<uint32, TimerState>   timers;         // AiTimerId -> state, only those differing from AiTimerDefault
	std::map<int32, TimerState>    ability_timers; // special ability -> its timer (present while the ability has one)
	std::vector<ProcLimitRecord>   proc_limits;    // by kind, then index
	std::vector<AiSpellRecord>     ai_spells;      // ascending index
	std::optional<CastRecord>      cast;           // a cast in progress (casting_spell_id set)
	// Process-clock deadlines as remaining ms, present only while still ahead (passed ones are 0 to the game).
	std::optional<int32> can_move_ms;  // Mob::time_until_can_move
	std::optional<int32> dont_heal_ms; // Mob::m_dont_*_me_before
	std::optional<int32> dont_buff_ms;
	std::optional<int32> dont_dot_ms;
	std::optional<int32> dont_root_ms;
	std::optional<int32> dont_snare_ms;
	std::optional<int32> dont_cure_ms;
	MobRef follow;
	uint32 follow_dist = 100;  // Mob::Mob
	bool   follow_run = true;  // Mob::Mob
	// Waypoints: the grid (its waypoints are content, built again from it) and where the NPC is on it.
	int32  grid = 0;
	int32  cur_wp = 0;
	int32  cur_wp_pause = 0;
	int32  max_wp = 0;
	int32  save_wp = 0;
	int32  wander_type = 0;
	int32  pause_type = 0;
	int32  patrol = 0;
	bool   roamer = false;
	float  waypoint_x = 0.0f; // m_CurrentWayPoint
	float  waypoint_y = 0.0f;
	float  waypoint_z = 0.0f;
	float  waypoint_heading = 0.0f;
	// m_GuardPoint. An NPC standing at its guard point (the state AI_Start leaves: SaveGuardSpot(GetPosition())) is
	// guard_own false: a load puts the guard point at the NPC's position (S5-3's record). guard_own true: guard_* hold
	// it (a roamer, a mob pulled away from it, a quest-set guard point).
	bool   guard_own = false;
	float  guard_x = 0.0f;
	float  guard_y = 0.0f;
	float  guard_z = 0.0f;
	float  guard_heading = 0.0f;
	float  guard_saved_x = 0.0f; // m_GuardPointSaved
	float  guard_saved_y = 0.0f;
	float  guard_saved_z = 0.0f;
	float  guard_saved_heading = 0.0f;
	uint32 guard_anim = 0; // 0: the NPC's spawn point's appearance (an NPC with none stands); else the appearance + 1
	bool   distracted = false; // DistractedFromGrid
	bool   pause_complete = false;
	// Roambox (NPC::m_roambox), defaults as NPC::AI_Init leaves them.
	float  roambox_distance = 0.0f;
	float  roambox_min_x = 0.0f;
	float  roambox_max_x = 0.0f;
	float  roambox_min_y = 0.0f;
	float  roambox_max_y = 0.0f;
	float  roambox_dest_x = 0.0f;
	float  roambox_dest_y = 0.0f;
	float  roambox_dest_z = 0.0f;
	uint32 roambox_delay = 2500;
	uint32 roambox_min_delay = 2500;
	// Flee and fear.
	bool   flee_mode = false;
	bool   fleeing = false; // currently_fleeing
	float  fear_x = -999999.0f; // m_FearWalkTarget, as Mob::Mob sets it
	float  fear_y = -999999.0f;
	float  fear_z = -999999.0f;
	// The movement goal (MobMovementManager's navigate-to) while the mob has movement queued: the load asks the
	// pathfinder again for it (zone-state.md 3.2: movement commands are not carried).
	std::optional<NavGoal> nav;
	// Combat flags set by spell effects and the AI rather than recomputed from buffs.
	bool   combat_event = false;
	bool   mezzed = false;
	bool   stunned = false;
	bool   silenced = false;
	bool   amnesiad = false;
	bool   delay_timer = false; // Mob::delaytimer: the spell end timer is the rapid recast guard
	int32  assist_cap = 0;
	bool   primary_aggro = false;
	bool   assist_aggro = false;

	bool operator==(const AiRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// The three sections and the content record, by mob uid.

struct NpcCombatState {
	std::map<uint64, BuffsRecord> buffs;
	std::map<uint64, HateRecord>  hate;
	std::map<uint64, AiRecord>    ai;
	std::map<uint64, RetiredSpellRecord> retired; // by RetiredHash of the record's bytes
	// Whether the state speaks for sections 6, 7 and 8 (a gather sets all three; a read sets each one the blob holds,
	// even empty). A load leaves a loading NPC's buffs, hate or AI alone for a section the state does not speak for (a
	// snapshot from before S5-4, rule 4).
	bool has_buffs = false;
	bool has_hate  = false;
	bool has_ai    = false;

	bool operator==(const NpcCombatState &) const = default;
};

Fields EncodeBuffs(const BuffsRecord &r);
Fields EncodeHate(const HateRecord &r);
Fields EncodeAi(const AiRecord &r);

// Adds the records of sections 2, 6, 7 and 8 (empty records are left out: rule 4). Sections 6, 7 and 8 are written,
// even with no record, when the state speaks for them (has_*).
void AddNpcCombat(StateBuilder &builder, const NpcCombatState &state);

// Reads sections 2, 6, 7 and 8 of a parsed blob, and which of 6, 7 and 8 it holds (has_*). A record kind this build does not know is skipped and named in
// `skipped`. False on a malformed record, a buff naming a retired record the state does not hold, or a second record
// of one mob.
bool ReadNpcCombat(const Blob &blob, NpcCombatState &out, std::vector<std::string> &skipped, std::string &error);

} // namespace hs::zone_state
