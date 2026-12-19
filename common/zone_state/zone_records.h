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

// Zone-level state as records (docs/server/zone-state.md 3.1, 3.5, 3.6, 5.2; slice S5-2): the zone itself, the
// entity ids, spawn points, doors, ground spawns, traps and areas. The structs here are plain data: zone/zone_state.cpp
// fills them from the live zone and applies them back; this file turns them into records and back and knows no zone
// code, so unit tests can run the whole round trip.
//
// Every field follows zone-state.md 4: no pointers (other entities by id and uid), timers whole (Timer::SavedState,
// remaining ms against the clock of the moment), defaults left out, deterministic bytes.

#include "common/timer.h"
#include "common/types.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace hs::zone_state {

using TimerState = Timer::SavedState;

// A timer that starts disabled with this period (most constructors Disable() right away).
TimerState DisabledTimer(uint32 period_ms);

// Default timer states, written down here (not read from rules) so that a writer and a reader with different rules
// agree on what a left-out timer means. Each is the state right after its owner's constructor (rule 2).
namespace timer_default {
TimerState ZoneAutoshutdown();   // rule-dependent period: the default is disabled 0, so it is always written
TimerState ZoneClientAuth();     // AUTHENTICATION_TIMEOUT 60 s
TimerState ZoneInitGrids();      // 10 s
TimerState ZoneQGlobalPurge();   // 30 s
TimerState ZoneSpawn2();         // 1 s
TimerState ZoneHotReload();      // 1 s
TimerState ZoneFellowship();     // 30 s
TimerState ZoneFellowshipBuff(); // rule-dependent: disabled 0
TimerState ZoneMobSettle();      // Timer(): disabled 0
TimerState SpawnConditionMinute(); // 3 s
TimerState EntityObject();       // 5 s
TimerState EntityDoor();         // 5 s
TimerState EntityCorpse();       // 2 s
TimerState EntityGroup();        // 1 s
TimerState EntityRaid();         // 1 s
TimerState EntityTrap();         // 1 s
TimerState Spawn();              // Timer(100000)
TimerState DoorClose();          // disabled 5 s
TimerState GroundSpawnRespawn(); // disabled 0
TimerState GroundSpawnDecay();   // disabled 300 s
TimerState DroppedItemDecay();   // disabled 300 s (S5-11)
TimerState TrapRespawn();        // disabled 600 s
TimerState TrapCheckArea();      // 1 s
TimerState TrapReset();          // disabled 5 s
} // namespace timer_default

// ---------------------------------------------------------------------------------------------------------------------
// Section 1: the zone record (uid 0).

struct NamedTimer {
	std::string name;
	TimerState  timer;
	bool operator==(const NamedTimer &) const = default;
};

struct PausedTimer {
	std::string name;
	uint32      remaining_ms = 0;
	bool operator==(const PausedTimer &) const = default;
};

// A zone-in authorization world sent for a player on the way in (zone/zone.h ZoneClientAuth_Struct).
struct ClientAuth {
	uint32      ip = 0;
	uint32      wid = 0;
	uint32      account_id = 0;
	int16       admin = 0;
	uint32      character_id = 0;
	uint32      ls_id = 0;
	bool        tells_off = false;
	std::string character_name;
	std::string ls_key;
	bool        stale = false;
	uint16      hailstone_protocol = 0;
	uint32      hailstone_caps = 0;
	uint32      hailstone_content = 0;
	bool        hailstone_zoning = false;
	uint64      hailstone_session = 0;
	bool        hailstone_local = false;
	bool operator==(const ClientAuth &) const = default;
};

struct ZoneRecord {
	std::map<std::string, std::string> variables;
	std::vector<NamedTimer>            timers;        // in the zone's order (the order they fire in a tick)
	std::vector<PausedTimer>           paused_timers;
	std::vector<int32>                 signals;       // queued, front first

	// EQ time: the reference the zone's clock counts from (world sets it).
	uint8  eq_hour = 0;
	uint8  eq_minute = 0;
	uint8  eq_day = 0;
	uint8  eq_month = 0;
	uint32 eq_year = 0;
	int64  eq_start_real = 0; // Unix seconds, as is
	int32  eq_timezone = 0;

