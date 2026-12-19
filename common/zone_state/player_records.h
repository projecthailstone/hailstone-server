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

// Players as records (docs/server/zone-state.md 3.11, 5.2 sections 13-17; slice S5-16). Plain data:
// zone/zone_state_client.cpp fills them from the live zone and applies them back; this file turns them into records and
// back, and holds the pure rules a load uses (what a load kind keeps of an offer and a trade, when the carried
// character copy may be used, which held records an absent owner gets back at its arrival), so the unit tests run the
// same code the zone does.
//
// - Section 13 `player` (uid: the player's entity uid): the volatile record of 3.11.1. A player's buffs are section 6
//   records under the same uid, as an NPC's are (S5-4). Not carried: the content-feed token (3.11.1: the target issues
//   a new one), the network stream, packet queues and caches.
// - Section 14 `player_full` (droppable): the in-memory character, with the lease's unit_seq and save_seq at the save
//   (7.5). Written for a planned move only (TakeFull's `with_full`, #zonestate save NAME full).
// - Section 15 `session`: client-resume's opaque blob, through the session hook (SessionHooks, zone side).
// - Section 16 `group` and `raid`: membership by character id and name.
// - Section 17 `trade` (droppable): an open player-player trade. Its items are in the traders' trade slots (inventory,
//   player DB), so only the coin and the two states are carried.

#include "common/types.h"
#include "common/zone_state/companion_records.h"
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

// How a state is being loaded: decides what a player keeps (zone-state.md 3.11.1's two columns; a load in place keeps
// what a planned move keeps).
enum class LoadKind : uint32 { kInPlace = 0, kMove = 1, kTakeover = 2 };
const char *LoadKindName(LoadKind k);

// ---------------------------------------------------------------------------------------------------------------------
// Section 13: a player.

// A Client Timer member the record carries (PlayerTimerName; zone/zone_state_client.cpp maps each id to its member).
// Ids are never reused.
enum PlayerTimerId : uint32 {
	kPlayerTimerCamp              = 1,
	kPlayerTimerConsumeFood       = 2,
	kPlayerTimerTribute           = 3,
	kPlayerTimerRest              = 4,
	kPlayerTimerAnonToggle        = 5,
	kPlayerTimerAfkToggle         = 6,
	kPlayerTimerHelmToggle        = 7,
	kPlayerTimerFishing           = 8,
	kPlayerTimerDead              = 9,
	kPlayerTimerRespawnFromHover  = 10,
	kPlayerTimerPickLock          = 11,
	kPlayerTimerCharmUpdate       = 12,
	kPlayerTimerCharmClassAttacks = 13,
	kPlayerTimerCharmCast         = 14,
	kPlayerTimerDynamicZoneRemoval = 15,
	kPlayerTimerConsentThrottle   = 16,
	kPlayerTimerBandolierThrottle = 17,
	kPlayerTimerTaskRequest       = 18,
	kPlayerTimerTrophy            = 19,
	kPlayerTimerPowerSource       = 20,
	kPlayerTimerItemQuest         = 21,
	kPlayerTimerGlobalChatLimiter = 22,
	kPlayerTimerKarmaUpdate       = 23,
	kPlayerTimerBotCamp           = 24,
	kPlayerTimerLast              = 24,
};
const char *PlayerTimerName(uint32 id);

struct PlayerTimerRecord {
	uint32     id = 0;
	TimerState timer = DisabledTimer(0);

	bool operator==(const PlayerTimerRecord &) const = default;
};

// ItemInstance::m_timers: a quest timer of an item the player holds, by the item's slot and item id. The serial number
// is the process's (handed out at item load): a hint that a load in place finds the same instance, never the key, as a
// Client loaded from the DB (a move, a takeover) has new serials.
struct PlayerItemTimerRecord {
	int32       slot = 0;
	int32       serial = 0;
	uint32      item_id = 0;
	std::string name;
	TimerState  timer = DisabledTimer(0);

