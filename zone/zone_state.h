#pragma once

// Saving and loading a running zone's state (docs/server/zone-state.md 6). common/zone_state/ holds the format and
// the records as plain data; this file reads them from the live zone and puts them back. Slice S5-2 carries the
// zone-level state: the zone record, entity ids and uids, spawn points, doors, ground spawns, traps and areas. Slice
// S5-3 adds the NPCs' core (section 5), proximities, a spawn point's NPC and a trap's hidden trigger NPC.
// S5-10 adds the doors' runtime changes (and doors made by quests) and the phase-one systems (section 21,
// zone/zone_state_systems.h). S5-4 adds the NPCs' combat and AI state (sections 2, 6, 7 and 8,
// zone/zone_state_npc_ai.cpp). S5-7 adds the quest timers (section 18, zone/zone_state_quest.cpp). S5-5 adds pets, swarm
// pets, bots, mercs and bot heal rotations (section 5 kinds 2-6, zone/zone_state_companions.cpp). S5-6 adds corpses
// (section 9), beacons, auras and encounters (section 12 kinds 2, 3 and 6; zone/zone_state_corpses.cpp). S5-8 adds the quest scripts'
// file-level state (section 19, zone/zone_state_lua.cpp). S5-16 adds the players (sections 13-17, their buffs in section
// 6; zone/zone_state_client.cpp): records, groups, raids, trades, the session blob, and the bots, mercs and pets a load
// holds for an owner who is not here until the owner arrives.
//
// Everything here runs on the zone thread, at a tick boundary (a GM command runs between ticks).

#include "common/types.h"
#include "common/zone_state/copy_job.h"
#include "common/zone_state/companion_records.h"
#include "common/zone_state/corpse_records.h"
#include "common/zone_state/format.h"
#include "common/zone_state/lua_records.h"
#include "common/zone_state/npc_ai_records.h"
#include "common/zone_state/player_records.h"
#include "common/zone_state/zone_records.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <array>
#include <bitset>
#include <vector>

class Bot;
class Client;
class Corpse;
class Doors;
class Encounter;
class HealRotation;
class Merc;
class Mob;
class Timer;
class NPC;
class Object;
struct LootItem;

namespace hs::zone_effects {
struct RestorePlan;
struct DeathData;
}

namespace hs::zone_state {

// Corpse::m_allowed_looters (MAX_LOOTERS slots) as LooterSlots and back (zone/zone_state_corpses.cpp).
LooterSlots LootersOf(const int *slots);
void SetLooters(int *slots, const LooterSlots &in);

}

