// Player support repairs from HS Control. A write to data a zone keeps in memory goes through
// offline_character.h; every write needs a reason, one transaction and an audit row.
#pragma once

#include "hs-control/api/common.h"
#include "hs-control/api/offline_character.h"
#include "common/hs_audit.h"

namespace hs::control::api {

void RegisterRepairAchievements(http::Router& router, Services& services, const EQEmuConfig* config);
void RegisterRepairCharacter(http::Router& router, Services& services, const EQEmuConfig* config);
void RegisterRepairDelivery(http::Router& router, Services& services, const EQEmuConfig* config);
void RegisterRepairItems(http::Router& router, Services& services, const EQEmuConfig* config);
void RegisterRepairPetitions(http::Router& router, Services& services, const EQEmuConfig* config);
http::Response RepairParcel(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
http::Response RepairMail(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	const std::string& world_short_name);
http::Response RepairPetitionsList(WorkerContext& ctx, const json& input);
http::Response RepairPetitionsAnswer(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	const std::string& world_short_name = "");
http::Response RepairPetitionsClose(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
http::Response RepairCharacterGet(WorkerContext& ctx, uint32_t character);
http::Response RepairCharacterMove(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	uint32_t holder_dead_s = 15, bool online_in_world = false);
http::Response RepairCharacterRestore(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	uint32_t holder_dead_s = 15, bool online_in_world = false);
http::Response RepairKeysRead(WorkerContext& ctx, uint32_t character);
http::Response RepairKeys(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	uint32_t holder_dead_s, bool online_in_world);
http::Response RepairItemRemove(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	uint32_t holder_dead_s, bool online_in_world);
http::Response RepairItemAdd(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	uint32_t holder_dead_s, bool online_in_world);
http::Response RepairAchievementsRead(WorkerContext& ctx, uint32_t character);
http::Response RepairAchievementsGrant(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	uint32_t holder_dead_s, bool online_in_world);
http::Response RepairAchievementsReward(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	uint32_t holder_dead_s, bool online_in_world);
http::Response RepairAchievementsSelection(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	uint32_t holder_dead_s, bool online_in_world);

} // namespace hs::control::api
