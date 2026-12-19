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

// Spirit Shrouds, the Shroud Bank (alternate storage) and Monster Missions, for RoF2 clients.
//
// Layouts follow the Hailstone client (src/net/shroud_packets.cpp, src/net/game_connection_shroud.cpp,
// docs/protocol/rof2-packets.md) and the RoF2 decompilation notes. Content lives in the shroud_* tables (custom
// migration 8); nothing is seeded and every part is off by rule (Shrouds:*).
//
// Character safety. A form never overwrites the character's own data in place:
//   1. Taking a form first copies, in one strict transaction, everything the form replaces into
//      character_shroud_state and the character_shroud_stash_* tables (race, class, gender, level, experience,
//      AA points, vitals, base stats and coin; the skills and AA rows; every row of the items on the character),
//      then writes the form's rows. If any statement fails nothing is changed.
//   2. Only then does the zone change its copy of the character and send OP_Shroud.
//   3. While the state row exists the character IS the form in the database, so a crash, disconnect or zone
//      simply loads the form again (LoadShroudState marks it); the original rows stay in the stash.
//   4. Removing the form reverses this in one strict transaction: what the form carried goes to the Shroud Bank
//      (character_shroud_bank), the stash is moved back, the state row is deleted. Items are never destroyed, except
//      a form's own starting items when Shrouds:ShroudDestroyStartingItems is set (they carry the custom data key
//      below).
//   5. While that rule is set, a starting item is attuned and bound to the form's possessions: it may not enter the
//      bank, shared bank, a trade, a world or tradeskill container, a merchant, tribute, housing or another
//      looter's hands (ShroudItemBound and its callers). Otherwise every new form would hand out a fresh set.

#include "common/eq_packet_structs.h"
#include "common/item_instance.h"
#include "common/races.h"
#include "common/rulesys.h"
#include "common/servertalk.h"
#include "common/shared_tasks.h"
#include "common/strings.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/npc.h"
#include "zone/task_client_state.h"
#include "zone/worldserver.h"
#include "zone/zone.h"
#include "zone/zonedb.h"

#include <fmt/format.h>
#include <algorithm>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "zone/zone_globals.h"

namespace {

// eqstr_us.txt ids the client prints for the server's answers.
constexpr uint32 kStrShroudBankNotEmpty     = 4557; // "You must empty your Shroud Bank before you can polymorph again."
constexpr uint32 kStrShroudDistracted       = 6197; // "You're too distracted to select a shroud right now."

// MonsterMissionResult codes: Hailstone shroud_packets.cpp MonsterMissionResult::message_id (3610, 3609, 3613,
// 3611, 3612, 3614, 3621).
enum MissionResult : uint32 {
	MissionSelected      = 0,
	MissionNotQualified  = 1,
	MissionUnknownFailure = 2,
	MissionNotAvailable  = 3,
	MissionSelectionLocked = 4,
	MissionAlreadyChosen = 5,
	MissionInsideMission = 6,
};

// OP_AltStorage actions (Hailstone AltStorageAction, CAltStorageWnd_HandleMessage 0x61da10).
enum AltStorageAction : uint32 {
	AltOpen     = 0,
	AltClose    = 1,
	AltWithdraw = 2,
	AltRefresh  = 3,
	AltRemove   = 4,
	AltInspect  = 5,
	AltCurrency = 6,
};

constexpr uint64 kAltStorageRefused = 0xFFFFFFFFFFFFFFFFULL;
constexpr char   kStartingItemKey[] = "shroud_template";

constexpr uint32 kMissionSelectIntervalMs = 1000;

constexpr uint8 ShroudTypeSpirit  = 1;
constexpr uint8 ShroudTypeMission = 2;

// Little-endian packet body.
struct Out {
	std::string b;

	void u8(uint8 v) { b.push_back(static_cast<char>(v)); }
	void u16(uint16 v) { b.append(reinterpret_cast<const char *>(&v), sizeof(v)); }
	void u32(uint32 v) { b.append(reinterpret_cast<const char *>(&v), sizeof(v)); }
	void i32(int32 v) { b.append(reinterpret_cast<const char *>(&v), sizeof(v)); }
	void u64(uint64 v) { b.append(reinterpret_cast<const char *>(&v), sizeof(v)); }
	void cstr(const std::string &s) { b.append(s.c_str(), strlen(s.c_str())); b.push_back('\0'); }
	void raw(const std::string &s) { b.append(s); }
	void fixed(const std::string &s, size_t size)
	{
		std::string v = s.substr(0, size - 1);
		v.resize(size, '\0');
		b.append(v);
	}

