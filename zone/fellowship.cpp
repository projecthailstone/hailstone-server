/*
	Fellowships and their campsites for the RoF2 client.

	Ported from The Second Calling community release (GPL-3), zone/fellowship.cpp. See fellowship.h for
	what was kept and what was left out.

	There is no in-memory registry: every read goes to the database and every change is written back
	before anything is sent. The one per-zone state is the campfires spawned here (entity ids mean
	nothing outside this process) and the open invitations (an invitation names a spawn of this zone).
*/
#include "zone/fellowship.h"

#include "common/bodytypes.h"
#include "common/classes.h"
#include "common/eq_packet_structs.h"
#include "common/fellowship_kit_domains.h"
#include "common/misc_functions.h"
#include "common/rulesys.h"
#include "common/servertalk.h"
#include "common/strings.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/map.h"
#include "zone/npc.h"
#include "zone/worldserver.h"
#include "zone/zone.h"
#include "zone/zone_content_feed.h"
#include "zone/zone_state_systems.h"
#include "zone/zonedb.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "zone/zone_globals.h"

namespace {

// RoF2's opcodes and sizes (Hailstone docs/protocol/rof2-packets.md "Fellowships").
constexpr uint32 kActionSize       = 0x434; // 0x7121
constexpr uint32 kInviteSize       = 0x434; // 0x62ab, the inviter's spawn id at 12
constexpr uint32 kRosterSize       = 2564;  // 0x6e4d with the campsite trailer
constexpr uint32 kRosterVersion    = 5;
constexpr uint32 kRosterHeaderSize = 1100;
constexpr uint32 kMemberSize       = 84;

// Open invitations by the invitee's character id. RoF2's yes (action 3) carries nothing else, so this
// is the only record of what is being accepted. Not stored: an invitation names a spawn of this zone.
struct PendingInvite {
	uint32 fellowship_id;
	uint32 inviter_character_id;
	uint32 expires;
};
thread_local std::map<uint32, PendingInvite> s_pending_invites;

// fellowship id -> its campfire in this zone. `members` is cached for the buff pulse and refreshed every
// 30 seconds.
struct ZoneCampfire {
	uint16              entity_id = 0;
	uint32              spell_id  = 0;
	uint32              roster_at = 0;
	bool                fire_lost = false;
	std::vector<uint32> members;
};
thread_local std::map<uint32, ZoneCampfire> s_campfires;

// The campsite kits this zone plays (Fellowships::Kits): the seed until LoadKits(true) runs at boot.
std::vector<FellowshipKit> &KitList()
{
	thread_local static std::vector<FellowshipKit> kits = hailstone::fellowship::SeedKits(); // per zone thread (H5-3b)
	return kits;
}

// Every kit spell this zone has known (one set per zone thread, H5-3b): the seed's and every list it loaded; it only grows. Campfire buffs are
// permanent and saved with the character, so a kit deleted or moved to another spell must still have its old
// spell stripped (FadeKitBuffs, StripStaleKitBuffs).
std::set<uint32> &KitSpellsEverKnown()
{
	thread_local static std::set<uint32> spells = [] {
		std::set<uint32> s;
		for (const auto &k : hailstone::fellowship::SeedKits()) {
			if (k.spell_id) {
				s.insert(k.spell_id);
			}
		}
		return s;
	}();
	return spells;
}

// Where KitList() stands against world's journal: Boot (the seed or only the rows that matched at boot), Clean,
// or Stale (a read after an apply was refused; the older list is kept). Anything but Clean reads again at the
// next version notice (hs::content::zone::OnVersion).
enum class KitListState { Boot, Clean, Stale };
thread_local KitListState s_kit_state          = KitListState::Boot;
thread_local bool         s_kits_read_in_notice = false; // the domain-23 hook read them during this notice

// One Fellowship Campfire Materials per empowered camp (live since 2019); the plain campfire is free. A kit's own
// material_item_id wins over the rule.
uint32 RequiredItemForKit(const FellowshipKit &kit)
{
	return hailstone::fellowship::RequiredItem(
		kit, static_cast<uint32>(std::max(0, RuleI(Fellowship, CampsiteMaterialItemID))));
}

// Disabled kits too: an existing camp keeps its buff.
uint32 KitSpell(uint32 kit_id)
{
	const auto *k = hailstone::fellowship::FindKit(KitList(), kit_id);
	return k ? k->spell_id : 0;
}

uint32 Now()
{
	return static_cast<uint32>(time(nullptr));
}

uint32 ThisZone()
{
	return zone ? zone->GetZoneID() : 0;
}

uint32 ThisInstance()
{
	return zone ? zone->GetInstanceID() : 0;
}

void PutU32(std::vector<uint8> &b, size_t at, uint32 v)
{
	memcpy(b.data() + at, &v, sizeof(v));
}

void PutF32(std::vector<uint8> &b, size_t at, float v)
{
	memcpy(b.data() + at, &v, sizeof(v));
}

void PutStr(std::vector<uint8> &b, size_t at, size_t field, const std::string &s)
{
	const size_t n = std::min(s.size(), field - 1);
	memcpy(b.data() + at, s.data(), n);
}

// --- loading ---------------------------------------------------------------

bool LoadMembers(uint32 fellowship_id, ZoneFellowship &f)
{
	auto results = database.QueryDatabase(fmt::format(
		"SELECT m.`character_id`, m.`xp_sharing`, m.`xp_capped`, "
		"cd.`name`, cd.`level`, cd.`class`, cd.`zone_id`, cd.`last_login` "
		"FROM `fellowship_member` m "
		"JOIN `character_data` cd ON cd.`id` = m.`character_id` "
		"WHERE m.`fellowship_id` = {} AND cd.`deleted_at` IS NULL ORDER BY m.`sort_order` ASC",
		fellowship_id
	));
	if (!results.Success()) {
		return false;
	}

	for (auto row = results.begin(); row != results.end(); ++row) {
		ZoneFellowshipMember m;
		m.character_id = Strings::ToUnsignedInt(row[0]);
		m.xp_sharing   = Strings::ToUnsignedInt(row[1]) != 0;
		m.xp_capped    = Strings::ToUnsignedInt(row[2]) != 0;
		m.name         = row[3] ? row[3] : "";
		m.level        = Strings::ToUnsignedInt(row[4]);
		m.class_id     = Strings::ToUnsignedInt(row[5]);
		m.zone_id      = Strings::ToUnsignedInt(row[6]);
		m.last_seen    = Strings::ToUnsignedInt(row[7]);
		f.members.push_back(m);
	}

	// A member standing in this zone is here now, at the level they have now (a new level is not saved yet).
	for (auto &m : f.members) {
		if (Client *online = entity_list.GetClientByCharID(m.character_id)) {
			m.zone_id   = ThisZone();
			m.last_seen = Now();
			m.level     = online->GetLevel();
		}
	}
	return true;
}

bool LoadHeader(const std::string &where, ZoneFellowship &f)
{
	auto results = database.QueryDatabase(fmt::format(
		"SELECT fs.`id`, fs.`motd`, fs.`campsite_zone_id`, fs.`campsite_instance_id`, "
		"fs.`campsite_x`, fs.`campsite_y`, fs.`campsite_z`, fs.`campsite_heading`, "
		"fs.`campsite_kit_id`, fs.`campsite_owner_id`, fs.`campsite_expires` "
		"FROM `fellowship` fs {} LIMIT 1",
		where
	));
	if (!results.Success() || results.RowCount() == 0) {
		return false;
	}

	auto row = results.begin();
	f.id                   = Strings::ToUnsignedInt(row[0]);
	f.motd                 = row[1] ? row[1] : "";
	f.campsite.zone_id     = Strings::ToUnsignedInt(row[2]);
	f.campsite.instance_id = Strings::ToUnsignedInt(row[3]);
	f.campsite.x           = Strings::ToFloat(row[4]);
	f.campsite.y           = Strings::ToFloat(row[5]);
	f.campsite.z           = Strings::ToFloat(row[6]);
	f.campsite.heading     = Strings::ToFloat(row[7]);
	f.campsite.kit_id      = Strings::ToUnsignedInt(row[8]);
	f.campsite.owner_id    = Strings::ToUnsignedInt(row[9]);
	f.campsite.expires     = Strings::ToUnsignedInt(row[10]);

	// Expiry is checked on every read, so an expired camp is gone even where no zone holds its fire.
	f.campsite.valid = f.campsite.zone_id != 0 && (f.campsite.expires == 0 || f.campsite.expires > Now());

	auto fire = s_campfires.find(f.id);
	f.campsite.entity_id = fire == s_campfires.end() ? 0 : fire->second.entity_id;
	return true;
}

// --- saving ----------------------------------------------------------------

void SaveMotd(const ZoneFellowship &f)
{
	database.QueryDatabase(fmt::format(
		"UPDATE `fellowship` SET `motd` = '{}' WHERE `id` = {}", Strings::Escape(f.motd), f.id));
}

void SaveCampsite(const ZoneFellowship &f)
{
	database.QueryDatabase(fmt::format(
		"UPDATE `fellowship` SET `campsite_zone_id` = {}, `campsite_instance_id` = {}, "
		"`campsite_x` = {}, `campsite_y` = {}, `campsite_z` = {}, `campsite_heading` = {}, "
		"`campsite_kit_id` = {}, `campsite_owner_id` = {}, `campsite_expires` = {} WHERE `id` = {}",
		f.campsite.valid ? f.campsite.zone_id : 0, f.campsite.valid ? f.campsite.instance_id : 0,
		f.campsite.x, f.campsite.y, f.campsite.z, f.campsite.heading,
		f.campsite.kit_id, f.campsite.owner_id, f.campsite.expires, f.id
	));
}

// Two zones may change one fellowship at once. A write that counts or rewrites the roster takes this
// row lock inside a transaction, so the other zone's write waits for the commit.
bool LockFellowshipRow(uint32 fellowship_id)
{
	const auto r = database.QueryDatabase(fmt::format(
		"SELECT `id` FROM `fellowship` WHERE `id` = {} FOR UPDATE", fellowship_id));
	return r.Success() && r.RowCount() == 1;
}

// Rewrites the whole roster (at most twelve rows; sort_order is positional). A member another zone
// added since `f` was loaded is kept after f's members; only `removed_id` is dropped. Returns how many
// such members were kept: the caller reloads `f` when it is not 0.
int SaveRoster(const ZoneFellowship &f, uint32 removed_id = 0)
{
	struct Row { uint32 character_id; bool xp_sharing; bool xp_capped; };
	std::vector<Row> rows;
	for (const auto &m : f.members) {
		rows.push_back({ m.character_id, m.xp_sharing, m.xp_capped });
	}

	database.TransactionBegin();
	int kept = 0;
	if (LockFellowshipRow(f.id)) {
		auto current = database.QueryDatabase(fmt::format(
			"SELECT `character_id`, `xp_sharing`, `xp_capped` FROM `fellowship_member` "
			"WHERE `fellowship_id` = {} ORDER BY `sort_order` ASC", f.id));
		for (auto row = current.begin(); row != current.end(); ++row) {
			const uint32 id    = Strings::ToUnsignedInt(row[0]);
			const bool   known = std::any_of(rows.begin(), rows.end(), [id](const Row &r) { return r.character_id == id; });
			if (id && id != removed_id && !known && rows.size() < FELLOWSHIP_MAX_MEMBERS) {
				rows.push_back({ id, Strings::ToUnsignedInt(row[1]) != 0, Strings::ToUnsignedInt(row[2]) != 0 });
				++kept;
			}
		}
	}

	database.QueryDatabase(fmt::format("DELETE FROM `fellowship_member` WHERE `fellowship_id` = {}", f.id));
	if (!rows.empty()) {
		std::string values;
		for (size_t i = 0; i < rows.size(); ++i) {
			if (!values.empty()) {
				values += ", ";
			}
			values += fmt::format("({}, {}, {}, {}, {}, {})",
				rows[i].character_id, f.id, i, rows[i].xp_sharing ? 1 : 0, rows[i].xp_capped ? 1 : 0, Now());
		}
		database.QueryDatabase(fmt::format(
			"INSERT INTO `fellowship_member` "
			"(`character_id`, `fellowship_id`, `sort_order`, `xp_sharing`, `xp_capped`, `joined`) VALUES {}", values));
	}

	if (!database.TransactionCommit().Success()) {
		database.TransactionRollback();
		LogError("Fellowship: the roster save of fellowship [{}] failed and was rolled back", f.id);
		return 0;
	}
	return kept;
}

// --- campfires -------------------------------------------------------------

// A campfire built in memory, so camps need no npc_types row: untargetable, immune to damage and aggro,
// named and findable (the Find window can lead a player back to it).
NPC *SpawnCampfire(const glm::vec4 &position)
{
	auto npc_type = new NPCType;
	memset(npc_type, 0, sizeof(NPCType));

	strn0cpy(npc_type->name, "Fellowship_Campfire", sizeof(npc_type->name));
	npc_type->race         = FELLOWSHIP_CAMPFIRE_RACE;
	npc_type->gender       = 2;
	npc_type->class_       = Class::Warrior;
	npc_type->level        = 1;
	npc_type->size         = 3;
	npc_type->max_hp       = 1000;
	npc_type->current_hp   = 1000;
	npc_type->light        = 1;
	npc_type->runspeed     = 0.0f;
	npc_type->bodytype     = BodyType::Humanoid;
	npc_type->untargetable = true;
	npc_type->show_name    = true;
	npc_type->findable     = true;
	strn0cpy(npc_type->special_abilities,
		fmt::format("{},1^{},1^{},1^{},1",
			SpecialAbility::MeleeImmunity, SpecialAbility::MagicImmunity,
			SpecialAbility::AggroImmunity, SpecialAbility::BeingAggroImmunity).c_str(),
		sizeof(npc_type->special_abilities));

	auto npc = new NPC(npc_type, nullptr, position, GravityBehavior::Ground);
	npc->GiveNPCTypeData(npc_type);
	entity_list.AddNPC(npc, true, true);
	return npc;
}

// The NPC behind a remembered entity id, if it is still our campfire (ids are reused, and a repop
// marks every NPC for removal).
NPC *CampfireNPC(uint16 entity_id)
{
	Mob *m = entity_id ? entity_list.GetMob(entity_id) : nullptr;
	if (!m || !m->IsNPC() || m->GetRace() != FELLOWSHIP_CAMPFIRE_RACE ||
		strncmp(m->GetName(), "Fellowship_Campfire", 19) != 0 || m->CastToNPC()->GetDepop()) {
		return nullptr;
	}
	return m->CastToNPC();
}

// A campfire for `f` in this zone, if its camp is here.
void EnsureCampfire(ZoneFellowship &f)
{
	if (!f.campsite.valid || f.campsite.zone_id != ThisZone() || f.campsite.instance_id != ThisInstance()) {
		return;
	}

	auto existing = s_campfires.find(f.id);
	if (existing != s_campfires.end() && CampfireNPC(existing->second.entity_id)) {
		f.campsite.entity_id = existing->second.entity_id;
		return;
	}

	NPC *fire = SpawnCampfire(glm::vec4(f.campsite.x, f.campsite.y, f.campsite.z, f.campsite.heading));
	if (!fire) {
		return;
	}

	ZoneCampfire cf;
	cf.entity_id         = fire->GetID();
	cf.spell_id          = KitSpell(f.campsite.kit_id);
	s_campfires[f.id]    = cf;
	f.campsite.entity_id = fire->GetID();
}

void DespawnCampfire(uint32 fellowship_id)
{
	auto it = s_campfires.find(fellowship_id);
	if (it == s_campfires.end()) {
		return;
	}

	// The campfire spells are permanent: take the buff back from everyone it reached.
	if (it->second.spell_id) {
		for (uint32 character_id : it->second.members) {
			Client *mc = entity_list.GetClientByCharID(character_id);
			if (mc && mc->FindBuff(it->second.spell_id)) {
				mc->BuffFadeBySpellID(it->second.spell_id);
			}
		}
	}

	if (NPC *fire = CampfireNPC(it->second.entity_id)) {
		entity_list.UpdateFindableNPCState(fire, true); // a depop does not take it out of the Find window
		fire->Depop(false);
	}
	s_campfires.erase(it);
}

// Fades every campfire spell `c` holds except `keep` (0 none).
// Every kit spell this process has known, retired ones too (KitSpellsEverKnown).
void FadeKitBuffs(Client *c, uint32 keep)
{
	for (const uint32 spell_id : KitSpellsEverKnown()) {
		if (spell_id != keep && c->FindBuff(spell_id)) {
			c->BuffFadeBySpellID(spell_id);
		}
	}
}

// A member who left or was removed: their campfire buffs go, and this zone's cached roster drops them now.
void FadeKitBuffsForLeaver(uint32 fellowship_id, uint32 character_id)
{
	auto it = s_campfires.find(fellowship_id);
	if (it != s_campfires.end()) {
		auto &m = it->second.members;
		m.erase(std::remove(m.begin(), m.end(), character_id), m.end());
	}
	if (Client *c = entity_list.GetClientByCharID(character_id)) {
		FadeKitBuffs(c, 0);
	}
}

// Drops an invitation whose time is up. Returns true if it is still open.
bool PruneExpiredInvite(std::map<uint32, PendingInvite>::iterator it)
{
	if (it == s_pending_invites.end()) {
		return false;
	}
	if (Now() > it->second.expires) {
		s_pending_invites.erase(it);
		return false;
	}
	return true;
}

// --- sending ---------------------------------------------------------------

// 0x6e4d, 2564 bytes (Hailstone docs/protocol/rof2-packets.md "Fellowships: roster"):
//   +0 u32 version (5), +4 u32 id, +8 name[64], +72 motd[1024], +1096 u32 count,
//   +1100 12 x {u32 character id, name[64], u32 zone, u32 level, u32 class, u32 last seen},
//   +2108 u32, +2112 12 x 32-byte handles, +2496 sharing[12], +2508 capped[12], +2520 offline[12],
//   +2532 the campsite: f32 y, f32 x, f32 z, u32 zone, u32 expiry, u32 expiry, u32, u32 active.
// The fork sent 0 as the version and set only the zone (+12) and "valid" at +16 in the trailer; the
// Hailstone client refuses a roster whose version is not 5 and reads the camp's active flag at +28.
// An empty fellowship (null, or no members) tells the client it is not, or no longer, in one.
void SendState(Client *c, const ZoneFellowship *f)
{
	if (!c) {
		return;
	}

	std::vector<uint8> b(kRosterSize, 0);
	PutU32(b, 0, kRosterVersion);

	if (f) {
		PutU32(b, 4, f->id);
		PutStr(b, 72, 1024, f->motd);

		uint32 count = static_cast<uint32>(f->members.size());
		if (count > FELLOWSHIP_MAX_MEMBERS) {
			LogError("Fellowship: [{}] has [{}] members; sending the first [{}]", f->id, count, FELLOWSHIP_MAX_MEMBERS);
			count = FELLOWSHIP_MAX_MEMBERS;
		}
		PutU32(b, 1096, count);

		for (uint32 i = 0; i < count; ++i) {
			const auto  &m  = f->members[i];
			const size_t at = kRosterHeaderSize + i * kMemberSize;
			PutU32(b, at, m.character_id);
			PutStr(b, at + 4, 64, m.name);
			PutU32(b, at + 68, m.zone_id);
			PutU32(b, at + 72, m.level);
			PutU32(b, at + 76, m.class_id);
			PutU32(b, at + 80, m.last_seen);
			b[2496 + i] = m.xp_sharing ? 1 : 0;
			b[2508 + i] = m.xp_capped ? 1 : 0;
			// A member with no known zone is offline. A member in another zone cannot be told from a logged-out
			// one here (character_data keeps the last zone), so only the zone-less case is flagged.
			b[2520 + i] = m.zone_id == 0 ? 1 : 0;
		}

		if (count && f->campsite.valid) {
			PutF32(b, 2532, f->campsite.y);
			PutF32(b, 2536, f->campsite.x);
			PutF32(b, 2540, f->campsite.z);
			PutU32(b, 2544, f->campsite.zone_id);
			PutU32(b, 2548, f->campsite.expires);
			PutU32(b, 2552, f->campsite.expires);
			PutU32(b, 2560, 1);
		}
	}

	auto outapp = std::make_unique<EQApplicationPacket>(OP_FellowshipUpdate, static_cast<uint32>(b.size()));
	memcpy(outapp->pBuffer, b.data(), b.size());
	c->QueuePacket(outapp.get());
}

void SendRemoval(Client *c, uint32 fellowship_id)
{
	ZoneFellowship gone;
	gone.id = fellowship_id;
	SendState(c, &gone);
}

// Tells world to have every zone refresh the listed characters (members, and one who just left).
void RelayUpdate(uint32 fellowship_id, const std::vector<uint32> &character_ids)
{
	ServerFellowshipUpdate_Struct up{};
	up.fellowship_id = fellowship_id;
	const uint32 cap = static_cast<uint32>(sizeof(up.character_ids) / sizeof(up.character_ids[0]));
	for (uint32 id : character_ids) {
		if (up.character_count >= cap) {
			break;
		}
		up.character_ids[up.character_count++] = id;
	}
	if (!up.character_count) {
		return;
	}
	auto pack = std::make_unique<ServerPacket>(ServerOP_FellowshipUpdate, sizeof(up));
	memcpy(pack->pBuffer, &up, sizeof(up));
	worldserver.SendPacket(pack.get());
}

void SendStateToMembers(const ZoneFellowship &f, uint32 also_notify = 0)
{
	std::vector<uint32> ids;
	for (const auto &m : f.members) {
		if (Client *mc = entity_list.GetClientByCharID(m.character_id)) {
			SendState(mc, &f);
		}
		ids.push_back(m.character_id);
	}
	if (also_notify) {
		ids.push_back(also_notify);
	}
	RelayUpdate(f.id, ids);
}

// --- the rejoin cooldown -----------------------------------------------------
// Live: a fellowship may be joined once every 20 hours. Kept in a data bucket because the character to
// check has usually just left and has no member row.
const char *const kJoinBucket = "fellowship_last_join";

uint32 JoinCooldownRemaining(Client *c)
{
	const uint32 window = static_cast<uint32>(std::max(0, RuleI(Fellowship, RejoinCooldownSeconds)));
	if (!window || !c) {
		return 0;
	}
	const uint32 last = Strings::ToUnsignedInt(c->GetBucket(kJoinBucket));
	if (!last) {
		return 0;
	}
	const uint32 now = Now();
	return now >= last + window ? 0 : (last + window) - now;
}

void StampJoin(Client *c)
{
	if (c && RuleI(Fellowship, RejoinCooldownSeconds) > 0) {
		c->SetBucket(kJoinBucket, std::to_string(Now()));
	}
}

void TellCooldown(Client *c, uint32 remaining)
{
	c->MessageString(Chat::Yellow, FELLOWSHIP_STR_JOIN_TOO_RECENT_SELF,
		std::to_string(remaining / 3600).c_str(), std::to_string((remaining % 3600) / 60).c_str());
}

// Destroys a fellowship and tells every former member, here and in other zones.
void DestroyFellowship(const ZoneFellowship &f, uint32 message_string_id)
{
	DespawnCampfire(f.id);

	database.QueryDatabase(fmt::format("DELETE FROM `fellowship_member` WHERE `fellowship_id` = {}", f.id));
	database.QueryDatabase(fmt::format("DELETE FROM `fellowship` WHERE `id` = {}", f.id));

	for (auto pi = s_pending_invites.begin(); pi != s_pending_invites.end();) {
		pi = pi->second.fellowship_id == f.id ? s_pending_invites.erase(pi) : std::next(pi);
	}

	std::vector<uint32> ids;
	for (const auto &m : f.members) {
		ids.push_back(m.character_id);
		Client *mc = entity_list.GetClientByCharID(m.character_id);
		if (!mc) {
			continue;
		}
		FadeKitBuffs(mc, 0);
		SendRemoval(mc, f.id);
		if (message_string_id) {
			mc->MessageString(Chat::Yellow, message_string_id);
		}
	}
	// The rows are gone, so each zone finds nothing for these characters and clears their window.
	RelayUpdate(f.id, ids);
	LogInfo("Fellowship: [{}] destroyed", f.id);
}

// The camp's chat lines go to every member: here directly, elsewhere through world.
void TellCampsiteToMembers(const ZoneFellowship &f, const std::string &line)
{
	// The receiving zone shows ServerOP_CZMessage text as is (no printf), so it goes unescaped.
	for (const auto &m : f.members) {
		if (Client *mc = entity_list.GetClientByCharID(m.character_id)) {
			mc->Message(Chat::Yellow, "%s", line.c_str());
			continue;
		}
		auto pack = std::make_unique<ServerPacket>(ServerOP_CZMessage, sizeof(CZMessage_Struct));
		auto *cz  = reinterpret_cast<CZMessage_Struct *>(pack->pBuffer);
		cz->update_type       = CZUpdateType_Character;
		cz->update_identifier = static_cast<int>(m.character_id);
		cz->type              = Chat::Yellow;
		strn0cpy(cz->message, line.c_str(), sizeof(cz->message));
		worldserver.SendPacket(pack.get());
	}
}

// Live refuses a camp on a slope. The map has no slope, so the floor is sampled at the builder and on
// a ring around them, and the spread of the heights is compared with the rule.
bool GroundIsTooSteepToCamp(Client *c)
{
	const float max_variance = static_cast<float>(RuleI(Fellowship, CampsiteMaxGroundVariance));
	if (max_variance <= 0.0f || !zone || !zone->zonemap) {
		return false; // no map: allow rather than refuse every camp in the zone
	}

	const float radius = static_cast<float>(RuleI(Fellowship, CampsiteGroundSampleRadius));
	float lowest = 0.0f, highest = 0.0f;
	bool  sampled = false;
	for (int i = -1; i < 8; ++i) {
		float x = c->GetX();
		float y = c->GetY();
		if (i >= 0) {
			const float angle = static_cast<float>(i) * (3.14159265f / 4.0f);
			x += radius * std::cos(angle);
			y += radius * std::sin(angle);
		}
		glm::vec3   probe(x, y, c->GetZ() + 10.0f);
		const float z = zone->zonemap->FindBestZ(probe, nullptr);
		if (z == BEST_Z_INVALID) {
			return true; // nothing under this sample: an edge or a hole
		}
		if (!sampled) {
			lowest = highest = z;
			sampled = true;
			continue;
		}
		lowest  = std::min(lowest, z);
		highest = std::max(highest, z);
	}

	const float variance  = highest - lowest;
	const bool  too_steep = sampled && variance > max_variance;
	LogInfo("Fellowship: [{}] campsite ground variance [{:.2f}] over radius [{:.0f}] (limit [{:.0f}]) [{}]",
		c->GetName(), variance, radius, max_variance, too_steep ? "refused" : "ok");
	return too_steep;
}

} // namespace

