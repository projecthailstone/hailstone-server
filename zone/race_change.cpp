// RoF2 race change window, server side.
//
// The Hailstone client implements the window in src/net/game_connection_names.cpp (160-300) and the
// packets in src/net/player_packets.cpp (83-104) and src/net/world_packets.cpp (268-272). The RoF2
// client's own result handler is Handle_RaceChangeResult @0x004ba750 (rof2decomp export/_globals.c).
//
// Grant model, as for name change and pet rename: a data bucket set by GrantRaceChange() (Lua and
// Perl), or rule Character:AlwaysAllowRaceChange. The choice table is built from the same content
// tables world uses for character creation (char_create_combinations, char_create_point_allocations),
// filtered for the player's class.

#include "zone/client.h"

#include "common/data_bucket.h"
#include "common/eq_constants.h"
#include "common/races.h"
#include "common/repositories/char_create_combinations_repository.h"
#include "common/repositories/char_create_point_allocations_repository.h"
#include "common/rulesys.h"
#include "common/zone_store.h"
#include "zone/zonedb.h"

#include <fmt/format.h>

#include <algorithm>
#include <cstring>
#include <set>
#include <vector>

namespace {

constexpr const char *kRaceChangeBucket = "race_change_allowed";

std::vector<CharCreateCombinationsRepository::CharCreateCombinations> LoadRaceChangeCombos(uint32 class_id)
{
	return CharCreateCombinationsRepository::GetWhere(
		content_db,
		fmt::format("`class` = {} ORDER BY race, deity, start_zone", class_id)
	);
}

void PutU32(unsigned char *&p, uint32 v)
{
	std::memcpy(p, &v, sizeof(v));
	p += sizeof(v);
}

} // namespace

bool Client::IsRaceChangeAllowed()
{
	if (RuleB(Character, AlwaysAllowRaceChange)) {
		return true;
	}

	auto k = GetScopedBucketKeys();
	k.key = kRaceChangeBucket;

	return !DataBucket::GetData(&database, k).value.empty();
}

bool Client::ClearRaceChange()
{
	if (!IsRaceChangeAllowed()) {
		return false;
	}

	auto k = GetScopedBucketKeys();
	k.key = kRaceChangeBucket;
	DataBucket::DeleteData(&database, k);

	return true;
}

// Hailstone client src/net/game_connection_names.cpp:252-258: 0x2105 (no fields) opens the window and
// re-enables the reminder; 0x19e9 (no fields) opens it only if the player has not turned reminders off.
void Client::InvokeRaceChangeWindow(bool immediate)
{
	if (!IsRaceChangeAllowed()) {
		return;
	}

	auto outapp = std::make_unique<EQApplicationPacket>(immediate ? OP_RaceChangeOpen : OP_RaceChangeReminder, 0);
	QueuePacket(outapp.get());
}

void Client::GrantRaceChange()
{
	auto k = GetScopedBucketKeys();
	k.key = kRaceChangeBucket;
	k.value = "allowed";
	DataBucket::SetData(&database, k);

	InvokeRaceChangeWindow(true);
}

// OP_RaceChangeOptions (0x4f2b). Hailstone client src/net/world_packets.cpp:228-272 (decoded with
// decode_char_create_data): u8 0, u32 allocation count, {u32 index, u32 base[7], u32 points[7]}...,
// u32 combination count, {u32 expansions, race, class, deity, allocation, start zone}...; stat order
// STR, DEX, AGI, STA, INT, WIS, CHA. No trailing bytes. The window lists the rows whose class is the
// player's and whose expansions the profile owns (game_connection_names.cpp:204-210).
void Client::SendRaceChangeOptions()
{
	const auto combos = LoadRaceChangeCombos(GetClass());

	std::set<uint32> wanted;
	for (const auto &c : combos) {
		wanted.insert(c.allocation_id);
	}

	std::vector<CharCreatePointAllocationsRepository::CharCreatePointAllocations> allocations;
	if (!wanted.empty()) {
		std::string ids;
		for (auto id : wanted) {
			ids += fmt::format("{}{}", ids.empty() ? "" : ",", id);
		}
		allocations = CharCreatePointAllocationsRepository::GetWhere(
			content_db,
			fmt::format("`id` IN ({}) ORDER BY id", ids)
		);
	}

	const uint32 size = sizeof(uint8) + sizeof(uint32) + allocations.size() * 15 * sizeof(uint32) +
		sizeof(uint32) + combos.size() * 6 * sizeof(uint32);

	auto outapp = std::make_unique<EQApplicationPacket>(OP_RaceChangeOptions, size);
	unsigned char *p = outapp->pBuffer;
	*p++ = 0;

	PutU32(p, static_cast<uint32>(allocations.size()));
	for (const auto &a : allocations) {
		PutU32(p, a.id);
		for (auto v : {a.base_str, a.base_dex, a.base_agi, a.base_sta, a.base_int, a.base_wis, a.base_cha}) {
			PutU32(p, v);
		}
		for (auto v : {a.alloc_str, a.alloc_dex, a.alloc_agi, a.alloc_sta, a.alloc_int, a.alloc_wis, a.alloc_cha}) {
			PutU32(p, v);
		}
	}

	PutU32(p, static_cast<uint32>(combos.size()));
	for (const auto &c : combos) {
		for (auto v : {c.expansions_req, c.race, c.class_, c.deity, c.allocation_id, c.start_zone}) {
			PutU32(p, v);
		}
	}

	QueuePacket(outapp.get());
}