	std::unique_ptr<EQApplicationPacket> packet(EmuOpcode op) const
	{
		auto p = std::make_unique<EQApplicationPacket>(op, b.size());
		if (!b.empty()) {
			memcpy(p->pBuffer, b.data(), b.size());
		}
		return p;
	}
};

uint32 ReadU32(const EQApplicationPacket *app, size_t at)
{
	uint32 v = 0;
	memcpy(&v, app->pBuffer + at, sizeof(v));
	return v;
}

uint64 ReadU64(const EQApplicationPacket *app, size_t at)
{
	uint64 v = 0;
	memcpy(&v, app->pBuffer + at, sizeof(v));
	return v;
}

// Text fields of the selection (BEL-separated) and stats (caret-separated) records may hold neither separator.
std::string CleanText(const std::string &s)
{
	std::string out;
	out.reserve(s.size());
	for (char c : s) {
		if (c != '\x07' && c != '^' && c != '\0') {
			out.push_back(c);
		}
	}
	return out;
}

// Items on the character, as the inventory table stores them (worn, general, cursor, and the bags' contents).
std::string PossessionsClause()
{
	return fmt::format(
		"(`slot_id` BETWEEN {} AND {} OR `slot_id` BETWEEN {} AND {} OR `slot_id` BETWEEN {} AND {})",
		EQ::invslot::POSSESSIONS_BEGIN, EQ::invslot::POSSESSIONS_END,
		EQ::invbag::GENERAL_BAGS_BEGIN, EQ::invbag::GENERAL_BAGS_END,
		EQ::invbag::CURSOR_BAG_BEGIN, EQ::invbag::CURSOR_BAG_END
	);
}

constexpr char kInventoryColumns[] =
	"`character_id`, `slot_id`, `item_id`, `charges`, `color`, `augment_one`, `augment_two`, `augment_three`, "
	"`augment_four`, `augment_five`, `augment_six`, `instnodrop`, `custom_data`, `ornament_icon`, "
	"`ornament_idfile`, `ornament_hero_model`, `guid`";

constexpr char kBankItemColumns[] =
	"`item_id`, `charges`, `color`, `augment_one`, `augment_two`, `augment_three`, `augment_four`, "
	"`augment_five`, `augment_six`, `instnodrop`, `custom_data`, `ornament_icon`, `ornament_idfile`, "
	"`ornament_hero_model`";

struct TemplateItem {
	int16  slot_id = 0;
	uint32 item_id = 0;
	int16  charges = 0;
};

struct ShroudTemplate {
	uint32      id        = 0;
	uint32      branch_id = 0;
	std::string name;
	std::string description;
	uint32      race      = 0;
	uint8       class_id  = 0;
	uint8       gender    = 255;
	uint8       level     = 1;
	uint32      hp        = 0;
	uint32      mana      = 0;
	uint32      endurance = 0;
	int32       str = 0, sta = 0, cha = 0, dex = 0, int_ = 0, agi = 0, wis = 0;
	bool        unlocked_by_default = false;
	std::vector<std::pair<uint32, uint32>> abilities; // {rank id, rank value}
	std::vector<TemplateItem>              items;
};

std::optional<ShroudTemplate> LoadTemplate(uint32 template_id)
{
	if (template_id == 0) {
		return std::nullopt;
	}

	auto results = database.QueryDatabase(
		fmt::format(
			"SELECT `id`, `branch_id`, `name`, `description`, `race`, `class`, `gender`, `level`, `hp`, `mana`, "
			"`endurance`, `str`, `sta`, `cha`, `dex`, `int`, `agi`, `wis`, `unlocked_by_default` "
			"FROM `shroud_templates` WHERE `id` = {} AND `enabled` = 1",
			template_id
		)
	);
	if (!results.Success() || results.RowCount() == 0) {
		return std::nullopt;
	}

	auto           row = results.begin();
	ShroudTemplate t;
	t.id                  = Strings::ToUnsignedInt(row[0]);
	t.branch_id           = Strings::ToUnsignedInt(row[1]);
	t.name                = CleanText(row[2] ? row[2] : "");
	t.description         = CleanText(row[3] ? row[3] : "");
	t.race                = Strings::ToUnsignedInt(row[4]);
	t.class_id            = static_cast<uint8>(Strings::ToUnsignedInt(row[5]));
	t.gender              = static_cast<uint8>(Strings::ToUnsignedInt(row[6]));
	t.level               = static_cast<uint8>(Strings::ToUnsignedInt(row[7]));
	t.hp                  = Strings::ToUnsignedInt(row[8]);
	t.mana                = Strings::ToUnsignedInt(row[9]);
	t.endurance           = Strings::ToUnsignedInt(row[10]);
	t.str                 = Strings::ToInt(row[11]);
	t.sta                 = Strings::ToInt(row[12]);
	t.cha                 = Strings::ToInt(row[13]);
	t.dex                 = Strings::ToInt(row[14]);
	t.int_                = Strings::ToInt(row[15]);
	t.agi                 = Strings::ToInt(row[16]);
	t.wis                 = Strings::ToInt(row[17]);
	t.unlocked_by_default = Strings::ToBool(row[18]);

	results = database.QueryDatabase(
		fmt::format(
			"SELECT `rank_id`, `rank_value` FROM `shroud_template_abilities` WHERE `template_id` = {} ORDER BY `rank_id`",
			template_id
		)
	);
	if (results.Success()) {
		for (auto r : results) {
			t.abilities.emplace_back(Strings::ToUnsignedInt(r[0]), Strings::ToUnsignedInt(r[1]));
		}
	}

	results = database.QueryDatabase(
		fmt::format(
			"SELECT `slot_id`, `item_id`, `charges` FROM `shroud_template_items` WHERE `template_id` = {} ORDER BY `slot_id`",
			template_id
		)
	);
	if (results.Success()) {
		for (auto r : results) {
			TemplateItem item;
			item.slot_id = static_cast<int16>(Strings::ToInt(r[0]));
			item.item_id = Strings::ToUnsignedInt(r[1]);
			item.charges = static_cast<int16>(Strings::ToInt(r[2]));
			t.items.push_back(item);
		}
	}

	return t;
}

// Slots a template item may start in: the worn and general slots and the general bags' contents.
bool ValidStartingSlot(int16 slot_id)
{
	return EQ::ValueWithin(slot_id, EQ::invslot::EQUIPMENT_BEGIN, EQ::invslot::GENERAL_END) ||
		EQ::ValueWithin(slot_id, EQ::invbag::GENERAL_BAGS_BEGIN, EQ::invbag::GENERAL_BAGS_END);
}

struct CatalogRow {
	uint32      progression_id = 0;
	std::string progression_name, progression_description;
	uint32      branch_id = 0;
	std::string branch_name, branch_description;
	uint32      template_id = 0;
	std::string template_name, template_description;
	uint32      level    = 0;
	bool        unlocked = false;
};

// Every enabled form a shroudkeeper lists, in display order, with whether the character has it.
std::vector<CatalogRow> LoadCatalog(uint32 character_id)
{
	std::vector<CatalogRow> rows;
	auto results = database.QueryDatabase(
		fmt::format(
			"SELECT p.`id`, p.`name`, p.`description`, b.`id`, b.`name`, b.`description`, t.`id`, t.`name`, "
			"t.`description`, t.`level`, (t.`unlocked_by_default` = 1 OR u.`template_id` IS NOT NULL) "
			"FROM `shroud_progressions` p "
			"JOIN `shroud_branches` b ON b.`progression_id` = p.`id` "
			"JOIN `shroud_templates` t ON t.`branch_id` = b.`id` AND t.`enabled` = 1 AND t.`id` <> 0 "
			"LEFT JOIN `character_shroud_unlocks` u ON u.`character_id` = {} AND u.`template_id` = t.`id` "
			"ORDER BY p.`sort_order`, p.`id`, b.`sort_order`, b.`id`, t.`sort_order`, t.`id`",
			character_id
		)
	);
	if (!results.Success()) {
		return rows;
	}

	for (auto row : results) {
		CatalogRow r;
		r.progression_id          = Strings::ToUnsignedInt(row[0]);
		r.progression_name        = CleanText(row[1] ? row[1] : "");
		r.progression_description = CleanText(row[2] ? row[2] : "");
		r.branch_id               = Strings::ToUnsignedInt(row[3]);
		r.branch_name             = CleanText(row[4] ? row[4] : "");
		r.branch_description      = CleanText(row[5] ? row[5] : "");
		r.template_id             = Strings::ToUnsignedInt(row[6]);
		r.template_name           = CleanText(row[7] ? row[7] : "");
		r.template_description    = CleanText(row[8] ? row[8] : "");
		r.level                   = Strings::ToUnsignedInt(row[9]);
		r.unlocked                = Strings::ToBool(row[10]);
		rows.push_back(std::move(r));
	}
	return rows;
}

// The stats record (Hailstone read_stats_text): id^name^description^class^level^hp^mana^endurance^str^sta^cha^
// dex^int^agi^wis^ability count^{rank id^rank value}...^item count^{item id^item name}...
std::string StatsText(const ShroudTemplate &t)
{
	std::vector<std::string> f;
	f.push_back(std::to_string(t.id));
	f.push_back(t.name);
	f.push_back(t.description);
	f.push_back(std::to_string(t.class_id));
	f.push_back(std::to_string(t.level));
	f.push_back(std::to_string(t.hp));
	f.push_back(std::to_string(t.mana));
	f.push_back(std::to_string(t.endurance));
	for (int32 v : {t.str, t.sta, t.cha, t.dex, t.int_, t.agi, t.wis}) {
		f.push_back(std::to_string(v));
	}
	f.push_back(std::to_string(t.abilities.size()));
	for (const auto &[rank, value] : t.abilities) {
		f.push_back(std::to_string(rank));
		f.push_back(std::to_string(value));
	}
	std::vector<std::pair<uint32, std::string>> items;
	for (const auto &item : t.items) {
		const auto *data = database.GetItem(item.item_id);
		if (data) {
			items.emplace_back(item.item_id, CleanText(data->Name));
		}
	}
	f.push_back(std::to_string(items.size()));
	for (const auto &[id, name] : items) {
		f.push_back(std::to_string(id));
		f.push_back(name);
	}
	return Strings::Join(f, "^");
}

bool TemplateHasAbility(const ShroudTemplate &t, uint32 rank_id)
{
	return std::any_of(t.abilities.begin(), t.abilities.end(), [&](const auto &a) { return a.first == rank_id; });
}

bool TemplateHasItem(const ShroudTemplate &t, uint32 item_id)
{
	return std::any_of(t.items.begin(), t.items.end(), [&](const TemplateItem &i) { return i.item_id == item_id; });
}

// The size the zone gives a player spawn of this race at zone-in (Handle_Connect_OP_ZoneEntry).
float PlayerSpawnSize(uint16 race)
{
	switch (race) {
		case Race::Ogre: return 9;
		case Race::Troll: return 8;
		case Race::VahShir:
		case Race::Barbarian: return 7;
		case Race::Human:
		case Race::HighElf:
		case Race::Erudite:
		case Race::Iksar:
		case Race::Drakkin: return 6;
		case Race::HalfElf: return 5.5f;
		case Race::WoodElf:
		case Race::DarkElf:
		case Race::Froglok2: return 5;
		case Race::Dwarf: return 4;
		case Race::Halfling: return 3.5f;
		case Race::Gnome: return 3;
		default: return 0;
	}
}

bool StrictOk(const MySQLRequestResult &r)
{
	return r.Success() && !database.TransactionStrictFailed();
}

// START TRANSACTION must have opened a new strict transaction: if it failed, or one was already open (its BEGIN
// returns no result then), the statements would run in autocommit or inside someone else's transaction.
bool BeginStrict()
{
	return database.TransactionBeginStrict().Success();
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------
// Starting items

// The template whose starting item this is, from the custom data ApplyShroud writes ("shroud_template^<id>^"), or 0.
uint32 Client::ShroudStartingTemplate(const std::string &custom_data)
{
	if (custom_data.find(kStartingItemKey) == std::string::npos) {
		return 0;
	}
	const auto parts = Strings::Split(custom_data, '^');
	for (size_t i = 0; i + 1 < parts.size(); ++i) {
		if (parts[i] == kStartingItemKey) {
			return Strings::ToUnsignedInt(parts[i + 1]);
		}
	}
	return 0;
}

uint32 Client::ShroudStartingTemplate(const EQ::ItemInstance *inst)
{
	return inst ? ShroudStartingTemplate(inst->GetCustomDataString()) : 0;
}

// A form's starting item, or a bag holding one: it may not leave the form's possessions. Only while starting items
// are destroyed at removal; otherwise the form hands them out anyway.
bool Client::ShroudItemBound(const EQ::ItemInstance *inst)
{
	if (!inst || !RuleB(Shrouds, ShroudDestroyStartingItems)) {
		return false;
	}
	if (ShroudStartingTemplate(inst)) {
		return true;
	}
	if (inst->IsClassBag()) {
		for (uint8 i = EQ::invbag::SLOT_BEGIN; i <= EQ::invbag::SLOT_END; ++i) {
			if (ShroudStartingTemplate(inst->GetItem(i))) {
				return true;
			}
		}
	}
	return false;
}

// The slots a bound item may occupy: the possessions RemoveShroud clears (PossessionsClause).
bool Client::ShroudSlotAllowed(int16 slot_id)
{
	return EQ::ValueWithin(slot_id, EQ::invslot::POSSESSIONS_BEGIN, EQ::invslot::POSSESSIONS_END) ||
		EQ::ValueWithin(slot_id, EQ::invbag::GENERAL_BAGS_BEGIN, EQ::invbag::GENERAL_BAGS_END) ||
		EQ::ValueWithin(slot_id, EQ::invbag::CURSOR_BAG_BEGIN, EQ::invbag::CURSOR_BAG_END);
}

// Two stacks may merge only when both or neither are the same form's starting items: charges moved into an untagged
// stack would outlive the form.
bool Client::ShroudStacksCompatible(const EQ::ItemInstance *a, const EQ::ItemInstance *b)
{
	return !RuleB(Shrouds, ShroudDestroyStartingItems) || ShroudStartingTemplate(a) == ShroudStartingTemplate(b);
}

// For the routes that would take the item out of the form (merchants, tribute, tradeskills, housing, augments).
bool Client::ShroudRefuseItem(const EQ::ItemInstance *inst)
{
	if (!ShroudItemBound(inst)) {
		return false;
	}
	Message(Chat::Red, "That belongs to your shroud form and cannot leave it.");
	return true;
}

// A form's starting item on a corpse: only that form may take it (the real character must not loot its form's
// corpse for a free set).
bool Client::ShroudLootAllowed(const std::string &custom_data)
{
	const uint32 template_id = ShroudStartingTemplate(custom_data);
	if (template_id == 0 || !RuleB(Shrouds, ShroudDestroyStartingItems)) {
		return true;
	}
	return IsShrouded() && m_shroud_template == template_id;
}

// A bound stack of this item among the possessions (an auto-combine could consume it).
bool Client::HasShroudBoundItem(uint32 item_id)
{
	if (!RuleB(Shrouds, ShroudDestroyStartingItems)) {
		return false;
	}
	for (int16 slot_id = EQ::invslot::POSSESSIONS_BEGIN; slot_id <= EQ::invslot::POSSESSIONS_END; ++slot_id) {
		const EQ::ItemInstance *inst = m_inv.GetItem(slot_id);
		if (!inst) {
			continue;
		}
		if (inst->GetID() == item_id && ShroudStartingTemplate(inst)) {
			return true;
		}
		if (inst->IsClassBag()) {
			for (uint8 i = EQ::invbag::SLOT_BEGIN; i <= EQ::invbag::SLOT_END; ++i) {
				const EQ::ItemInstance *content = inst->GetItem(i);
				if (content && content->GetID() == item_id && ShroudStartingTemplate(content)) {
					return true;
				}
			}
		}
	}
	return false;
}

// ---------------------------------------------------------------------------------------------------------------
// State

void Client::LoadShroudState()
{
	m_shroud_type           = 0;
	m_shroud_template       = 0;
	m_shroud_shared_task_id = 0;
	m_pp.profile_type       = 0;

	auto results = database.QueryDatabase(
		fmt::format(
			"SELECT `template_id`, `shroud_type`, `shared_task_id` FROM `character_shroud_state` WHERE `character_id` = {}",
			CharacterID()
		)
	);
	if (!results.Success() || results.RowCount() == 0) {
		return;
	}

	auto row = results.begin();
	m_shroud_template       = Strings::ToUnsignedInt(row[0]);
	m_shroud_type           = static_cast<uint8>(Strings::ToUnsignedInt(row[1]));
	m_shroud_shared_task_id = Strings::ToBigInt(row[2]);
	if (m_shroud_type == 0) {
		m_shroud_type = ShroudTypeSpirit;
	}
	m_pp.profile_type = m_shroud_type;
	LogInfo("[{}] is in shroud form template [{}] type [{}]", GetCleanName(), m_shroud_template, m_shroud_type);
}

void Client::SendShroudZoneInPackets()
{
	// The shroud packets have RoF2 layouts only (patch-6: SoD and UF map some of the opcodes without encoders).
	if (RuleB(Shrouds, ShroudsEnabled)) {
		SendShroudProgress();
	}
}

bool Client::ShroudBankHasItems()
{
	auto results = database.QueryDatabase(
		fmt::format("SELECT 1 FROM `character_shroud_bank` WHERE `character_id` = {} LIMIT 1", CharacterID())
	);
	return results.Success() && results.RowCount() > 0;
}

bool Client::HasShroudUnlocked(uint32 template_id)
{
	auto t = LoadTemplate(template_id);
	if (!t) {
		return false;
	}
	if (t->unlocked_by_default) {
		return true;
	}
	auto results = database.QueryDatabase(
		fmt::format(
			"SELECT 1 FROM `character_shroud_unlocks` WHERE `character_id` = {} AND `template_id` = {}",
			CharacterID(),
			template_id
		)
	);
	return results.Success() && results.RowCount() > 0;
}

bool Client::UnlockShroud(uint32 template_id)
{
	if (!LoadTemplate(template_id)) {
		return false;
	}
	auto results = database.QueryDatabase(
		fmt::format(
			"INSERT IGNORE INTO `character_shroud_unlocks` (`character_id`, `template_id`) VALUES ({}, {})",
			CharacterID(),
			template_id
		)
	);
	if (!results.Success()) {
		return false;
	}
	if (RuleB(Shrouds, ShroudsEnabled)) {
		SendShroudProgress();
	}
	return true;
}

bool Client::RemoveShroudUnlock(uint32 template_id)
{
	auto results = database.QueryDatabase(
		fmt::format(
			"DELETE FROM `character_shroud_unlocks` WHERE `character_id` = {} AND `template_id` = {}",
			CharacterID(),
			template_id
		)
	);
	if (results.Success() && RuleB(Shrouds, ShroudsEnabled)) {
		SendShroudProgress();
	}
	return results.Success();
}

bool Client::ShroudNpcInRange(uint16 entity_id)
{
	if (entity_id == 0) {
		return false;
	}
	Mob *npc = entity_list.GetMob(entity_id);
	if (!npc || !npc->IsNPC() || npc->IsCorpse()) {
		return false;
	}
	return Distance(GetPosition(), npc->GetPosition()) <= RuleR(Shrouds, ShroudNpcRange);
}

// Nothing may be mid-flight that the swap of the items on the character or of the class would leave dangling. The
// client must be connected: QueuePacket defers packets before that, and OP_Shroud carries item pointers that the
// encoder reads (shroud-8).
bool Client::ShroudTransitionAllowed(bool notify)
{
	const bool busy = m_shroud_busy || IsDead() || GetHP() <= 0 || IsZoning() || IsTrader() || IsBuyer() ||
		(trade && trade->state != TradeNone) || GetTradeskillObject() != nullptr || IsCasting() ||
		IsAIControlled() || !ClientDataLoaded() || !Connected();
	if (busy && notify) {
		MessageString(Chat::Red, kStrShroudDistracted);
	}
	return !busy;
}

// The zone's copy of the character's items, read again from the database (which the transaction changed).
void Client::ReloadInventoryAfterShroud()
{
	for (int16 slot_id = EQ::invslot::POSSESSIONS_BEGIN; slot_id <= EQ::invslot::POSSESSIONS_END; ++slot_id) {
		if (slot_id != EQ::invslot::slotCursor && m_inv.GetItem(slot_id)) {
			m_inv.DeleteItem(slot_id);
		}
	}
	while (!m_inv.CursorEmpty()) {
		EQ::ItemInstance *inst = m_inv.PopItem(EQ::invslot::slotCursor);
		safe_delete(inst);
	}
	for (int16 slot_id = EQ::invslot::BANK_BEGIN; slot_id <= EQ::invslot::BANK_END; ++slot_id) {
		if (m_inv.GetItem(slot_id)) {
			m_inv.DeleteItem(slot_id);
		}
	}
	for (int16 slot_id = EQ::invslot::SHARED_BANK_BEGIN; slot_id <= EQ::invslot::SHARED_BANK_END; ++slot_id) {
		if (m_inv.GetItem(slot_id)) {
			m_inv.DeleteItem(slot_id);
		}
	}

	if (!database.GetInventory(this)) {
		// No inventory rows at all: GetInventory stops before the shared bank.
		database.GetSharedBank(CharacterID(), &m_inv, true);
	}
}

void Client::SetShroudBody(uint16 race_id, uint8 class_id, uint8 gender_id, uint8 level_id)
{
	race        = race_id;
	base_race   = race_id;
	class_      = class_id;
	gender      = gender_id;
	base_gender = gender_id;
	level       = level_id;
	size        = PlayerSpawnSize(race_id);
	base_size   = size;
	InitInnates();
}

// OP_Shroud to the player (spawn, base profile, the items on it) and to everyone else in the zone (spawn).
// Hailstone game_connection_shroud.cpp apply_shroud_transition; Handle_Msg6562_ReplacePlayer @0x4c2ea0.
void Client::SendShroudReplace()
{
	NewSpawn_Struct ns{};
	FillSpawnStruct(&ns, nullptr); // NPC 0: the client accepts no other value here

	std::vector<EQ::InternalSerializedItem_Struct> items;
	for (int16 slot_id = EQ::invslot::POSSESSIONS_BEGIN; slot_id <= EQ::invslot::POSSESSIONS_END; ++slot_id) {
		const EQ::ItemInstance *inst = m_inv[slot_id];
		if (inst) {
			items.push_back({slot_id, inst});
		}
	}

	const size_t self_size = sizeof(ShroudReplace_Struct) + items.size() * sizeof(EQ::InternalSerializedItem_Struct);
	auto self = std::make_unique<EQApplicationPacket>(OP_Shroud, self_size);
	auto *s   = reinterpret_cast<ShroudReplace_Struct *>(self->pBuffer);
	s->spawn_id     = GetID();
	s->spawn        = ns.spawn;
	s->has_profile  = 1;
	s->profile_type = m_shroud_type;
	m_pp.entityid   = GetID();
	m_pp.profile_type = m_shroud_type;
	memcpy(static_cast<void *>(&s->profile), static_cast<const void *>(&m_pp), sizeof(PlayerProfile_Struct));
	s->item_count = static_cast<uint32>(items.size());
	if (!items.empty()) {
		memcpy(self->pBuffer + sizeof(ShroudReplace_Struct), items.data(), items.size() * sizeof(EQ::InternalSerializedItem_Struct));
	}
	QueuePacket(self.get());

	auto other = std::make_unique<EQApplicationPacket>(OP_Shroud, sizeof(ShroudReplace_Struct));
	auto *o    = reinterpret_cast<ShroudReplace_Struct *>(other->pBuffer);
	o->spawn_id = GetID();
	o->spawn    = ns.spawn;
	entity_list.QueueClients(this, other.get(), true);
}

// ---------------------------------------------------------------------------------------------------------------
// Taking and removing a form

bool Client::ApplyShroud(uint32 template_id, uint8 shroud_type, int64 shared_task_id)
{
	if (IsShrouded()) {
		Message(Chat::Red, "You are already in another form.");
		return false;
	}
	if (!ShroudTransitionAllowed(true)) {
		return false;
	}
	if (!RuleB(Shrouds, ShroudBankEnabled)) {
		// What the form finds goes to the Shroud Bank at removal; without it the items could not be reached and
		// the full bank would refuse every later form (shroud-5).
		LogError("[{}] cannot take shroud template [{}]: Shrouds:ShroudBankEnabled is off", GetCleanName(), template_id);
		Message(Chat::Red, "You cannot take another form right now.");
		return false;
	}
	if (ShroudBankHasItems()) {
		MessageString(Chat::Red, kStrShroudBankNotEmpty);
		return false;
	}

	auto t = LoadTemplate(template_id);
	if (!t) {
		LogError("[{}] shroud template [{}] does not exist or is disabled", GetCleanName(), template_id);
		return false;
	}
	if (t->race == 0 || t->class_id == 0 || t->class_id > Class::PLAYER_CLASS_COUNT || t->level == 0 ||
		GetEXPForLevel(t->level) == 0xFFFFFFFF) {
		LogError("Shroud template [{}] has an invalid race, class or level", template_id);
		return false;
	}

	m_shroud_busy = true;
	if (GetPet() && GetPet()->IsNPC()) {
		GetPet()->CastToNPC()->Depop();
	}
	Save(1); // the database must hold what the stash copies

	const uint32 cid       = CharacterID();
	const uint8  gender_id = t->gender <= 2 ? t->gender : static_cast<uint8>(m_pp.gender);

	if (!BeginStrict()) {
		m_shroud_busy = false;
		LogError("[{}] could not take shroud template [{}]: no transaction, nothing was changed", GetCleanName(), template_id);
		Message(Chat::Red, "The transformation failed.");
		return false;
	}
	bool ok = StrictOk(database.QueryDatabase(
		fmt::format(
			"INSERT INTO `character_shroud_state` (`character_id`, `template_id`, `shroud_type`, `shared_task_id`, "
			"`race`, `class`, `gender`, `level`, `exp`, `aa_exp`, `aa_points`, `aa_points_spent`, `cur_hp`, `mana`, "
			"`endurance`, `str`, `sta`, `cha`, `dex`, `int`, `agi`, `wis`, `platinum`, `gold`, `silver`, `copper`) "
			"VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {})",
			cid, template_id, shroud_type, shared_task_id, m_pp.race, m_pp.class_, m_pp.gender, m_pp.level, m_pp.exp,
			m_pp.expAA, m_pp.aapoints, m_pp.aapoints_spent, m_pp.cur_hp, m_pp.mana, m_pp.endurance, m_pp.STR,
			m_pp.STA, m_pp.CHA, m_pp.DEX, m_pp.INT, m_pp.AGI, m_pp.WIS,
			static_cast<uint32>(std::max(0, m_pp.platinum) + std::max(0, m_pp.platinum_cursor)),
			static_cast<uint32>(std::max(0, m_pp.gold) + std::max(0, m_pp.gold_cursor)),
			static_cast<uint32>(std::max(0, m_pp.silver) + std::max(0, m_pp.silver_cursor)),
			static_cast<uint32>(std::max(0, m_pp.copper) + std::max(0, m_pp.copper_cursor))
		)
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format(
			"INSERT INTO `character_shroud_stash_inventory` ({0}) SELECT {0} FROM `inventory` "
			"WHERE `character_id` = {1} AND {2}",
			kInventoryColumns, cid, PossessionsClause()
		)
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format("DELETE FROM `inventory` WHERE `character_id` = {} AND {}", cid, PossessionsClause())
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format(
			"INSERT INTO `character_shroud_stash_skills` (`character_id`, `skill_id`, `value`) "
			"SELECT `id`, `skill_id`, `value` FROM `character_skills` WHERE `id` = {}",
			cid
		)
	));
	ok = ok && StrictOk(database.QueryDatabase(fmt::format("DELETE FROM `character_skills` WHERE `id` = {}", cid)));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format(
			"INSERT INTO `character_shroud_stash_aa` (`character_id`, `aa_id`, `aa_value`, `charges`) "
			"SELECT `id`, `aa_id`, `aa_value`, `charges` FROM `character_alternate_abilities` WHERE `id` = {}",
			cid
		)
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format("DELETE FROM `character_alternate_abilities` WHERE `id` = {}", cid)
	));