int ZoneFellowship::IndexOf(uint32 character_id) const
{
	for (size_t i = 0; i < members.size(); ++i) {
		if (members[i].character_id == character_id) {
			return static_cast<int>(i);
		}
	}
	return -1;
}

namespace Fellowships {

bool Enabled()
{
	return RuleB(Fellowship, FellowshipsEnabled);
}

bool EnabledFor(Client *c)
{
	return c && Enabled();
}

bool ShareFellowship(uint32 character_a, uint32 character_b)
{
	if (!character_a || !character_b) {
		return false;
	}
	if (character_a == character_b) {
		return true;
	}
	auto results = database.QueryDatabase(fmt::format(
		"SELECT 1 FROM `fellowship_member` a JOIN `fellowship_member` b ON b.`fellowship_id` = a.`fellowship_id` "
		"WHERE a.`character_id` = {} AND b.`character_id` = {} LIMIT 1", character_a, character_b));
	return results.Success() && results.RowCount() > 0;
}

bool Load(uint32 fellowship_id, ZoneFellowship &out)
{
	out = ZoneFellowship{};
	if (!fellowship_id || !LoadHeader(fmt::format("WHERE fs.`id` = {}", fellowship_id), out)) {
		return false;
	}
	LoadMembers(out.id, out);
	return true;
}

bool LoadForCharacter(uint32 character_id, ZoneFellowship &out)
{
	out = ZoneFellowship{};
	if (!character_id) {
		return false;
	}
	const std::string where = fmt::format(
		"JOIN `fellowship_member` m ON m.`fellowship_id` = fs.`id` WHERE m.`character_id` = {}", character_id);
	if (!LoadHeader(where, out)) {
		return false;
	}
	LoadMembers(out.id, out);
	return true;
}

void SendStateFor(Client *c)
{
	if (!c) {
		return;
	}
	ZoneFellowship f;
	if (LoadForCharacter(c->CharacterID(), f)) {
		EnsureCampfire(f);
		SendState(c, &f);
	} else {
		SendState(c, nullptr);
	}
}

void ApplyRemoteUpdate(uint32 fellowship_id, const uint32 *character_ids, uint32 count)
{
	if (!Enabled() || !character_ids) {
		return;
	}
	count = std::min<uint32>(count, FELLOWSHIP_MAX_MEMBERS + 1);
	for (uint32 i = 0; i < count; ++i) {
		Client *c = entity_list.GetClientByCharID(character_ids[i]);
		if (!EnabledFor(c)) {
			continue;
		}
		// Read again rather than trust the sender: one who left and joined another fellowship gets the new one.
		ZoneFellowship f;
		if (LoadForCharacter(c->CharacterID(), f)) {
			SendState(c, &f);
		} else {
			SendRemoval(c, fellowship_id);
		}
	}
}

bool Create(Client *c)
{
	if (!c) {
		return false;
	}

	ZoneFellowship existing;
	if (LoadForCharacter(c->CharacterID(), existing)) {
		return false;
	}
	// eqstr 6481 covers creating as well as joining.
	if (const uint32 wait = JoinCooldownRemaining(c)) {
		TellCooldown(c, wait);
		return false;
	}

	database.TransactionBegin();
	const auto   ins = database.QueryDatabase(fmt::format(
		"INSERT INTO `fellowship` (`motd`, `created`) VALUES ('', {})", Now()));
	const uint32 id  = ins.Success() ? ins.LastInsertedID() : 0;
	const bool member_ok = id && database.QueryDatabase(fmt::format(
		"INSERT INTO `fellowship_member` (`character_id`, `fellowship_id`, `sort_order`, `joined`) VALUES ({}, {}, 0, {})",
		c->CharacterID(), id, Now())).Success();
	if (!member_ok || !database.TransactionCommit().Success()) {
		database.TransactionRollback();
		LogError("Fellowship: could not create a fellowship for [{}]", c->GetName());
		return false;
	}

	LogInfo("Fellowship: [{}] created fellowship [{}]", c->GetName(), id);
	return true;
}

void Invite(Client *inviter, uint32 target_spawn_id)
{
	if (!inviter) {
		return;
	}

	ZoneFellowship f;
	if (!LoadForCharacter(inviter->CharacterID(), f)) {
		inviter->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		return;
	}
	if (RuleB(Fellowship, LeaderOnlyInvite) && !f.IsLeader(inviter->CharacterID())) {
		inviter->Message(Chat::Yellow, "Only the fellowship leader can invite new members.");
		return;
	}
	if (f.IsFull()) {
		inviter->MessageString(Chat::Yellow, FELLOWSHIP_STR_FULL);
		return;
	}

	Mob *target_mob = target_spawn_id <= 0xFFFF ? entity_list.GetMob(static_cast<uint16>(target_spawn_id)) : nullptr;
	if (!target_mob || !target_mob->IsClient()) {
		inviter->Message(Chat::Yellow, "You must target a player to invite them to your fellowship.");
		return;
	}
	Client *target = target_mob->CastToClient();
	if (target == inviter) {
		inviter->Message(Chat::Yellow, "You are already in your own fellowship.");
		return;
	}
	if (!EnabledFor(target)) {
		inviter->Message(Chat::Yellow, "%s cannot join a fellowship.", target->GetCleanName());
		return;
	}

	ZoneFellowship theirs;
	if (LoadForCharacter(target->CharacterID(), theirs)) {
		inviter->MessageString(Chat::Yellow, FELLOWSHIP_STR_TARGET_IN_ONE);
		return;
	}

	auto existing = s_pending_invites.find(target->CharacterID());
	if (PruneExpiredInvite(existing)) {
		inviter->Message(Chat::Yellow, "%s is already considering an invitation.", target->GetCleanName());
		return;
	}

	PendingInvite pi{};
	pi.fellowship_id        = f.id;
	pi.inviter_character_id = inviter->CharacterID();
	pi.expires              = Now() + static_cast<uint32>(std::max(0, RuleI(Fellowship, InviteTimeoutSeconds)));
	s_pending_invites[target->CharacterID()] = pi;

	// 0x62ab: RoF2's 0x434-byte body; the client reads the inviter's spawn id at 12. The fork sent 16
	// bytes, which the Hailstone client refuses (it takes 0x434 or the 1080-byte extended form only). The
	// action word 5 at 0 is what the request carries; RoF2 does not read it.
	std::vector<uint8> b(kInviteSize, 0);
	PutU32(b, 0, 5);
	PutU32(b, 12, inviter->GetID());
	auto outapp = std::make_unique<EQApplicationPacket>(OP_FellowshipInvite, static_cast<uint32>(b.size()));
	memcpy(outapp->pBuffer, b.data(), b.size());
	target->QueuePacket(outapp.get());

	LogInfo("Fellowship: [{}] invited [{}] to fellowship [{}]", inviter->GetName(), target->GetName(), f.id);
}

void Accept(Client *invitee)
{
	if (!invitee) {
		return;
	}

	auto it = s_pending_invites.find(invitee->CharacterID());
	if (!PruneExpiredInvite(it)) {
		LogInfo("Fellowship: [{}] accepted an invitation that no longer exists", invitee->GetName());
		return;
	}
	const uint32 fellowship_id = it->second.fellowship_id;
	const uint32 inviter_id    = it->second.inviter_character_id;
	s_pending_invites.erase(it);

	ZoneFellowship f;
	if (!Load(fellowship_id, f)) {
		invitee->Message(Chat::Yellow, "That fellowship no longer exists.");
		return;
	}
	ZoneFellowship theirs;
	if (LoadForCharacter(invitee->CharacterID(), theirs)) {
		invitee->MessageString(Chat::Yellow, FELLOWSHIP_STR_TARGET_IN_ONE);
		return;
	}
	if (f.IsFull()) {
		invitee->MessageString(Chat::Yellow, FELLOWSHIP_STR_FULL);
		return;
	}
	if (const uint32 wait = JoinCooldownRemaining(invitee)) {
		TellCooldown(invitee, wait);
		if (Client *inv = entity_list.GetClientByCharID(inviter_id)) {
			inv->MessageString(Chat::Yellow, FELLOWSHIP_STR_JOIN_TOO_RECENT_OTHER, invitee->GetCleanName(),
				std::to_string(wait / 3600).c_str(), std::to_string((wait % 3600) / 60).c_str());
		}
		return;
	}

	// Counted and inserted under the row lock: another zone may have added a member since `f` was read.
	bool joined = false;
	bool full   = false;
	database.TransactionBegin();
	if (LockFellowshipRow(f.id)) {
		auto n = database.QueryDatabase(fmt::format(
			"SELECT COUNT(*), COALESCE(MAX(`sort_order`) + 1, 0) FROM `fellowship_member` WHERE `fellowship_id` = {}", f.id));
		auto         row = n.begin();
		const uint32 cnt = (n.Success() && n.RowCount()) ? Strings::ToUnsignedInt(row[0]) : FELLOWSHIP_MAX_MEMBERS;
		const uint32 pos = (n.Success() && n.RowCount()) ? Strings::ToUnsignedInt(row[1]) : 0;
		full = cnt >= FELLOWSHIP_MAX_MEMBERS;
		if (!full) {
			joined = database.QueryDatabase(fmt::format(
				"INSERT INTO `fellowship_member` (`character_id`, `fellowship_id`, `sort_order`, `joined`) VALUES ({}, {}, {}, {})",
				invitee->CharacterID(), f.id, pos, Now())).Success();
		}
	}
	if (!database.TransactionCommit().Success()) {
		database.TransactionRollback();
		joined = false;
	}
	if (!joined) {
		if (full) {
			invitee->MessageString(Chat::Yellow, FELLOWSHIP_STR_FULL);
		} else {
			invitee->Message(Chat::Yellow, "That fellowship no longer exists.");
			LogError("Fellowship: [{}] could not join fellowship [{}]", invitee->GetName(), f.id);
		}
		return;
	}
	StampJoin(invitee);

	LogInfo("Fellowship: [{}] joined fellowship [{}]", invitee->GetName(), f.id);
	Load(f.id, f);
	SendStateToMembers(f);
}

// RoF2 sends action 4 for the invitation dialog's no and for its 100-second timeout (Hailstone
// docs/mechanics.md "Fellowships"). The fork's comments call 4 a "legacy camp destruction" in one place
// and a decline in another; it is handled as a decline.
void Decline(Client *c)
{
	if (!c) {
		return;
	}
	auto it = s_pending_invites.find(c->CharacterID());
	if (it == s_pending_invites.end()) {
		return;
	}
	const uint32 inviter_id = it->second.inviter_character_id;
	s_pending_invites.erase(it);
	if (Client *inviter = entity_list.GetClientByCharID(inviter_id)) {
		inviter->Message(Chat::Yellow, "%s has declined your fellowship invitation.", c->GetCleanName());
	}
}

void Leave(Client *c)
{
	if (!c) {
		return;
	}

	ZoneFellowship f;
	if (!LoadForCharacter(c->CharacterID(), f)) {
		c->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		return;
	}

	const uint32 fellowship_id = f.id;
	const int    index         = f.IndexOf(c->CharacterID());
	if (index < 0) {
		return;
	}
	f.members.erase(f.members.begin() + index);
	FadeKitBuffsForLeaver(fellowship_id, c->CharacterID());

	if (f.members.empty()) {
		DestroyFellowship(f, 0);
		SendRemoval(c, fellowship_id);
		c->MessageString(Chat::Yellow, FELLOWSHIP_STR_YOU_LEFT);
		return;
	}

	// A leader who leaves is succeeded by the next member: erase() moved them to the front.
	if (SaveRoster(f, c->CharacterID())) {
		Load(fellowship_id, f);
	}

	SendRemoval(c, fellowship_id);
	c->MessageString(Chat::Yellow, FELLOWSHIP_STR_YOU_LEFT);
	for (const auto &m : f.members) {
		if (Client *mc = entity_list.GetClientByCharID(m.character_id)) {
			mc->MessageString(Chat::Yellow, FELLOWSHIP_STR_MEMBER_LEFT, c->GetName());
		}
	}
	SendStateToMembers(f, c->CharacterID());
}

void Remove(Client *leader, uint32 target_character_id)
{
	if (!leader) {
		return;
	}

	ZoneFellowship f;
	if (!LoadForCharacter(leader->CharacterID(), f)) {
		leader->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		return;
	}
	if (!f.IsLeader(leader->CharacterID())) {
		leader->Message(Chat::Yellow, "Only the fellowship leader can remove members.");
		return;
	}
	if (target_character_id == leader->CharacterID()) {
		Leave(leader);
		return;
	}

	const int index = f.IndexOf(target_character_id);
	if (index < 0) {
		leader->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		return;
	}

	const uint32      fellowship_id = f.id;
	const std::string removed_name  = f.members[index].name;
	f.members.erase(f.members.begin() + index);
	FadeKitBuffsForLeaver(fellowship_id, target_character_id);

	if (SaveRoster(f, target_character_id)) {
		Load(fellowship_id, f);
	}

	if (Client *removed = entity_list.GetClientByCharID(target_character_id)) {
		SendRemoval(removed, fellowship_id);
		removed->MessageString(Chat::Yellow, FELLOWSHIP_STR_YOU_LEFT);
	}
	LogInfo("Fellowship: [{}] removed [{}] from fellowship [{}]", leader->GetName(), removed_name, fellowship_id);
	SendStateToMembers(f, target_character_id);
}

void Disband(Client *leader)
{
	if (!leader) {
		return;
	}
	ZoneFellowship f;
	if (!LoadForCharacter(leader->CharacterID(), f)) {
		leader->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		return;
	}
	if (!f.IsLeader(leader->CharacterID())) {
		leader->Message(Chat::Yellow, "Only the fellowship leader can end the fellowship.");
		return;
	}
	DestroyFellowship(f, FELLOWSHIP_STR_DISBANDED);
}

void Promote(Client *leader, uint32 target_character_id)
{
	if (!leader) {
		return;
	}
	ZoneFellowship f;
	if (!LoadForCharacter(leader->CharacterID(), f)) {
		leader->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		return;
	}
	if (!f.IsLeader(leader->CharacterID())) {
		leader->Message(Chat::Yellow, "Only the fellowship leader can promote a new leader.");
		return;
	}
	const int index = f.IndexOf(target_character_id);
	if (index < 0) {
		leader->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		return;
	}
	if (index == 0) {
		leader->MessageString(Chat::Yellow, FELLOWSHIP_STR_ALREADY_LEADER);
		return;
	}

	// The promotion is the reorder: the first member leads.
	std::rotate(f.members.begin(), f.members.begin() + index, f.members.begin() + index + 1);
	if (SaveRoster(f)) {
		Load(f.id, f);
	}
	LogInfo("Fellowship: [{}] promoted [{}] in fellowship [{}]", leader->GetName(), f.members.front().name, f.id);
	SendStateToMembers(f);
}

void SetMotd(Client *leader, const char *text)
{
	if (!leader) {
		return;
	}
	ZoneFellowship f;
	if (!LoadForCharacter(leader->CharacterID(), f)) {
		leader->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		return;
	}
	if (!f.IsLeader(leader->CharacterID())) {
		leader->Message(Chat::Yellow, "Only the fellowship leader can set the message of the day.");
		return;
	}

	char clamped[1024];
	strn0cpy(clamped, text ? text : "", sizeof(clamped)); // the 1024-byte field need not end in a NUL
	if (f.motd == clamped) {
		return; // misc-4: unchanged, so nothing to save or resend
	}
	f.motd = clamped;
	SaveMotd(f);

	for (const auto &m : f.members) {
		if (Client *mc = entity_list.GetClientByCharID(m.character_id)) {
			mc->MessageString(Chat::Yellow, FELLOWSHIP_STR_MOTD, f.motd.c_str());
		}
	}
	SendStateToMembers(f);
}

// Members toggle their own flag; the leader may toggle anyone's. The flag is stored and shown, but no
// experience or vitality moves: how sharing feeds vitality is not established (zone/fellowship_vitality.cpp
// holds the pool, which scripts set).
void ToggleXPShare(Client *actor, uint32 target_character_id)
{
	if (!actor) {
		return;
	}
	ZoneFellowship f;
	if (!LoadForCharacter(actor->CharacterID(), f)) {
		actor->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		return;
	}
	if (!RuleB(Fellowship, SharingToggleEnabled)) {
		actor->Message(Chat::Yellow, "Fellowship experience sharing is disabled on this server.");
		return;
	}
	if (target_character_id != actor->CharacterID() && !f.IsLeader(actor->CharacterID())) {
		actor->Message(Chat::Yellow, "Only the fellowship leader can toggle XP for other fellowship members.");
		return;
	}
	const int index = f.IndexOf(target_character_id);
	if (index < 0) {
		actor->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		return;
	}

	f.members[index].xp_sharing = !f.members[index].xp_sharing;
	database.QueryDatabase(fmt::format(
		"UPDATE `fellowship_member` SET `xp_sharing` = {} WHERE `character_id` = {}",
		f.members[index].xp_sharing ? 1 : 0, target_character_id));
	SendStateToMembers(f);
}

// /fsay: the client prints the sender's own line, so it goes to the other members only, wherever they
// are, as a named channel message world delivers to the zone holding them.
void Say(Client *c, uint8 chan_num, uint8 language, uint8 lang_skill, const char *message)
{
	ZoneFellowship f;
	if (!EnabledFor(c) || !LoadForCharacter(c->CharacterID(), f)) {
		if (c) {
			c->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		}
		return;
	}
	// The chat path copies text as-is (no format strings), so the message goes through unchanged.
	const std::string text = message ? message : "";
	for (const auto &m : f.members) {
		if (m.character_id == c->CharacterID() || m.name.empty()) {
			continue;
		}
		if (!worldserver.SendChannelMessage(c, m.name.c_str(), chan_num, 0, language, lang_skill, text.c_str())) {
			c->Message(Chat::White, "Error: World server disconnected");
			break;
		}
	}
}

const std::vector<FellowshipKit> &Kits()
{
	return KitList();
}

namespace {

void ReadKits(hailstone::fellowship::ZoneLoadMode mode)
{
	using hailstone::fellowship::ZoneLoadOutcome;

	auto result = hs::content::LoadZoneKits(content_db, ZoneContentFeed::Version(), mode);
	if (result.Took()) {
		for (const auto &k : result.kits) {
			if (k.spell_id) {
				KitSpellsEverKnown().insert(k.spell_id);
			}
		}
		KitList()   = std::move(result.kits);
		s_kit_state = result.Clean() ? KitListState::Clean : KitListState::Boot;
	}
	else if (s_kit_state == KitListState::Clean) {
		s_kit_state = KitListState::Stale;
	}

	if (result.Clean()) {
		LogInfo("Fellowship: {}", result.message);
	}
	else {
		LogWarning("Fellowship: {}", result.message);
	}
}

// A boot list (seed or partial) reads like boot again; a list that was clean once only takes a clean read.
hailstone::fellowship::ZoneLoadMode RetryMode()
{
	return s_kit_state == KitListState::Boot ? hailstone::fellowship::ZoneLoadMode::BootRetry
	                                         : hailstone::fellowship::ZoneLoadMode::AfterApply;
}

} // namespace

void LoadKits(bool at_boot)
{
	if (!at_boot) {
		ReadKits(RetryMode());
		return;
	}

	// every apply that changes hs_fellowship_kits; a version that moved without names runs it too
	hs::content::zone::OnDomainChanged(hs::content::kDomainKits, [] {
		ReadKits(RetryMode());
		s_kits_read_in_notice = true;
	});
	// any other notice while the list does not match the journal: the first one (world's boot apply may have
	// committed after this zone read), or one after a refused read
	hs::content::zone::OnVersion([] {
		const bool read_now   = s_kits_read_in_notice;
		s_kits_read_in_notice = false;
		if (!read_now && s_kit_state != KitListState::Clean) {
			ReadKits(RetryMode());
		}
	});

	ReadKits(hailstone::fellowship::ZoneLoadMode::Boot);
}

// 0x074d: u32 count, then {u8 available, u32 kit id, u32 description id, cstr name}.
// 0x0c12 sends {u32 available only, u32 category mask}; a mask of all bits (or 0) is every category.
void SendKitCatalog(Client *c, uint32 available_only, uint32 category_mask)
{
	if (!c) {
		return;
	}

	// enabled kits of the asked categories (a mask of 0 or of every bit is every category)
	struct Offer { const FellowshipKit *kit; bool buildable; };
	std::vector<Offer> offered;
	for (const FellowshipKit *kit : hailstone::fellowship::InCategories(KitList(), category_mask)) {
		const uint32 material  = RequiredItemForKit(*kit);
		const bool   buildable = material == 0 || c->CountItem(material) > 0;
		if (!buildable && available_only) {
			continue;
		}
		offered.push_back({ kit, buildable });
	}

	uint32 size = sizeof(uint32);
	for (const auto &o : offered) {
		size += 1 + 4 + 4 + static_cast<uint32>(o.kit->name.size()) + 1;
	}

	auto  outapp = std::make_unique<EQApplicationPacket>(OP_FellowshipKitCatalog, size);
	char *buf    = reinterpret_cast<char *>(outapp->pBuffer);
	VARSTRUCT_ENCODE_TYPE(uint32, buf, static_cast<uint32>(offered.size()));
	for (const auto &o : offered) {
		VARSTRUCT_ENCODE_TYPE(uint8, buf, o.buildable ? 1 : 0);
		VARSTRUCT_ENCODE_TYPE(uint32, buf, o.kit->kit_id);
		VARSTRUCT_ENCODE_TYPE(uint32, buf, o.kit->dbstr_id);
		VARSTRUCT_ENCODE_STRING(buf, o.kit->name.c_str());
	}
	c->QueuePacket(outapp.get());

	LogInfo("Fellowship: sent [{}] campsite kits to [{}] (available only [{}] mask [{:#x}])",
		offered.size(), c->GetName(), available_only, category_mask);
}

void CreateCampsite(Client *c, uint32 kit_id)
{
	if (!c) {
		return;
	}

	ZoneFellowship f;
	if (!LoadForCharacter(c->CharacterID(), f)) {
		c->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		return;
	}
	if (f.campsite.valid) {
		SendState(c, &f); // the window thought there was none: show it the camp
		return;
	}

	// A camp where the return spell is blocked could not be reached; blocked_spells rows for the return
	// spell turn camps off for a zone or an area.
	const uint32 return_spell = static_cast<uint32>(std::max(0, RuleI(Fellowship, CampsiteReturnSpellID)));
	if (return_spell && zone && zone->IsSpellBlocked(return_spell, glm::vec3(c->GetX(), c->GetY(), c->GetZ()))) {
		c->MessageString(Chat::Yellow, FELLOWSHIP_STR_CANNOT_PLACE_HERE);
		return;
	}
	if (RuleB(Fellowship, CampsiteBlockInstancedZones) && ThisInstance() != 0) {
		c->MessageString(Chat::Yellow, FELLOWSHIP_STR_CANNOT_PLACE_HERE);
		return;
	}
	if (GroundIsTooSteepToCamp(c)) {
		c->MessageString(Chat::Yellow, FELLOWSHIP_STR_CANNOT_PLACE_HERE);
		return;
	}

	// a disabled kit is not buildable
	const FellowshipKit *kit = hailstone::fellowship::FindKit(KitList(), kit_id);
	if (!kit || !kit->enabled) {
		c->Message(Chat::Yellow, "That campsite kit is not available.");
		return;
	}
	const uint32 material_id = RequiredItemForKit(*kit);
	if (material_id && c->CountItem(material_id) == 0) {
		c->Message(Chat::Yellow, "You do not have what you need to build that camp.");
		return;
	}

	// Live: enough members in the zone and close enough together. How close is the rule's number.
	const uint32 required = static_cast<uint32>(std::max(0, RuleI(Fellowship, CampsiteMinMembersInZone)));
	const float  max_dist = static_cast<float>(RuleI(Fellowship, CampsiteMemberDistance));
	uint32 in_zone = 0;
	uint32 near_by = 0;
	for (const auto &m : f.members) {
		Client *mc = entity_list.GetClientByCharID(m.character_id);
		if (!mc) {
			continue;
		}
		++in_zone;
		if (max_dist <= 0.0f || mc == c || c->CalculateDistance(mc) <= max_dist) {
			++near_by;
		}
	}
	if (near_by < required) {
		c->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_ENOUGH_IN_ZONE);
		if (in_zone >= required) {
			c->Message(Chat::Yellow, "%u of your %u fellowship members here are within %.0f units of you; you need %u.",
				near_by, in_zone, max_dist, required);
		}
		return;
	}