// OP_RaceChangeConfirm (0x6995), server to client, 16 bytes. RoF2 Handle_RaceChangeResult @0x004ba750:
// u32 race (-1 = refused, string 6409), deity, starting city, drakkin heritage; on success it also sets
// its bind zone to 202. Hailstone client src/net/player_packets.cpp:83-95 reads race and deity.
void Client::SendRaceChangeResult(bool success)
{
	auto outapp = std::make_unique<EQApplicationPacket>(OP_RaceChangeConfirm, 4 * sizeof(uint32));
	unsigned char *p = outapp->pBuffer;
	if (!success) {
		PutU32(p, 0xFFFFFFFFu);
	} else {
		PutU32(p, m_pp.race);
		PutU32(p, m_pp.deity);
		PutU32(p, m_pp.binds[4].zone_id);
		PutU32(p, m_pp.drakkin_heritage);
	}
	QueuePacket(outapp.get());
}

// OP_RaceChangeQuery (0x754e), empty. Hailstone client src/net/game_connection_names.cpp:166-169
// sends it when the window opens.
void Client::Handle_OP_RaceChangeQuery(const EQApplicationPacket *app)
{
	if (!IsRaceChangeAllowed()) {
		LogInfo("[{}] asked for race change options without a grant", GetCleanName());
		return;
	}

	SendRaceChangeOptions();
}

// OP_RaceChangeConfirm (0x6995), client to server, 16 bytes: u32 race, deity, start zone, 0.
// Hailstone client src/net/player_packets.cpp:97-104 (encode_race_change), sent from
// game_connection_names.cpp:247-249 after the player confirms a choice.
void Client::Handle_OP_RaceChangeConfirm(const EQApplicationPacket *app)
{
	if (app->size != 4 * sizeof(uint32)) {
		LogError("Wrong size on OP_RaceChangeConfirm: got [{}], expected [{}]", app->size, 4 * sizeof(uint32));
		SendRaceChangeResult(false);
		return;
	}

	uint32 race_id, deity_id, start_zone;
	std::memcpy(&race_id, app->pBuffer, sizeof(uint32));
	std::memcpy(&deity_id, app->pBuffer + 4, sizeof(uint32));
	std::memcpy(&start_zone, app->pBuffer + 8, sizeof(uint32));

	if (!IsRaceChangeAllowed()) {
		LogInfo("[{}] tried to change race without a grant", GetCleanName());
		SendRaceChangeResult(false);
		return;
	}

	// The client refuses itself while an illusion (SPA 58) is on (game_connection_names.cpp:177-180);
	// the server checks it too, and any other race override.
	if (spellbonuses.Illusion || GetRace() != GetBaseRace()) {
		SendRaceChangeResult(false);
		return;
	}

	const auto combos = LoadRaceChangeCombos(GetClass());
	const auto match  = std::find_if(
		combos.begin(), combos.end(), [&](const auto &c) {
			return c.race == race_id && c.deity == deity_id && c.start_zone == start_zone &&
				(c.expansions_req & m_pp.expansions) == c.expansions_req;
		}
	);
	if (match == combos.end() || race_id == 0 || race_id > UINT16_MAX) {
		LogInfo(
			"[{}] race change refused: race [{}] class [{}] deity [{}] start zone [{}] is not a valid combination",
			GetCleanName(), race_id, GetClass(), deity_id, start_zone
		);
		SendRaceChangeResult(false);
		return;
	}

	const uint32 old_race = GetBaseRace();

	SetBaseRace(race_id);
	base_race = static_cast<uint16>(race_id);
	SetDeity(deity_id);
	if (start_zone && GetZone(start_zone)) {
		SetStartZone(start_zone);
	}

	if (RuleB(Character, RaceChangeBindsToPoK)) {
		if (auto pok = GetZone(Zones::POKNOWLEDGE)) {
			SetBindPoint2(0, Zones::POKNOWLEDGE, 0, glm::vec4(pok->safe_x, pok->safe_y, pok->safe_z, pok->safe_heading));
		}
	}

	ClearRaceChange();
	CalcBonuses();
	Save(1);

	SendRaceChangeResult(true);

	// Everyone in the zone sees the new model. The RoF2 client already redraws itself from the result
	// (Handle_RaceChangeResult calls the player's SetRace), so this is for the others.
	AppearanceStruct a{};
	a.race_id   = static_cast<uint16>(race_id);
	a.gender_id = GetBaseGender();
	a.size      = GetRaceGenderDefaultHeight(race_id, GetBaseGender());
	SendIllusionPacket(a);

	LogInfo(
		"[{}] changed race from [{}] to [{}] (deity [{}], start zone [{}])",
		GetCleanName(), old_race, race_id, deity_id, start_zone
	);
}
