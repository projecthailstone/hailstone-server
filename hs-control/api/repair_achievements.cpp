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
// Player support repairs: Offline achievement credit grants and reward ledger settlement.
// A zone holds a logged-in character's achievement state in memory and drains pending updates and rewards, so
// every write here checks world (AskWorldOnline) and locks character_data and the online lease (RefuseOnline).
#include "hs-control/api/repair.h"
#include "hs-control/api/transactional.h"
#include "common/achievement_state_updates.h"
#include "common/eqemu_config.h"
#include "common/hs_audit.h"
#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hs::control::api {
namespace {
using http::Response;

constexpr uint32_t kListLimit = 500;

Response Invalid(const std::string& message) { return Response::Error(400, "invalid", message); }
Response Conflict(const std::string& message) { return Response::Error(409, "conflict", message); }
Response NotFound(const std::string& message) { return Response::Error(404, "missing", message); }
Response AchievementsUnavailable()
{
	return Response::Error(503, "unavailable", "Achievement repair unavailable. Refresh before retrying.");
}

bool ReasonText(const std::string& s)
{
	return !s.empty() && s.size() <= 200 && s.find_first_not_of(' ') != std::string::npos &&
		std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

bool ReadInt(const json& input, const char* key, int64_t minimum, int64_t maximum, int64_t& out)
{
	const auto it = input.find(key);
	if (it == input.end() || (!it->is_number_integer() && !it->is_number_unsigned())) return false;
	if (it->is_number_unsigned()) {
		const uint64_t v = it->get<uint64_t>();
		if (maximum < 0 || v > static_cast<uint64_t>(maximum)) return false;
		if (minimum > 0 && v < static_cast<uint64_t>(minimum)) return false;
		out = static_cast<int64_t>(v);
		return true;
	}
	const int64_t v = it->get<int64_t>();
	if (v < minimum || v > maximum) return false;
	out = v;
	return true;
}

bool ReadUint64(const json& input, const char* key, uint64_t minimum, uint64_t maximum, uint64_t& out)
{
	const auto it = input.find(key);
	if (it == input.end() || (!it->is_number_integer() && !it->is_number_unsigned())) return false;
	if (it->is_number_unsigned()) {
		const uint64_t v = it->get<uint64_t>();
		if (v < minimum || v > maximum) return false;
		out = v;
		return true;
	}
	const int64_t v = it->get<int64_t>();
	if (v < 0) return false;
	const uint64_t u = static_cast<uint64_t>(v);
	if (u < minimum || u > maximum) return false;
	out = u;
	return true;
}

bool DbInt(const char* text, int64_t& out)
{
	if (!text) return false;
	const std::string_view view(text);
	const auto parsed = std::from_chars(view.data(), view.data() + view.size(), out);
	return parsed.ec == std::errc{} && parsed.ptr == view.data() + view.size();
}

bool DbUint64(const char* text, uint64_t& out)
{
	if (!text) return false;
	const std::string_view view(text);
	const auto parsed = std::from_chars(view.data(), view.data() + view.size(), out);
	return parsed.ec == std::errc{} && parsed.ptr == view.data() + view.size();
}

bool DbUint32(const char* text, uint32_t& out)
{
	uint64_t v = 0;
	if (!DbUint64(text, v) || v > std::numeric_limits<uint32_t>::max()) return false;
	out = static_cast<uint32_t>(v);
	return true;
}

hs::audit::Entry Actor(const http::Request& req, const std::string& action, const std::string& target, const std::string& reason)
{
	hs::audit::Entry e;
	e.source = req.caller->AuditSource();
	e.admin_id = req.caller->admin_id;
	e.admin_name = req.caller->name;
	e.role = auth::RoleName(req.caller->role);
	e.request_id = req.request_id;
	e.action = action;
	e.target_type = target;
	e.message = reason;
	return e;
}

std::optional<Response> LockCharacter(WorkerContext& ctx, uint32_t character, Response unavailable)
{
	auto owner = ctx.db.QueryDatabase(fmt::format(
		"SELECT id FROM character_data WHERE id={} AND deleted_at IS NULL FOR UPDATE", character), false);
	if (!owner.Success()) return unavailable;
	if (!owner.RowCount()) return NotFound("Character not found.");
	if (owner.RowCount() != 1 || !owner.begin()[0]) return unavailable;
	return std::nullopt;
}

struct ContentAchievement {
	bool readable = false;
	bool found = false;
	bool enabled = false;
	bool component_found = false;
	uint32_t version = 0;
	std::string name;
};

// Read through the content database before starting the player transaction (docs/server/databases.md).
ContentAchievement ReadContentAchievement(WorkerContext& ctx, uint32_t achievement_id,
	bool check_component, uint8_t component_type, uint32_t component_id)
{
	ContentAchievement def;
	if (!ctx.ContentReady()) return def;
	auto& content = ctx.Content();
	auto rows = content.QueryDatabase(fmt::format(
		"SELECT name, version, enabled FROM achievements WHERE id={} LIMIT 2", achievement_id), false);
	if (!rows.Success() || rows.RowCount() > 1) return def;
	if (rows.RowCount() == 0) {
		def.readable = true;
		return def;
	}
	auto row = rows.begin();
	uint32_t version = 0, enabled = 0;
	if (!DbUint32(row[1], version) || !DbUint32(row[2], enabled)) return def;
	def.name = row[0] ? row[0] : "";
	def.version = version;
	def.enabled = enabled != 0;
	def.found = true;
	if (check_component && def.enabled) {
		auto comp = content.QueryDatabase(fmt::format(
			"SELECT 1 FROM achievement_components "
			"WHERE achievement_id={} AND component_type={} AND component_id={} LIMIT 1",
			achievement_id, static_cast<uint32_t>(component_type), component_id), false);
		if (!comp.Success()) return def;
		def.component_found = comp.RowCount() > 0;
	}
	def.readable = true;
	return def;
}

struct GrantRequest {
	uint32_t character = 0;
	uint32_t achievement_id = 0;
	bool advance = false;
	uint8_t component_type = 0;
	uint32_t component_id = 0;
	uint32_t amount = 0;
	std::string reason;
};

std::string ParseGrant(const json& input, GrantRequest& req)
{
	if (!input.is_object()) return "Check the character, achievement and reason.";
	for (auto it = input.begin(); it != input.end(); ++it) {
		const auto& key = it.key();
		if (key != "character" && key != "achievement_id" && key != "reason" &&
		    key != "component_type" && key != "component_id" && key != "amount") {
			return "Unknown achievement grant field. Check the fields.";
		}
	}
	int64_t character = 0;
	uint64_t achievement_id = 0;
	if (!ReadInt(input, "character", 1, INT32_MAX, character)) return "Check the character.";
	if (!ReadUint64(input, "achievement_id", 1, std::numeric_limits<uint32_t>::max(), achievement_id))
		return "Check the achievement ID.";
	const auto reason = StringField(input, "reason");
	if (!reason || !ReasonText(*reason)) return "Provide a reason of up to 200 bytes.";

	const bool has_type = input.contains("component_type");
	const bool has_comp = input.contains("component_id");
	const bool has_amount = input.contains("amount");
	if (has_type || has_comp || has_amount) {
		if (!has_type || !has_comp || !has_amount) {
			return "Provide component_type, component_id and amount together, or omit all three.";
		}
		int64_t component_type = 0;
		uint64_t component_id = 0, amount = 0;
		if (!ReadInt(input, "component_type", 0, 2, component_type))
			return "Component type must be 0, 1 or 2.";
		if (!ReadUint64(input, "component_id", 0, std::numeric_limits<uint32_t>::max(), component_id))
			return "Check the component ID.";
		if (!ReadUint64(input, "amount", 1, std::numeric_limits<uint32_t>::max(), amount))
			return "Amount must be from 1 to 4294967295.";
		req.advance = true;
		req.component_type = static_cast<uint8_t>(component_type);
		req.component_id = static_cast<uint32_t>(component_id);
		req.amount = static_cast<uint32_t>(amount);
	}
	req.character = static_cast<uint32_t>(character);
	req.achievement_id = static_cast<uint32_t>(achievement_id);
	req.reason = *reason;
	return {};
}

struct RewardRequest {
	uint32_t character = 0;
	uint32_t achievement_id = 0;
	uint64_t reward_id = 0;
	bool resend = false;
	std::string outcome;
	std::string reason;
};

std::string ParseReward(const json& input, RewardRequest& req)
{
	if (!input.is_object()) return "Check the character, achievement, reward, outcome and reason.";
	for (auto it = input.begin(); it != input.end(); ++it) {
		const auto& key = it.key();
		if (key != "character" && key != "achievement_id" && key != "reward_id" &&
		    key != "outcome" && key != "reason") {
			return "Unknown achievement reward field. Check the fields.";
		}
	}
	int64_t character = 0;
	uint64_t achievement_id = 0, reward_id = 0;
	if (!ReadInt(input, "character", 1, INT32_MAX, character)) return "Check the character.";
	if (!ReadUint64(input, "achievement_id", 1, std::numeric_limits<uint32_t>::max(), achievement_id))
		return "Check the achievement ID.";
	if (!ReadUint64(input, "reward_id", 1, std::numeric_limits<uint64_t>::max(), reward_id))
		return "Check the reward ID.";
	const auto outcome = StringField(input, "outcome");
	if (!outcome || (*outcome != "resend" && *outcome != "delivered"))
		return "Outcome must be resend or delivered.";
	const auto reason = StringField(input, "reason");
	if (!reason || !ReasonText(*reason)) return "Provide a reason of up to 200 bytes.";
	req.character = static_cast<uint32_t>(character);
	req.achievement_id = static_cast<uint32_t>(achievement_id);
	req.reward_id = reward_id;
	req.resend = *outcome == "resend";
	req.outcome = *outcome;
	req.reason = *reason;
	return {};
}

struct SelectionRequest {
	uint32_t character = 0;
	uint32_t achievement_id = 0;
	uint32_t reward_set_id = 0;
	std::string reason;
};

std::string ParseSelection(const json& input, SelectionRequest& req)
{
	if (!input.is_object()) return "Check the character, achievement, reward set and reason.";
	for (auto it = input.begin(); it != input.end(); ++it) {
		const auto& key = it.key();
		if (key != "character" && key != "achievement_id" && key != "reward_set_id" && key != "reason") {
			return "Unknown achievement selection field. Check the fields.";
		}
	}
	int64_t character = 0;
	uint64_t achievement_id = 0, reward_set_id = 0;
	if (!ReadInt(input, "character", 1, INT32_MAX, character)) return "Check the character.";
	if (!ReadUint64(input, "achievement_id", 1, std::numeric_limits<uint32_t>::max(), achievement_id))
		return "Check the achievement ID.";
	if (!ReadUint64(input, "reward_set_id", 1, std::numeric_limits<uint32_t>::max(), reward_set_id))
		return "Check the reward set ID.";
	const auto reason = StringField(input, "reason");
	if (!reason || !ReasonText(*reason)) return "Provide a reason of up to 200 bytes.";
	req.character = static_cast<uint32_t>(character);
	req.achievement_id = static_cast<uint32_t>(achievement_id);
	req.reward_set_id = static_cast<uint32_t>(reward_set_id);
	req.reason = *reason;
	return {};
}

} // namespace

http::Response RepairAchievementsRead(WorkerContext& ctx, uint32_t character)
{
	if (!character || character > static_cast<uint32_t>(INT32_MAX))
		return Invalid("Check the character.");
	if (!ctx.connected) return AchievementsUnavailable();
	auto owner = ctx.db.QueryDatabase(fmt::format(
		"SELECT id FROM character_data WHERE id={} AND deleted_at IS NULL", character), false);
	if (!owner.Success()) return AchievementsUnavailable();
	if (!owner.RowCount()) return NotFound("Character not found.");

	struct RewardRow {
		uint32_t achievement_id = 0;
		uint64_t reward_id = 0;
		uint32_t status = 0;
		uint32_t attempt_count = 0;
		uint32_t last_attempt_at = 0;
		std::string last_error;
	};
	struct SelectionRow {
		uint32_t achievement_id = 0;
		uint32_t reward_set_id = 0;
		uint32_t selected_option_id = 0;
		uint32_t status = 0;
		uint32_t attempt_count = 0;
		std::string last_error;
	};
	struct QueuedRow {
		uint64_t update_id = 0;
		uint32_t achievement_id = 0;
		uint32_t operation = 0;
		uint32_t component_type = 0;
		uint32_t component_id = 0;
		uint32_t requested_value = 0;
		uint32_t status = 0;
		uint32_t attempt_count = 0;
		std::string last_error;
	};
	struct CompletedRow {
		uint32_t achievement_id = 0;
		uint32_t completed_at = 0;
	};

	std::set<uint32_t> achievement_ids;

	auto reward_res = ctx.db.QueryDatabase(fmt::format(
		"SELECT achievement_id, reward_id, status, attempt_count, last_attempt_at, last_error "
		"FROM character_achievement_rewards "
		"WHERE character_id={} AND status<>1 ORDER BY achievement_id, reward_id LIMIT {}",
		character, kListLimit), false);
	if (!reward_res.Success()) return AchievementsUnavailable();
	std::vector<RewardRow> rewards;
	for (auto row = reward_res.begin(); row != reward_res.end(); ++row) {
		RewardRow r;
		if (!DbUint32(row[0], r.achievement_id) || !DbUint64(row[1], r.reward_id) ||
		    !DbUint32(row[2], r.status) || !DbUint32(row[3], r.attempt_count) ||
		    !DbUint32(row[4], r.last_attempt_at))
			return AchievementsUnavailable();
		r.last_error = row[5] ? row[5] : "";
		achievement_ids.insert(r.achievement_id);
		rewards.push_back(std::move(r));
	}

	auto sel_res = ctx.db.QueryDatabase(fmt::format(
		"SELECT achievement_id, reward_set_id, selected_option_id, status, attempt_count, last_error "
		"FROM character_achievement_reward_selections "
		"WHERE character_id={} AND status<>1 ORDER BY achievement_id, reward_set_id LIMIT {}",
		character, kListLimit), false);
	if (!sel_res.Success()) return AchievementsUnavailable();
	std::vector<SelectionRow> selections;
	for (auto row = sel_res.begin(); row != sel_res.end(); ++row) {
		SelectionRow s;
		if (!DbUint32(row[0], s.achievement_id) || !DbUint32(row[1], s.reward_set_id) ||
		    !DbUint32(row[2], s.selected_option_id) || !DbUint32(row[3], s.status) ||
		    !DbUint32(row[4], s.attempt_count))
			return AchievementsUnavailable();
		s.last_error = row[5] ? row[5] : "";
		achievement_ids.insert(s.achievement_id);
		selections.push_back(std::move(s));
	}

	auto queued_res = ctx.db.QueryDatabase(fmt::format(
		"SELECT update_id, achievement_id, operation, component_type, component_id, "
		"requested_value, status, attempt_count, last_error "
		"FROM character_achievement_pending_updates "
		"WHERE character_id={} ORDER BY update_id LIMIT {}",
		character, kListLimit), false);
	if (!queued_res.Success()) return AchievementsUnavailable();
	std::vector<QueuedRow> queued;
	for (auto row = queued_res.begin(); row != queued_res.end(); ++row) {
		QueuedRow q;
		if (!DbUint64(row[0], q.update_id) || !DbUint32(row[1], q.achievement_id) ||
		    !DbUint32(row[2], q.operation) || !DbUint32(row[3], q.component_type) ||
		    !DbUint32(row[4], q.component_id) || !DbUint32(row[5], q.requested_value) ||
		    !DbUint32(row[6], q.status) || !DbUint32(row[7], q.attempt_count))
			return AchievementsUnavailable();
		q.last_error = row[8] ? row[8] : "";
		achievement_ids.insert(q.achievement_id);
		queued.push_back(std::move(q));
	}

	auto comp_res = ctx.db.QueryDatabase(fmt::format(
		"SELECT achievement_id, completed_at "
		"FROM character_achievements "
		"WHERE character_id={} ORDER BY completed_at DESC, achievement_id ASC LIMIT {}",
		character, kListLimit), false);
	if (!comp_res.Success()) return AchievementsUnavailable();
	std::vector<CompletedRow> completed;
	for (auto row = comp_res.begin(); row != comp_res.end(); ++row) {
		CompletedRow c;
		if (!DbUint32(row[0], c.achievement_id) || !DbUint32(row[1], c.completed_at))
			return AchievementsUnavailable();
		achievement_ids.insert(c.achievement_id);
		completed.push_back(std::move(c));
	}

	// Separate content query: content and player tables may live in different databases.
	std::map<uint32_t, std::string> names;
	if (!achievement_ids.empty()) {
		if (!ctx.ContentReady()) return AchievementsUnavailable();
		std::string in_list;
		for (const uint32_t id : achievement_ids) {
			if (!in_list.empty()) in_list += ',';
			in_list += std::to_string(id);
		}
		auto defs = ctx.Content().QueryDatabase(fmt::format(
			"SELECT id, name FROM achievements WHERE id IN ({})", in_list), false);
		if (!defs.Success()) return AchievementsUnavailable();
		for (auto row = defs.begin(); row != defs.end(); ++row) {
			uint32_t id = 0;
			if (!DbUint32(row[0], id)) continue;
			names[id] = row[1] ? row[1] : "";
		}
	}

	const auto name_of = [&](uint32_t id) -> const std::string& {
		static const std::string empty;
		const auto it = names.find(id);
		return it != names.end() ? it->second : empty;
	};

	json rewards_json = json::array();
	for (const auto& r : rewards) {
		rewards_json.push_back({
			{"achievement_id", r.achievement_id},
			{"name", name_of(r.achievement_id)},
			{"reward_id", r.reward_id},
			{"status", r.status},
			{"attempt_count", r.attempt_count},
			{"last_attempt_at", r.last_attempt_at},
			{"last_error", r.last_error},
		});
	}

	json selections_json = json::array();
	for (const auto& s : selections) {
		selections_json.push_back({
			{"achievement_id", s.achievement_id},
			{"name", name_of(s.achievement_id)},
			{"reward_set_id", s.reward_set_id},
			{"selected_option_id", s.selected_option_id},
			{"status", s.status},
			{"attempt_count", s.attempt_count},
			{"last_error", s.last_error},
		});
	}

	json queued_json = json::array();
	for (const auto& q : queued) {
		queued_json.push_back({
			{"update_id", q.update_id},
			{"achievement_id", q.achievement_id},
			{"name", name_of(q.achievement_id)},
			{"operation", q.operation},
			{"component_type", q.component_type},
			{"component_id", q.component_id},
			{"requested_value", q.requested_value},
			{"status", q.status},
			{"attempt_count", q.attempt_count},
			{"last_error", q.last_error},
		});
	}

	json completed_json = json::array();
	for (const auto& c : completed) {
		completed_json.push_back({
			{"achievement_id", c.achievement_id},
			{"name", name_of(c.achievement_id)},
			{"completed_at", c.completed_at},
		});
	}

	return Ok({
		{"character", character},
		{"rewards", std::move(rewards_json)},
		{"selections", std::move(selections_json)},
		{"queued", std::move(queued_json)},
		{"completed", std::move(completed_json)},
	});
}

http::Response RepairAchievementsGrant(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	uint32_t holder_dead_s, bool online_in_world)
{
	if (!ctx.connected || !ctx.store) return AchievementsUnavailable();
	GrantRequest req;
	const std::string error = ParseGrant(input, req);
	const bool parsed = error.empty();
	ContentAchievement def;
	if (parsed) {
		entry.target_key = std::to_string(req.character);
		entry.message = req.advance
			? fmt::format("character {} advance achievement {} component {}/{} by {}: {}",
				req.character, req.achievement_id, static_cast<uint32_t>(req.component_type),
				req.component_id, req.amount, req.reason)
			: fmt::format("character {} complete achievement {}: {}",
				req.character, req.achievement_id, req.reason);
		// Content is read before starting the player transaction (docs/server/databases.md).
		def = ReadContentAchievement(ctx, req.achievement_id, req.advance, req.component_type, req.component_id);
	}
	if (!ctx.db.TransactionBeginStrict().Success()) return AchievementsUnavailable();
	const auto change = [&]() -> Response {
		if (!Transactional(ctx.db, "character_data") ||
		    !Transactional(ctx.db, "character_achievements") ||
		    !Transactional(ctx.db, "character_achievement_pending_updates")) {
			return AchievementsUnavailable();
		}
		if (!parsed) return Invalid(error);
		if (!def.readable) return AchievementsUnavailable();
		if (!def.found) return NotFound("Achievement not found.");
		if (!def.enabled) return Conflict("That achievement is disabled.");
		if (req.advance && !def.component_found) return NotFound("Achievement component not found.");

		AchievementStateUpdates::Request update;
		update.target_type = AchievementStateUpdates::TargetType::Character;
		update.target_id = req.character;
		update.achievement_id = req.achievement_id;
		update.version = def.version;
		if (req.advance) {
			update.operation = AchievementStateUpdates::Operation::Advance;
			update.component_type = static_cast<AchievementStateUpdates::ComponentType>(req.component_type);
			update.component_id = req.component_id;
			update.value = req.amount;
		} else {
			update.operation = AchievementStateUpdates::Operation::Complete;
			update.component_type = AchievementStateUpdates::ComponentType::Completion;
			update.component_id = 0;
			update.value = 0;
		}
		if (!AchievementStateUpdates::IsValidRequest(update)) {
			return Invalid("Check the achievement grant fields.");
		}

		if (auto refused = LockCharacter(ctx, req.character, AchievementsUnavailable())) return *refused;
		if (auto refused = RefuseOnline(ctx, req.character, holder_dead_s, online_in_world, "granting achievement credit"))
			return *refused;

		auto completed = ctx.db.QueryDatabase(fmt::format(
			"SELECT achievement_id FROM character_achievements "
			"WHERE character_id={} AND achievement_id={} LIMIT 1 FOR UPDATE",
			req.character, req.achievement_id), false);
		if (!completed.Success()) return AchievementsUnavailable();
		if (completed.RowCount() > 0)
			return Conflict("The character has already completed that achievement.");

		auto duplicate = ctx.db.QueryDatabase(fmt::format(
			"SELECT update_id FROM character_achievement_pending_updates "
			"WHERE character_id={} AND operation={} AND achievement_id={} "
			"AND component_type={} AND component_id={} AND requested_value={} "
			"AND status={} LIMIT 1 FOR UPDATE",
			req.character,
			static_cast<uint32_t>(update.operation),
			update.achievement_id,
			static_cast<uint32_t>(update.component_type),
			update.component_id,
			update.value,
			static_cast<uint32_t>(AchievementStateUpdates::Status::Pending)), false);
		if (!duplicate.Success()) return AchievementsUnavailable();
		if (duplicate.RowCount() > 0)
			return Conflict("An identical achievement update is already queued for this character.");

		auto inserted = ctx.db.QueryDatabase(fmt::format(
			"INSERT INTO character_achievement_pending_updates "
			"(character_id, source_target_type, source_target_id, operation, "
			"achievement_id, component_type, component_id, requested_value, "
			"`version`, status, attempt_count, created_at, last_attempt_at, last_error) "
			"VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, 0, UNIX_TIMESTAMP(), 0, '')",
			req.character,
			static_cast<uint32_t>(update.target_type),
			update.target_id,
			static_cast<uint32_t>(update.operation),
			update.achievement_id,
			static_cast<uint32_t>(update.component_type),
			update.component_id,
			update.value,
			update.version,
			static_cast<uint32_t>(AchievementStateUpdates::Status::Pending)), false);
		if (!inserted.Success() || inserted.RowsAffected() != 1) return AchievementsUnavailable();
		const uint64_t update_id = inserted.LastInsertedID();

		entry.after = Dump({
			{"update_id", update_id},
			{"character", req.character},
			{"achievement_id", update.achievement_id},
			{"operation", static_cast<uint32_t>(update.operation)},
			{"component_type", static_cast<uint32_t>(update.component_type)},
			{"component_id", update.component_id},
			{"requested_value", update.value},
			{"version", update.version},
			{"status", static_cast<uint32_t>(AchievementStateUpdates::Status::Pending)},
		});
		const std::string label = def.name.empty()
			? fmt::format("achievement #{}", req.achievement_id)
			: fmt::format("achievement #{} ({})", req.achievement_id, def.name);
		const std::string msg = req.advance
			? fmt::format("Queued progress (+{}) on {} for character #{}.", req.amount, label, req.character)
			: fmt::format("Queued completion of {} for character #{}.", label, req.character);
		return Ok({
			{"message", msg},
			{"character", req.character},
			{"achievement_id", req.achievement_id},
			{"update_id", update_id},
			{"operation", static_cast<uint32_t>(update.operation)},
		});
	};
	auto response = change();
	if (response.status != 200) {
		ctx.db.TransactionRollbackStrict();
		entry.result = response.status >= 500 ? "failed" : "denied";
		entry.before.reset();
		entry.after.reset();
		if (!ctx.store->WriteAudit(entry)) return AchievementsUnavailable();
		return response;
	}
	if (!ctx.store->WriteAudit(entry)) {
		ctx.db.TransactionRollbackStrict();
		return AchievementsUnavailable();
	}
	if (!ctx.db.TransactionCommitStrict().Success()) return AchievementsUnavailable();
	return response;
}

http::Response RepairAchievementsReward(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	uint32_t holder_dead_s, bool online_in_world)
{
	if (!ctx.connected || !ctx.store) return AchievementsUnavailable();
	RewardRequest req;
	const std::string error = ParseReward(input, req);
	const bool parsed = error.empty();
	if (parsed) {
		entry.target_key = std::to_string(req.character);
		entry.message = fmt::format("character {} achievement {} reward {} {}: {}",
			req.character, req.achievement_id, req.reward_id, req.outcome, req.reason);
	}
	if (!ctx.db.TransactionBeginStrict().Success()) return AchievementsUnavailable();
	const auto change = [&]() -> Response {
		if (!Transactional(ctx.db, "character_data") ||
		    !Transactional(ctx.db, "character_achievement_rewards") ||
		    !Transactional(ctx.db, "character_achievement_reward_selections")) {
			return AchievementsUnavailable();
		}
		if (!parsed) return Invalid(error);
		if (auto refused = LockCharacter(ctx, req.character, AchievementsUnavailable())) return *refused;
		if (auto refused = RefuseOnline(ctx, req.character, holder_dead_s, online_in_world, "settling achievement rewards"))
			return *refused;

		auto found = ctx.db.QueryDatabase(fmt::format(
			"SELECT status, attempt_count, granted_at, last_attempt_at, last_error "
			"FROM character_achievement_rewards "
			"WHERE character_id={} AND achievement_id={} AND reward_id={} FOR UPDATE",
			req.character, req.achievement_id, req.reward_id), false);
		if (!found.Success()) return AchievementsUnavailable();
		if (!found.RowCount()) return NotFound("Achievement reward not found.");
		if (found.RowCount() != 1) return AchievementsUnavailable();

		auto row = found.begin();
		uint32_t status = 0, attempt_count = 0, granted_at = 0, last_attempt_at = 0;
		if (!DbUint32(row[0], status) || !DbUint32(row[1], attempt_count) ||
		    !DbUint32(row[2], granted_at) || !DbUint32(row[3], last_attempt_at))
			return AchievementsUnavailable();
		const std::string last_error = row[4] ? row[4] : "";

		if (status == 2) return Conflict("The game retries this reward at the next login.");
		if (status == 1) return Conflict("Already delivered.");
		if (status != 0) return Conflict("That achievement reward cannot be settled in its current state.");

		auto updated = req.resend
			? ctx.db.QueryDatabase(fmt::format(
				"UPDATE character_achievement_rewards "
				"SET status=2, last_error='released by staff' "
				"WHERE character_id={} AND achievement_id={} AND reward_id={} AND status=0",
				req.character, req.achievement_id, req.reward_id), false)
			: ctx.db.QueryDatabase(fmt::format(
				"UPDATE character_achievement_rewards "
				"SET status=1, granted_at=UNIX_TIMESTAMP(), last_error='' "
				"WHERE character_id={} AND achievement_id={} AND reward_id={} AND status=0",
				req.character, req.achievement_id, req.reward_id), false);
		if (!updated.Success() || updated.RowsAffected() != 1) return AchievementsUnavailable();

		// If no status-0 reward row remains for this character+achievement, reopen any blocked selection.
		auto remaining = ctx.db.QueryDatabase(fmt::format(
			"SELECT reward_id FROM character_achievement_rewards "
			"WHERE character_id={} AND achievement_id={} AND status=0 LIMIT 1 FOR UPDATE",
			req.character, req.achievement_id), false);
		if (!remaining.Success()) return AchievementsUnavailable();

		json reopened_sets = json::array();
		if (remaining.RowCount() == 0) {
			auto sel = ctx.db.QueryDatabase(fmt::format(
				"SELECT reward_set_id, selected_option_id, status "
				"FROM character_achievement_reward_selections "
				"WHERE character_id={} AND achievement_id={} "
				"AND (status=3 OR (status=0 AND selected_option_id<>0)) FOR UPDATE",
				req.character, req.achievement_id), false);
			if (!sel.Success()) return AchievementsUnavailable();
			if (sel.RowCount() > 0) {
				for (auto srow = sel.begin(); srow != sel.end(); ++srow) {
					uint32_t set_id = 0;
					if (!DbUint32(srow[0], set_id)) return AchievementsUnavailable();
					reopened_sets.push_back(set_id);
				}
				auto sel_updated = ctx.db.QueryDatabase(fmt::format(
					"UPDATE character_achievement_reward_selections "
					"SET status=2, last_error='released by staff' "
					"WHERE character_id={} AND achievement_id={} "
					"AND (status=3 OR (status=0 AND selected_option_id<>0))",
					req.character, req.achievement_id), false);
				if (!sel_updated.Success() || sel_updated.RowsAffected() != sel.RowCount())
					return AchievementsUnavailable();
			}
		}

		entry.before = Dump({
			{"character", req.character},
			{"achievement_id", req.achievement_id},
			{"reward_id", req.reward_id},
			{"status", status},
			{"attempt_count", attempt_count},
			{"granted_at", granted_at},
			{"last_attempt_at", last_attempt_at},
			{"last_error", last_error},
		});
		entry.after = Dump({
			{"character", req.character},
			{"achievement_id", req.achievement_id},
			{"reward_id", req.reward_id},
			{"status", req.resend ? 2 : 1},
			{"outcome", req.outcome},
			{"reopened_selections", reopened_sets},
		});
		const std::string msg = req.resend
			? fmt::format("Released reward #{} for achievement #{} to retry at next login.",
				req.reward_id, req.achievement_id)
			: fmt::format("Marked reward #{} for achievement #{} as delivered.",
				req.reward_id, req.achievement_id);
		return Ok({
			{"message", msg},
			{"character", req.character},
			{"achievement_id", req.achievement_id},
			{"reward_id", req.reward_id},
			{"outcome", req.outcome},
			{"reopened_selections", std::move(reopened_sets)},
		});
	};
	auto response = change();
	if (response.status != 200) {
		ctx.db.TransactionRollbackStrict();
		entry.result = response.status >= 500 ? "failed" : "denied";
		entry.before.reset();
		entry.after.reset();
		if (!ctx.store->WriteAudit(entry)) return AchievementsUnavailable();
		return response;
	}
	if (!ctx.store->WriteAudit(entry)) {
		ctx.db.TransactionRollbackStrict();
		return AchievementsUnavailable();
	}
	if (!ctx.db.TransactionCommitStrict().Success()) return AchievementsUnavailable();
	return response;
}

http::Response RepairAchievementsSelection(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	uint32_t holder_dead_s, bool online_in_world)
{
	if (!ctx.connected || !ctx.store) return AchievementsUnavailable();
	SelectionRequest req;
	const std::string error = ParseSelection(input, req);
	const bool parsed = error.empty();
	if (parsed) {
		entry.target_key = std::to_string(req.character);
		entry.message = fmt::format("character {} achievement {} reward set {} reopen: {}",
			req.character, req.achievement_id, req.reward_set_id, req.reason);
	}
	if (!ctx.db.TransactionBeginStrict().Success()) return AchievementsUnavailable();
	const auto change = [&]() -> Response {
		if (!Transactional(ctx.db, "character_data") ||
		    !Transactional(ctx.db, "character_achievement_rewards") ||
		    !Transactional(ctx.db, "character_achievement_reward_selections")) {
			return AchievementsUnavailable();
		}
		if (!parsed) return Invalid(error);
		if (auto refused = LockCharacter(ctx, req.character, AchievementsUnavailable())) return *refused;
		if (auto refused = RefuseOnline(ctx, req.character, holder_dead_s, online_in_world,
		    "reopening achievement reward selections")) {
			return *refused;
		}

		auto found = ctx.db.QueryDatabase(fmt::format(
			"SELECT selected_option_id, status, attempt_count, last_error "
			"FROM character_achievement_reward_selections "
			"WHERE character_id={} AND achievement_id={} AND reward_set_id={} FOR UPDATE",
			req.character, req.achievement_id, req.reward_set_id), false);
		if (!found.Success()) return AchievementsUnavailable();
		if (!found.RowCount()) return NotFound("Achievement reward selection not found.");
		if (found.RowCount() != 1) return AchievementsUnavailable();

		auto row = found.begin();
		uint32_t selected_option_id = 0, status = 0, attempt_count = 0;
		if (!DbUint32(row[0], selected_option_id) || !DbUint32(row[1], status) ||
		    !DbUint32(row[2], attempt_count))
			return AchievementsUnavailable();
		const std::string last_error = row[3] ? row[3] : "";

		if (status != 3) {
			if (status == 1) return Conflict("Already delivered.");
			if (status == 2) return Conflict("The game retries this reward selection at the next login.");
			return Conflict("Only ambiguous reward selections can be reopened.");
		}

		auto unconfirmed = ctx.db.QueryDatabase(fmt::format(
			"SELECT reward_id FROM character_achievement_rewards "
			"WHERE character_id={} AND achievement_id={} AND status=0 LIMIT 1 FOR UPDATE",
			req.character, req.achievement_id), false);
		if (!unconfirmed.Success()) return AchievementsUnavailable();
		if (unconfirmed.RowCount() > 0) return Conflict("Settle the unconfirmed rewards first.");

		auto updated = ctx.db.QueryDatabase(fmt::format(
			"UPDATE character_achievement_reward_selections "
			"SET status=2, last_error='released by staff' "
			"WHERE character_id={} AND achievement_id={} AND reward_set_id={} AND status=3",
			req.character, req.achievement_id, req.reward_set_id), false);
		if (!updated.Success() || updated.RowsAffected() != 1) return AchievementsUnavailable();

		entry.before = Dump({
			{"character", req.character},
			{"achievement_id", req.achievement_id},
			{"reward_set_id", req.reward_set_id},
			{"selected_option_id", selected_option_id},
			{"status", status},
			{"attempt_count", attempt_count},
			{"last_error", last_error},
		});
		entry.after = Dump({
			{"character", req.character},
			{"achievement_id", req.achievement_id},
			{"reward_set_id", req.reward_set_id},
			{"selected_option_id", selected_option_id},
			{"status", 2},
		});
		return Ok({
			{"message", fmt::format("Reopened reward set #{} for achievement #{} to retry at next login.",
				req.reward_set_id, req.achievement_id)},
			{"character", req.character},
			{"achievement_id", req.achievement_id},
			{"reward_set_id", req.reward_set_id},
		});
	};
	auto response = change();
	if (response.status != 200) {
		ctx.db.TransactionRollbackStrict();
		entry.result = response.status >= 500 ? "failed" : "denied";
		entry.before.reset();
		entry.after.reset();
		if (!ctx.store->WriteAudit(entry)) return AchievementsUnavailable();
		return response;
	}
	if (!ctx.store->WriteAudit(entry)) {
		ctx.db.TransactionRollbackStrict();
		return AchievementsUnavailable();
	}
	if (!ctx.db.TransactionCommitStrict().Success()) return AchievementsUnavailable();
	return response;
}

void RegisterRepairAchievements(http::Router& router, Services& s, const EQEmuConfig* config)
{
	const uint32_t holder_dead_s = config ? config->ClusterLease.holder_dead_s : 15;
	router.AddSession("GET", "repair/achievements", auth::kPlayersManage,
		[&s](http::Request& req, http::Reply reply) {
			const auto raw = req.QueryParam("character");
			int64_t character = 0;
			if (!raw || raw->empty() || !DbInt(raw->c_str(), character) ||
			    character < 1 || character > INT32_MAX || std::to_string(character) != *raw)
				return reply(Invalid("Check the character."));
			const uint32_t id = static_cast<uint32_t>(character);
			s.workers.Then<Response>(s.loop, [id](WorkerContext& ctx) {
				return RepairAchievementsRead(ctx, id);
			}, reply);
		});
	router.AddSession("POST", "repair/achievements/grant", auth::kPlayersManage,
		[&s, holder_dead_s](http::Request& req, http::Reply reply) {
			const auto body = BodyObject(req, reply);
			if (!body) return;
			const auto reason = StringField(*body, "reason").value_or("");
			if (!ReasonText(reason))
				return reply(Invalid("Provide a reason of up to 200 bytes."));
			int64_t character = 0;
			if (!ReadInt(*body, "character", 1, INT32_MAX, character))
				return reply(Invalid("Check the character."));
			auto entry = Actor(req, "repair.achievements.grant", "character_achievement_pending_updates", reason);
			const uint32_t id = static_cast<uint32_t>(character);
			AskWorldOnline(s, id, reply, [&s, input = std::move(*body), entry, holder_dead_s, reply](bool online) mutable {
				s.workers.Then<Response>(s.loop, [input = std::move(input), entry, holder_dead_s, online](WorkerContext& ctx) {
					return RepairAchievementsGrant(ctx, input, entry, holder_dead_s, online);
				}, reply);
			});
		});
	router.AddSession("POST", "repair/achievements/reward", auth::kPlayersManage,
		[&s, holder_dead_s](http::Request& req, http::Reply reply) {
			const auto body = BodyObject(req, reply);
			if (!body) return;
			const auto reason = StringField(*body, "reason").value_or("");
			if (!ReasonText(reason))
				return reply(Invalid("Provide a reason of up to 200 bytes."));
			int64_t character = 0;
			if (!ReadInt(*body, "character", 1, INT32_MAX, character))
				return reply(Invalid("Check the character."));
			auto entry = Actor(req, "repair.achievements.reward", "character_achievement_rewards", reason);
			const uint32_t id = static_cast<uint32_t>(character);
			AskWorldOnline(s, id, reply, [&s, input = std::move(*body), entry, holder_dead_s, reply](bool online) mutable {
				s.workers.Then<Response>(s.loop, [input = std::move(input), entry, holder_dead_s, online](WorkerContext& ctx) {
					return RepairAchievementsReward(ctx, input, entry, holder_dead_s, online);
				}, reply);
			});
		});
	router.AddSession("POST", "repair/achievements/selection", auth::kPlayersManage,
		[&s, holder_dead_s](http::Request& req, http::Reply reply) {
			const auto body = BodyObject(req, reply);
			if (!body) return;
			const auto reason = StringField(*body, "reason").value_or("");
			if (!ReasonText(reason))
				return reply(Invalid("Provide a reason of up to 200 bytes."));
			int64_t character = 0;
			if (!ReadInt(*body, "character", 1, INT32_MAX, character))
				return reply(Invalid("Check the character."));
			auto entry = Actor(req, "repair.achievements.selection", "character_achievement_reward_selections", reason);
			const uint32_t id = static_cast<uint32_t>(character);
			AskWorldOnline(s, id, reply, [&s, input = std::move(*body), entry, holder_dead_s, reply](bool online) mutable {
				s.workers.Then<Response>(s.loop, [input = std::move(input), entry, holder_dead_s, online](WorkerContext& ctx) {
					return RepairAchievementsSelection(ctx, input, entry, holder_dead_s, online);
				}, reply);
			});
		});
}

} // namespace hs::control::api