	uint8  weather = 0;
	uint8  weather_intensity = 0;
	int64  weather_next = 0; // Unix seconds, as is (Zone::weather_timer)

	// Timers the zone holds by pointer: present when the zone has one.
	std::optional<TimerState> weather_timer;
	std::optional<TimerState> instance_timer;
	std::optional<TimerState> instance_shutdown_timer;
	std::optional<TimerState> instance_warning_timer;

	TimerState autoshutdown_timer    = timer_default::ZoneAutoshutdown();
	TimerState clientauth_timer      = timer_default::ZoneClientAuth();
	TimerState initgrids_timer       = timer_default::ZoneInitGrids();
	TimerState qglobal_purge_timer   = timer_default::ZoneQGlobalPurge();
	TimerState spawn2_timer          = timer_default::ZoneSpawn2();
	TimerState hot_reload_timer      = timer_default::ZoneHotReload();
	TimerState fellowship_timer      = timer_default::ZoneFellowship();
	TimerState fellowship_buff_timer = timer_default::ZoneFellowshipBuff();
	TimerState mob_settle_timer      = timer_default::ZoneMobSettle();
	uint32     settle_old_client_count = 0;

	std::vector<ClientAuth> client_auth; // in list order
	std::map<uint16, int16> spawn_conditions; // condition id -> value
	TimerState              spawn_condition_minute_timer = timer_default::SpawnConditionMinute();
	std::vector<uint32>     discovered_items;
	bool                    hotzone = false;
	// D5-8 (hot-patch-ops.md 9.2, zone 1.1): every reload world numbered at or below it is in the zone. Absent from a
	// state written before D5-8 or by a zone that did not know its generation: a load leaves the zone's own.
	std::optional<uint64>   reload_generation;
	// and the generations above it the zone had also processed (ascending; a lower one was still queued)
	std::vector<uint64>     reload_done;