namespace hs::zone_state {

// What a load into a zone with clients in it changed that those clients were shown: ground spawns re-keyed, moved,
// picked or put back, and doors opened or closed. ZoneAccess::Apply lists them; SendLoadRefresh tells the clients.
struct LoadRefresh {
	struct GroundSpawn {
		Object *object = nullptr;
		uint32  old_drop_id = 0;
		bool    was_shown = false; // the respawn timer was off: the clients had it on the ground
	};
	std::vector<GroundSpawn> ground_spawns;
	std::vector<Doors *>     doors;
	// NPCs the load made, re-keyed or changed in what a client sees: the old id (0 for a new NPC) is removed from the
	// clients and the NPC sent again. NPCs the load removed told the clients themselves (~Mob).
	struct Npc {
		NPC   *npc = nullptr;
		uint16 old_id = 0;
	};
	std::vector<Npc>         npcs;
	bool                     doors_respawn = false; // a door's look changed, or one was made or removed (S5-10)
	// S5-6: corpses the load made or re-keyed (old id 0: made), removed under the old id and sent again; the old ids of
	// auras the load re-keyed (an aura sends itself again to the clients it shows to); players whose aura window lists
	// another aura or id now.
	struct CorpseShown {
		Corpse *corpse = nullptr;
		uint16  old_id = 0;
	};
	std::vector<CorpseShown> corpses;
	std::vector<uint16>      aura_old_ids;
	std::vector<Client *>    aura_windows;
};

// S5-5: the pets and swarm pets a load puts in (NPCs: each takes its saved uid, entity id and core record as S5-3's
// NPCs do), and the bots and mercs it updates in place.
struct CompanionPlace {
	NPC                  *npc = nullptr;
	uint64                uid = 0;
	const NpcRecord      *core = nullptr;
	const PetRecord      *pet = nullptr;   // a pet's record, or
	const SwarmPetRecord *swarm = nullptr; // a swarm pet's
	bool                  fresh = false;   // made by the load
	bool                  keep_id = false; // a player's pet the player brought back: it keeps its entity id
};
struct CompanionPlan {
	std::vector<std::pair<Bot *, uint64>>  bots;  // paired with their record (the bot has taken the record's uid)
	std::vector<std::pair<Merc *, uint64>> mercs;
	std::vector<CompanionPlace>            places;
	std::vector<uint64>                    create;  // pet and swarm pet records with no live counterpart
	std::vector<uint16>                    removed; // entity ids of the live pets and swarm pets the load removed
};

// An entity whose id a load in place gives out (S5-2's doors, ground spawns, traps; S5-3's NPCs; S5-6's corpses,
// beacons, auras and encounters): how to take it out of its entity-list map under its old id, and put it back under
// the new one. cur 0: made by the load, holding none.
// S5-16: what a load holds for the players who were not in the zone, by character id, until each arrives or the hold
// runs out (zone/zone_state_client.cpp; kept on the Zone).
struct HeldPlayers {
	LoadKind                     kind = LoadKind::kInPlace;
	uint32                       until_ms = 0;  // Timer::GetCurrentTime() at which the hold ends
	uint32                       started_unix = 0; // time() when the load made the hold (ZoneInDropsHold)
	std::map<uint32, HeldPlayer> players;
	// A held character's zone-in as Handle_Connect_OP_ZoneEntry read it (NoteZoneEntry): character_data.ingame and
	// last_login, before anything of the zone-in can save the character. By character id; taken by PlayerArrived.
	struct ZoneEntry {
		bool   login_from_world = false;
		uint32 last_save_unix = 0;
	};
	std::map<uint32, ZoneEntry>  zone_entries;
	std::vector<std::string>     last_arrival;  // the notes of the last arrival (#zonestate held)
	// S5-20, a takeover's hold: each held lease's save_seq as the takeover read it (TakeoverUsesRecord)
	std::map<uint32, uint64>     lease_save_seqs;
};


struct RekeyJob {
	const char                  *what;
	uint16                       cur;
	uint16                       want;
	std::function<void()>        erase;
	std::function<void(uint16)>  insert;
};

// S5-6: a load in place of corpses, beacons, auras and encounters between its steps (zone/zone_state_corpses.cpp).
struct ShortLivedLoad;
struct ShortLivedLoadDeleter {
	void operator()(ShortLivedLoad *p) const;
};
using ShortLivedLoadPtr = std::unique_ptr<ShortLivedLoad, ShortLivedLoadDeleter>;

// The friend of Zone, EntityList, Entity, Mob, NPC, Spawn2, SpawnConditionManager, Doors, Object and Trap that reads
// and writes their saved fields.
class ZoneAccess {
public:
	// The zone-level state of the running zone, now.
	static void Gather(ZoneLevelState &out, NpcCombatState *combat = nullptr,
		const std::bitset<65536> *quiet = nullptr);