	const uint32 duration = static_cast<uint32>(std::max(0, RuleI(Fellowship, CampsiteDurationSeconds)));
	f.campsite.valid       = true;
	f.campsite.x           = c->GetX();
	f.campsite.y           = c->GetY();
	f.campsite.z           = c->GetZ();
	f.campsite.heading     = c->GetHeading();
	f.campsite.zone_id     = ThisZone();
	f.campsite.instance_id = ThisInstance();
	f.campsite.kit_id      = kit->kit_id;
	f.campsite.owner_id    = c->CharacterID();
	f.campsite.expires     = duration ? Now() + duration : 0;

	SaveCampsite(f);
	EnsureCampfire(f);
	if (material_id) {
		c->RemoveItem(material_id, 1); // charged only once the camp stands
	}

	LogInfo("Fellowship: [{}] built campsite kit [{}] for fellowship [{}] at [{:.1f} {:.1f} {:.1f}] expires [{}]",
		c->GetName(), kit->kit_id, f.id, f.campsite.x, f.campsite.y, f.campsite.z, f.campsite.expires);
	TellCampsiteToMembers(f, fmt::format("{} has placed a Fellowship campsite in {}.",
		c->GetCleanName(), zone ? zone->GetLongName() : "this zone"));
	SendStateToMembers(f);
}