	bool operator==(const ZoneRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Section 3: ids (uid 0).

struct IdsRecord {
	std::vector<uint16> free_ids; // the free-id queue, front first
	uint32              uid_era = 0;
	uint32              uid_counter = 0; // the last counter handed out
	TimerState object_timer = timer_default::EntityObject();
	TimerState door_timer   = timer_default::EntityDoor();
	TimerState corpse_timer = timer_default::EntityCorpse();
	TimerState group_timer  = timer_default::EntityGroup();
	TimerState raid_timer   = timer_default::EntityRaid();
	TimerState trap_timer   = timer_default::EntityTrap();
	// S5-17 (zone-state.md 12, minor 1.1): ids freed shortly before the snapshot (id, ms since it was freed), oldest
	// first. A load keeps each from new entities until ZoneState:IdCooldownSeconds have passed since it was freed.
	std::vector<std::pair<uint16, uint32>> recent_freed;

	bool operator==(const IdsRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Section 4: spawn points, uid = ContentUid(kKindSpawn, spawn2 id). The NPC itself is in section 5; the spawn names it
// by entity id and uid (S5-3, minor 1.1).

struct SpawnRecord {
	uint32     spawn2_id = 0; // from the uid
	bool       enabled = true;
	TimerState timer = timer_default::Spawn();
	uint32     respawn_s = 0;
	uint32     variance = 0;
	uint32     kill_count = 0;
	uint32     current_npc_id = 0;
	bool       npc_up = false;
	bool       despawned = false;
	uint16     npc_entity_id = 0; // the spawn's NPC (Spawn2::npcthis), 0 when none
	uint64     npc_uid = 0;

	bool operator==(const SpawnRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Section 10: doors, uid = the door's entity uid.

struct DoorRecord {
	uint16     entity_id = 0;
	uint32     door_id = 0; // the zone's door id (what the client knows the door by)
	uint32     db_id = 0;
	bool       open = false;
	TimerState close_timer = timer_default::DoorClose();
	bool       triggered = false;
	bool       disable_timer = false;

	// Runtime changes (S5-10, zone-state.md 3.5). `made`: the door was made at runtime by a quest (CreateDoor) and has
	// no content row; it writes every field below. A content door writes each only when it differs from its row.
	bool                       made = false;
	std::optional<std::string> name; // the model
	std::optional<float>       x;
	std::optional<float>       y;
	std::optional<float>       z;
	std::optional<float>       heading;
	std::optional<uint32>      size;
	std::optional<int32>       incline;
	std::optional<uint32>      open_type;
	std::optional<int32>       invert_state;
	std::optional<uint32>      lockpick;
	std::optional<uint32>      key_item;
	std::optional<uint32>      no_keyring;

	bool operator==(const DoorRecord &) const = default;
};

// What quests can change on a door, as one set of values: the door's content row (or its values when it was made), or
// what it has now. DoorChanges writes the fields of `now` that differ from `base` (all of them for a made door);
// DoorLook applies a record's fields over `base`.
struct DoorLook {
	std::string name;
	float       x = 0.0f;
	float       y = 0.0f;
	float       z = 0.0f;
	float       heading = 0.0f;
	uint32      size = 100;
	int32       incline = 0;
	uint32      open_type = 0;
	int32       invert_state = 0;
	uint32      lockpick = 0;
	uint32      key_item = 0;
	uint32      no_keyring = 0;

	bool operator==(const DoorLook &) const = default;
};
void DoorChanges(DoorRecord &r, const DoorLook &now, const DoorLook &base, bool made);
DoorLook DoorLookOf(const DoorRecord &r, const DoorLook &base);

// Doors made at runtime by quests, at a load (S5-10). Made doors pair up by door id, in entity id order on both sides:
// this zone's made doors beyond the state's count go (the highest entity ids), and the state's made doors beyond this
// zone's count are made again. A saved made door whose door id is now a content door here, and the state has no content
// door of that id (the door was written to the content database since the save, by #door save), is not made again: the
// first of that id (by entity id) pairs with the content door instead, so there is one door per door id.
struct MadeDoorPlan {
	std::map<uint32, size_t> remove;     // door id -> how many of this zone's made doors go
	std::map<uint32, size_t> make;       // door id -> how many of the state's made doors are made again (the last ones)
	std::set<uint32>         as_content; // door ids whose first saved made door pairs with this zone's content door

	bool operator==(const MadeDoorPlan &) const = default;
};
MadeDoorPlan PlanMadeDoors(const std::map<uint32, size_t> &saved_made, const std::set<uint32> &saved_content,
	const std::map<uint32, size_t> &live_made, const std::set<uint32> &live_content);

// ---------------------------------------------------------------------------------------------------------------------
// Section 11: ground spawns (kind 1), uid = the object's entity uid.

struct GroundSpawnRecord {
	uint16      entity_id = 0;
	uint32      item_id = 0;
	std::string name; // the object's model name
	float       x = 0.0f;
	float       y = 0.0f;
	float       z = 0.0f;
	float       heading = 0.0f;
	TimerState  respawn_timer = timer_default::GroundSpawnRespawn();
	TimerState  decay_timer = timer_default::GroundSpawnDecay();

	bool operator==(const GroundSpawnRecord &) const = default;
};

// Section 11, kind 2: a dropped item (S5-11), uid = the object's entity uid. With a ground_id the item itself is the
// hs_ground_items row's (the player DB wins, zone-state.md 3.5, 10.2): the record maps that row to its entity id,
// position and decay timer. Without one (ZoneState:PersistGroundItems off, or a drop that was not persisted) the
// record carries the item too (item_data, hs::ground_items' item format), so a load into a fresh zone can make it.
struct DroppedItemRecord {
	uint16      entity_id = 0;
	uint32      ground_id = 0;
	uint32      item_id = 0;
	float       x = 0.0f;
	float       y = 0.0f;
	float       z = 0.0f;
	float       heading = 0.0f;
	TimerState  decay_timer = timer_default::DroppedItemDecay();
	std::string item_data; // only when ground_id is 0

	bool operator==(const DroppedItemRecord &) const = default;
};

// How a load in place pairs the state's dropped items with the zone's (pure, so it is unit-tested): a record with a
// ground id goes with the live object of that ground id; the others by item id, in entity id order on both sides.
// Live objects with a ground id are matched only by it.
struct DroppedLive {
	size_t index = 0; // the caller's index of the live object
	uint16 entity_id = 0;
	uint32 ground_id = 0;
	uint32 item_id = 0;
};
struct DroppedPairing {
	std::vector<std::pair<size_t, uint64>> pairs;       // live index, record uid
	std::vector<uint64>                    saved_only;  // record uids with no live object, ascending
	std::vector<size_t>                    live_only;   // live indexes with no record, as given
};
DroppedPairing PairDroppedItems(const std::map<uint64, DroppedItemRecord> &saved, const std::vector<DroppedLive> &live);

// Section 11, kind 3: a world container's last user (slice WC, zone-state.md 16.13), uid = WorldContainerUid(its
// object id). Written only for a container that answers to a character (the one using it now, else its last user:
// hs::world_container::Effective); its contents are object_contents' (the player DB wins, 3.5). The section at minor
// 2 or more speaks for every world container: one with no record has no last user. A record without tag 2 (none) or
// a section at 1.1 (no records: the zone's containers are left as they are) is an older writer's.
struct WorldContainerRecord {
	uint32 object_id = 0; // the object table's id (object_contents.parentid)
	uint32 last_user = 0; // character id, 0: none

	bool operator==(const WorldContainerRecord &) const = default;
};
inline uint64 WorldContainerUid(uint32 object_id) { return ContentUid(kKindWorldContainer, object_id); }
constexpr uint8 kObjectsMinorWorldContainers = 2;

// What a load does to the zone's world containers (pure, unit-tested): a live container whose object_contents rows
// carry a stamp (`db_stamps`: object id -> hs_last_user, the containers with rows and a non-zero stamp) keeps that
// stamp, since its contents are those rows' (3.5: the player DB wins) and the stamp is written in the same unit as
// they are; any other takes its record's last user, or none when the state has no record of it. Records of containers
// not in this zone are named.
struct WorldContainerPlan {
	std::map<uint32, uint32> last_user;   // live object id -> last user (0: none)
	std::vector<uint32>      not_here;    // record object ids with no live container, ascending
	std::vector<uint32>      db_wins;     // live object ids whose DB stamp differs from the record (or no record)
};
WorldContainerPlan PlanWorldContainers(const std::map<uint64, WorldContainerRecord> &saved,
	const std::vector<uint32> &live_object_ids, const std::map<uint32, uint32> &db_stamps = {});

// ---------------------------------------------------------------------------------------------------------------------
// Section 12: traps (kind 1, uid = entity uid) and areas (kind 4, uid = ContentUid(kKindArea, id)).

struct TrapRecord {
	uint16      entity_id = 0;
	uint32      trap_id = 0; // the trap's original id; never changes
	uint32      db_id = 0;   // the trap row spawned now (a trap group picks another on respawn)
	float       x = 0.0f;
	float       y = 0.0f;
	float       z = 0.0f;
	TimerState  respawn_timer = timer_default::TrapRespawn();
	TimerState  check_area_timer = timer_default::TrapCheckArea();
	TimerState  reset_timer = timer_default::TrapReset();
	bool        detected = false;
	bool        disarmed = false;
	uint32      times_triggered = 0;
	uint32      character_id = 0;
	float       max_z_diff = 0.0f;
	float       radius = 0.0f;
	uint32      chance = 0;
	uint32      effect = 0;
	int32       effect_value = 0;
	int32       effect_value2 = 0;
	uint32      skill = 0;
	uint32      level = 0;
	uint32      respawn_time = 0;
	uint32      respawn_var = 0;
	uint32      triggered_number = 0;
	uint32      group = 0;
	bool        despawn_when_triggered = false;
	bool        undetectable = false;
	std::string message;
	uint16      trigger_entity_id = 0; // the hidden trigger NPC (Trap::hiddenTrigger, S5-3), 0 when none
	uint64      trigger_uid = 0;

	bool operator==(const TrapRecord &) const = default;
};

struct AreaRecord {
	int32 id = 0;
	int32 type = 0;
	float min_x = 0.0f;
	float max_x = 0.0f;
	float min_y = 0.0f;
	float max_y = 0.0f;
	float min_z = 0.0f;
	float max_z = 0.0f;

	bool operator==(const AreaRecord &) const = default;
};

// Section 12, kind 5: a quest-made proximity (EntityList::proximity_list, NPC::proximity), uid = the NPC's uid.
struct ProximityRecord {
	uint16 entity_id = 0; // the NPC's
	float  min_x = 0.0f;
	float  max_x = 0.0f;
	float  min_y = 0.0f;
	float  max_y = 0.0f;
	float  min_z = 0.0f;
	float  max_z = 0.0f;
	bool   say = false;
	bool   set = true;

	bool operator==(const ProximityRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Section 5: NPCs (kind 1), uid = the NPC's entity uid (S5-3: the NPC's core; combat and AI are S5-4's, pets, bots and
// mercs S5-5's). A field that is "as the NPC type" is left out: std::optional fields are present only when the NPC
// differs from its type (rule 4), and the loader puts the type's value back when one is absent.

struct NpcLootItemRecord {
	uint32      item_id = 0;
	uint16      charges = 0;
	int16       equip_slot = -1; // EQ::invslot::SLOT_INVALID
	uint16      lootslot = 0;
	uint32      aug[6] = {};
	bool        attuned = false;
	std::string custom_data;
	uint32      ornament_icon = 0;
	uint32      ornament_idfile = 0;
	uint32      ornament_hero_model = 0;
	uint16      trivial_min_level = 0;
	uint16      trivial_max_level = 0;
	uint16      npc_min_level = 0;
	uint16      npc_max_level = 0;
	uint32      lootdrop_id = 0;

	bool operator==(const NpcLootItemRecord &) const = default;
};

constexpr int kSpecialAbilityMax    = 58; // SpecialAbility::Max (common/emu_constants.h); checked in zone/zone_state.cpp
constexpr int kSpecialAbilityParams = 9;  // SpecialAbility::MaxParameters

struct SpecialAbilityRecord {
	int32 ability = 0;
	int32 level = 0;
	int32 params[kSpecialAbilityParams] = {};

	bool Zero() const;
	bool operator==(const SpecialAbilityRecord &) const = default;
};

// A mob's special abilities: the entries with a level or a parameter set, by ability.
using SpecialAbilityTable = std::map<int32, SpecialAbilityRecord>;

// The table Mob::ProcessSpecialAbilities makes from an npc_types special_abilities string (the NPC type's default).
SpecialAbilityTable ParseSpecialAbilities(std::string_view text);
// What a record carries: the entries of `live` that differ from `type`, and an all-zero entry for each ability `type`
// has and `live` does not. In ability order.
std::vector<SpecialAbilityRecord> DiffSpecialAbilities(const SpecialAbilityTable &type, const SpecialAbilityTable &live);
// The table a load puts back: `type` with the record's entries on top.
SpecialAbilityTable ApplySpecialAbilities(SpecialAbilityTable type, const std::vector<SpecialAbilityRecord> &diff);

// The runtime stat overrides of a mob: NPC::ModifyNPCStat keeps each as the entity variable "modify_stat_<stat>", so
// they travel with the entity variables. This picks them out (stat -> value).
std::map<std::string, std::string> NpcOverrides(const std::map<std::string, std::string> &entity_variables);

struct NpcRecord {
	uint16      entity_id = 0;
	uint32      npc_type_id = 0;
	uint32      spawn2_id = 0;     // the spawn point it belongs to (NPC::respawn2), 0 for a quest spawn
	uint32      spawngroup_id = 0;
	bool        trap_trigger = false; // a trap's hidden trigger: the trap makes it (section 12 names it)
	std::string name;              // the entity name (unique in the zone, as the clients know it)
	std::optional<std::string> last_name;
	float       x = 0.0f;
	float       y = 0.0f;
	float       z = 0.0f;
	float       heading = 0.0f;
	std::optional<int64>  hp;      // absent: full (max)
	std::optional<int64>  mana;    // absent: full (max)
	std::optional<uint32> level;   // absent: the type's
	std::optional<uint32> race;
	std::optional<uint32> gender;
	std::optional<uint32> texture;
	std::optional<uint32> helm_texture;
	std::optional<float>  size;
	uint32      appearance = 0;    // EmuAppearance, eaStanding 0
	bool        invulnerable = false;
	bool        targetable = true;
	uint32      copper = 0;
	uint32      silver = 0;
	uint32      gold = 0;
	uint32      platinum = 0;
	std::vector<NpcLootItemRecord>     loot_items; // in the NPC's list order
	std::map<std::string, std::string> entity_variables;
	std::vector<SpecialAbilityRecord>  special_abilities; // DiffSpecialAbilities against the type
	// The level NPC::LevelScale rolled between the type's level and maxlevel, when it is not the type's level (0: no
	// roll, or the type's level). The stats that come from it (max hp, damage, the scaled stats) are not carried: a
	// load makes the NPC with this roll, so they come out the same (zone-state.md 16.2).
	uint32      rolled_level = 0;
	// Not 0: the NPC runs on its own type data (NPC::NPCTypedata_ours: eq.create_npc, the zone controller, a trap's
	// trigger), and this is NpcTypeHash of it. The fields above are left out against that data, not the content type,
	// so such a record pairs only with a live NPC of the same hash and is never made from the content type.
	uint64      type_hash = 0;

	bool operator==(const NpcRecord &) const = default;
};

// Matching a state's NPCs to a running zone's for a load in place (zone/zone_state.cpp). Pure, so the unit tests run
// the same rules: the same uid first (a load of this boot's own state); then a spawn-linked record to the NPC its spawn
// point holds; then the unlinked records to the unlinked NPCs of the same type (and type hash), both in entity id
// order. A pair whose NPC type, type hash, level roll or runtime overrides (NpcOverrides) differ is not a pair: that
// NPC goes and the record's is made fresh, so no override or rolled stat of the live NPC lingers. Trap triggers are
// matched through their traps, not here. A record with a type hash that pairs with nothing is in `create` too; the zone
// cannot make it (its type data is not carried) and notes it.
struct NpcLive {
	uint64 uid = 0;
	uint16 entity_id = 0;
	uint32 npc_type_id = 0;
	uint32 spawn2_id = 0;
	std::map<std::string, std::string> overrides;
	uint32 rolled_level = 0; // as NpcRecord::rolled_level
	uint64 type_hash = 0;    // as NpcRecord::type_hash
};
struct NpcMatch {
	std::vector<std::pair<size_t, uint64>> pairs;  // live index, record uid
	std::vector<size_t>                    remove; // live indexes, ascending
	std::vector<uint64>                    create; // record uids, ascending
};
NpcMatch MatchNpcs(const std::vector<NpcLive> &live, const std::map<uint64, NpcRecord> &records);

// The entity ids a load in place moved or removed, for the ids other entities still hold (a buff's caster, a swarm
// pet's owner and target, a follow, an extended target): a moved id maps to its new one, a removed id to 0, any other
// id to itself.
struct EntityIdRemap {
	std::map<uint16, uint16> moved;
	std::set<uint16>         removed;
	bool   empty() const { return moved.empty() && removed.empty(); }
	uint32 operator()(uint32 id) const
	{
		if (id == 0 || id > 0xFFFF) {
			return id;
		}
		auto it = moved.find(static_cast<uint16>(id));
		if (it != moved.end()) {
			return it->second;
		}
		return removed.count(static_cast<uint16>(id)) ? 0 : id;
	}
};

inline uint64 SpawnUid(uint32 spawn2_id) { return ContentUid(kKindSpawn, spawn2_id); }
inline uint64 AreaUid(int32 area_id) { return ContentUid(kKindArea, static_cast<uint32>(area_id)); }

// The whole zone-level state: what S5-2 saves, with S5-3's NPCs and proximities.
struct ZoneLevelState {
	ZoneRecord                           zone;
	IdsRecord                            ids;
	std::map<uint64, SpawnRecord>        spawns;        // by uid
	std::map<uint64, DoorRecord>         doors;         // by entity uid
	std::map<uint64, GroundSpawnRecord>  ground_spawns; // by entity uid
	std::map<uint64, DroppedItemRecord>  dropped_items; // by entity uid (S5-11)
	std::map<uint64, WorldContainerRecord> world_containers; // by WorldContainerUid (slice WC)
	// The writer spoke for world containers' last users (objects at minor 2 or more). False for an older state: a
	// load leaves the zone's containers as they are.
	bool                                 has_world_containers = true;
	std::map<uint64, TrapRecord>         traps;         // by entity uid
	std::map<uint64, AreaRecord>         areas;         // by uid
	std::map<uint64, NpcRecord>          npcs;          // by entity uid (S5-3)
	std::map<uint64, ProximityRecord>    proximities;   // by the NPC's uid (S5-3)

	bool operator==(const ZoneLevelState &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Records to a blob: every slice adds its sections' records to one builder, which writes them in canonical order
// (sections by id, records by uid) with the state digest and record count of the whole state (zone-state.md 5.3).

class StateBuilder {
public:
	// A record; a second one with the same section and uid replaces the first (and is reported by Finish).
	void Add(uint16 section, uint64 uid, uint32 kind, const Fields &fields);
	// The section is written even with no record: its presence tells a reader the writer stated it (an empty section
	// says "none", a missing one "not known to the writer", zone-state.md 16.4).
	void Touch(uint16 section) { sections_[section]; }
	// The blob (HSZS). header: zone, epoch, seq, content, build, wall clock and flags; digest, count and section count
	// are filled in. Empty with `error` set on failure.
	std::string Finish(Header header, std::string &error, bool compress = false, int level = 1) const;

	uint64 digest() const { return digest_.digest(); }
	uint32 count() const { return digest_.count(); }
	bool ok() const { return error_.empty(); }
	const std::string &error() const { return error_; }

	struct Entry {
		uint32      kind = 0;
		std::string fields;
	};
	// The records by section and uid (S5-19's delta producer reads them; a touched section has an empty map).
	const std::map<uint16, std::map<uint64, Entry>> &sections() const { return sections_; }

private:
	std::map<uint16, std::map<uint64, Entry>> sections_;
	StateDigest                               digest_;
	std::string                               error_;
};

// Encoders: one record's fields. Exposed for the zone code's in-place checks and for tests.
Fields EncodeTimer(const TimerState &timer, const TimerState &def);
// S5-19 (zone-state.md 8.2): while one lives on this thread, EncodeTimer leaves out a running timer's time left. The
// continuous copies encode a frame a second time this way: a record whose bytes differ only in time left has not
// changed for the fingerprint (it goes again with the rolling refresh).
class TimersWithoutTimeLeft {
public:
	TimersWithoutTimeLeft();
	~TimersWithoutTimeLeft();
	TimersWithoutTimeLeft(const TimersWithoutTimeLeft &)            = delete;
	TimersWithoutTimeLeft &operator=(const TimersWithoutTimeLeft &) = delete;

private:
	bool was_;
};
bool DecodeTimer(const FieldView &view, uint32 tag, const TimerState &def, TimerState &out, std::string &error);

Fields EncodeZone(const ZoneRecord &r);
Fields EncodeIds(const IdsRecord &r);
Fields EncodeSpawn(const SpawnRecord &r);
Fields EncodeDoor(const DoorRecord &r);
Fields EncodeGroundSpawn(const GroundSpawnRecord &r);
Fields EncodeDroppedItem(const DroppedItemRecord &r);
Fields EncodeWorldContainer(const WorldContainerRecord &r);
Fields EncodeTrap(const TrapRecord &r);
Fields EncodeArea(const AreaRecord &r);
Fields EncodeProximity(const ProximityRecord &r);
Fields EncodeNpc(const NpcRecord &r);
// An NPC record's fields (kind 1) back into a record; `depth` is the nesting depth they sit at (S5-5 nests an NPC core
// record in its pet, swarm pet records).
bool DecodeNpcFields(std::string_view fields, NpcRecord &r, std::string &error, int depth = 0);

// ---------------------------------------------------------------------------------------------------------------------
// The id side of a load into a running zone (zone/zone_state.cpp ZoneAccess::Apply), free of zone code so the unit
// tests run the same code the zone does.

// Entity ids during a load: each restored entity asks for its saved id; it gets it when that id is free here (free in
// the queue at the start, or given back by an entity moved earlier in the same load). Afterwards the free queue is
// rebuilt: the saved order first (the ids free here too), then the ids free here in the order of the queue at the
// start, then the ids the moves gave back, in the order they were given back.
class IdRekeyPlan {
public:
	explicit IdRekeyPlan(std::vector<uint16> queue_now);

	// An entity holding `cur` whose saved id is `want`. True when it must move to `want` (the plan then counts `want`
	// taken and `cur` free). False when it keeps `cur`: `want` is `cur` or 0, or `want` is held here (`held` set).
	bool Take(uint16 cur, uint16 want, bool &held);

	// The free queue after the load, front first. `held_saved`: ids the state lists free that are held here (by an
	// entity the load does not carry).
	std::vector<uint16> BuildQueue(const std::vector<uint16> &saved_free, size_t &held_saved) const;

	bool IsFree(uint16 id) const { return free_.count(id) != 0; }

	// Every carried entity at once (S5-3: NPCs come and go, so one entity's saved id is often another's id here). Each
	// request is an entity holding `cur` (0: made by the load, holding none) whose saved id is `want`. All the `cur`
	// ids are given back first; then every request whose `want` is free takes it; then the rest keep `cur` when it is
	// still free, else take the first free id (the queue at the start first, then the ids given back). In request order.
	struct Request {
		uint16 cur = 0;
		uint16 want = 0;
	};
	enum class Got : uint8 { kWanted, kKept, kOther, kNone };
	struct Result {
		uint16 id = 0;
		Got    got = Got::kNone;
	};
	std::vector<Result> Assign(const std::vector<Request> &requests);

private:
	bool Claim(uint16 id);
	void Release(uint16 id);
	uint16 ClaimAny();

	std::set<uint16>    free_;
	std::vector<uint16> queue_now_;
	std::vector<uint16> freed_;
};

// The uid generator after a load (zone-state.md 4, rule 1: a uid is never reused). Restored entities keep their saved
// uids; the generator never goes back. Same era: the larger counter. Another era: this zone's era and counter are
// kept (the file's era is spent, a later uid of it may already exist in the process that wrote the file).
struct UidCursor {
	uint32 era = 0;
	uint32 counter = 0;
	bool operator==(const UidCursor &) const = default;
};
UidCursor UidCursorAfterLoad(UidCursor now, UidCursor saved);

// Adds every zone-level record to `builder`.
void AddZoneLevel(StateBuilder &builder, const ZoneLevelState &state);

// Reads the zone-level sections (1, 3, 4, 5, 10, 11, 12) of a parsed blob. Sections of other slices are left alone; a
// record kind this build does not know in these sections is skipped and named in `skipped`. False on a malformed
// record (a field of the wrong wire type, a broken nested list, a second zone or ids record).
bool ReadZoneLevel(const Blob &blob, ZoneLevelState &out, std::vector<std::string> &skipped, std::string &error);

// ---------------------------------------------------------------------------------------------------------------------
// Tools for #zonestate (zone-state.md 14): sizes, digests per section, and differences between two blobs.

struct SectionSize {
	uint16 section = 0;
	uint32 records = 0;
	uint64 bytes = 0;                               // the records' bytes, uncompressed
	std::map<uint32, std::pair<uint32, uint64>> kinds; // kind -> (records, bytes)
	uint64 digest = 0;                              // the section's share of the state digest
};
std::vector<SectionSize> SizeReport(const Blob &blob);

// The differences between two states, one line each: a section only in one, a record only in one, a record whose kind
// differs, or the fields that differ (by tag name from schema.h, with both values). At most max_lines lines; a last
// line says how many more there were.
std::vector<std::string> DiffBlobs(const Blob &a, const Blob &b, size_t max_lines = 50);

// The name of a tag (schema.h kTags), or "tag<n>".
std::string TagName(uint16 section, uint32 kind, uint32 tag);

} // namespace hs::zone_state