	// Puts a zone-level state into the running zone of the same zone and instance, in place and quietly (rule 6): no
	// quest or add-on event, no packet to a client. Doors, ground spawns and traps are matched by their content key
	// (door id; model name, item and order; trap id; dropped items by ground item id, else item and order, S5-11) and
	// take the saved entity id (when it is free here) and uid;
	// spawn points by spawn2 id; areas are replaced. NPCs (S5-3) are matched by MatchNpcs: a matched NPC takes the
	// record's state, an NPC the state does not have is removed and an NPC only the state has is made, all quietly; a
	// trap's hidden trigger follows its trap. Entity ids are given out for all of them at once (IdRekeyPlan::Assign).
	// What could not be matched or applied is a line in `notes`. Players are not carried until S5-16, and pets, bots,
	// mercs and auras until S5-5 and S5-6, so an entity id they hold here stays theirs. The uid generator never goes
	// back (UidCursorAfterLoad). `refresh`, when given, lists what clients in the zone were shown that the load
	// changed.
	// `combat` (S5-4): the carried NPCs' buffs, hate lists and AI state, put in with them (buffs before the vitals, so a
	// max-HP buff's hit points are not held to the unbuffed maximum; references after every NPC has its id and uid).
	// nullptr leaves the NPCs' combat state as it is.
	// `companions` (S5-5): pets, swarm pets, bots, mercs and heal rotations (MatchCompanions, MatchById); nullptr (a
	// state from before S5-5) leaves them all as they are. `short_lived` (S5-6): NPC corpses, player corpses' runtime
	// fields, beacons, auras and encounters, put in with the rest (ZoneAccess::PrepareShortLived, ApplyShortLived).
	// nullptr leaves them as they are.
	// `players` (S5-16): the players in the zone take their records (matched by character id; each keeps its entity
	// id and takes its saved uid), the groups, raids and trades are checked and put back, and what the state has of a
	// player who is not here is held for its arrival (HeldPlayers, PlayerArrived). nullptr (a state from before S5-16)
	// leaves the players as they are. `kind`: what a player keeps (OffersAfterLoad, TradeAfterLoad).
	static void Apply(const ZoneLevelState &in, std::vector<std::string> &notes, LoadRefresh *refresh = nullptr,
		const NpcCombatState *combat = nullptr, const CompanionState *companions = nullptr,
		const ShortLivedState *short_lived = nullptr, const PlayerState *players = nullptr,
		LoadKind kind = LoadKind::kInPlace);

	// S5-16 (zone/zone_state_client.cpp): the zone's players. Their buffs go into `combat` (section 6 under each
	// player's uid). `with_full`: section 14 too (a planned move's final copy, #zonestate save NAME full).
	static void GatherPlayers(PlayerState &out, NpcCombatState &combat, bool with_full);
	// A held player arrived (zone/client_packet.cpp CompleteConnect: a zone-in; the resume attach: a resume): its
	// bots, mercs and pet are made or updated from the held records, and on a resume its player record and session blob
	// are put back (question 17.13). A zone-in uses the hold only when ZoneInDropsHold allows it (an owner back from
	// character select, saved last before the hold began); else the held entry is dropped. Nothing when nothing is
	// held for the character.
	static void PlayerArrived(Client *c, Arrival how);
	// Handle_Connect_OP_ZoneEntry, once the character's data is read: what a zone-in arrival of a held character
	// needs to know (HeldPlayers::ZoneEntry). Nothing when the character is not held.
	static void NoteZoneEntry(uint32 character_id, bool login_from_world, uint32 last_save_unix);
	// #zonestate players [name]: one line per player as the state carries it (the fields a live test reads).
	static void DescribePlayers(const std::string &which, std::vector<std::string> &lines);
	// #zonestate held: what the last load holds, per character.
	static void DescribeHeld(std::vector<std::string> &lines);
	// #zonestate trade open A B | accept NAME | show (test servers: ZoneState:AllowLoadCommand): a trade between two
	// players opened as the client's request and answer open it, an accept click as the client's own; one line back.
	static std::string TestTrade(const std::vector<std::string> &args);
	// #zonestate rezoffer NAME XP [SPELL] (test servers): a pending rez offer as a rez spell on the player's newest
	// corpse leaves it (Client::SetPendingRezzData).
	static std::string TestRezOffer(const std::string &name, int32 xp, int32 spell_id);
	// The Client data members and how a load treats each (zone-state.md 3.11.1's code twin; the checklist test reads
	// this file's kClientMembers table).
	static size_t ClientMemberCount();
	// S5-16: client-resume's session blob (section 15). The zone state only carries it; zone_state_client.cpp writes
	// and reads it (hs::resume::move::EncodeSessionBlob, C5-5): a format byte, the Hailstone session id (u64), the last
	// resync id sent (u32) and the same-host attaches (u32), little-endian; format 2 (a planned move's final only) adds
	// the move slot the target builds the player's placeholder from (client-resume.md 8.2).
	static std::string SessionBlobOf(Client *c);
	// The blob put back for a player: in place (the same session) it is checked against the client's session; on a
	// resume it tells the session apart. Lines in `notes` for what differs.
	static void ApplySessionBlob(Client *c, std::string_view blob, LoadKind kind, std::vector<std::string> &notes);
	// C5-5: the held players' session blobs (character id, blob), for a move's commit to find its seamless arrivals
	static std::vector<std::pair<uint32, std::string>> HeldSessionBlobs();
	// S5-20: a takeover's hold learns each held lease's save_seq (TakeoverUsesRecord at the player's resume)
	static void SetHeldLeaseSeqs(const std::map<uint32, uint64> &save_seqs);
	// The character ids the hold still waits for
	static std::vector<uint32> HeldCharacters();