void DestroyCampsite(Client *c)
{
	if (!c) {
		return;
	}
	ZoneFellowship f;
	if (!LoadForCharacter(c->CharacterID(), f)) {
		c->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		return;
	}
	if (!f.campsite.valid) {
		c->MessageString(Chat::Yellow, FELLOWSHIP_STR_NO_CAMPSITE);
		return;
	}
	// Live: only the builder may take a camp down, from anywhere.
	if (f.campsite.owner_id && f.campsite.owner_id != c->CharacterID()) {
		c->Message(Chat::Yellow, "Only the character who built the campfire can destroy it.");
		return;
	}

	DespawnCampfire(f.id);
	f.campsite = ZoneFellowshipCampsite{};
	SaveCampsite(f);

	LogInfo("Fellowship: [{}] destroyed the campsite of fellowship [{}]", c->GetName(), f.id);
	TellCampsiteToMembers(f, fmt::format("{} has destroyed the Fellowship campsite.", c->GetCleanName()));
	SendStateToMembers(f);
}

bool TeleportToCampsite(Client *c)
{
	if (!c) {
		return false;
	}
	ZoneFellowship f;
	if (!LoadForCharacter(c->CharacterID(), f)) {
		c->MessageString(Chat::Yellow, FELLOWSHIP_STR_NOT_A_MEMBER);
		return false;
	}
	if (!f.campsite.valid) {
		c->MessageString(Chat::Yellow, FELLOWSHIP_STR_NO_CAMPSITE);
		return false;
	}
	// Live: at rest (so it is no escape from a fight) and not invisible.
	if (RuleB(Fellowship, CampsiteReturnRequiresRest) && c->GetRestTimerRemaining() > 0) {
		c->Message(Chat::Yellow, "You must be at rest to return to your fellowship's campfire.");
		return false;
	}
	if (RuleB(Fellowship, CampsiteReturnBlockedWhileInvisible) &&
		(c->GetInvisibleLevel() > 0 || c->GetInvisibleUndeadLevel() > 0)) {
		c->Message(Chat::Yellow, "You cannot return to your fellowship's campfire while invisible.");
		return false;
	}

	// The camp's zone is not running here, so only a whole-zone block (type 1) can be checked.
	const uint32 ret_spell = static_cast<uint32>(std::max(0, RuleI(Fellowship, CampsiteReturnSpellID)));
	if (ret_spell) {
		auto blocked = database.QueryDatabase(fmt::format(
			"SELECT 1 FROM `blocked_spells` WHERE `zoneid` = {} AND `spellid` = {} AND `type` = 1 LIMIT 1",
			f.campsite.zone_id, ret_spell));
		if (blocked.Success() && blocked.RowCount() > 0) {
			c->MessageString(Chat::Yellow, FELLOWSHIP_STR_NO_TELEPORT_HERE);
			return false;
		}
	}

	LogInfo("Fellowship: [{}] returning to the campsite of fellowship [{}] in zone [{}]",
		c->GetName(), f.id, f.campsite.zone_id);
	c->MovePC(f.campsite.zone_id, f.campsite.instance_id, f.campsite.x, f.campsite.y, f.campsite.z, f.campsite.heading);
	return true;
}