	bool operator==(const PlayerItemTimerRecord &) const = default;
};
// Whether the item in `slot` (its item id and serial here) is the one a timer record was saved from: the same slot and
// item id (a record without an item id: the same serial).
inline bool ItemTimerMatches(const PlayerItemTimerRecord &t, int32 slot, uint32 item_id, int32 serial)
{
	return t.slot == slot && (t.item_id != 0 ? t.item_id == item_id : t.serial == serial);
}

constexpr uint32 kZoneModeIdle = 5; // ZoneUnsolicited (zone/client.h): no zone request in flight; checked in the zone code

struct PlayerRecord {
	// identity and entity
	uint32      character_id = 0;
	uint32      account_id = 0;
	uint16      entity_id = 0;
	std::string name;
	bool        gm = false;
	// position and vitals
	float  x = 0.0f;
	float  y = 0.0f;
	float  z = 0.0f;
	float  heading = 0.0f;
	int64  hp = 0;
	int64  mana = 0;
	int64  endurance = 0;
	uint32 appearance = 0; // EmuAppearance (eaStanding 0, eaSitting 1, ...)
	bool   afk = false;
	bool   manual_afk = false;
	bool   lfg = false;
	// combat
	MobRef target;
	bool   auto_attack = false;
	bool   auto_fire = false;
	bool   feigned = false;
	MobRef pet;                // the pet entity (its record is section 5's, with this player as owner)
	// merchant, loot, a world container in use (3.7, 3.5)
	MobRef merchant;           // Mob::m_merchant_session_entity_id
	MobRef looting;            // Mob::entity_id_being_looted
	uint16 tradeskill_object_entity_id = 0; // Client::m_tradeskill_object
	// S5-20: the lease's save_seq after the session's last fenced commit (ZoneFence::Get), for a takeover's choice of
	// copy or DB (zone-state.md 9.4 step 2; TakeoverUsesRecord)
	uint64 save_seq = 0;
	bool   seqs_known = false;
	// rez offer (carried on every load: the corpse is in the DB and the offer is worth exp)
	int32       rez_xp = 0;
	uint32      rez_corpse_db_id = 0;
	int32       rez_spell_id = 0;
	std::string rez_corpse_name;
	// translocate and sacrifice offers (cancelled by a takeover)
	bool   translocate_pending = false;
	int64  translocate_time = 0; // TranslocateTime: wall-clock seconds, saved as it is (rule 2)
	uint32 translocate_zone_id = 0;
	uint32 translocate_instance_id = 0;
	float  translocate_x = 0.0f;
	float  translocate_y = 0.0f;
	float  translocate_z = 0.0f;
	float  translocate_heading = 0.0f;
	int32  translocate_spell_id = 0;
	bool   sacrifice_pending = false;
	MobRef sacrifice_caster;
	// duel (a takeover keeps an accepted duel and cancels a pending challenge)
	MobRef duel_target;
	MobRef duel_challenger;
	bool   duel_accepted = false;
	// guild invitation (cancelled by a takeover)
	bool   guild_invitation = false;
	// a zone summon in progress (cleared by a takeover)
	uint32 summon_zone_id = 0;
	float  summon_x = 0.0f;
	float  summon_y = 0.0f;
	float  summon_z = 0.0f;
	float  summon_heading = 0.0f;
	uint32 summon_ignore_restrictions = 0;
	uint32 zone_mode = 5; // ZoneMode (zone/client.h); kZoneModeIdle when no zone request is in flight
	// the Hailstone handshake (not repeated)
	uint32 hs_protocol = 0;
	uint32 hs_caps = 0;
	uint32 hs_content = 0;
	bool   hs_zoning = false;
	// small session settings
	bool   tellsoff = false;
	bool   pvp_prompt_pending = false;
	uint32 pvp_prompt_age_ms = 0; // since m_pvp_prompt_sent_ms (0: never sent)
	// timers (by PlayerTimerId, ascending) and item timers (by slot, serial, name)
	std::vector<PlayerTimerRecord>     timers;
	std::vector<PlayerItemTimerRecord> item_timers;