	// The form's skills: every skill its class has at its level, at that level's cap.
	uint32 shroud_skills[MAX_PP_SKILL] = {};
	std::vector<std::string> skill_rows;
	for (int skill = 0; skill <= EQ::skills::HIGHEST_SKILL && skill < static_cast<int>(MAX_PP_SKILL); ++skill) {
		const uint16 cap = MaxSkill(static_cast<EQ::skills::SkillType>(skill), t->class_id, t->level);
		if (cap > 0) {
			shroud_skills[skill] = cap;
			skill_rows.push_back(fmt::format("({}, {}, {})", cid, skill, cap));
		}
	}
	if (ok && !skill_rows.empty()) {
		ok = StrictOk(database.QueryDatabase(
			fmt::format(
				"INSERT INTO `character_skills` (`id`, `skill_id`, `value`) VALUES {}",
				Strings::Implode(",", skill_rows)
			)
		));
	}

	// The form's AA ranks, stored as the character table stores them (first rank id, rank level).
	std::vector<std::string> aa_rows;
	for (const auto &[rank_id, rank_value] : t->abilities) {
		AA::Rank *rank = zone->GetAlternateAdvancementRank(static_cast<int>(rank_id));
		if (!rank || !rank->base_ability) {
			LogError("Shroud template [{}] lists unknown AA rank [{}]", template_id, rank_id);
			continue;
		}
		int       rank_level = 0;
		AA::Rank *walk       = rank->base_ability->first;
		while (walk) {
			++rank_level;
			if (walk == rank) {
				break;
			}
			walk = walk->next;
		}
		if (!walk) {
			continue;
		}
		aa_rows.push_back(fmt::format("({}, {}, {}, 0)", cid, rank->base_ability->first_rank_id, rank_level));
	}
	if (ok && !aa_rows.empty()) {
		ok = StrictOk(database.QueryDatabase(
			fmt::format(
				"REPLACE INTO `character_alternate_abilities` (`id`, `aa_id`, `aa_value`, `charges`) VALUES {}",
				Strings::Implode(",", aa_rows)
			)
		));
	}