void SpawnZoneCampfires()
{
	if (!Enabled() || !zone) {
		return;
	}
	auto results = database.QueryDatabase(fmt::format(
		"SELECT `id` FROM `fellowship` WHERE `campsite_zone_id` = {} AND `campsite_instance_id` = {} "
		"AND (`campsite_expires` = 0 OR `campsite_expires` > {})", ThisZone(), ThisInstance(), Now()));
	if (!results.Success()) {
		return;
	}
	uint32 spawned = 0;
	for (auto row = results.begin(); row != results.end(); ++row) {
		ZoneFellowship f;
		if (Load(Strings::ToUnsignedInt(row[0]), f)) {
			EnsureCampfire(f);
			++spawned;
		}
	}
	if (spawned) {
		LogInfo("Fellowship: restored [{}] campfire(s) in this zone", spawned);
	}
}

void Process()
{
	if (!Enabled() || s_campfires.empty()) {
		return;
	}

	// gone: the camp expired or was destroyed (clear the row); moved: rebuilt in another zone (despawn only).
	std::vector<uint32> gone;
	std::vector<uint32> moved;
	for (const auto &kv : s_campfires) {
		ZoneFellowship f;
		if (!Load(kv.first, f) || !f.campsite.valid) {
			gone.push_back(kv.first);
		} else if (f.campsite.zone_id != ThisZone() || f.campsite.instance_id != ThisInstance()) {
			moved.push_back(kv.first);
		}
	}

	for (uint32 id : moved) {
		DespawnCampfire(id);
	}
	for (uint32 id : gone) {
		DespawnCampfire(id);
		ZoneFellowship f;
		if (Load(id, f)) {
			const bool expired = f.campsite.zone_id != 0; // a destroyed camp was cleared already
			f.campsite = ZoneFellowshipCampsite{};
			SaveCampsite(f);
			if (expired) {
				TellCampsiteToMembers(f, "Your Fellowship campsite has expired.");
			}
			SendStateToMembers(f);
			LogInfo("Fellowship: campsite of fellowship [{}] expired", id);
		}
	}
}