	// S5-5 (zone/zone_state_companions.cpp): the zone's pets, swarm pets, bots, mercs and heal rotations.
	static void GatherCompanions(CompanionState &out);
	// A pet or swarm pet (in the NPC list) that the companion gather carries.
	static bool CompanionNpc(NPC *n);
	// Whether any part of the zone state carries this mob as an entity: an NPC (S5-3), a pet, swarm pet, bot or merc
	// (S5-5). Players are S5-16's.
	static bool CarriedMob(Mob *m);
	// #zonestate pets: one line per pet, swarm pet, bot and merc (the target, an entity id or name, or all), and per
	// heal rotation.
	static void DescribeCompanions(const std::string &which, Mob *target, std::vector<std::string> &lines);

	// S5-4 (zone/zone_state_npc_ai.cpp): the combat and AI state of the NPCs Gather carries.
	static void GatherNpcCombat(NpcCombatState &out);

	// S5-6 (zone/zone_state_corpses.cpp): the zone's corpses, beacons, auras and encounters.
	static void GatherShortLived(ShortLivedState &out);
	// The first half of their load, in Apply before the entity ids are given out: each live one paired with a record
	// (PairShortLived; player corpses by corpse DB id), the live ones the state does not have removed quietly (their
	// ids back to the free queue and in `remap`'s removed ids: a buff an aura cast names no caster then), the NPC
	// corpses, beacons, auras and encounters only the state has made. `jobs` gets one RekeyJob per carried entity.
	// A state that does not speak for a kind (from before S5-6) leaves that kind alone.
	static ShortLivedLoadPtr PrepareShortLived(const ShortLivedState &in, std::vector<std::string> &notes,
		EntityIdRemap &remap, LoadRefresh *refresh, std::vector<RekeyJob> &jobs);
	// A job PrepareShortLived gave out found no entity id: a made entity is dropped, a live one keeps its id.
	static void ShortLivedUnplaced(ShortLivedLoad &load, size_t job, std::vector<std::string> &notes);
	// The second half, once every carried NPC has its id and uid (an aura's owner, a beacon's caster, a looter are
	// found through `lookup`): each record put into its entity.
	static void ApplyShortLived(ShortLivedLoad &load, const MobLookup &lookup, std::vector<std::string> &notes,
		LoadRefresh *refresh);
	// An encounter out of the zone quietly (S5-9; S5-6's load): its event registrations, its quest timers (no
	// EVENT_TIMER_STOP), its entry in the encounter map and the entity list (its id back to the free queue), then the
	// entity itself. No EVENT_ENCOUNTER_UNLOAD (rule 6).
	static void RemoveEncounterQuietly(Encounter *e);
	// #zonestate corpses: one line per corpse, beacon, aura and encounter (DescribeShortLived below).
	static void DescribeShortLived(const std::string &which, std::vector<std::string> &lines);

