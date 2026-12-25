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
#include "zone/live_positions.h"

#include "common/hs_live_positions.h"
#include "common/hs_live_ops.h"
#include "common/item_data.h"
#include "common/loot.h"
#include "common/json/json.hpp"
#include "common/rulesys.h"
#include "common/content_registry.h"
#include "zone/corpse.h"
#include "zone/entity.h"
#include "zone/hs_units.h"
#include "zone/mob.h"
#include "zone/npc.h"
#include "zone/map.h"
#include "zone/zone_globals.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <openssl/sha.h>
#include <cstddef>
#include <utility>
#include <vector>

namespace hs::live_positions {
namespace {

using json = nlohmann::json;

constexpr size_t kMaxActors = 6000;
constexpr size_t kMaxJsonBytes = 900 * 1024;
constexpr size_t kMaxInspectItems = 256;
constexpr size_t kMaxInspectBytes = 64 * 1024;
thread_local hs::live_positions::SnapshotCursor g_snapshot_cursor;

bool FiniteActor(const Mob &mob)
{
	return std::isfinite(mob.GetX()) && std::isfinite(mob.GetY()) && std::isfinite(mob.GetZ()) &&
	       std::isfinite(mob.GetHeading()) && std::isfinite(mob.GetSize()) && std::isfinite(mob.GetZOffset());
}

json ActorRow(const Mob &mob, int kind, uint32_t npc_type_id, uint32_t spawn_id, uint32_t token,
		      bool include_combat, bool combat, bool include_health)
{
	json row = json::array({mob.GetID(), kind, mob.GetX(), mob.GetY(), mob.GetZ(), mob.GetHeading(),
	                        hs::live_positions::SafeText(mob.GetName()),
	                        npc_type_id, spawn_id, mob.GetRace(), mob.GetGender(), mob.GetTexture(), mob.GetSize(),
	                        mob.GetZOffset(), mob.GetLevel(), token, 0});
	if (include_combat) row.push_back(combat ? 1 : 0);
	if (include_health) {
		if (kind == 1 || kind == 2) {
			constexpr int64_t kMaxSafeInteger = 9007199254740991LL;
			const auto maximum = std::clamp<int64_t>(mob.GetMaxHP(), 0, kMaxSafeInteger);
			const auto current = std::clamp<int64_t>(mob.GetHP(), 0, maximum);
			row.push_back(json{{"current", current}, {"maximum", maximum}});
		}
		else row.push_back(nullptr);
	}
	return row;
}

std::string Status(const char *status)
{
	return json{{"status", status}}.dump();
}

bool ValidLiveAugments(uint32_t item_id, uint16_t charges, const std::array<uint32_t, 6> &augments)
{
	auto *instance = database.CreateItem(item_id, charges);
	if (!instance) return false;
	const auto *base = instance->GetItem();
	bool valid = true;
	for (uint8_t slot = 0; slot < augments.size(); ++slot) {
		if (augments[slot] == 0) continue;
		if (hs::content::Now().ItemRetired(augments[slot])) return false;
		const auto *augment = database.GetItem(augments[slot]);
		bool restricted = true;
		if (base && augment) {
			const auto type = base->ItemType;
			switch (augment->AugRestrict) {
				case EQ::item::AugRestrictionAny: restricted = false; break;
				case EQ::item::AugRestrictionArmor: restricted = type != EQ::item::ItemTypeArmor; break;
				case EQ::item::AugRestrictionWeapons:
					restricted = !(type == EQ::item::ItemType1HSlash || type == EQ::item::ItemType1HBlunt ||
					               type == EQ::item::ItemType1HPiercing || type == EQ::item::ItemTypeMartial ||
					               type == EQ::item::ItemType2HSlash || type == EQ::item::ItemType2HBlunt ||
					               type == EQ::item::ItemType2HPiercing || type == EQ::item::ItemTypeBow);
					break;
				case EQ::item::AugRestriction1HWeapons:
					restricted = !(type == EQ::item::ItemType1HSlash || type == EQ::item::ItemType1HBlunt ||
					               type == EQ::item::ItemType1HPiercing || type == EQ::item::ItemTypeMartial); break;
				case EQ::item::AugRestriction2HWeapons:
					restricted = !(type == EQ::item::ItemType2HSlash || type == EQ::item::ItemType2HBlunt ||
					               type == EQ::item::ItemType2HPiercing || type == EQ::item::ItemTypeBow); break;
				case EQ::item::AugRestriction1HSlash: restricted = type != EQ::item::ItemType1HSlash; break;
				case EQ::item::AugRestriction1HBlunt: restricted = type != EQ::item::ItemType1HBlunt; break;
				case EQ::item::AugRestrictionPiercing: restricted = type != EQ::item::ItemType1HPiercing; break;
				case EQ::item::AugRestrictionHandToHand: restricted = type != EQ::item::ItemTypeMartial; break;
				case EQ::item::AugRestriction2HSlash: restricted = type != EQ::item::ItemType2HSlash; break;
				case EQ::item::AugRestriction2HBlunt: restricted = type != EQ::item::ItemType2HBlunt; break;
				case EQ::item::AugRestriction2HPierce: restricted = type != EQ::item::ItemType2HPiercing; break;
				case EQ::item::AugRestrictionBows: restricted = type != EQ::item::ItemTypeBow; break;
				case EQ::item::AugRestrictionShields: restricted = type != EQ::item::ItemTypeShield; break;
				case EQ::item::AugRestriction1HSlash1HBluntOrHandToHand:
					restricted = !(type == EQ::item::ItemType1HSlash || type == EQ::item::ItemType1HBlunt || type == EQ::item::ItemTypeMartial); break;
				case EQ::item::AugRestriction1HBluntOrHandToHand:
					restricted = !(type == EQ::item::ItemType1HBlunt || type == EQ::item::ItemTypeMartial); break;
				default: restricted = true; break;
			}
		}
		if (!augment || augment->AugType == 0 || restricted || !instance->IsAugmentSlotAvailable(augment->AugType, slot)) {
			valid = false;
			break;
		}
	}
	safe_delete(instance);
	return valid;
}

bool CanAddLiveLootSnapshotItem(const LootItems &loot)
{
	if (loot.size() >= kMaxInspectItems) return false;
	constexpr size_t kRevisionHeaderBytes = 7 + 7 * sizeof(uint64_t);
	constexpr size_t kRevisionItemFixedBytes = 20 * sizeof(uint64_t);
	size_t bytes = kRevisionHeaderBytes;
	for (const auto *item : loot) {
		if (!item || item->custom_data.size() > kMaxInspectBytes - bytes ||
		    kRevisionItemFixedBytes > kMaxInspectBytes - bytes - item->custom_data.size()) return false;
		bytes += kRevisionItemFixedBytes + item->custom_data.size();
	}
	return bytes <= kMaxInspectBytes - kRevisionItemFixedBytes;
}

} // namespace

std::string Capture(bool include_combat, bool include_health, std::optional<uint32_t> since)
{
	if (!zone) {
		return Status("unavailable");
	}
	if (!RuleB(Zone, EnableHailstoneLivePositions)) {
		g_snapshot_cursor.Reset();
		return Status("disabled");
	}

	json rows = json::array();
	for (const auto &[id, mob] : entity_list.GetMobList()) {
		if (!mob || id == 0 || mob->GetID() == 0) {
			continue;
		}
		int kind = -1;
		if (mob->IsClient()) {
			kind = 0;
		}
		else if (mob->IsNPC()) {
			kind = mob->IsPet() ? 2 : 1;
		}
		if (kind < 0) {
			continue;
		}
		if (!FiniteActor(*mob)) {
			return Status("invalid_position");
		}

		uint32_t spawn_id = 0;
		if (kind == 1 || kind == 2) {
			const NPC *npc = mob->CastToNPC();
			if (npc) {
				spawn_id = npc->GetSpawnPointID();
			}
		}
		const uint32_t token = kind == 1 || kind == 2 ? mob->GetLiveActorToken() : 0;
		rows.push_back(ActorRow(*mob, kind, (kind == 1 || kind == 2) ? mob->GetNPCTypeID() : 0,
		                        spawn_id, token, include_combat, mob->IsEngaged(), include_health));
		if (rows.size() > kMaxActors) {
			return Status("too_large");
		}
	}

	for (const auto &[id, corpse] : entity_list.GetCorpseList()) {
		if (!corpse || id == 0 || corpse->GetID() == 0) {
			continue;
		}
		if (!FiniteActor(*corpse)) {
			return Status("invalid_position");
		}
		const bool player_corpse = corpse->IsPlayerCorpse();
		const uint32_t token = player_corpse ? 0 : corpse->GetLiveActorToken();
		rows.push_back(ActorRow(*corpse, player_corpse ? 4 : 3,
		                        player_corpse ? 0 : corpse->GetNPCTypeID(),
		                        0, token, include_combat, false, include_health));
		if (rows.size() > kMaxActors) {
			return Status("too_large");
		}
	}

	json response;
	if (!since) {
		// Preserve the pre-cursor contract for older HS Control versions and REST callers.
		response = json{{"status", "ok"}, {"rows", std::move(rows)}};
	}
	else {
		hs::live_positions::SnapshotCursor::Rows keyed;
		for (auto& row : rows) {
			if (!row.is_array() || row.empty() || !row[0].is_number_unsigned()) return Status("invalid_actor");
			const auto id = row[0].get<uint64_t>();
			if (id == 0 || id > UINT32_MAX || !keyed.emplace(static_cast<uint32_t>(id), std::move(row)).second) {
				return Status("invalid_actor");
			}
		}
		response = g_snapshot_cursor.Update(*since, include_combat, include_health, std::move(keyed), kMaxJsonBytes);
		if (response.value("status", std::string()) == "too_large") {
			return Status("too_large");
		}
	}
	const std::string output = hs::live_positions::Serialize(response);
	return output.size() <= kMaxJsonBytes ? output : Status("too_large");
}

std::string CaptureMapGeometry(uint32_t first_triangle, uint32_t triangle_count)
{
	if (!zone) return Status("unavailable");
	if (!RuleB(Zone, EnableHailstoneLivePositions)) return Status("disabled");
	if (!zone->zonemap || triangle_count == 0 || triangle_count > 3000) return Status("unavailable");
	std::vector<float> vertices;
	uint32_t total = 0;
	if (!zone->zonemap->CopyCollisionTriangles(first_triangle, triangle_count, vertices, total)) return Status("invalid_range");
	json rows = json::array();
	rows.get_ref<json::array_t&>().reserve(vertices.size());
	for (const float value : vertices) {
		if (!std::isfinite(value)) return Status("invalid_geometry");
		rows.push_back(value);
	}
	return json{{"status", "ok"}, {"offset", first_triangle}, {"total", total}, {"vertices", std::move(rows)}}.dump();
}

std::string PickMapPoint(const glm::vec3 &from, const glm::vec3 &to)
{
	if (!zone) return Status("unavailable");
	if (!RuleB(Zone, EnableHailstoneLivePositions)) return Status("disabled");
	if (!zone->zonemap) return Status("unavailable");
	const auto bounded = [](const glm::vec3 &point) {
		return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z) &&
	       std::abs(point.x) <= 2000000.0f && std::abs(point.y) <= 2000000.0f && std::abs(point.z) <= 2000000.0f;
	};
	const auto delta = to - from;
	if (!bounded(from) || !bounded(to) || delta.x * delta.x + delta.y * delta.y + delta.z * delta.z < 0.0001f)
		return Status("invalid_ray");
	glm::vec3 hit;
	if (!zone->zonemap->RaycastCollision(from, to, hit)) return Status("no_hit");
	return json{{"status", "ok"}, {"position", json::array({hit.x, hit.y, hit.z})}}.dump();
}