	bool HasRezOffer() const { return rez_spell_id > 0; }
	bool operator==(const PlayerRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Section 14: the in-memory character for a planned move (7.5).

struct PlayerFullItemRecord {
	int32       slot = 0;
	std::string item; // hs::ground_items::EncodeItem (common/hs_ground_items.h): the instance with its bag contents

	bool operator==(const PlayerFullItemRecord &) const = default;
};

struct PlayerFullRecord {
	uint32      character_id = 0;
	uint64      unit_seq = 0;   // the lease's sequences after the session's last fenced commit (ZoneFence::Get)
	uint64      save_seq = 0;
	bool        seqs_known = false;
	uint64      layout = 0;     // PlayerFullLayout(): the profile structs' sizes the bytes were written with
	std::string profile;        // PlayerProfile_Struct
	std::string extended;       // ExtendedProfile_Struct
	std::vector<PlayerFullItemRecord> inventory; // ascending slot

	bool operator==(const PlayerFullRecord &) const = default;
};

// A layout id for the raw profile structs: their sizes, so a build whose structs differ does not read the bytes.
uint64 PlayerFullLayout(size_t profile_size, size_t extended_size);

// The lease's sequences now (hs_character_online, world-ha.md 5.2), as the target reads them at the move's step 5.
struct LeaseSeqs {
	uint64 unit_seq = 0;
	uint64 save_seq = 0;
	bool   known = false;
};
enum class FullCopyUse : uint8 { kUse, kNoSeqs, kSeqsDiffer, kLayout, kEmpty };
const char *FullCopyUseName(FullCopyUse u);
// Whether the carried copy may stand for the character (7.5): both sequences known and equal to the lease's now, and
// written with this build's layout. Anything else: the target loads the character from the DB.
FullCopyUse UseCarriedCopy(const PlayerFullRecord &carried, const LeaseSeqs &lease, uint64 layout_here);

// A crash takeover's choice for a resumed player's soft fields (zone-state.md 9.4 step 2, world-ha.md 8.1; S5-20):
// the copy's player record only when its save_seq is known and equal to the lease's save_seq as the takeover read it
// (`lease_save_seq`, nullopt: no held lease row for the character); else the DB's (the character as loaded).
enum class TakeoverRecordUse : uint8 { kUse, kNoSeqs, kNoLease, kSeqsDiffer };
const char *TakeoverRecordUseName(TakeoverRecordUse u);
TakeoverRecordUse TakeoverUsesRecord(const PlayerRecord &r, std::optional<uint64> lease_save_seq);

// ---------------------------------------------------------------------------------------------------------------------
// Section 15: client-resume's session blob.

struct SessionRecord {
	uint32      character_id = 0;
	std::string blob;

	bool operator==(const SessionRecord &) const = default;
};
constexpr size_t kSessionBlobMaxDefault = 4096; // ZoneState:SessionBlobMax
// A blob over the cap is not written (the player then resumes with a full resync).
inline bool SessionBlobFits(size_t size, size_t max) { return size <= max; }

// ---------------------------------------------------------------------------------------------------------------------
// Section 16: groups and raids.

enum class MemberKind : uint32 { kClient = 0, kBot = 1, kMerc = 2 };

struct GroupMemberRecord {
	std::string name;
	uint32      character_id = 0; // a player's; a bot's or merc's owner is not named here
	MemberKind  kind = MemberKind::kClient;
	bool        here = false;     // in this zone at the save

	bool operator==(const GroupMemberRecord &) const = default;
};

struct GroupRecord {
	uint32      group_id = 0;
	std::string leader;
	std::vector<GroupMemberRecord> members; // the group's slot order
	std::string main_tank;
	std::string assist;
	std::string puller;

	bool operator==(const GroupRecord &) const = default;
};

struct RaidMemberRecord {
	std::string name;
	uint32      character_id = 0; // a player's; 0 for a bot (RaidMember::member is the Bot forced to Client*)
	uint32      group_number = 0xFFFFFFFF; // RAID_GROUPLESS
	bool        group_leader = false;
	bool        raid_leader = false;
	MemberKind  kind = MemberKind::kClient;
	bool        here = false;

	bool operator==(const RaidMemberRecord &) const = default;
};

struct RaidRecord {
	uint32      raid_id = 0;
	std::string leader;
	std::vector<RaidMemberRecord> members; // ascending name

	bool operator==(const RaidRecord &) const = default;
};

// ---------------------------------------------------------------------------------------------------------------------
// Section 17: an open player-player trade.

enum class TradeSide : uint32 { kNone = 0, kTrading = 1, kAccepted = 2, kCompleting = 3 }; // TradeState
struct TradeCoin {
	uint32 pp = 0;
	uint32 gp = 0;
	uint32 sp = 0;
	uint32 cp = 0;
	bool operator==(const TradeCoin &) const = default;
};
struct TradeRecord {
	uint32    a_character_id = 0; // the lower character id
	uint32    b_character_id = 0;
	TradeSide a_state = TradeSide::kTrading;
	TradeSide b_state = TradeSide::kTrading;
	TradeCoin a_coin;
	TradeCoin b_coin;

	bool operator==(const TradeRecord &) const = default;
};
inline uint64 TradeUid(uint32 a, uint32 b) { return ContentUid(kKindTrade, a < b ? a : b); }
inline uint64 GroupUid(uint32 group_id) { return ContentUid(kKindGroup, group_id); }
inline uint64 RaidUid(uint32 raid_id) { return ContentUid(kKindRaid, raid_id); }

// ---------------------------------------------------------------------------------------------------------------------
// The players' whole state.

struct PlayerState {
	std::map<uint64, PlayerRecord>     players;  // by the player's uid
	std::map<uint64, PlayerFullRecord> full;     // by the player's uid (planned move only)
	std::map<uint64, SessionRecord>    sessions; // by the player's uid
	std::map<uint64, GroupRecord>      groups;
	std::map<uint64, RaidRecord>       raids;
	std::map<uint64, TradeRecord>      trades;
	bool has_players = false; // the blob had section 13 (a state from before S5-16 does not speak for players)

	bool operator==(const PlayerState &) const = default;
};

Fields EncodePlayer(const PlayerRecord &r);
Fields EncodePlayerFull(const PlayerFullRecord &r);
Fields EncodeSession(const SessionRecord &r);
Fields EncodeGroup(const GroupRecord &r);
Fields EncodeRaid(const RaidRecord &r);
Fields EncodeTrade(const TradeRecord &r);

// Adds sections 13-17. Sections 13, 15 and 16 are written even when empty (they speak for the zone's players: none);
// 14 only with records (a planned move's), 17 always (droppable).
void AddPlayers(StateBuilder &builder, const PlayerState &state);

// Reads sections 13-17. False on a malformed record, a player whose character id is 0 or listed twice, a trade whose
// uid is not its lower character id's, a trade of a character with itself.
bool ReadPlayers(const Blob &blob, PlayerState &out, std::vector<std::string> &skipped, std::string &error);

// ---------------------------------------------------------------------------------------------------------------------
// The rules a load follows (pure).

// What a load of `kind` keeps of a player's offers (3.11.1): returns the record with what it cancels cleared, and the
// names of what it cancelled. A load in place and a planned move keep everything; a takeover keeps the rez offer and
// an accepted duel, and cancels translocate and sacrifice offers, a pending duel challenge, a guild invitation and a
// zone summon in progress.
PlayerRecord OffersAfterLoad(LoadKind kind, const PlayerRecord &r, std::vector<std::string> &cancelled);

// A trade on load (3.7, question 17.2): a load in place and a planned move keep it with both accept flags cleared (each
// trader must accept again what it sees after the load); a takeover cancels it (false).
bool TradeAfterLoad(LoadKind kind, const TradeRecord &in, TradeRecord &out);

// What a load holds for a player who is not in the zone (question 17.13): the player's own records and the bots,
// mercs and pets it owns (a bot's pet with its bot), with their buffs, hate and AI records (by uid), until the player
// arrives (zone-in or resume) or the hold runs out.
struct HeldPlayer {
	uint32                 character_id = 0;
	uint64                 uid = 0;            // the player's uid in the state
	std::optional<PlayerRecord>  player;
	std::optional<SessionRecord> session;
	std::optional<PlayerFullRecord> full;
	CompanionState         companions;          // bots, mercs, pets (heal rotations are not held)
	NpcCombatState         combat;              // sections 6-8 of the player and its companions, and section 2's records
	std::set<uint64>       trades;              // trade uids naming it (a trade needs both: dropped)
};
// Builds one HeldPlayer per player record whose character is not in `here` (character ids of the players in the
// zone), and one for each owner of a held bot, merc or pet when the owner has no player record (its record was not
// carried, but its companions were). Pets whose owner is a held bot go with the bot's owner.
std::map<uint32, HeldPlayer> PlanHeld(const PlayerState &players, const CompanionState &companions,
	const NpcCombatState &combat, const std::set<uint32> &here);

// How a held player arrives (zone-in from character select or another zone; a resume onto its held client or a
// placeholder).
enum class Arrival : uint8 { kZoneIn, kResume };
// Whether a zone-in may use the hold (a resume always may). Only an owner who comes back from character select
// (`login_from_world`: character_data.ingame, which world sets at enter-world and a zone clears at the player's
// disconnect) and whose character was last saved (`last_save_unix`: character_data.last_login, Client::Save's stamp,
// as the zone-in read it) before the hold began (`hold_started_unix`) was away the whole time: it camped or lost its
// link, as a takeover's player may log in again. A player who comes from another zone, or who was saved anywhere
// after the hold began, played on elsewhere: its pet may have died, its bots been camped, its fights ended, so the
// held records are stale. nullptr: the hold is used; else why it is dropped.
const char *ZoneInDropsHold(bool login_from_world, uint32 last_save_unix, uint32 hold_started_unix);
// A planned move's hold (LoadKind kMove, S5-17, zone-state.md 7.6): its players come back through a loading screen, a
// zone-in from "another zone" (the decoy zone change). The hold is used unless the character was saved after the
// hold began (it played on somewhere else); the source's last save (step 0) is before the hold.
const char *MoveZoneInDropsHold(uint32 last_save_unix, uint32 hold_started_unix);

// What the arrival does with the held records: the player record and session blob only on a resume (a zone-in loaded
// the character from the DB, which is newer than the copy then); the companions on both (17.13: "made at the owner's
// resume"; a zone-in within the hold counts only when ZoneInDropsHold allows it). Bots
// and mercs in `live_bots` / `live_mercs` (by id) are updated in place, the others made from the player DB; the pet
// record is applied to the owner's pet when it has one (`has_pet`), else made.
struct ArrivalPlan {
	bool                apply_player = false;
	bool                apply_session = false;
	std::vector<uint64> update_bots;  // record uids
	std::vector<uint64> make_bots;
	std::vector<uint64> update_mercs;
	std::vector<uint64> make_mercs;
	uint64              pet = 0;      // the owner's pet record uid, 0: none
	bool                make_pet = false;
	std::vector<uint64> bot_pets;     // records of pets owned by the held bots (applied once their bot is up)
};
ArrivalPlan PlanArrival(const HeldPlayer &held, Arrival how, const std::set<uint32> &live_bots,
	const std::set<uint32> &live_mercs, bool has_pet);

// The hold's length: a player has ZoneState:ResumeWaitSeconds to come back (as a placeholder waits, section 12) and
// then the link-dead time a held client would have had (Zone:ClientLinkdeadMS).
inline uint64 HoldMs(uint32 resume_wait_s, uint32 linkdead_ms) { return uint64(resume_wait_s) * 1000 + linkdead_ms; }

} // namespace hs::zone_state