	// The form's starting items, marked so the removal can tell them from what the form found, and attuned while they
	// are bound to the form (the client then refuses trades and the shared bank itself).
	const int bound_items = RuleB(Shrouds, ShroudDestroyStartingItems) ? 1 : 0;
	std::vector<std::string> item_rows;
	for (const auto &item : t->items) {
		const auto *data = database.GetItem(item.item_id);
		if (!data || !ValidStartingSlot(item.slot_id)) {
			LogError("Shroud template [{}] item [{}] in slot [{}] skipped", template_id, item.item_id, item.slot_id);
			continue;
		}
		int16 charges = item.charges;
		if (charges <= 0) {
			charges = data->MaxCharges > 0 ? data->MaxCharges : (data->Stackable ? 1 : 0);
		}
		item_rows.push_back(
			fmt::format(
				"({}, {}, {}, {}, {}, '{}^{}^')",
				cid, item.slot_id, item.item_id, charges, bound_items, kStartingItemKey, template_id
			)
		);
	}
	if (ok && !item_rows.empty()) {
		ok = StrictOk(database.QueryDatabase(
			fmt::format(
				"INSERT INTO `inventory` (`character_id`, `slot_id`, `item_id`, `charges`, `instnodrop`, `custom_data`) VALUES {}",
				Strings::Implode(",", item_rows)
			)
		));
	}

	const uint32 form_exp = GetEXPForLevel(t->level);
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format(
			"UPDATE `character_data` SET `race` = {}, `class` = {}, `gender` = {}, `level` = {}, `exp` = {}, "
			"`aa_exp` = 0, `aa_points` = 0, `aa_points_spent` = 0, `str` = {}, `sta` = {}, `cha` = {}, `dex` = {}, "
			"`int` = {}, `agi` = {}, `wis` = {} WHERE `id` = {}",
			t->race, t->class_id, gender_id, t->level, form_exp, std::max(0, t->str), std::max(0, t->sta),
			std::max(0, t->cha), std::max(0, t->dex), std::max(0, t->int_), std::max(0, t->agi), std::max(0, t->wis),
			cid
		)
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format(
			"UPDATE `character_currency` SET `platinum` = 0, `gold` = 0, `silver` = 0, `copper` = 0, "
			"`platinum_cursor` = 0, `gold_cursor` = 0, `silver_cursor` = 0, `copper_cursor` = 0 WHERE `id` = {}",
			cid
		)
	));

	if (!ok) {
		database.TransactionRollbackStrict();
		m_shroud_busy = false;
		LogError("[{}] could not take shroud template [{}]: the database refused the change, nothing was changed", GetCleanName(), template_id);
		Message(Chat::Red, "The transformation failed.");
		return false;
	}
	if (!database.TransactionCommitStrict().Success()) {
		m_shroud_busy = false;
		LogError("[{}] shroud template [{}]: commit failed, nothing was changed", GetCleanName(), template_id);
		Message(Chat::Red, "The transformation failed.");
		return false;
	}

	// From here the database holds the form; the zone's copy follows.
	m_shroud_type           = shroud_type;
	m_shroud_template       = template_id;
	m_shroud_shared_task_id = shared_task_id;

	m_pp.race           = t->race;
	m_pp.class_         = t->class_id;
	m_pp.gender         = gender_id;
	m_pp.level          = t->level;
	m_pp.exp            = form_exp;
	m_pp.expAA          = 0;
	m_pp.aapoints       = 0;
	m_pp.aapoints_spent = 0;
	m_pp.STR            = std::max(0, t->str);
	m_pp.STA            = std::max(0, t->sta);
	m_pp.CHA            = std::max(0, t->cha);
	m_pp.DEX            = std::max(0, t->dex);
	m_pp.INT            = std::max(0, t->int_);
	m_pp.AGI            = std::max(0, t->agi);
	m_pp.WIS            = std::max(0, t->wis);
	m_pp.platinum = m_pp.gold = m_pp.silver = m_pp.copper = 0;
	m_pp.platinum_cursor = m_pp.gold_cursor = m_pp.silver_cursor = m_pp.copper_cursor = 0;
	memcpy(m_pp.skills, shroud_skills, sizeof(m_pp.skills));
	m_pp.profile_type = shroud_type;
	SetShroudBody(static_cast<uint16>(t->race), t->class_id, gender_id, t->level);

	FinishShroudTransition();
	LogInfo("[{}] took shroud template [{}] ({}) type [{}]", GetCleanName(), template_id, t->name, shroud_type);
	return true;
}

// After either transaction: reload what the database changed, recompute, and show it. Buffs and memorised spells do
// not cross between the character and the form (a level-restricted buff only the form could take, or a gem the
// other body could not memorise). The form starts at full vitals; the character returns to those it left with
// (hp, mana and endurance >= 0), capped to its maximums.
void Client::FinishShroudTransition(int64 hp, int64 mana, int64 endurance)
{
	BuffFadeAll();
	UnmemSpellAll(false); // the profile in OP_Shroud carries the empty gems
	ReloadInventoryAfterShroud();
	memset(m_pp.aa_array, 0, sizeof(m_pp.aa_array));
	database.LoadAlternateAdvancement(this);
	CalcBonuses();
	SetHP(hp < 0 ? GetMaxHP() : std::clamp<int64>(hp, 1, std::max<int64>(1, GetMaxHP())));
	SetMana(mana < 0 ? GetMaxMana() : std::min<int64>(mana, GetMaxMana()));
	SetEndurance(static_cast<int32>(endurance < 0 ? GetMaxEndurance() : std::min<int64>(endurance, GetMaxEndurance())));
	m_pp.cur_hp    = GetHP();
	m_pp.mana      = GetMana();
	m_pp.endurance = GetEndurance();

	SendShroudReplace();
	SendAlternateAdvancementTable();
	SendAlternateAdvancementPoints();
	Save(1);
	m_shroud_busy = false;
}

