/*
	Fellowships and their campsites for the RoF2 client.

	Ported from The Second Calling community release (GPL-3), zone/fellowship.{h,cpp}, reduced to the
	RoF2 paths on a stock EQEmu server: create, invite, accept and decline, leave, remove, promote,
	disband, the MOTD, the sharing flag, /fsay, the campsite kit catalog, building and destroying a
	camp, its campfire and buff, and the insignia's return to it. Vitality is stored and sent
	(zone/fellowship_vitality.cpp) but only scripts change it. Left out: XP sharing (the flag is stored
	and shown but moves no experience), corpse consent, multiclass rosters, the ToB
	client and the server's other custom systems.

	Wire layouts follow the Hailstone client's docs/protocol/rof2-packets.md "Fellowships" where the
	fork's comments disagree: the roster starts with version 5, the campsite trailer is y, x, z, zone,
	expiry, expiry, unused, active, and the invitation is the 0x434-byte body with the inviter at 12.

	Rules the client relies on:
	  1. The first roster member leads. There is no leader flag; a promotion reorders the roster.
	  2. A removal is a roster for the same fellowship that leaves the character out.
	  3. At most twelve members: RoF2's roster has twelve slots.
*/
#pragma once

#include "common/hailstone/fellowship_kits.h"
#include "common/types.h"

#include <string>
#include <vector>

class Client;

constexpr uint32 FELLOWSHIP_MAX_MEMBERS = 12;

// eqstr ids the RoF2 client ships.
constexpr uint32 FELLOWSHIP_STR_NOT_A_MEMBER          = 4573;  // You are not a member of a fellowship.
constexpr uint32 FELLOWSHIP_STR_YOU_LEFT              = 4590;  // You are no longer in a fellowship.
constexpr uint32 FELLOWSHIP_STR_DISBANDED             = 4591;  // Your fellowship has disbanded.
constexpr uint32 FELLOWSHIP_STR_MEMBER_LEFT           = 4592;  // %1 has left the fellowship.
constexpr uint32 FELLOWSHIP_STR_TARGET_IN_ONE         = 11010; // Target is already in a fellowship.
constexpr uint32 FELLOWSHIP_STR_FULL                  = 11011; // Fellowship is full
constexpr uint32 FELLOWSHIP_STR_ALREADY_LEADER        = 11013; // That player is already the fellowship leader.
constexpr uint32 FELLOWSHIP_STR_MOTD                  = 11014; // Fellowship MOTD: %1
constexpr uint32 FELLOWSHIP_STR_NO_CAMPSITE           = 11017; // Your Fellowship does not have a campsite.
constexpr uint32 FELLOWSHIP_STR_JOIN_TOO_RECENT_OTHER = 6480;  // Cannot add %1 ... for another %2 hours and %3 minutes
constexpr uint32 FELLOWSHIP_STR_JOIN_TOO_RECENT_SELF  = 6481;  // You cannot create or join a fellowship for another %1 hours and %2 minutes
constexpr uint32 FELLOWSHIP_STR_CANNOT_PLACE_HERE     = 9195;  // Cannot place a camp at this location.
constexpr uint32 FELLOWSHIP_STR_NOT_ENOUGH_IN_ZONE    = 9196;  // You do not have enough fellowship members in the zone to create the camp.
constexpr uint32 FELLOWSHIP_STR_NO_TELEPORT_HERE      = 11016; // Your campsite is in an area that cannot be teleported to.

// The campfire model: PEQ's own campfire NPCs are race 567.
constexpr uint16 FELLOWSHIP_CAMPFIRE_RACE = 567;

// Campsite kit categories: ids from RoF2's Resources/campsitecategories.txt (1 General, 6 Illusions,
// 7 Buffs). The client asks with the bit 1 << id. The categories and the kits are content now
// (hs_fellowship_kit_categories, hs_fellowship_kits; docs/server/hailstone-native.md section 5).
constexpr uint8 FELLOWSHIP_CAT_GENERAL  = hailstone::fellowship::kCategoryGeneral;
constexpr uint8 FELLOWSHIP_CAT_ILLUSION = hailstone::fellowship::kCategoryIllusion;
constexpr uint8 FELLOWSHIP_CAT_BUFF     = hailstone::fellowship::kCategoryBuff;

// One row of the campsite kit catalog (0x074d): hs_fellowship_kits as the zone plays it.
using FellowshipKit = hailstone::fellowship::Kit;