// The campfire's spell for every member in range, cast at the member's level (the spells scale with the
// caster's level and the campfire is level 1), and faded from those who walk out of range.
void PulseCampfireBuffs()
{
	if (s_campfires.empty()) {
		return;
	}

	const float  range    = static_cast<float>(RuleI(Fellowship, CampsiteBuffRange));
	const float  range_sq = range * range;
	const uint32 now      = Now();

	for (auto &kv : s_campfires) {
		ZoneCampfire &cf = kv.second;
		if (!cf.spell_id || !IsValidSpell(cf.spell_id)) {
			continue;
		}

		Mob *fire = CampfireNPC(cf.entity_id);
		if (!fire) {
			// The NPC went without DespawnCampfire (a #repop): fade the buff now, raise the fire next pulse.
			if (!cf.fire_lost) {
				for (uint32 character_id : cf.members) {
					Client *mc = entity_list.GetClientByCharID(character_id);
					if (mc && mc->FindBuff(cf.spell_id)) {
						mc->BuffFadeBySpellID(cf.spell_id);
					}
				}
				cf.fire_lost = true;
				continue;
			}
			ZoneFellowship f;
			if (Load(kv.first, f)) {
				EnsureCampfire(f);
			}
			continue;
		}
		cf.fire_lost = false;

		ZoneFellowship f;
		if (now - cf.roster_at >= 30 && LoadMembers(kv.first, f)) {
			const std::vector<uint32> before = std::move(cf.members);
			cf.members.clear();
			for (const auto &m : f.members) {
				cf.members.push_back(m.character_id);
			}
			cf.roster_at = now;
			for (uint32 character_id : before) {
				if (std::find(cf.members.begin(), cf.members.end(), character_id) != cf.members.end()) {
					continue;
				}
				Client *left = entity_list.GetClientByCharID(character_id);
				if (left && left->FindBuff(cf.spell_id)) {
					left->BuffFadeBySpellID(cf.spell_id);
				}
			}
		}

		for (uint32 character_id : cf.members) {
			Client *mc = entity_list.GetClientByCharID(character_id);
			if (!mc) {
				continue;
			}
			const bool in_range = DistanceSquared(mc->GetPosition(), fire->GetPosition()) <= range_sq;
			const bool has_buff = mc->FindBuff(cf.spell_id);
			if (in_range && !has_buff) {
				fire->SpellFinished(cf.spell_id, mc, EQ::spells::CastingSlot::Item, 0, -1,
					spells[cf.spell_id].resist_difficulty, false, static_cast<int>(mc->GetLevel()));
			} else if (!in_range && has_buff) {
				mc->BuffFadeBySpellID(cf.spell_id);
			}
		}
	}
}