bool Client::RemoveShroud()
{
	if (!IsShrouded()) {
		return false;
	}
	if (!ShroudTransitionAllowed(true)) {
		return false;
	}

	m_shroud_busy = true;
	if (GetPet() && GetPet()->IsNPC()) {
		GetPet()->CastToNPC()->Depop();
	}
	Save(1);

	const uint32 cid = CharacterID();

	if (!BeginStrict()) {
		m_shroud_busy = false;
		LogError("[{}] could not leave shroud form: no transaction, nothing was changed", GetCleanName());
		Message(Chat::Red, "The transformation failed.");
		return false;
	}
	auto state = database.QueryDatabase(
		fmt::format(
			"SELECT `race`, `class`, `gender`, `level`, `exp`, `aa_exp`, `aa_points`, `aa_points_spent`, `cur_hp`, "
			"`mana`, `endurance`, `str`, `sta`, `cha`, `dex`, `int`, `agi`, `wis`, `platinum`, `gold`, `silver`, "
			"`copper` FROM `character_shroud_state` WHERE `character_id` = {} FOR UPDATE",
			cid
		)
	);
	if (!StrictOk(state) || state.RowCount() == 0) {
		database.TransactionRollbackStrict();
		m_shroud_busy = false;
		LogError("[{}] is marked shrouded but has no stored original form", GetCleanName());
		return false;
	}

	auto         row             = state.begin();
	const uint32 race_id         = Strings::ToUnsignedInt(row[0]);
	const uint8  class_id        = static_cast<uint8>(Strings::ToUnsignedInt(row[1]));
	const uint8  gender_id       = static_cast<uint8>(Strings::ToUnsignedInt(row[2]));
	const uint8  level_id        = static_cast<uint8>(Strings::ToUnsignedInt(row[3]));
	const uint32 exp             = Strings::ToUnsignedInt(row[4]);
	const uint32 aa_exp          = Strings::ToUnsignedInt(row[5]);
	const uint32 aa_points       = Strings::ToUnsignedInt(row[6]);
	const uint32 aa_points_spent = Strings::ToUnsignedInt(row[7]);
	const uint32 stats[7]        = {
		Strings::ToUnsignedInt(row[11]), Strings::ToUnsignedInt(row[12]), Strings::ToUnsignedInt(row[13]),
		Strings::ToUnsignedInt(row[14]), Strings::ToUnsignedInt(row[15]), Strings::ToUnsignedInt(row[16]),
		Strings::ToUnsignedInt(row[17])
	};
	const int64 vitals[3] = {
		Strings::ToBigInt(row[8]), Strings::ToBigInt(row[9]), Strings::ToBigInt(row[10])
	};
	const uint64 coin[4] = {
		Strings::ToUnsignedBigInt(row[18]), Strings::ToUnsignedBigInt(row[19]),
		Strings::ToUnsignedBigInt(row[20]), Strings::ToUnsignedBigInt(row[21])
	};
	// The coin the form carried comes back with the character (Shrouds:ShroudReturnFormCoin). It cannot come from the
	// starting items: those cannot be sold, traded or given as tribute (ShroudItemBound).
	const bool   return_coin  = RuleB(Shrouds, ShroudReturnFormCoin);
	const uint64 form_coin[4] = {
		return_coin ? static_cast<uint64>(std::max(0, m_pp.platinum) + std::max(0, m_pp.platinum_cursor)) : 0,
		return_coin ? static_cast<uint64>(std::max(0, m_pp.gold) + std::max(0, m_pp.gold_cursor)) : 0,
		return_coin ? static_cast<uint64>(std::max(0, m_pp.silver) + std::max(0, m_pp.silver_cursor)) : 0,
		return_coin ? static_cast<uint64>(std::max(0, m_pp.copper) + std::max(0, m_pp.copper_cursor)) : 0
	};
	const bool coin_lost = !return_coin &&
		(m_pp.platinum || m_pp.gold || m_pp.silver || m_pp.copper || m_pp.platinum_cursor || m_pp.gold_cursor ||
		 m_pp.silver_cursor || m_pp.copper_cursor);
	int32 restored_coin[4];
	for (int i = 0; i < 4; ++i) {
		restored_coin[i] = static_cast<int32>(std::min<uint64>(coin[i] + form_coin[i], 2000000000ULL));
	}

	// What the form carried goes to the Shroud Bank, its own starting items excepted when so configured. Those are
	// destroyed by their tag wherever the character or its account holds them, not only among the possessions.
	// When starting items are kept instead, they lose the tag on the way into the bank and become ordinary items.
	bool        ok = true;
	std::string bank_filter;
	std::string bank_select = kBankItemColumns;
	if (RuleB(Shrouds, ShroudDestroyStartingItems)) {
		bank_filter = fmt::format(
			" AND (`custom_data` IS NULL OR `custom_data` NOT LIKE '%{}^%')",
			kStartingItemKey
		);
		ok = ok && StrictOk(database.QueryDatabase(
			fmt::format(
				"DELETE FROM `inventory` WHERE `character_id` = {} AND `custom_data` LIKE '%{}^%'",
				cid, kStartingItemKey
			)
		));
		ok = ok && StrictOk(database.QueryDatabase(
			fmt::format(
				"DELETE FROM `sharedbank` WHERE `account_id` = {} AND `custom_data` LIKE '%{}^%'",
				AccountID(), kStartingItemKey
			)
		));
	}
	else {
		const std::string column = "`custom_data`";
		bank_select.replace(
			bank_select.find(column), column.size(),
			fmt::format("REPLACE(`custom_data`, '{}^{}^', '')", kStartingItemKey, m_shroud_template)
		);
	}
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format(
			"INSERT INTO `character_shroud_bank` (`character_id`, {0}) SELECT `character_id`, {1} FROM `inventory` "
			"WHERE `character_id` = {2} AND {3} AND `item_id` > 0{4} ORDER BY `slot_id`",
			kBankItemColumns, bank_select, cid, PossessionsClause(), bank_filter
		)
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format("DELETE FROM `inventory` WHERE `character_id` = {} AND {}", cid, PossessionsClause())
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format(
			"INSERT INTO `inventory` ({0}) SELECT {0} FROM `character_shroud_stash_inventory` WHERE `character_id` = {1}",
			kInventoryColumns, cid
		)
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format("DELETE FROM `character_shroud_stash_inventory` WHERE `character_id` = {}", cid)
	));
	ok = ok && StrictOk(database.QueryDatabase(fmt::format("DELETE FROM `character_skills` WHERE `id` = {}", cid)));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format(
			"INSERT INTO `character_skills` (`id`, `skill_id`, `value`) "
			"SELECT `character_id`, `skill_id`, `value` FROM `character_shroud_stash_skills` WHERE `character_id` = {}",
			cid
		)
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format("DELETE FROM `character_shroud_stash_skills` WHERE `character_id` = {}", cid)
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format("DELETE FROM `character_alternate_abilities` WHERE `id` = {}", cid)
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format(
			"INSERT INTO `character_alternate_abilities` (`id`, `aa_id`, `aa_value`, `charges`) "
			"SELECT `character_id`, `aa_id`, `aa_value`, `charges` FROM `character_shroud_stash_aa` WHERE `character_id` = {}",
			cid
		)
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format("DELETE FROM `character_shroud_stash_aa` WHERE `character_id` = {}", cid)
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format(
			"UPDATE `character_data` SET `race` = {}, `class` = {}, `gender` = {}, `level` = {}, `exp` = {}, "
			"`aa_exp` = {}, `aa_points` = {}, `aa_points_spent` = {}, `str` = {}, `sta` = {}, `cha` = {}, "
			"`dex` = {}, `int` = {}, `agi` = {}, `wis` = {} WHERE `id` = {}",
			race_id, class_id, gender_id, level_id, exp, aa_exp, aa_points, aa_points_spent, stats[0], stats[1],
			stats[2], stats[3], stats[4], stats[5], stats[6], cid
		)
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format(
			"UPDATE `character_currency` SET `platinum` = {}, `gold` = {}, `silver` = {}, `copper` = {}, "
			"`platinum_cursor` = 0, `gold_cursor` = 0, `silver_cursor` = 0, `copper_cursor` = 0 WHERE `id` = {}",
			restored_coin[0], restored_coin[1], restored_coin[2], restored_coin[3], cid
		)
	));
	ok = ok && StrictOk(database.QueryDatabase(
		fmt::format("DELETE FROM `character_shroud_state` WHERE `character_id` = {}", cid)
	));

	if (!ok) {
		database.TransactionRollbackStrict();
		m_shroud_busy = false;
		LogError("[{}] could not leave shroud form: the database refused the change, nothing was changed", GetCleanName());
		Message(Chat::Red, "The transformation failed.");
		return false;
	}
	if (!database.TransactionCommitStrict().Success()) {
		m_shroud_busy = false;
		LogError("[{}] leaving shroud form: commit failed, nothing was changed", GetCleanName());
		Message(Chat::Red, "The transformation failed.");
		return false;
	}

	const uint32 old_template = m_shroud_template;
	m_shroud_type           = 0;
	m_shroud_template       = 0;
	m_shroud_shared_task_id = 0;

	m_pp.race           = race_id;
	m_pp.class_         = class_id;
	m_pp.gender         = gender_id;
	m_pp.level          = level_id;
	m_pp.exp            = exp;
	m_pp.expAA          = aa_exp;
	m_pp.aapoints       = aa_points;
	m_pp.aapoints_spent = aa_points_spent;
	m_pp.STR            = stats[0];
	m_pp.STA            = stats[1];
	m_pp.CHA            = stats[2];
	m_pp.DEX            = stats[3];
	m_pp.INT            = stats[4];
	m_pp.AGI            = stats[5];
	m_pp.WIS            = stats[6];
	m_pp.platinum       = restored_coin[0];
	m_pp.gold           = restored_coin[1];
	m_pp.silver         = restored_coin[2];
	m_pp.copper         = restored_coin[3];
	m_pp.platinum_cursor = m_pp.gold_cursor = m_pp.silver_cursor = m_pp.copper_cursor = 0;
	m_pp.profile_type   = 0;
	database.LoadCharacterSkills(cid, &m_pp);
	SetShroudBody(static_cast<uint16>(race_id), class_id, gender_id, level_id);

	// OP_ShroudRemove first: the client takes the next OP_Shroud as the return (game_connection_shroud.cpp).
	auto remove = std::make_unique<EQApplicationPacket>(OP_ShroudRemove, 0);
	QueuePacket(remove.get());
	FinishShroudTransition(vitals[0], vitals[1], vitals[2]);
	if (coin_lost) {
		Message(Chat::Yellow, "The coin your form carried fades with it.");
	}

	if (form_coin[0] || form_coin[1] || form_coin[2] || form_coin[3]) {
		// Action 6: the coin handed back from the form (eqstr 6188).
		Out out;
		out.u32(AltCurrency);
		for (uint64 c : form_coin) {
			out.u32(static_cast<uint32>(std::min<uint64>(c, 0xFFFFFFFFULL)));
		}
		QueuePacket(out.packet(OP_AltStorage).get());
	}

	LogInfo("[{}] left shroud template [{}]", GetCleanName(), old_template);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Selection window

// OP_ShroudSelectionWindow (0x2ec3), Hailstone decode_shroud_selection: u32 shroudkeeper spawn id, u32 status,
// u32 reserved, then the BEL-separated PROGRESSION / BRANCH / TEMPLATE records and a terminating NUL.
bool Client::OpenShroudSelection(Mob *keeper)
{
	if (!RuleB(Shrouds, ShroudsEnabled) || !keeper || !keeper->IsNPC()) {
		return false;
	}
	if (IsShrouded()) {
		Message(Chat::Red, "You must return to your own form first.");
		return false;
	}

	Out out;
	out.u32(keeper->GetID());
	if (ShroudBankHasItems()) {
		// A nonzero status: the client prints eqstr 4557 and offers the Shroud Bank (0x414320). The shroudkeeper
		// may then open the bank.
		m_shroud_bank_npc = keeper->GetID();
		out.u32(1);
		out.u32(0);
		out.u8(0);
		QueuePacket(out.packet(OP_ShroudSelectionWindow).get());
		return true;
	}

	std::vector<std::string> fields;
	uint32                   progression = 0, branch = 0;
	for (const auto &r : LoadCatalog(CharacterID())) {
		if (r.progression_id != progression || fields.empty()) {
			progression = r.progression_id;
			branch      = 0;
			fields.insert(fields.end(), {"PROGRESSION", std::to_string(r.progression_id), r.progression_name, r.progression_description});
		}
		if (r.branch_id != branch) {
			branch = r.branch_id;
			// The branch's u32 progress: no source says what it counts, so 0.
			fields.insert(fields.end(), {"BRANCH", std::to_string(r.branch_id), r.branch_name, r.branch_description, "0"});
		}
		fields.insert(fields.end(), {"TEMPLATE", r.template_name, std::to_string(r.template_id), std::to_string(r.level), r.unlocked ? "1" : "0"});
	}

	out.u32(0);
	out.u32(0);
	out.cstr(Strings::Join(fields, "\x07"));
	QueuePacket(out.packet(OP_ShroudSelectionWindow).get());

	m_shroud_offer_npc  = keeper->GetID();
	m_shroud_offer_open = true;
	return true;
}