std::string Inspect(uint32_t id, uint8_t kind, uint32_t token, const std::string &name)
{
	if (!zone || !RuleB(Zone, EnableHailstoneLivePositions)) return Status("disabled");
	if (id == 0 || token == 0 || !hs::live::ValidLiveActorName(name) ||
	    (kind != 1 && kind != 2 && kind != 3)) return Status("invalid_selection");
	const LootItems *loot = nullptr;
	uint32_t copper = 0, silver = 0, gold = 0, platinum = 0;
	uint64_t loot_generation = 0;
	if (kind == 1 || kind == 2) {
		Mob *mob = entity_list.GetMob(id);
		if (!mob || !mob->IsNPC() || mob->IsPet() != (kind == 2) || mob->GetLiveActorToken() != token ||
		    !hs::live_positions::SameWireText(mob->GetName(), name)) return Status("stale");
		NPC *npc = mob->CastToNPC();
		if (!npc) return Status("stale");
		loot = &npc->GetLootItems();
		copper = npc->GetCopper();
		silver = npc->GetSilver();
		gold = npc->GetGold();
		platinum = npc->GetPlatinum();
		loot_generation = npc->GetLiveLootGeneration();
	}
	else {
		const auto found = entity_list.GetCorpseList().find(id);
		if (found == entity_list.GetCorpseList().end() || !found->second || found->second->IsPlayerCorpse() ||
		    found->second->IsStale() || found->second->IsDepopping() ||
		    found->second->GetLiveActorToken() != token ||
		    !hs::live_positions::SameWireText(found->second->GetName(), name)) return Status("stale");
		Corpse *corpse = found->second;
		loot = &corpse->GetLootItems();
		copper = corpse->GetCopper();
		silver = corpse->GetSilver();
		gold = corpse->GetGold();
		platinum = corpse->GetPlatinum();
		loot_generation = corpse->GetLiveLootGeneration();
	}
	if (!loot || loot->size() > kMaxInspectItems) return Status("too_large");
	json items = json::array();
	std::string revision_data;
	const auto add_bytes = [&revision_data](const void *data, size_t size) {
		revision_data.append(static_cast<const char *>(data), size);
	};
	const auto add_u64 = [&add_bytes](uint64_t value) {
		std::array<unsigned char, 8> bytes{};
		for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<unsigned char>(value >> (i * 8));
		add_bytes(bytes.data(), bytes.size());
	};
	add_bytes("HSLOOT1", 7); // versioned, domain-separated canonical encoding
	add_u64(kind);
	add_u64(loot_generation);
	add_u64(platinum); add_u64(gold); add_u64(silver); add_u64(copper);
	add_u64(loot->size());
	uint32_t index = 0;
	for (const LootItem *entry : *loot) {
		if (!entry || entry->item_id == 0) return Status("invalid_loot");
		constexpr size_t kRevisionItemFixedBytes = 20 * sizeof(uint64_t);
		if (entry->custom_data.size() > kMaxInspectBytes - kRevisionItemFixedBytes ||
		    revision_data.size() > kMaxInspectBytes - kRevisionItemFixedBytes - entry->custom_data.size()) {
			return Status("too_large");
		}
		const EQ::ItemData *item = database.GetItem(entry->item_id);
		if (!item) return Status("invalid_loot");
		const auto name_len = strnlen(item->Name, sizeof(item->Name));
		items.push_back({{"index", index++}, {"item_id", entry->item_id},
		                 {"name", std::string(item->Name, name_len)}, {"icon", item->Icon},
		                 {"charges", entry->charges}});
		add_u64(entry->item_id); add_u64(static_cast<uint16_t>(entry->charges));
		add_u64(static_cast<uint16_t>(entry->equip_slot)); add_u64(entry->lootslot);
		add_u64(entry->aug_1); add_u64(entry->aug_2); add_u64(entry->aug_3);
		add_u64(entry->aug_4); add_u64(entry->aug_5); add_u64(entry->aug_6);
		add_u64(entry->attuned ? 1 : 0);
		add_u64(entry->custom_data.size()); add_bytes(entry->custom_data.data(), entry->custom_data.size());
		add_u64(entry->ornamenticon); add_u64(entry->ornamentidfile); add_u64(entry->ornament_hero_model);
		add_u64(entry->trivial_min_level); add_u64(entry->trivial_max_level);
		add_u64(entry->npc_min_level); add_u64(entry->npc_max_level); add_u64(entry->lootdrop_id);
	}
	std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
	if (!SHA256(reinterpret_cast<const unsigned char *>(revision_data.data()), revision_data.size(), digest.data())) {
		return Status("revision_failed");
	}
	char revision_text[SHA256_DIGEST_LENGTH * 2 + 1]{};
	for (size_t i = 0; i < digest.size(); ++i) {
		std::snprintf(revision_text + i * 2, sizeof(revision_text) - i * 2, "%02x", digest[i]);
	}
	json result{{"status", "ok"}, {"kind", kind},
	            {"editable", RuleB(Zone, EnableHailstoneLiveActions) && (kind == 1 || kind == 3)},
	            {"revision", revision_text},
	            {"coin", {{"platinum", platinum}, {"gold", gold}, {"silver", silver}, {"copper", copper}}},
	            {"items", std::move(items)}};
	const std::string output = result.dump(-1, ' ', false, json::error_handler_t::replace);
	return output.size() <= kMaxInspectBytes ? output : Status("too_large");
}