// The campfire spells are permanent and saved with the character, so one earned elsewhere (another
// zone, before a camp, before leaving the fellowship) goes at zone-in unless this zone's campfire of the
// character's own fellowship grants it and they stand in its range.
static void StripStaleKitBuffs(Client *c)
{
	bool holds_any = false;
	for (const uint32 spell_id : KitSpellsEverKnown()) {
		if (c->FindBuff(spell_id)) {
			holds_any = true;
			break;
		}
	}
	if (!holds_any) {
		return;
	}

	uint32 keep = 0;
	ZoneFellowship f;
	if (LoadForCharacter(c->CharacterID(), f)) {
		auto it = s_campfires.find(f.id);
		if (it != s_campfires.end() && it->second.spell_id) {
			if (Mob *fire = CampfireNPC(it->second.entity_id)) {
				const float range = static_cast<float>(RuleI(Fellowship, CampsiteBuffRange));
				if (DistanceSquared(c->GetPosition(), fire->GetPosition()) <= range * range) {
					keep = it->second.spell_id;
				}
			}
		}
	}
	FadeKitBuffs(c, keep);
}

void OnZoneIn(Client *c)
{
	if (c) {
		c->SendFellowshipVitality(); // zone/fellowship_vitality.cpp; its own rule
	}
	if (!EnabledFor(c)) {
		return;
	}
	// The window asks for the roster once and survives zoning, so the roster is pushed at every zone-in.
	SendStateFor(c);
	NotifyMembersOf(c);
	StripStaleKitBuffs(c);
}