// The form is one a shroudkeeper lists and the offer is still open and in reach.
static std::optional<ShroudTemplate> OfferedTemplate(Client *c, uint32 template_id, uint16 offer_npc, bool offer_open)
{
	if (!RuleB(Shrouds, ShroudsEnabled) || !offer_open || !c->ShroudNpcInRange(offer_npc)) {
		return std::nullopt;
	}
	auto t = LoadTemplate(template_id);
	if (!t || t->branch_id == 0) {
		return std::nullopt;
	}
	return t;
}

// OP_ShroudRequestStats (0x2b37): u32 selection id (Hailstone encode_shroud_request_stats; the native sender at
// 0x41375f counts the opcode in its length, the payload is 4 bytes). Answered with OP_ShroudRespondStats.
void Client::Handle_OP_ShroudRequestStats(const EQApplicationPacket *app)
{
	if (app->size < sizeof(uint32)) {
		return;
	}
	const uint32 selection_id = ReadU32(app, 0);
	auto         t            = OfferedTemplate(this, selection_id, m_shroud_offer_npc, m_shroud_offer_open);

	// OP_ShroudRespondStats (0x6c04), decode_shroud_stats: u32 selection id, u32 has data, the caret text.
	Out out;
	out.u32(selection_id);
	if (!t) {
		out.u32(0);
	}
	else {
		out.u32(1);
		out.cstr(StatsText(*t));
	}
	QueuePacket(out.packet(OP_ShroudRespondStats).get());
}

// OP_ShroudRequestAbility (0x3acc): u32 selection id, u32 AA rank id. The answer echoes both; the client shows the
// rank from OP_SendAATable.
void Client::Handle_OP_ShroudRequestAbility(const EQApplicationPacket *app)
{
	if (app->size < 2 * sizeof(uint32)) {
		return;
	}
	const uint32 selection_id = ReadU32(app, 0);
	const uint32 rank_id      = ReadU32(app, 4);
	auto         t            = OfferedTemplate(this, selection_id, m_shroud_offer_npc, m_shroud_offer_open);
	if (!t || !TemplateHasAbility(*t, rank_id)) {
		return;
	}
	Out out;
	out.u32(selection_id);
	out.u32(rank_id);
	QueuePacket(out.packet(OP_ShroudRespondAbility).get());
}

void Client::SendShroudItemReply(EmuOpcode op, uint32 selection_id, uint32 item_id)
{
	// The packet carries a pointer to the stack-owned instance: a deferred copy (QueuePacket before the client is
	// connected) would be encoded after it is freed (shroud-8).
	if (!Connected()) {
		return;
	}
	std::unique_ptr<EQ::ItemInstance> inst(database.CreateItem(item_id));
	if (!inst) {
		return;
	}
	auto  outapp       = std::make_unique<EQApplicationPacket>(op, sizeof(ShroudItemReply_Struct));
	auto *reply        = reinterpret_cast<ShroudItemReply_Struct *>(outapp->pBuffer);
	reply->selection_id = selection_id;
	reply->item_id      = item_id;
	reply->inst         = inst.get();
	QueuePacket(outapp.get()); // the encoder serializes the instance before this returns
}

// OP_ShroudRequestItem (0x4b25): u32 selection id, u32 item id. Answered with OP_ShroudRespondItem.
void Client::Handle_OP_ShroudRequestItem(const EQApplicationPacket *app)
{
	if (app->size < 2 * sizeof(uint32)) {
		return;
	}
	const uint32 selection_id = ReadU32(app, 0);
	const uint32 item_id      = ReadU32(app, 4);
	auto         t            = OfferedTemplate(this, selection_id, m_shroud_offer_npc, m_shroud_offer_open);
	if (!t || !TemplateHasItem(*t, item_id)) {
		return;
	}
	SendShroudItemReply(OP_ShroudRespondItem, selection_id, item_id);
}

// OP_ShroudSelect (0x1cd0): u32 selection id. The server admits the form and answers with OP_Shroud.
void Client::Handle_OP_ShroudSelect(const EQApplicationPacket *app)
{
	if (app->size < sizeof(uint32)) {
		return;
	}
	const uint32 selection_id = ReadU32(app, 0);
	auto         t            = OfferedTemplate(this, selection_id, m_shroud_offer_npc, m_shroud_offer_open);
	if (!t) {
		Message(Chat::Red, "That form is not offered to you.");
		return;
	}
	if (!HasShroudUnlocked(selection_id)) {
		Message(Chat::Red, "You have not unlocked that form.");
		return;
	}
	m_shroud_offer_open = false;
	m_shroud_offer_npc  = 0;
	ApplyShroud(selection_id, ShroudTypeSpirit, 0);
}

// OP_ShroudSelectCancel (0x79da): empty. The offer is withdrawn.
void Client::Handle_OP_ShroudSelectCancel(const EQApplicationPacket *app)
{
	m_shroud_offer_open = false;
	m_shroud_offer_npc  = 0;
}

// OP_ShroudProgress (0x541d), decode_shroud_progress: u32 row count, then for each progression BEL-separated
// "PROGRESSION", id, name, description, unlocked forms, total forms, next form's name and description, percent.
// The text has no terminator (the client reads it to the end of the packet).
void Client::SendShroudProgress()
{
	struct Progress {
		uint32      id = 0;
		std::string name, description, next_name, next_description;
		uint32      unlocked = 0, total = 0;
	};
	std::vector<Progress> rows;
	for (const auto &r : LoadCatalog(CharacterID())) {
		if (rows.empty() || rows.back().id != r.progression_id) {
			rows.push_back({r.progression_id, r.progression_name, r.progression_description, "", "", 0, 0});
		}
		auto &p = rows.back();
		++p.total;
		if (r.unlocked) {
			++p.unlocked;
		}
		else if (p.next_name.empty()) {
			p.next_name        = r.template_name;
			p.next_description = r.template_description;
		}
	}
	if (rows.empty()) {
		return;
	}

	std::vector<std::string> fields;
	for (const auto &p : rows) {
		const uint32 percent = p.total ? p.unlocked * 100 / p.total : 0;
		fields.insert(fields.end(), {
			"PROGRESSION", std::to_string(p.id), p.name, p.description, std::to_string(p.unlocked),
			std::to_string(p.total), p.next_name, p.next_description, std::to_string(percent)
		});
	}
	Out out;
	out.u32(static_cast<uint32>(rows.size()));
	out.raw(Strings::Join(fields, "\x07"));
	QueuePacket(out.packet(OP_ShroudProgress).get());
}

// ---------------------------------------------------------------------------------------------------------------
// The Shroud Bank

bool Client::OpenShroudBank(Mob *npc)
{
	if (!RuleB(Shrouds, ShroudBankEnabled) || !npc || !npc->IsNPC() || IsShrouded()) {
		return false;
	}
	m_shroud_bank_npc = npc->GetID();
	if (!ShroudBankHasItems()) {
		QueuePacket(std::make_unique<EQApplicationPacket>(OP_AltStorageNoItems, 0).get());
		return true;
	}
	// The shroudkeeper opens the window in the same interaction (docs/unknowns.md, Shroud Bank access).
	Out out;
	out.u32(AltOpen);
	out.u32(npc->GetID());
	QueuePacket(out.packet(OP_AltStorage).get());
	m_shroud_bank_open = npc->GetID();
	SendShroudBankList();
	return true;
}

// OP_AltStorageList (0x1115), decode_alt_storage_list: u32 retention seconds, u32 count, then {name, u32 icon,
// u64 key, u32 quantity} per row. An empty bank is OP_AltStorageNoItems (0x0728, empty).
void Client::SendShroudBankList()
{
	auto results = database.QueryDatabase(
		fmt::format(
			"SELECT `id`, `item_id`, `charges` FROM `character_shroud_bank` WHERE `character_id` = {} ORDER BY `id`",
			CharacterID()
		)
	);
	if (!results.Success()) {
		return;
	}

	Out    rows;
	uint32 count = 0;
	for (auto row : results) {
		const uint64 key  = Strings::ToUnsignedBigInt(row[0]);
		const auto  *item = database.GetItem(Strings::ToUnsignedInt(row[1]));
		if (!item || key == 0) {
			continue;
		}
		const int32 charges = Strings::ToInt(row[2]);
		rows.cstr(item->Name);
		rows.u32(item->Icon);
		rows.u64(key);
		rows.u32(item->Stackable && charges > 0 ? static_cast<uint32>(charges) : 1);
		++count;
	}
	if (count == 0) {
		QueuePacket(std::make_unique<EQApplicationPacket>(OP_AltStorageNoItems, 0).get());
		return;
	}

	Out out;
	out.u32(static_cast<uint32>(std::max(0, RuleI(Shrouds, ShroudBankRetentionSeconds))));
	out.u32(count);
	out.raw(rows.b);
	QueuePacket(out.packet(OP_AltStorageList).get());
}

EQ::ItemInstance *Client::LoadShroudBankItem(uint64 key)
{
	auto results = database.QueryDatabase(
		fmt::format(
			"SELECT {} FROM `character_shroud_bank` WHERE `id` = {} AND `character_id` = {}",
			kBankItemColumns, key, CharacterID()
		)
	);
	if (!results.Success() || results.RowCount() == 0) {
		return nullptr;
	}
	auto row = results.begin();
	auto *inst = database.CreateItem(
		Strings::ToUnsignedInt(row[0]),
		static_cast<int16>(Strings::ToInt(row[1])),
		Strings::ToUnsignedInt(row[3]), Strings::ToUnsignedInt(row[4]), Strings::ToUnsignedInt(row[5]),
		Strings::ToUnsignedInt(row[6]), Strings::ToUnsignedInt(row[7]), Strings::ToUnsignedInt(row[8]),
		Strings::ToBool(row[9]),
		row[10] ? row[10] : "",
		Strings::ToUnsignedInt(row[11]), Strings::ToUnsignedInt(row[12]), Strings::ToUnsignedInt(row[13])
	);
	if (inst) {
		const uint32 color = Strings::ToUnsignedInt(row[2]);
		if (color) {
			inst->SetColor(color);
		}
		if (Strings::ToInt(row[1]) == std::numeric_limits<int16>::max()) {
			inst->SetCharges(-1);
		}
	}
	return inst;
}