	// The packets a load in place owes the clients already in the zone (#zonestate load): a ground spawn's old drop id
	// removed and the object sent again under its new id and position, a door's open state. A real load into a fresh
	// zone has no clients and sends nothing.
	static void SendLoadRefresh(const LoadRefresh &refresh);

	// A door's quest-settable fields (S5-10): now, and as its content row or its making set them. SetLook changes the
	// door to `look` and says whether anything changed.
	static DoorLook LookNow(const Doors *d);
	static DoorLook LookOriginal(const Doors *d);
	static bool SetLook(Doors *d, const DoorLook &look);
	// #zonestate npc (DescribeNpcs below).
	static void DescribeNpcs(const std::string &which, NPC *target, std::vector<std::string> &lines);
	// #zonestate combat (DescribeNpcCombat below).
	static void DescribeNpcCombat(const std::string &which, NPC *target, std::vector<std::string> &lines);
	// #zonestate combat idle (DescribeNpcCombat with "idle").
	static void DescribeIdleCombat(std::vector<std::string> &lines);

	// S5-3: the NPCs the entity load carries (not pets, swarm pets, bots, mercs, horses or auras, nor an NPC on its way
	// out). Public for the quest timers' load (S5-7: a live owner of a kind not carried keeps its timers).
	static bool CarriedNpc(NPC *n);
	// S5-19 (zone-state.md 8.2 step 1, zone/zone_copy.cpp): an NPC's fingerprint for the continuous copies: vitals,
	// position (to half a unit), heading, buffs (count, first slot), hate list (size, top), target, cast, movement,
	// appearance, the running AI timer count, the AI record's flags and its state generation. Equal fingerprints: its records are not serialized that frame.
	static uint64 CopyFingerprint(NPC *n);
	static void PrefetchFingerprint(NPC *n);
	// What ClassifyCarried (common/zone_state/companion_records.h) decides CarriedNpc and CompanionNpc from.
	static CarryFacts CarryFactsOf(NPC *n);