void HandleZoneOut(Client *c)
{
	if (c) {
		s_pending_invites.erase(c->CharacterID()); // the invitation named a spawn of this zone
	}
}

void NotifyMembersOf(Client *c)
{
	if (!c || !Enabled()) {
		return;
	}
	ZoneFellowship f;
	if (!LoadForCharacter(c->CharacterID(), f) || f.members.size() < 2) {
		return;
	}
	SendStateToMembers(f);
}

} // namespace Fellowships

// Zone state (docs/server/zone-state.md 2.5, slice S5-10): open invitations and this zone's campfires as records
// and back. The kit list and its read state are not carried: they are read again at the next version notice.
namespace hs::zone_state {

void GatherFellowships(SystemsState &out)
{
	for (const auto &[fellowship_id, cf] : s_campfires) {
		CampfireRecord r;
		r.entity_id  = cf.entity_id;
		r.entity_uid = CampfireNPC(cf.entity_id) ? MobUid(cf.entity_id) : 0;
		r.spell_id   = cf.spell_id;
		r.roster_at  = cf.roster_at;
		r.fire_lost  = cf.fire_lost;
		r.members    = cf.members;
		out.campfires[fellowship_id] = r;
	}
	for (const auto &[invitee, pi] : s_pending_invites) {
		out.fellowship_invites[invitee] = FellowshipInviteRecord{pi.fellowship_id, pi.inviter_character_id, pi.expires};
	}
}

void ApplyFellowships(const SystemsState &in, Notes &notes)
{
	// Campfires: the saved fire NPC by its uid. A saved entity id is never written as it is (it means nothing in this
	// process, and a uid of 0 means the fire was already gone when saved, as after a #repop): a fire that is not here
	// leaves this zone's own campfire for the fellowship, if it raised one; with neither, the saved entry is kept with no
	// fire (its members, so their buff fades), and the next pulses fade the buff and raise the fire again.
	for (const auto &[fellowship_id, r] : in.campfires) {
		ZoneCampfire cf;
		cf.entity_id = 0;
		cf.spell_id  = r.spell_id;
		cf.roster_at = r.roster_at;
		cf.fire_lost = r.fire_lost;
		cf.members   = r.members;
		Mob *m = ResolveMob(r.entity_id, r.entity_uid);
		switch (DecideSavedRef(m != nullptr, s_campfires.count(fellowship_id) != 0)) {
			case SavedRef::Resolved:
				cf.entity_id = m->GetID();
				break;
			case SavedRef::KeepOwn:
				if (r.entity_uid != 0) {
					notes.push_back(fmt::format("campfire of fellowship {} (uid {:#x}) is not in this zone: the zone's own "
						"campfire stays", fellowship_id, r.entity_uid));
				}
				continue;
			case SavedRef::Detach:
				if (r.entity_uid != 0) {
					notes.push_back(fmt::format("campfire of fellowship {} (uid {:#x}) is not in this zone: the next "
						"pulse raises it again", fellowship_id, r.entity_uid));
				}
				break;
		}
		s_campfires[fellowship_id] = cf;
	}
	for (const auto &[fellowship_id, cf] : s_campfires) {
		if (!in.campfires.count(fellowship_id)) {
			notes.push_back(fmt::format("campfire of fellowship {} is not in the state: it stays", fellowship_id));
		}
	}

	s_pending_invites.clear();
	for (const auto &[invitee, r] : in.fellowship_invites) {
		s_pending_invites[invitee] = PendingInvite{r.fellowship_id, r.inviter_character_id, r.expires};
	}
}

} // namespace hs::zone_state