// Moves one stored row onto the character. The row leaves the bank and enters the inventory in one transaction.
bool Client::WithdrawShroudBankItem(uint64 key)
{
	std::unique_ptr<EQ::ItemInstance> inst(LoadShroudBankItem(key));
	if (!inst || !inst->GetItem()) {
		return false;
	}
	const auto *item = inst->GetItem();
	if (CheckLoreConflict(item)) {
		// The stored copy can never come out while the character owns one, and a full bank refuses every form
		// (shroud-5). A second withdraw of the same row discards it.
		if (m_shroud_bank_discard_key != key) {
			m_shroud_bank_discard_key = key;
			Message(
				Chat::Red,
				"You already have %s. Withdraw it again to destroy the stored copy.",
				item->Name
			);
			return false;
		}
		m_shroud_bank_discard_key = 0;
		auto removed = database.QueryDatabase(
			fmt::format("DELETE FROM `character_shroud_bank` WHERE `id` = {} AND `character_id` = {}", key, CharacterID())
		);
		if (removed.Success() && removed.RowsAffected() == 1) {
			LogInfo("[{}] discarded lore duplicate [{}] ({}) from the Shroud Bank", GetCleanName(), item->Name, item->ID);
			Message(Chat::Yellow, "The stored %s is destroyed.", item->Name);
			// Action 4 (Remove) drops the row from the open window: {u32 action, u32, i32 key} (Hailstone
			// shroud_packets.cpp decode_alt_storage, AltStorageAction::Remove).
			Out out;
			out.u32(AltRemove);
			out.u32(0);
			out.i32(static_cast<int32>(key));
			QueuePacket(out.packet(OP_AltStorage).get());
		}
		return false;
	}
	m_shroud_bank_discard_key = 0;
	const bool  is_arrow = item->ItemType == EQ::item::ItemTypeArrow;
	const int16 slot_id  = m_inv.FindFreeSlot(inst->IsClassBag(), false, item->Size, is_arrow);
	if (slot_id == INVALID_INDEX || slot_id == EQ::invslot::slotCursor || m_inv.GetItem(slot_id)) {
		Message(Chat::Red, "You have no room for that.");
		return false;
	}

	if (!BeginStrict()) {
		return false;
	}
	auto removed = database.QueryDatabase(
		fmt::format("DELETE FROM `character_shroud_bank` WHERE `id` = {} AND `character_id` = {}", key, CharacterID())
	);
	bool ok = StrictOk(removed) && removed.RowsAffected() == 1;
	ok      = ok && database.SaveInventory(CharacterID(), inst.get(), slot_id) && !database.TransactionStrictFailed();
	if (!ok) {
		database.TransactionRollbackStrict();
		return false;
	}
	if (!database.TransactionCommitStrict().Success()) {
		return false;
	}

	m_inv.PutItem(slot_id, *inst);
	SendItemPacket(slot_id, m_inv.GetItem(slot_id), ItemPacketTrade);
	return true;
}

// OP_AltStorage (0x7b71) from the client, Hailstone decode/encode_alt_storage: u32 action, then Open {u32 entity},
// Withdraw {u32 reserved, u64 key}, Inspect {u32 reserved, u64 key, u32 preview, u32 reserved}; Close and Refresh
// carry nothing more.
void Client::Handle_OP_AltStorage(const EQApplicationPacket *app)
{
	if (!RuleB(Shrouds, ShroudBankEnabled) || app->size < sizeof(uint32)) {
		return;
	}
	const uint32 action = ReadU32(app, 0);
	switch (action) {
		case AltOpen: {
			if (app->size < 8) {
				return;
			}
			const uint32 entity_id = ReadU32(app, 4);
			Mob         *npc       = entity_list.GetMob(static_cast<uint16>(entity_id));
			// The bank window's Shroud Bank button names the banker; a shroudkeeper that offered the bank also may.
			const bool   allowed   = npc && npc->IsNPC() && entity_id <= 0xFFFF &&
				(npc->GetClass() == Class::Banker || entity_id == m_shroud_bank_npc);
			if (!allowed || IsShrouded() || !ShroudNpcInRange(static_cast<uint16>(entity_id))) {
				return;
			}
			m_shroud_bank_open = static_cast<uint16>(entity_id);
			SendShroudBankList();
			break;
		}
		case AltClose:
			m_shroud_bank_open = 0;
			break;
		case AltRefresh:
			if (m_shroud_bank_open && ShroudNpcInRange(m_shroud_bank_open)) {
				SendShroudBankList();
			}
			break;
		case AltWithdraw: {
			if (app->size < 16) {
				return;
			}
			const uint64 key = ReadU64(app, 8);
			const bool   ok  = m_shroud_bank_open && !IsShrouded() && ShroudNpcInRange(m_shroud_bank_open) &&
				ShroudTransitionAllowed(false) && WithdrawShroudBankItem(key);
			// The acknowledgement: the key, or all ones when refused (CAltStorageWnd_HandleMessage case 2).
			Out out;
			out.u32(AltWithdraw);
			out.u32(0);
			out.u64(ok ? key : kAltStorageRefused);
			QueuePacket(out.packet(OP_AltStorage).get());
			break;
		}
		case AltInspect: {
			if (app->size < 16 || !m_shroud_bank_open || !ShroudNpcInRange(m_shroud_bank_open)) {
				return;
			}
			std::unique_ptr<EQ::ItemInstance> inst(LoadShroudBankItem(ReadU64(app, 8)));
			if (inst) {
				SendItemPacket(0, inst.get(), ItemPacketViewLink);
			}
			break;
		}
		default:
			break;
	}
}

// ---------------------------------------------------------------------------------------------------------------
// Monster Missions

namespace {

struct MissionRole {
	uint32      template_id = 0;
	int32       min_players = 0;
	int32       max_players = 0;
	std::string name;
};

std::vector<MissionRole> LoadMissionRoles(uint32 task_id)
{
	std::vector<MissionRole> roles;
	auto results = database.QueryDatabase(
		fmt::format(
			"SELECT r.`template_id`, r.`min_players`, r.`max_players`, t.`name` FROM `shroud_task_templates` r "
			"JOIN `shroud_templates` t ON t.`id` = r.`template_id` AND t.`enabled` = 1 "
			"WHERE r.`task_id` = {} AND r.`template_id` <> 0 ORDER BY r.`sort_order`, r.`template_id`",
			task_id
		)
	);
	if (!results.Success()) {
		return roles;
	}
	for (auto row : results) {
		roles.push_back({
			Strings::ToUnsignedInt(row[0]), Strings::ToInt(row[1]), Strings::ToInt(row[2]),
			row[3] ? row[3] : ""
		});
	}
	return roles;
}

bool MissionLocked(int64 shared_task_id)
{
	auto results = database.QueryDatabase(
		fmt::format("SELECT `locked` FROM `shared_task_monster_locks` WHERE `shared_task_id` = {}", shared_task_id)
	);
	if (!results.Success() || results.RowCount() == 0) {
		return false;
	}
	auto row = results.begin();
	return Strings::ToBool(row[0]);
}

void RelayMission(const ServerSharedTaskMonsterRelay_Struct &relay)
{
	auto pack = std::make_unique<ServerPacket>(ServerOP_SharedTaskMonsterRelay, sizeof(ServerSharedTaskMonsterRelay_Struct));
	memcpy(pack->pBuffer, &relay, sizeof(relay));
	worldserver.SendPacket(pack.get());
}

} // namespace

// The client's active shared task, its task id and roles, when Monster Missions apply to it.
bool Client::GetMonsterMission(int64 &shared_task_id, uint32 &task_id)
{
	shared_task_id = 0;
	task_id        = 0;
	if (!RuleB(Shrouds, MonsterMissionsEnabled) || !GetTaskState() || !GetTaskState()->HasActiveSharedTask()) {
		return false;
	}
	shared_task_id = GetSharedTaskId();
	task_id        = static_cast<uint32>(GetTaskState()->GetActiveSharedTask().task_id);
	return shared_task_id > 0 && task_id > 0;
}

uint32 Client::GetMonsterMissionTemplate()
{
	int64  shared_task_id = 0;
	uint32 task_id        = 0;
	if (!GetMonsterMission(shared_task_id, task_id)) {
		return 0;
	}
	auto results = database.QueryDatabase(
		fmt::format(
			"SELECT `template_id` FROM `shared_task_monster_assignments` WHERE `shared_task_id` = {} AND `character_id` = {}",
			shared_task_id,
			CharacterID()
		)
	);
	if (!results.Success() || results.RowCount() == 0) {
		return 0;
	}
	auto row = results.begin();
	return Strings::ToUnsignedInt(row[0]);
}

// OP_MonsterMissionCatalog (0x3c54), decode_monster_mission_catalog (0x482ae0): u32, u32, u32 task id, u32, u8 lock
// existing assignments, u32 count, then {u32 template id, i32 minimum, i32 maximum, u32 reserved, u8 selectable,
// name} per role. The unnamed dwords are zero.
void Client::SendMonsterMissionCatalog()
{
	int64  shared_task_id = 0;
	uint32 task_id        = 0;
	if (!GetMonsterMission(shared_task_id, task_id)) {
		return;
	}
	const auto roles = LoadMissionRoles(task_id);
	if (roles.empty()) {
		return;
	}
	Out out;
	out.u32(0);
	out.u32(0);
	out.u32(task_id);
	out.u32(0);
	out.u8(MissionLocked(shared_task_id) ? 1 : 0);
	out.u32(static_cast<uint32>(roles.size()));
	for (const auto &role : roles) {
		out.u32(role.template_id);
		out.i32(role.min_players);
		out.i32(role.max_players);
		out.u32(0);
		out.u8(1); // selectable: qualification is not modelled, capacity is checked on selection
		out.cstr(role.name);
	}
	QueuePacket(out.packet(OP_MonsterMissionCatalog).get());
}

static std::optional<uint32> MissionRoleRequest(Client *c, const EQApplicationPacket *app, size_t size)
{
	if (app->size < size) {
		return std::nullopt;
	}
	int64  shared_task_id = 0;
	uint32 task_id        = 0;
	if (!c->GetMonsterMission(shared_task_id, task_id)) {
		return std::nullopt;
	}
	const uint32 template_id = ReadU32(app, 8);
	const auto   roles       = LoadMissionRoles(task_id);
	if (std::none_of(roles.begin(), roles.end(), [&](const MissionRole &r) { return r.template_id == template_id; })) {
		return std::nullopt;
	}
	return template_id;
}

// C->S: two zero dwords (encode_monster_mission_catalog_request).
void Client::Handle_OP_MonsterMissionCatalog(const EQApplicationPacket *app)
{
	if (app->size < 8) {
		return;
	}
	SendMonsterMissionCatalog();
}