std::string Act(uint32_t id, uint8_t kind, uint32_t token, const std::string &name, const std::string &action, const glm::vec3 &position)
{
	if (!zone || !RuleB(Zone, EnableHailstoneLivePositions) || !RuleB(Zone, EnableHailstoneLiveActions)) {
		return Status("disabled");
	}
	if (!hs::live::ValidLiveNpcAction(id, kind, token, name, action)) {
		return Status("invalid_selection");
	}
	Mob *mob = nullptr;
	Corpse *npc_corpse = nullptr;
	if (kind == 1) {
		mob = entity_list.GetMob(id);
		if (!mob || !mob->IsNPC() || mob->IsPet() || mob->GetLiveActorToken() != token ||
		    !hs::live_positions::SameWireText(mob->GetName(), name)) return Status("stale");
	} else if (kind == 2) {
		mob = entity_list.GetMob(id);
		if (!mob || !mob->IsNPC() || !mob->IsPet() || mob->GetLiveActorToken() != token ||
		    !hs::live_positions::SameWireText(mob->GetName(), name)) return Status("stale");
	} else if (kind == 3) {
		const auto found = entity_list.GetCorpseList().find(id);
		if (found == entity_list.GetCorpseList().end() || !found->second) return Status("stale");
		if (!found->second->IsNPCCorpse()) return Status("refused");
		if (found->second->IsStale() || found->second->IsDepopping() || found->second->GetLiveActorToken() != token ||
		    !hs::live_positions::SameWireText(found->second->GetName(), name)) return Status("stale");
		npc_corpse = found->second;
		mob = npc_corpse;
		if (npc_corpse->IsBeingLooted()) return Status("refused");
		if (action == "remove") {
			npc_corpse->DepopNPCCorpse();
			return Status("ok");
		}
	} else {
		return Status("invalid_selection");
	}
	if (kind == 1 || kind == 2) {
		auto *npc = mob->CastToNPC();
		if (npc->GetHP() <= 0 || npc->GetDepop() || npc->IsQueuedForCorpse()) return Status("stale");
	}
	if (action == "move") {
		if ((kind == 1 && (mob->IsEngaged() || mob->IsRunning())) || !zone->zonemap) return Status("refused");
		if (!hs::live::FinitePositionComponent(position.x) || !hs::live::FinitePositionComponent(position.y) ||
		    !hs::live::FinitePositionComponent(position.z)) return Status("invalid_position");
		glm::vec3 requested = position;
		glm::vec3 probe = requested;
		probe.z += 1.0f;
		glm::vec3 ground;
		const float ground_z = zone->zonemap->FindGround(probe, &ground);
		if (!std::isfinite(ground_z) || ground_z == BEST_Z_INVALID || !std::isfinite(ground.z) ||
		    std::abs(ground.z - ground_z) > 0.001f || std::abs(ground.z - requested.z) > 20.0f ||
		    !std::isfinite(ground.x) || !std::isfinite(ground.y) || !std::isfinite(ground.z) ||
		    !hs::live::FinitePositionComponent(ground.x) || !hs::live::FinitePositionComponent(ground.y) ||
		    !hs::live::FinitePositionComponent(ground.z)) return Status("unsafe_position");
		const float placed_z = ground.z + mob->GetZOffset();
		if (!std::isfinite(placed_z) || !hs::live::FinitePositionComponent(placed_z)) return Status("unsafe_position");
		mob->GMMove(ground.x, ground.y, placed_z, mob->GetHeading(), false);
		return json{{"status", "ok"}, {"position", {ground.x, ground.y, placed_z}}}.dump();
	}
	if (action == "heal") {
		mob->RestoreHealth();
	}
	else if (action == "kill") {
		auto *npc = mob->CastToNPC();
		// runs between ticks, outside any unit: the death's writes (respawn, rewards) need their own
		HS_ACTION_UNIT(unit, "live.action", 0);
		if (!npc->Death(npc, 0, SPELL_UNKNOWN, EQ::skills::SkillHandtoHand)) return Status("refused");
	}
	else if (action == "depop") {
		mob->CastToNPC()->Depop(true);
	}
	else {
		return Status("invalid_action");
	}
	return Status("ok");
}