struct ZoneFellowshipMember {
	uint32      character_id = 0;
	std::string name;
	uint32      level        = 0;
	uint32      class_id     = 0;
	uint32      zone_id      = 0;
	uint32      last_seen    = 0;
	bool        xp_sharing   = false;
	bool        xp_capped    = false;
};

struct ZoneFellowshipCampsite {
	bool   valid       = false;
	float  x           = 0.0f;
	float  y           = 0.0f;
	float  z           = 0.0f;
	float  heading     = 0.0f;
	uint32 zone_id     = 0;
	uint32 instance_id = 0;
	uint32 kit_id      = 0;
	uint32 owner_id    = 0;   // only this character may destroy it
	uint32 expires     = 0;   // unix time; 0 never
	uint16 entity_id   = 0;   // the campfire in this zone, if spawned here
};

struct ZoneFellowship {
	uint32                            id = 0;
	std::string                       motd;
	ZoneFellowshipCampsite            campsite;
	std::vector<ZoneFellowshipMember> members;   // [0] is the leader

	bool IsLeader(uint32 character_id) const {
		return !members.empty() && members.front().character_id == character_id;
	}
	bool IsMember(uint32 character_id) const { return IndexOf(character_id) >= 0; }
	int  IndexOf(uint32 character_id) const;
	bool IsFull() const { return members.size() >= FELLOWSHIP_MAX_MEMBERS; }
};

namespace Fellowships {

// Rule Fellowship:Enabled, and a RoF2 client (the only one whose opcodes are mapped).
bool Enabled();
bool EnabledFor(Client *c);

// Every read goes to the database and every change is written before anything is sent, so zones
// never hold diverging copies of one fellowship. Roster names, levels, classes and zones come from
// character_data.
bool Load(uint32 fellowship_id, ZoneFellowship &out);
bool LoadForCharacter(uint32 character_id, ZoneFellowship &out);

// Whether two characters are in the same fellowship, online or not (housing access).
bool ShareFellowship(uint32 character_a, uint32 character_b);

// Sends the character's fellowship, or an empty roster when there is none.
void SendStateFor(Client *c);

bool Create(Client *c);

// target_spawn_id is the target's spawn id, so an invitation works in one zone only.
void Invite(Client *inviter, uint32 target_spawn_id);
// The accept (action 3) carries nothing; the invitation recorded by Invite says what it accepts.
void Accept(Client *invitee);
// Action 4: the dialog's no and its timeout.
void Decline(Client *c);
void Leave(Client *c);
void Remove(Client *leader, uint32 target_character_id);
void Disband(Client *leader);
void Promote(Client *leader, uint32 target_character_id);
void SetMotd(Client *leader, const char *text);
void ToggleXPShare(Client *actor, uint32 target_character_id);

// /fsay (channel 21): to the other members, wherever they are.
void Say(Client *c, uint8 chan_num, uint8 language, uint8 lang_skill, const char *message);

// The kits this zone plays, in catalog order, disabled ones included (existing camps still resolve them).
// Loaded from hs_fellowship_kits at boot, then again whenever an apply changes domain 23, and at every other
// version notice while the list does not match world's journal; only rows that match the journal are taken
// (hs::content::LoadZoneKits, hailstone::fellowship::ResolveZoneKits).
const std::vector<FellowshipKit> &Kits();
// at_boot: once, from zone main (also registers the domain-23 and version hooks); false reads again now.
void LoadKits(bool at_boot);

void SendKitCatalog(Client *c, uint32 available_only, uint32 category_mask);
void CreateCampsite(Client *c, uint32 kit_id);
void DestroyCampsite(Client *c);
// The insignia's spell (rule CampsiteReturnSpellID) has no effect of its own; the server moves the
// caster to the camp. Returns false when there was nowhere to go.
bool TeleportToCampsite(Client *c);

// Zone boot and repop: the campfires of camps in this zone.
void SpawnZoneCampfires();
// Periodic: expires camps and removes campfires whose camp moved or ended.
void Process();
// Periodic: the campfire's spell for members in range, and off again for those who leave it.
void PulseCampfireBuffs();

// Zone-in: the roster, the other members' rosters (this member's zone), stale campfire buffs.
void OnZoneIn(Client *c);
void HandleZoneOut(Client *c);
// A level change: the other members' rosters show it.
void NotifyMembersOf(Client *c);

// Relayed through world: refresh every listed character in this zone.
void ApplyRemoteUpdate(uint32 fellowship_id, const uint32 *character_ids, uint32 count);

} // namespace Fellowships