// C->S: {u32, u32, u32 template id, u32} and 4096 zero bytes (0x76df53). The answer has the same four dwords
// followed by the caret text (0x4822d2 skips 16 bytes).
void Client::Handle_OP_MonsterMissionStats(const EQApplicationPacket *app)
{
	auto template_id = MissionRoleRequest(this, app, 16);
	if (!template_id) {
		return;
	}
	auto t = LoadTemplate(*template_id);
	if (!t) {
		return;
	}
	Out out;
	out.u32(0);
	out.u32(0);
	out.u32(*template_id);
	out.u32(0);
	out.cstr(StatsText(*t));
	QueuePacket(out.packet(OP_MonsterMissionStats).get());
}

// C->S and S->C: {u32, u32, u32 template id, u32 rank id}.
void Client::Handle_OP_MonsterMissionAbility(const EQApplicationPacket *app)
{
	auto template_id = MissionRoleRequest(this, app, 16);
	if (!template_id) {
		return;
	}
	const uint32 rank_id = ReadU32(app, 12);
	auto         t       = LoadTemplate(*template_id);
	if (!t || !TemplateHasAbility(*t, rank_id)) {
		return;
	}
	Out out;
	out.u32(0);
	out.u32(0);
	out.u32(*template_id);
	out.u32(rank_id);
	QueuePacket(out.packet(OP_MonsterMissionAbility).get());
}

// C->S: {u32, u32, u32 template id, u32 item id}. S->C: u32 item id, the item (0x48250c).
void Client::Handle_OP_MonsterMissionItem(const EQApplicationPacket *app)
{
	auto template_id = MissionRoleRequest(this, app, 16);
	if (!template_id) {
		return;
	}
	const uint32 item_id = ReadU32(app, 12);
	auto         t       = LoadTemplate(*template_id);
	if (!t || !TemplateHasItem(*t, item_id)) {
		return;
	}
	SendShroudItemReply(OP_MonsterMissionItem, 0, item_id);
}

// OP_MonsterMissionResult (0x5a67): {u32, u32, u32 template id, u32 result}.
void Client::SendMonsterMissionResult(uint32 template_id, uint32 result)
{
	Out out;
	out.u32(0);
	out.u32(0);
	out.u32(template_id);
	out.u32(result);
	QueuePacket(out.packet(OP_MonsterMissionResult).get());
}

// C->S: {u32, u32, u32 template id} (encode_monster_mission_select). The choice is checked and stored in one
// transaction (role capacity is shared by members in any zone), then world tells every member.
void Client::Handle_OP_MonsterMissionSelect(const EQApplicationPacket *app)
{
	if (app->size < 12) {
		return;
	}
	const uint32 requested = ReadU32(app, 8);
	int64        shared_task_id = 0;
	uint32       task_id        = 0;
	if (!GetMonsterMission(shared_task_id, task_id)) {
		SendMonsterMissionResult(requested, MissionNotAvailable);
		return;
	}
	const auto roles = LoadMissionRoles(task_id);
	const auto role  = std::find_if(roles.begin(), roles.end(), [&](const MissionRole &r) { return r.template_id == requested; });
	if (role == roles.end()) {
		SendMonsterMissionResult(requested, MissionNotAvailable);
		return;
	}
	if (m_shroud_type == ShroudTypeMission) {
		SendMonsterMissionResult(requested, MissionInsideMission);
		return;
	}
	if (IsShrouded()) {
		SendMonsterMissionResult(requested, MissionUnknownFailure);
		return;
	}
	// Each accepted choice is a locking transaction, a world relay and a packet to every member (shroud-9).
	const uint32 now = Timer::GetCurrentTime();
	if (m_monster_mission_select_ms != 0 && now - m_monster_mission_select_ms < kMissionSelectIntervalMs) {
		SendMonsterMissionResult(requested, MissionUnknownFailure);
		return;
	}
	m_monster_mission_select_ms = now;

	uint32 result = MissionSelected;
	if (!BeginStrict()) {
		SendMonsterMissionResult(requested, MissionUnknownFailure);
		return;
	}
	auto current = database.QueryDatabase(
		fmt::format(
			"SELECT `character_id`, `template_id` FROM `shared_task_monster_assignments` WHERE `shared_task_id` = {} FOR UPDATE",
			shared_task_id
		)
	);
	bool ok = StrictOk(current);
	uint32 mine = 0, taken = 0;
	if (ok) {
		for (auto row : current) {
			const uint32 character_id = Strings::ToUnsignedInt(row[0]);
			const uint32 template_id  = Strings::ToUnsignedInt(row[1]);
			if (character_id == CharacterID()) {
				mine = template_id;
			}
			else if (template_id == requested) {
				++taken;
			}
		}
		if (mine == requested) {
			result = MissionAlreadyChosen;
		}
		else if (mine != 0 && MissionLocked(shared_task_id)) {
			result = MissionSelectionLocked;
		}
		else if (role->max_players > 0 && taken >= static_cast<uint32>(role->max_players)) {
			result = MissionNotAvailable;
		}
		else {
			ok = StrictOk(database.QueryDatabase(
				fmt::format(
					"REPLACE INTO `shared_task_monster_assignments` (`shared_task_id`, `character_id`, `template_id`) VALUES ({}, {}, {})",
					shared_task_id, CharacterID(), requested
				)
			));
		}
	}
	if (!ok || result != MissionSelected) {
		database.TransactionRollbackStrict();
		SendMonsterMissionResult(requested, ok ? result : MissionUnknownFailure);
		return;
	}
	if (!database.TransactionCommitStrict().Success()) {
		SendMonsterMissionResult(requested, MissionUnknownFailure);
		return;
	}

	SendMonsterMissionResult(requested, MissionSelected);

	ServerSharedTaskMonsterRelay_Struct relay{};
	relay.shared_task_id = shared_task_id;
	relay.kind           = SharedTaskMonsterRelay::Assignment;
	relay.task_id        = task_id;
	relay.template_id    = requested;
	strn0cpy(relay.name, GetCleanName(), sizeof(relay.name));
	RelayMission(relay);
}

// Locks or unlocks role changes for the client's shared task (quest API). Members who have a role keep it.
bool Client::SetMonsterMissionLock(bool locked)
{
	int64  shared_task_id = 0;
	uint32 task_id        = 0;
	if (!GetMonsterMission(shared_task_id, task_id)) {
		return false;
	}
	auto results = database.QueryDatabase(
		fmt::format(
			"REPLACE INTO `shared_task_monster_locks` (`shared_task_id`, `locked`) VALUES ({}, {})",
			shared_task_id,
			locked ? 1 : 0
		)
	);
	if (!results.Success()) {
		return false;
	}
	ServerSharedTaskMonsterRelay_Struct relay{};
	relay.shared_task_id = shared_task_id;
	relay.kind           = SharedTaskMonsterRelay::Lock;
	relay.task_id        = task_id;
	relay.locked         = locked ? 1 : 0;
	RelayMission(relay);
	return true;
}

// Transforms the client into its chosen role (quest API, e.g. on entering the mission), through the same path as a
// Spirit Shroud with profile type 2.
bool Client::StartMonsterMission()
{
	int64  shared_task_id = 0;
	uint32 task_id        = 0;
	if (!GetMonsterMission(shared_task_id, task_id)) {
		return false;
	}
	const uint32 template_id = GetMonsterMissionTemplate();
	if (template_id == 0) {
		Message(Chat::Red, "You have not chosen a role for this mission.");
		return false;
	}
	return ApplyShroud(template_id, ShroudTypeMission, shared_task_id);
}

bool Client::EndMonsterMission()
{
	return m_shroud_type == ShroudTypeMission && RemoveShroud();
}

// A Monster Mission form lasts only as long as its shared task (shroud-4): once the task is completed, quit, failed,
// expired or gone (also found at zone-in, when the task state loads without it), the form is removed. Called from the
// client's tick; RemoveShroud waits while the character is dead, casting, trading or zoning, so it is retried.
void Client::CheckMonsterMissionEnded()
{
	if (m_shroud_type != ShroudTypeMission || m_shroud_busy) {
		return;
	}
	bool active = false;
	if (RuleB(Shrouds, MonsterMissionsEnabled) && RuleB(TaskSystem, EnableTaskSystem)) {
		if (!IsTaskStateLoaded()) {
			return; // not loaded (yet, or a database error): don't end the form on missing data
		}
		active = GetTaskState()->HasActiveSharedTask() && GetSharedTaskId() == m_shroud_shared_task_id;
	}
	if (active || !ShroudTransitionAllowed(false)) {
		return;
	}
	const int64 shared_task_id = m_shroud_shared_task_id;
	if (RemoveShroud()) {
		LogInfo("[{}] left Monster Mission form: shared task [{}] is no longer active", GetCleanName(), shared_task_id);
		Message(Chat::Yellow, "Your mission has ended and you return to your own form.");
	}
}

// A relayed role change or lock for one member (world -> zone, ServerOP_SharedTaskMonsterRelay).
void Client::HandleMonsterMissionRelay(const ServerSharedTaskMonsterRelay_Struct &relay)
{
	if (!RuleB(Shrouds, MonsterMissionsEnabled)) {
		return;
	}
	Out out;
	out.u32(0);
	out.u32(0);
	if (relay.kind == SharedTaskMonsterRelay::Assignment) {
		// OP_MonsterMissionAssignment (0x2e8d): {u32, u32, char[64] member name, u32 template id}.
		out.fixed(relay.name, 64);
		out.u32(relay.template_id);
		QueuePacket(out.packet(OP_MonsterMissionAssignment).get());
	}
	else if (relay.kind == SharedTaskMonsterRelay::Lock) {
		// OP_SharedTaskTemplateLock (0x28bc), decode_shared_task_template_lock: {u32, u32, u32 task id, u8 locked}.
		out.u32(relay.task_id);
		out.u8(relay.locked);
		QueuePacket(out.packet(OP_SharedTaskTemplateLock).get());
	}
}

// The member list's per-member role (SharedTaskMemberList "monster mission" field) for the client's shared task.
uint32 Client::MonsterMissionTemplateFor(uint32 character_id)
{
	int64  shared_task_id = 0;
	uint32 task_id        = 0;
	if (!GetMonsterMission(shared_task_id, task_id)) {
		return 0;
	}
	auto results = database.QueryDatabase(
		fmt::format(
			"SELECT `template_id` FROM `shared_task_monster_assignments` WHERE `shared_task_id` = {} AND `character_id` = {}",
			shared_task_id,
			character_id
		)
	);
	if (!results.Success() || results.RowCount() == 0) {
		return 0;
	}
	auto row = results.begin();
	return Strings::ToUnsignedInt(row[0]);
}