	// S5-12 (zone/zone_effects.cpp): a corpse's loot as records (kind 4 rows), and the rows above a load's snapshot
	// applied (zone-state.md 10.1): NPCs that died made dead with their corpses, loot and coin taken off corpses, objects
	// picked up removed (a ground spawn hidden until its respawn), dropped ones put back from hs_ground_items, merchant
	// lists and world containers read again. Lines in `notes` for what was not found.
	static std::vector<NpcLootItemRecord> CorpseLoot(Corpse *c);
	// A new NPC corpse's part of a kind 4 row: its loot, looters, look, place and timers (`now_ms`: Unix ms).
	static void CorpseDeathData(Corpse *c, uint64 now_ms, hs::zone_effects::DeathData &d);
	static void ApplyEffects(const hs::zone_effects::RestorePlan &plan, std::vector<std::string> &notes);
	static void ReloadTempMerchant(uint32 merchant_id);

private:
	// S5-5 (zone/zone_state_companions.cpp).
	static PetRecord PetToRecord(NPC *n);
	static SwarmPetRecord SwarmToRecord(NPC *n);
	static BotRecord BotToRecord(Bot *b, uint32 now);
	static MercRecord MercToRecord(Merc *m, uint32 now);
	static HealRotationRecord HealRotationToRecord(HealRotation *hr, uint32 now);
	// The load's companion steps, in Apply's order: pair bots, mercs, pets and swarm pets with the records (bots and
	// mercs take their saved uids at once; live pets and swarm pets the state lacks are removed, a player's kept);
	// `npc_by_record` is the NPC load's pairs (record uid -> live NPC), for an NPC owner's pet.
	static void PlanCompanions(const CompanionState &in, const std::map<uint64, NPC *> &npc_by_record,
		CompanionPlan &plan, std::vector<std::string> &notes);
	// The pets and swarm pets only the state has, made (not yet in the entity list); `npc_by_record` now holds the
	// NPCs the NPC load made too.
	static void MakeCompanions(const CompanionState &in, const std::map<uint64, NPC *> &npc_by_record,
		CompanionPlan &plan, std::vector<std::string> &notes);
	// After every place has its id, uid and core record: owners, pet and swarm fields; bots and mercs (core, buffs,
	// vitals, timers). Every companion goes into `combat_mobs` (uid -> mob) for the hate and AI step.
	static void LinkCompanions(const CompanionState &in, const CompanionPlan &plan, const MobLookup &lookup,
		const NpcCombatState *combat, LoadRefresh *refresh, std::map<uint64, NPC *> &combat_mobs,
		std::vector<std::string> &notes);
	static void ApplyHealRotations(const CompanionState &in, const MobLookup &lookup, std::vector<std::string> &notes);
	static NpcRecord NpcToRecord(NPC *n, bool trap_trigger);
	// Puts a record into an NPC (matched, or just made: `fresh`, whose runtime overrides are replayed), quietly.
	static void ApplyNpcRecord(NPC *n, uint64 uid, const NpcRecord &r, bool fresh, std::vector<std::string> &notes,
		const NpcCombatState *combat, const MobLookup *lookup);
	// S5-4: one NPC's combat state out of the live NPC, and back in (buffs; then hate, feign memory and AI, which name
	// other mobs and so run once every carried NPC has its id and uid).
	static void GatherNpcs(ZoneLevelState *core, NpcCombatState *combat, const std::bitset<65536> *quiet);
	static void NpcCombatOf(NPC *n, NpcCombatState &out);
	// The AI spell list a cast's `casting_spell_AIindex` points into: a bot's `AIBot_spells`, else `AIspells`
	// (zone/zone_state_companions.cpp). Its size is the "no AI spell" index; the spell id at an index, -1 past the end.
	static size_t AiSpellCount(NPC *n);
	static int32 AiSpellIdAt(NPC *n, size_t index);
	// The timer of a mob an AiTimerId names (nullptr: none, as AI_walking_timer while the AI does not run).
	static Timer *AiTimerOf(NPC *n, uint32 id);
	// The state of each carried AI timer an NPC settles into when nothing happens to it (indexed by AiTimerId; for ids
	// with no timer, unused): the attack timers as NPC::SetAttackTimer sets them for this NPC now, due; the timers only
	// checked in a fight due; the rest as the constructor leaves them. A timer in this state is not written, and a load
	// puts a timer the state leaves out into it (zone-state.md 16.4).
	static std::array<TimerState, kAiTimerLast + 1> IdleAiTimers(NPC *n);
	// A timer as gather carries it: Settled, and a due fight-only timer as its idle state.
	static TimerState CarriedAiTimer(uint32 id, const TimerState &now, const TimerState &idle);
	// `lookup` finds saved references in this zone (MakeLookup: by uid, then a player by character id).
	static MobLookup MakeLookup();
	static void ApplyNpcBuffs(NPC *n, uint64 uid, const NpcCombatState &in, const MobLookup &lookup,
		std::vector<std::string> &notes);
	// The same for any mob (S5-16: a player's): true when the buffs were put back (the caller tells a client). A
	// player's buff that is not in the record fades the normal way, and a saved buff it did not hold has its effects
	// outside the bonuses put on (Client::ReapplyBuffEffects); an NPC's are emptied quietly.
	static bool ApplyMobBuffs(Mob *m, uint64 uid, const NpcCombatState &in, const MobLookup &lookup,
		std::vector<std::string> &notes);
	// A mob's buffs as its section 6 record, with the retired records they read.
	static void BuffsOf(Mob *m, NpcCombatState &out);
	// S5-19: only the retired spell records a mob's buffs read (BuffsOf's section 2 part), for an NPC a continuous
	// copy's frame keeps quiet
	static void RetiredOf(Mob *m, NpcCombatState &out);
	// S5-16 (zone/zone_state_client.cpp).
	static PlayerRecord PlayerToRecord(Client *c, uint32 now);
	// One of the carried Client timers (PlayerTimerId), nullptr for an id this build does not know.
	static Timer *PlayerTimerOf(Client *c, uint32 id);
	// Before the lookup is made: each player here whose character the state has takes the record's uid.
	static void PlacePlayers(const PlayerState &in, std::map<uint64, Client *> &placed, std::vector<std::string> &notes);
	// After the NPCs and companions: the records put into the players here, groups, raids and trades checked and put
	// back, the absent players' records held.
	static void ApplyPlayers(const PlayerState &in, LoadKind kind, const std::map<uint64, Client *> &placed,
		const CompanionState *companions, const NpcCombatState *combat, const MobLookup &lookup,
		std::vector<std::string> &notes, bool hold);
	static void ApplyPlayerRecord(Client *c, const PlayerRecord &r, LoadKind kind, std::vector<std::string> &notes);
	static void ApplyGroups(const PlayerState &in, std::vector<std::string> &notes);
	static void ApplyTrades(const PlayerState &in, LoadKind kind, std::vector<std::string> &notes);
	// A held player's bots, mercs and pet at its arrival (PlayerArrived).
	static void MakeHeldCompanions(Client *c, const HeldPlayer &held, const ArrivalPlan &plan, const MobLookup &lookup,
		std::vector<std::string> &notes);
	// A pet (not charmed, not a swarm pet) with owner id 0: one PlanCompanions let go of its owner for the load. Its
	// GetOwner would depop it, so nothing asks for it (NPC::CalcBonuses) until LinkCompanions ties it again.
	static bool DetachedPet(NPC *n);
	static void ApplyNpcCombat(NPC *n, uint64 uid, const NpcCombatState &in, const MobLookup &lookup,
		std::vector<std::string> &notes, LoadRefresh *refresh);
	static void RemoveNpcQuietly(NPC *n);
	// S5-6: SendLoadRefresh's corpse and aura parts (old ids first, then what is sent again).
	static void SendShortLivedRemovals(const LoadRefresh &refresh);
	static void SendShortLivedSpawns(const LoadRefresh &refresh);
	static void AddNpcQuietly(NPC *n, uint16 id);
	static void DetachNpcId(NPC *n);
	static void AttachNpcId(NPC *n, uint16 id);
	// What a client was shown of an NPC (to tell whether a load in place must send it again).
	static std::string Seen(NPC *n);
};

// #zonestate npc: one line per NPC (the GM's target, an entity id or name, or every NPC with an entity variable): its
// uid, state generation, record size and the core fields a live test reads.
void DescribeNpcs(const std::string &which, NPC *target, std::vector<std::string> &lines);

// #zonestate combat: one line per NPC (as DescribeNpcs picks them): engaged, target, hate list, feign memory, buffs
// with their casters and tics, a cast in progress, hp and max hp, the AI record's size.
void DescribeNpcCombat(const std::string &which, NPC *target, std::vector<std::string> &lines);

// #zonestate corpses [npc|player|beacon|aura|encounter]: one line per corpse (uid, entity id and name, the NPC's uid,
// loot items, coin, decay and unlock time left, looters, lock, the looter now), beacon, aura (owner, spell, time left,
// the mobs it cast on) and encounter, in entity id order.
void DescribeShortLived(const std::string &which, std::vector<std::string> &lines);

// The header of a state taken now: zone, instance, seq (the zone tick), content set and version, build, wall clock.
Header CurrentHeader();

// The whole state this build saves, as an HSZS blob. Empty with `error` set on failure.
// `with_full` (S5-16): section 14 too, every player's in-memory character with its lease sequences (a planned move's
// final copy; #zonestate save NAME full).
// for_move (S5-17): the ids record carries the recently freed ids with their age (ids.recent_freed)
std::string TakeFull(std::string &error, bool compress = false, bool with_full = false, bool for_move = false);

// S5-19 (zone-state.md 8.2; zone/zone_copy.cpp): a continuous copy's frame. What the frame leaves out is kept by the
// delta producer as last sent.
struct CopyGather {
	const std::bitset<65536>               *quiet_npcs = nullptr; // NPCs (core, buffs, hate, AI, proximity) left out
	std::map<std::string, LuaScriptRecord> *lua_cache  = nullptr; // LuaParser::GatherZoneStateForCopy's cache
	bool                                    lua_all    = false;   // every script captured again
	std::function<bool(const std::string &)> lua_due;             // a script's refresh is due
	bool                                    quest      = true;    // section 18 gathered
	bool                                    addons     = true;    // section 20 gathered
};
// The zone's state as TakeFull gathers it (without player_full), as plain record structs (S5-19b, zone-state.md 8.2
// step 2): the zone thread's part of a frame. EncodeCopy (common/zone_state/copy_job.h) makes its records on the
// stream's worker. False with `error`.
bool CaptureForCopy(const CopyGather &g, CopySnapshot &out, std::string &error);

// A full blob checked for this zone: parsed, CRC, the section majors (zone-state.md 5.4), zone and instance, and the
// digest and record count of its records against its header (5.3).
bool ParseForThisZone(std::string_view bytes, Blob &out, std::vector<std::string> &dropped, std::string &error);

// #zonestate verify (zone-state.md 6.3): the round trip a load makes, without a second zone. Takes a full, reads its
// records back into plain state and writes them again (the bytes must be equal) and checks the digest. With
// `apply_in_place` (ZoneState:AllowLoadCommand: it is a load into the live zone) it then applies the state to this
// zone in place and takes a full again at the same tick (equal again: a load of a zone's own state changes nothing).
// Lines report each step; false at the first difference, with the differing fields.
bool Verify(std::vector<std::string> &lines, bool apply_in_place);

// #zonestate load: a saved full put into this zone in place (ZoneAccess::Apply). Afterwards each section of the file
// is compared with the zone's state now: `lines` says which are equal and lists the differences of the others.
std::string TakeCold(std::string &error);
bool LoadCold(std::string_view bytes, std::vector<std::string> &lines);
bool LoadInPlace(std::string_view bytes, std::vector<std::string> &lines);

// A planned move's load on the target (zone-state.md 7.2 step 4, slice S5-17): LoadInPlace's checks and apply with
// LoadKind kMove (players who are not here are held for their arrival; references to them parked), then the state
// taken again: per section, the sent and the new digest (the zone's own sections should be equal: `fidelity` lists
// those that differ).
struct MoveLoad {
	bool                                       loaded = false;
	uint64                                     digest = 0;     // the sent state's (its header's, checked: 5.3)
	uint64                                     now_digest = 0; // the state taken after the load
	uint64                                     apply_ms = 0;
	std::map<uint16, uint64>                   sent_sections;
	std::map<uint16, uint64>                   now_sections;
	std::string                                fidelity;   // the player-free sections that differ ("" none)
	std::vector<std::pair<uint32, std::string>> characters; // the players the state carries (id, name)
	std::vector<std::string>                   lines;
};
bool LoadForMove(std::string_view bytes, MoveLoad &out);
// A crash takeover's load on the old backup (zone-state.md 9.4, slice S5-20): as LoadForMove with LoadKind kTakeover
// (trades and offers cancelled, held players' soft fields from the copy only by save_seq)
bool LoadForTakeover(std::string_view bytes, MoveLoad &out);

// Saved states live in <server>/zone_state/. A name is 1-64 characters of [A-Za-z0-9_.-], not starting with a dot.
bool ValidStateFileName(std::string_view name);
std::string StateFilePath(std::string_view name);
bool WriteStateFile(std::string_view name, const std::string &bytes, std::string &error);
bool ReadStateFile(std::string_view name, std::string &bytes, std::string &error);

// A loot item as its record and back (zone/zone_state_corpses.cpp; S5-12's kind 4 rows use them too).
NpcLootItemRecord LootItemRecordOf(const LootItem &i);
LootItem *NewLootItem(const NpcLootItemRecord &r);

} // namespace hs::zone_state