std::string EditLoot(uint32_t id, uint8_t kind, uint32_t token, const std::string &name, const std::string &edit_json)
{
	if (!zone || !RuleB(Zone, EnableHailstoneLivePositions) || !RuleB(Zone, EnableHailstoneLiveActions)) {
		return Status("disabled");
	}
	if (kind != 1 && kind != 3) return Status("invalid_selection");
	if (id == 0 || token == 0 || !hs::live::ValidLiveActorName(name)) return Status("invalid_selection");
	const auto request = json::parse(edit_json, nullptr, false);
	if (!request.is_object() || !request.contains("op") || !request["op"].is_string() ||
	    !request.contains("revision") || !request["revision"].is_string()) return Status("invalid_operation");
	const auto operation = request["op"].get<std::string>();
	const auto revision = request["revision"].get<std::string>();
	if (revision.size() != 64 || !std::all_of(revision.begin(), revision.end(), [](unsigned char c) {
		return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
	})) return Status("invalid_operation");
	const auto current = json::parse(Inspect(id, kind, token, name), nullptr, false);
	if (!current.is_object() || !current.contains("status") || !current["status"].is_string()) return Status("stale");
	const auto current_status = current["status"].get<std::string>();
	if (current_status != "ok") {
		if (current_status == "too_large" || current_status == "disabled" || current_status == "invalid_loot" ||
		    current_status == "invalid_selection") return Status(current_status.c_str());
		return Status("stale");
	}
	if (!current.contains("revision") || current["revision"] != revision) return Status("stale");

	const auto read_u32 = [&request](const char *key, uint32_t &out, uint32_t maximum) {
		const auto it = request.find(key);
		if (it == request.end() || !it->is_number_integer()) return false;
		if (it->is_number_unsigned()) {
			const auto value = it->get<uint64_t>();
			if (value > maximum) return false;
			out = static_cast<uint32_t>(value);
			return true;
		}
		const auto value = it->get<int64_t>();
		if (value < 0 || static_cast<uint64_t>(value) > maximum) return false;
		out = static_cast<uint32_t>(value);
		return true;
	};
	const auto read_augments = [&request](std::array<uint32_t, 6> &out) {
		if (!request.contains("augments")) return true;
		const auto &value = request["augments"];
		if (!value.is_array() || value.size() > out.size()) return false;
		for (size_t i = 0; i < value.size(); ++i) {
			if (!value[i].is_number_integer()) return false;
			if (value[i].is_number_unsigned()) {
				const auto n = value[i].get<uint64_t>();
				if (n > UINT32_MAX) return false;
				out[i] = static_cast<uint32_t>(n);
			}
			else {
				const auto n = value[i].get<int64_t>();
				if (n < 0 || static_cast<uint64_t>(n) > UINT32_MAX) return false;
				out[i] = static_cast<uint32_t>(n);
			}
		}
		return true;
	};
	uint32_t index = 0, item_id = 0, expected_item_id = 0, charges = 0;
	const bool has_charges = request.contains("charges");
	std::array<uint32_t, 6> augments{};
	const bool has_index = request.contains("index");
	const bool has_expected = request.contains("expected_item_id");
	const bool has_item = request.contains("item_id");
	if (has_index && !read_u32("index", index, UINT16_MAX)) return Status("invalid_operation");
	if (has_expected && !read_u32("expected_item_id", expected_item_id, UINT32_MAX)) return Status("invalid_operation");
	if (has_item && !read_u32("item_id", item_id, UINT32_MAX)) return Status("invalid_operation");
	if (request.contains("charges") && !read_u32("charges", charges, 32766)) return Status("invalid_operation");
	bool equip = request.contains("equip") && request["equip"].is_boolean() ? request["equip"].get<bool>() : false;
	if (request.contains("equip") && !request["equip"].is_boolean()) return Status("invalid_operation");
	if (!read_augments(augments)) return Status("invalid_operation");
	const bool has_augments = request.contains("augments");
	const auto only_fields = [&request](std::initializer_list<std::string_view> allowed) {
		for (auto it = request.begin(); it != request.end(); ++it) {
			if (std::find(allowed.begin(), allowed.end(), it.key()) == allowed.end()) return false;
		}
		return true;
	};
	for (auto it = request.begin(); it != request.end(); ++it) {
		if (it.key() != "op" && it.key() != "revision" && it.key() != "index" && it.key() != "expected_item_id" &&
		    it.key() != "item_id" && it.key() != "charges" && it.key() != "equip" && it.key() != "augments" &&
		    it.key() != "platinum" && it.key() != "gold" && it.key() != "silver" && it.key() != "copper") {
			return Status("invalid_operation");
		}
	}

	if (kind == 1) {
		Mob *mob = entity_list.GetMob(id);
		if (!mob || !mob->IsNPC() || mob->IsPet() || mob->GetLiveActorToken() != token ||
		    !hs::live_positions::SameWireText(mob->GetName(), name)) return Status("stale");
		auto *npc = mob->CastToNPC();
		if (!npc || npc->GetHP() <= 0 || npc->GetDepop() || npc->IsQueuedForCorpse()) return Status("stale");
		if (operation == "add") {
			if (!only_fields({"op", "revision", "item_id", "charges", "equip", "augments"}) || !has_item || item_id == 0)
				return Status("invalid_operation");
			if (!CanAddLiveLootSnapshotItem(npc->GetLootItems())) return Status("too_large");
			if (hs::content::Now().ItemRetired(item_id) || !database.GetItem(item_id) || !ValidLiveAugments(item_id, static_cast<uint16>(charges), augments)) return Status("invalid_item");
			if (!npc->AddLiveLootItem(item_id, static_cast<uint16>(charges), equip, augments)) return Status("refused");
		}
		else if (operation == "update") {
			if (!only_fields({"op", "revision", "index", "expected_item_id", "item_id", "charges", "equip", "augments"}) ||
			    !has_index || !has_expected || !has_item || !expected_item_id || !item_id || !database.GetItem(item_id) ||
			    (item_id != expected_item_id && hs::content::Now().ItemRetired(item_id)))
				return Status("invalid_operation");
			if (index >= npc->GetLootItems().size()) return Status("stale");
			auto it = npc->GetLootItems().begin();
			std::advance(it, index);
			const auto *entry = *it;
			if (!entry || entry->item_id != expected_item_id) return Status("stale");
			const uint16_t update_charges = has_charges ? static_cast<uint16_t>(charges) : static_cast<uint16_t>(entry->charges);
			if (!request.contains("equip")) equip = entry->equip_slot >= EQ::invslot::EQUIPMENT_BEGIN && entry->equip_slot <= EQ::invslot::EQUIPMENT_END;
			if (!has_augments) augments = {entry->aug_1, entry->aug_2, entry->aug_3, entry->aug_4, entry->aug_5, entry->aug_6};
			if (!ValidLiveAugments(item_id, update_charges, augments)) return Status("invalid_item");
			if (!npc->UpdateLiveLootItem(index, expected_item_id, item_id, update_charges, equip, augments)) return Status("refused");
		}
		else if (operation == "remove") {
			if (!only_fields({"op", "revision", "index", "item_id"}) || !has_index || !has_item || !item_id) return Status("invalid_operation");
			if (index >= npc->GetLootItems().size()) return Status("stale");
			auto it = npc->GetLootItems().begin();
			std::advance(it, index);
			if (!*it || (*it)->item_id != item_id) return Status("stale");
			if (!npc->RemoveLiveLootItem(index, item_id)) return Status("refused");
		}
		else if (operation == "clear") {
			if (!only_fields({"op", "revision"})) return Status("invalid_operation");
			npc->ClearLiveLootItems();
		}
		else if (operation == "coin") {
			uint32_t platinum = 0, gold = 0, silver = 0, copper = 0;
			if (!only_fields({"op", "revision", "platinum", "gold", "silver", "copper"}) ||
			    !request.contains("platinum") || !request.contains("gold") || !request.contains("silver") ||
			    !request.contains("copper") || !read_u32("platinum", platinum, 100000000) ||
			    !read_u32("gold", gold, 100000000) || !read_u32("silver", silver, 100000000) ||
			    !read_u32("copper", copper, 100000000)) return Status("invalid_operation");
			npc->AddLootCash(copper, silver, gold, platinum);
		}
		else return Status("invalid_operation");
	}
	else {
		const auto found = entity_list.GetCorpseList().find(id);
		if (found == entity_list.GetCorpseList().end() || !found->second || found->second->IsPlayerCorpse() || found->second->IsStale() ||
		    found->second->GetLiveActorToken() != token || !hs::live_positions::SameWireText(found->second->GetName(), name)) return Status("stale");
		auto *corpse = found->second;
		if (corpse->IsBeingLooted()) return Status("refused");
		if (operation == "add") {
			if (!only_fields({"op", "revision", "item_id", "charges", "equip", "augments"}) || !has_item || item_id == 0)
				return Status("invalid_operation");
			if (!CanAddLiveLootSnapshotItem(corpse->GetLootItems())) return Status("too_large");
			if (hs::content::Now().ItemRetired(item_id) || !database.GetItem(item_id) || !ValidLiveAugments(item_id, static_cast<uint16>(charges), augments)) return Status("invalid_item");
			int16 equip_slot = EQ::invslot::SLOT_INVALID;
			if (equip) {
				const auto *data = database.GetItem(item_id);
				if (data->NoPet) return Status("refused");
				for (int slot = EQ::invslot::EQUIPMENT_BEGIN; slot <= EQ::invslot::EQUIPMENT_END; ++slot) {
					if ((data->Slots & (1u << slot)) && corpse->GetWornItem(slot) == 0) { equip_slot = static_cast<int16>(slot); break; }
				}
				if (equip_slot == EQ::invslot::SLOT_INVALID) return Status("refused");
			}
			corpse->AddItem(item_id, static_cast<uint16>(charges), equip_slot,
			                augments[0], augments[1], augments[2], augments[3], augments[4], augments[5]);
			if (equip_slot != EQ::invslot::SLOT_INVALID) {
				const auto material = EQ::InventoryProfile::CalcMaterialFromSlot(equip_slot);
				if (material != EQ::textures::materialInvalid) corpse->SendWearChange(material);
			}
		}
		else if (operation == "update") {
			if (!only_fields({"op", "revision", "index", "expected_item_id", "item_id", "charges", "equip", "augments"}) ||
			    !has_index || !has_expected || !has_item || !expected_item_id || !item_id || !database.GetItem(item_id) ||
			    (item_id != expected_item_id && hs::content::Now().ItemRetired(item_id)))
				return Status("invalid_operation");
			if (index >= corpse->GetLootItems().size()) return Status("stale");
			auto it = corpse->GetLootItems().begin();
			std::advance(it, index);
			auto *entry = *it;
			if (!entry || entry->item_id != expected_item_id) return Status("stale");
			const uint16_t update_charges = has_charges ? static_cast<uint16_t>(charges) : static_cast<uint16_t>(entry->charges);
			if (!has_augments) augments = {entry->aug_1, entry->aug_2, entry->aug_3, entry->aug_4, entry->aug_5, entry->aug_6};
			if (!ValidLiveAugments(item_id, update_charges, augments)) return Status("invalid_item");
			if (!request.contains("equip")) equip = entry->equip_slot >= EQ::invslot::EQUIPMENT_BEGIN && entry->equip_slot <= EQ::invslot::EQUIPMENT_END;
			const auto old_slot = entry->equip_slot;
			int16 equip_slot = EQ::invslot::SLOT_INVALID;
			if (equip) {
				const auto *data = database.GetItem(item_id);
				if (!data || data->NoPet) return Status("refused");
				if (old_slot >= EQ::invslot::EQUIPMENT_BEGIN && old_slot <= EQ::invslot::EQUIPMENT_END &&
				    (data->Slots & (1u << old_slot))) equip_slot = old_slot;
				else for (int slot = EQ::invslot::EQUIPMENT_BEGIN; slot <= EQ::invslot::EQUIPMENT_END; ++slot) {
					if ((data->Slots & (1u << slot)) && corpse->GetWornItem(slot) == 0) { equip_slot = static_cast<int16>(slot); break; }
				}
				if (equip_slot == EQ::invslot::SLOT_INVALID) return Status("refused");
			}
			auto *instance = database.CreateItem(item_id, update_charges, augments[0], augments[1], augments[2], augments[3], augments[4], augments[5]);
			if (!instance) return Status("invalid_item");
			safe_delete(instance);
			entry->item_id = item_id;
			if (has_charges) entry->charges = static_cast<int16>(charges);
			entry->aug_1 = augments[0]; entry->aug_2 = augments[1]; entry->aug_3 = augments[2];
			entry->aug_4 = augments[3]; entry->aug_5 = augments[4]; entry->aug_6 = augments[5];
			entry->equip_slot = equip_slot;
			if (expected_item_id != item_id) {
				entry->attuned = false;
				entry->custom_data.clear();
				entry->ornamenticon = 0;
				entry->ornamentidfile = 0;
				entry->ornament_hero_model = 0;
				entry->trivial_min_level = 0;
				entry->trivial_max_level = 0;
				entry->npc_min_level = 0;
				entry->npc_max_level = 0;
				entry->lootdrop_id = 0;
			}
			corpse->MarkLiveLootChanged();
			for (const auto changed_slot : {old_slot, equip_slot}) {
				const auto material = EQ::InventoryProfile::CalcMaterialFromSlot(changed_slot);
				if (material != EQ::textures::materialInvalid) corpse->SendWearChange(material);
			}
			corpse->UpdateEquipmentLight();
			if (corpse->UpdateActiveLight()) corpse->SendAppearancePacket(AppearanceType::Light, corpse->GetActiveLightType());
		}
		else if (operation == "remove") {
			if (!only_fields({"op", "revision", "index", "item_id"}) || !has_index || !has_item || !item_id ||
			    index >= corpse->GetLootItems().size()) return Status("invalid_operation");
			auto it = corpse->GetLootItems().begin();
			std::advance(it, index);
			if (!*it || (*it)->item_id != item_id) return Status("stale");
			corpse->RemoveItem(*it);
		}
		else if (operation == "clear") {
			if (!only_fields({"op", "revision"})) return Status("invalid_operation");
			std::vector<LootItem *> items(corpse->GetLootItems().begin(), corpse->GetLootItems().end());
			for (auto *entry : items) corpse->RemoveItem(entry);
		}
		else if (operation == "coin") {
			uint32_t platinum = 0, gold = 0, silver = 0, copper = 0;
			if (!only_fields({"op", "revision", "platinum", "gold", "silver", "copper"}) ||
			    !request.contains("platinum") || !request.contains("gold") || !request.contains("silver") ||
			    !request.contains("copper") || !read_u32("platinum", platinum, 100000000) ||
			    !read_u32("gold", gold, 100000000) || !read_u32("silver", silver, 100000000) ||
			    !read_u32("copper", copper, 100000000)) return Status("invalid_operation");
			corpse->SetCash(copper, silver, gold, platinum);
		}
		else return Status("invalid_operation");
	}

	const auto updated = json::parse(Inspect(id, kind, token, name), nullptr, false);
	if (!updated.is_object() || updated.value("status", std::string()) != "ok" || !updated.contains("revision")) {
		return Status("outcome_unknown");
	}
	return json{{"status", "ok"}, {"revision", updated["revision"]}}.dump();
}

void Reset()
{
	g_snapshot_cursor.Reset();
}

} // namespace hs::live_positions
