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
// Player support repairs: Move a character to a zone's safe point, or restore a soft-deleted one.
// Both writes modify character_data, which a running zone holds in memory, so the character must be offline
// (AskWorldOnline on the loop, then RefuseOnline under the character_data row lock).
#include "hs-control/api/repair.h"
#include "hs-control/api/transactional.h"
#include "common/eqemu_config.h"
#include "common/hs_audit.h"
#include "fmt/format.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace hs::control::api {
namespace {
using http::Response;

Response Invalid(const std::string& message) { return Response::Error(400, "invalid", message); }
Response NotFound(const std::string& message) { return Response::Error(404, "missing", message); }
Response Conflict(const std::string& message) { return Response::Error(409, "conflict", message); }
Response CharacterUnavailable()
{
	return Response::Error(503, "unavailable", "Character repair unavailable. Refresh before retrying.");
}

bool ReasonText(const std::string& s)
{
	return !s.empty() && s.size() <= 200 && s.find_first_not_of(' ') != std::string::npos &&
		std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

bool ValidZoneShortName(const std::string& s)
{
	return !s.empty() && s.size() <= 32 &&
		std::all_of(s.begin(), s.end(), [](unsigned char c) {
			return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
		});
}

bool ValidCharacterName(const std::string& s)
{
	return s.size() >= 4 && s.size() <= 15 &&
		std::all_of(s.begin(), s.end(), [](unsigned char c) {
			return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
		});
}

// Database::DeleteCharacter appends "-deleted-<unixtime>" when soft-deleting (common/database.cpp).
std::string StripDeletedSuffix(const std::string& name)
{
	constexpr std::string_view marker = "-deleted-";
	const auto pos = name.rfind(marker);
	if (pos == std::string::npos) return name;
	const auto tail = std::string_view(name).substr(pos + marker.size());
	if (tail.empty()) return name;
	if (std::any_of(tail.begin(), tail.end(), [](unsigned char c) { return c < '0' || c > '9'; }))
		return name;
	return name.substr(0, pos);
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

bool ParsePositiveId(std::string_view text, uint32_t& out)
{
	if (text.empty() || text.front() == '0') return false;
	int64_t v = 0;
	const auto parsed = std::from_chars(text.data(), text.data() + text.size(), v);
	if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return false;
	if (v < 1 || v > INT32_MAX) return false;
	out = static_cast<uint32_t>(v);
	return true;
}

bool DbInt(const char* text, int64_t& out)
{
	if (!text) return false;
	const std::string_view view(text);
	const auto parsed = std::from_chars(view.data(), view.data() + view.size(), out);
	return parsed.ec == std::errc{} && parsed.ptr == view.data() + view.size();
}

bool DbDouble(const char* text, double& out)
{
	if (!text || !*text) return false;
	char* end = nullptr;
	const double v = std::strtod(text, &end);
	if (end == text || *end != '\0' || !std::isfinite(v)) return false;
	out = v;
	return true;
}

std::string Quote(Database& db, const std::string& text)
{
	return "'" + db.Escape(text) + "'";
}

hs::audit::Entry Actor(const http::Request& req, const std::string& action, const std::string& target,
	const std::string& reason)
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

struct MoveRequest {
	uint32_t character = 0;
	std::string zone;
	std::string reason;
};

std::string ParseMove(const json& input, MoveRequest& req)
{
	if (!input.is_object()) return "Check the character, zone and reason.";
	for (auto it = input.begin(); it != input.end(); ++it) {
		const auto& key = it.key();
		if (key != "character" && key != "zone" && key != "reason")
			return "Unknown move field. Check the move fields.";
	}
	int64_t character = 0;
	if (!ReadInt(input, "character", 1, INT32_MAX, character)) return "Check the character.";
	req.character = static_cast<uint32_t>(character);
	const auto zone = StringField(input, "zone");
	if (!zone || !ValidZoneShortName(*zone))
		return "Check the zone short name (1 to 32 ASCII letters, digits or underscores).";
	req.zone = *zone;
	const auto reason = StringField(input, "reason");
	if (!reason || !ReasonText(*reason)) return "Provide a reason of up to 200 bytes.";
	req.reason = *reason;
	return {};
}

struct ContentZone {
	bool readable = false;
	bool found = false;
	int64_t zone_id = 0;
	std::string short_name;
	double safe_x = 0;
	double safe_y = 0;
	double safe_z = 0;
	double safe_heading = 0;
};

// Read version 0 of the target zone from the content database before starting the player transaction.
ContentZone ReadContentZone(WorkerContext& ctx, const std::string& short_name)
{
	ContentZone zone;
	if (!ctx.ContentReady()) return zone;
	auto& content = ctx.Content();
	auto found = content.QueryDatabase(fmt::format(
		"SELECT zoneidnumber,short_name,safe_x,safe_y,safe_z,safe_heading "
		"FROM zone WHERE LOWER(short_name)=LOWER({}) AND version=0 LIMIT 2",
		Quote(content, short_name)), false);
	if (!found.Success() || found.RowCount() > 1) return zone;
	if (found.RowCount() == 0) {
		zone.readable = true;
		return zone;
	}
	auto row = found.begin();
	if (!DbInt(row[0], zone.zone_id) || zone.zone_id < 1 || zone.zone_id > INT32_MAX || !row[1] ||
	    !DbDouble(row[2], zone.safe_x) || !DbDouble(row[3], zone.safe_y) ||
	    !DbDouble(row[4], zone.safe_z) || !DbDouble(row[5], zone.safe_heading))
		return zone;
	zone.short_name = row[1];
	zone.readable = true;
	zone.found = true;
	return zone;
}

struct RestoreRequest {
	uint32_t character = 0;
	std::optional<std::string> name;
	std::string reason;
};

std::string ParseRestore(const json& input, RestoreRequest& req)
{
	if (!input.is_object()) return "Check the character, name and reason.";
	for (auto it = input.begin(); it != input.end(); ++it) {
		const auto& key = it.key();
		if (key != "character" && key != "name" && key != "reason")
			return "Unknown restore field. Check the restore fields.";
	}
	int64_t character = 0;
	if (!ReadInt(input, "character", 1, INT32_MAX, character)) return "Check the character.";
	req.character = static_cast<uint32_t>(character);
	if (const auto it = input.find("name"); it != input.end() && !it->is_null()) {
		if (!it->is_string()) return "Character name must be 4 to 15 letters only.";
		const auto& name = it->get_ref<const std::string&>();
		if (!ValidCharacterName(name)) return "Character name must be 4 to 15 letters only.";
		req.name = name;
	}
	const auto reason = StringField(input, "reason");
	if (!reason || !ReasonText(*reason)) return "Provide a reason of up to 200 bytes.";
	req.reason = *reason;
	return {};
}
} // namespace

http::Response RepairCharacterGet(WorkerContext& ctx, uint32_t character)
{
	if (!ctx.connected || !ctx.ContentReady()) return CharacterUnavailable();
	if (character == 0 || character > static_cast<uint32_t>(INT32_MAX))
		return Invalid("Check the character ID.");
	auto rows = ctx.db.QueryDatabase(fmt::format(
		"SELECT id,name,account_id,level,zone_id,x,y,z,deleted_at IS NOT NULL "
		"FROM character_data WHERE id={} LIMIT 2", character), false);
	if (!rows.Success() || rows.RowCount() > 1) return CharacterUnavailable();
	if (rows.RowCount() == 0) return NotFound("Character not found.");
	auto row = rows.begin();
	int64_t id = 0, account_id = 0, level = 0, zone_id = 0;
	double x = 0, y = 0, z = 0;
	if (!DbInt(row[0], id) || !row[1] || !DbInt(row[2], account_id) ||
	    !DbInt(row[3], level) || !DbInt(row[4], zone_id) ||
	    !DbDouble(row[5], x) || !DbDouble(row[6], y) || !DbDouble(row[7], z) || !row[8])
		return CharacterUnavailable();
	const std::string name = row[1];
	const bool deleted = std::string_view(row[8]) == "1";
	std::string zone_short_name;
	if (zone_id > 0) {
		auto zone = ctx.Content().QueryDatabase(fmt::format(
			"SELECT short_name FROM zone WHERE zoneidnumber={} AND version=0 LIMIT 1", zone_id), false);
		if (!zone.Success()) return CharacterUnavailable();
		if (zone.RowCount() == 1 && zone.begin()[0]) zone_short_name = zone.begin()[0];
	}
	const std::string original_name = deleted ? StripDeletedSuffix(name) : name;
	return Ok({
		{"id", id},
		{"name", name},
		{"account_id", account_id},
		{"level", level},
		{"zone_id", zone_id},
		{"zone_short_name", zone_short_name},
		{"x", x},
		{"y", y},
		{"z", z},
		{"deleted", deleted},
		{"original_name", original_name},
	});
}

http::Response RepairCharacterMove(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	uint32_t holder_dead_s, bool online_in_world)
{
	if (!ctx.connected || !ctx.store) return CharacterUnavailable();
	MoveRequest req;
	const std::string error = ParseMove(input, req);
	const bool parsed = error.empty();
	ContentZone zone;
	if (parsed) {
		entry.target_key = std::to_string(req.character);
		entry.message = fmt::format("character {} zone {}: {}", req.character, req.zone, req.reason);
		zone = ReadContentZone(ctx, req.zone);
	}
	if (!ctx.db.TransactionBeginStrict().Success()) return CharacterUnavailable();
	const auto change = [&]() -> Response {
		if (!Transactional(ctx.db, "character_data")) return CharacterUnavailable();
		if (!parsed) return Invalid(error);
		if (!zone.readable) return CharacterUnavailable();
		if (!zone.found) return NotFound("Zone not found.");
		auto cur = ctx.db.QueryDatabase(fmt::format(
			"SELECT name,zone_id,zone_instance,x,y,z,heading,deleted_at IS NOT NULL "
			"FROM character_data WHERE id={} FOR UPDATE", req.character), false);
		if (!cur.Success()) return CharacterUnavailable();
		if (!cur.RowCount()) return NotFound("Character not found.");
		if (cur.RowCount() != 1) return CharacterUnavailable();
		auto row = cur.begin();
		int64_t old_zone_id = 0, old_instance = 0;
		double old_x = 0, old_y = 0, old_z = 0, old_heading = 0;
		if (!row[0] || !DbInt(row[1], old_zone_id) || !DbInt(row[2], old_instance) ||
		    !DbDouble(row[3], old_x) || !DbDouble(row[4], old_y) ||
		    !DbDouble(row[5], old_z) || !DbDouble(row[6], old_heading) || !row[7])
			return CharacterUnavailable();
		const std::string name = row[0];
		const bool deleted = std::string_view(row[7]) == "1";
		if (deleted) return Conflict("Cannot move a deleted character. Restore the character first.");
		if (auto refused = RefuseOnline(ctx, req.character, holder_dead_s, online_in_world, "moving the character"))
			return *refused;
		auto updated = ctx.db.QueryDatabase(fmt::format(
			"UPDATE character_data SET zone_id={},zone_instance=0,x={:.6f},y={:.6f},z={:.6f},heading={:.6f} "
			"WHERE id={} AND deleted_at IS NULL",
			zone.zone_id, zone.safe_x, zone.safe_y, zone.safe_z, zone.safe_heading, req.character), false);
		if (!updated.Success()) return CharacterUnavailable();
		auto saved = ctx.db.QueryDatabase(fmt::format(
			"SELECT zone_id,zone_instance FROM character_data WHERE id={} AND deleted_at IS NULL",
			req.character), false);
		if (!saved.Success() || saved.RowCount() != 1) return CharacterUnavailable();
		int64_t saved_zone = 0, saved_instance = 0;
		if (!DbInt(saved.begin()[0], saved_zone) || !DbInt(saved.begin()[1], saved_instance) ||
		    saved_zone != zone.zone_id || saved_instance != 0)
			return CharacterUnavailable();
		entry.before = Dump({{"zone_id", old_zone_id}, {"zone_instance", old_instance},
			{"x", old_x}, {"y", old_y}, {"z", old_z}, {"heading", old_heading}});
		entry.after = Dump({{"zone_id", zone.zone_id}, {"zone", zone.short_name}, {"zone_instance", 0},
			{"x", zone.safe_x}, {"y", zone.safe_y}, {"z", zone.safe_z}, {"heading", zone.safe_heading}});
		entry.message = fmt::format("character {} moved to {} ({}): {}",
			req.character, zone.short_name, zone.zone_id, req.reason);
		return Ok({
			{"message", fmt::format("Moved {} (#{}) to {} (zone #{}) at ({:.2f}, {:.2f}, {:.2f}).",
				name, req.character, zone.short_name, zone.zone_id, zone.safe_x, zone.safe_y, zone.safe_z)},
			{"character", req.character},
			{"zone_id", zone.zone_id},
			{"zone", zone.short_name},
			{"zone_instance", 0},
			{"x", zone.safe_x},
			{"y", zone.safe_y},
			{"z", zone.safe_z},
			{"heading", zone.safe_heading},
		});
	};
	auto response = change();
	if (response.status != 200) {
		ctx.db.TransactionRollbackStrict();
		entry.result = response.status >= 500 ? "failed" : "denied";
		entry.before.reset();
		entry.after.reset();
		if (!ctx.store->WriteAudit(entry)) return CharacterUnavailable();
		return response;
	}
	if (!ctx.store->WriteAudit(entry)) {
		ctx.db.TransactionRollbackStrict();
		return CharacterUnavailable();
	}
	if (!ctx.db.TransactionCommitStrict().Success()) return CharacterUnavailable();
	return response;
}

http::Response RepairCharacterRestore(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	uint32_t holder_dead_s, bool online_in_world)
{
	if (!ctx.connected || !ctx.store) return CharacterUnavailable();
	RestoreRequest req;
	const std::string error = ParseRestore(input, req);
	const bool parsed = error.empty();
	if (parsed) {
		entry.target_key = std::to_string(req.character);
		entry.message = fmt::format("character {}: {}", req.character, req.reason);
	}
	if (!ctx.db.TransactionBeginStrict().Success()) return CharacterUnavailable();
	const auto change = [&]() -> Response {
		if (!Transactional(ctx.db, "character_data")) return CharacterUnavailable();
		if (!parsed) return Invalid(error);
		auto cur = ctx.db.QueryDatabase(fmt::format(
			"SELECT name,deleted_at IS NOT NULL FROM character_data WHERE id={} FOR UPDATE",
			req.character), false);
		if (!cur.Success()) return CharacterUnavailable();
		if (!cur.RowCount()) return NotFound("Character not found.");
		if (cur.RowCount() != 1 || !cur.begin()[0] || !cur.begin()[1]) return CharacterUnavailable();
		const std::string current_name = cur.begin()[0];
		const bool deleted = std::string_view(cur.begin()[1]) == "1";
		if (!deleted) return Conflict("That character is not deleted.");
		if (auto refused = RefuseOnline(ctx, req.character, holder_dead_s, online_in_world, "restoring the character"))
			return *refused;
		std::string restored_name = req.name ? *req.name : StripDeletedSuffix(current_name);
		if (req.name) { // the game stores names as "Name"
			for (size_t i = 0; i < restored_name.size(); ++i) {
				const auto c = static_cast<unsigned char>(restored_name[i]);
				restored_name[i] = static_cast<char>(i == 0 ? std::toupper(c) : std::tolower(c));
			}
		}
		if (!ValidCharacterName(restored_name))
			return Invalid("Character name must be 4 to 15 letters only. Provide a valid name.");
		const std::string quoted_name = Quote(ctx.db, restored_name);
		auto taken_char = ctx.db.QueryDatabase(fmt::format(
			"SELECT id FROM character_data WHERE id<>{} AND LOWER(name)=LOWER({}) LIMIT 1 FOR UPDATE",
			req.character, quoted_name), false);
		if (!taken_char.Success()) return CharacterUnavailable();
		if (taken_char.RowCount() > 0)
			return Conflict("That name is already used by another character. Provide a different name.");
		// Ask first: a failed statement would abort the strict transaction. No bot_data table means no bots.
		auto bots = ctx.db.QueryDatabase(std::string("SHOW TABLES LIKE 'bot\\_data'"), false);
		if (!bots.Success()) return CharacterUnavailable();
		if (bots.RowCount() > 0) {
			auto taken_bot = ctx.db.QueryDatabase(fmt::format(
				"SELECT bot_id FROM bot_data WHERE LOWER(name)=LOWER({}) LIMIT 1 FOR UPDATE", quoted_name), false);
			if (!taken_bot.Success()) return CharacterUnavailable();
			if (taken_bot.RowCount() > 0) return Conflict("That name is already used by a bot. Provide a different name.");
		}
		auto updated = ctx.db.QueryDatabase(fmt::format(
			"UPDATE character_data SET name={},deleted_at=NULL WHERE id={} AND deleted_at IS NOT NULL",
			quoted_name, req.character), false);
		if (!updated.Success()) {
			const bool duplicate = updated.ErrorNumber() == 1062 ||
				updated.ErrorMessage().find("Duplicate entry") != std::string::npos;
			if (duplicate) return Conflict("That name is already in use. Provide a different name.");
			return CharacterUnavailable();
		}
		if (updated.RowsAffected() != 1) return CharacterUnavailable();
		auto saved = ctx.db.QueryDatabase(fmt::format(
			"SELECT name,deleted_at IS NULL FROM character_data WHERE id={}", req.character), false);
		if (!saved.Success() || saved.RowCount() != 1 || !saved.begin()[0] || !saved.begin()[1] ||
		    std::string(saved.begin()[0]) != restored_name || std::string_view(saved.begin()[1]) != "1")
			return CharacterUnavailable();
		entry.before = Dump({{"name", current_name}, {"deleted", true}});
		entry.after = Dump({{"name", restored_name}, {"deleted", false}});
		entry.message = fmt::format("character {} restored as {}: {}",
			req.character, restored_name, req.reason);
		return Ok({
			{"message", fmt::format(
				"Restored character #{} as {}. Any bots owned by this character were renamed when it was deleted and were left unchanged.",
				req.character, restored_name)},
			{"character", req.character},
			{"name", restored_name},
			{"previous_name", current_name},
		});
	};
	auto response = change();
	if (response.status != 200) {
		ctx.db.TransactionRollbackStrict();
		entry.result = response.status >= 500 ? "failed" : "denied";
		entry.before.reset();
		entry.after.reset();
		if (!ctx.store->WriteAudit(entry)) return CharacterUnavailable();
		return response;
	}
	if (!ctx.store->WriteAudit(entry)) {
		ctx.db.TransactionRollbackStrict();
		return CharacterUnavailable();
	}
	if (!ctx.db.TransactionCommitStrict().Success()) return CharacterUnavailable();
	return response;
}

void RegisterRepairCharacter(http::Router& router, Services& s, const EQEmuConfig* config)
{
	const uint32_t holder_dead_s = config ? config->ClusterLease.holder_dead_s : 15;
	router.AddSession("GET", "repair/character", auth::kPlayersRead,
		[&s](http::Request& req, http::Reply reply) {
			std::optional<std::string> raw;
			std::string_view query = req.query;
			while (!query.empty()) {
				const auto split = query.find('&');
				const auto param = query.substr(0, split);
				const auto eq = param.find('=');
				if (eq == param.npos) return reply(Invalid("Check the character ID."));
				const auto key = http::PercentDecode(param.substr(0, eq), true);
				const auto value = http::PercentDecode(param.substr(eq + 1), true);
				if (!key || !value || *key != "character" || raw.has_value())
					return reply(Invalid("Check the character ID."));
				raw = *value;
				if (split == query.npos) break;
				query.remove_prefix(split + 1);
			}
			uint32_t character = 0;
			if (!raw || !ParsePositiveId(*raw, character))
				return reply(Invalid("Check the character ID."));
			s.workers.Then<Response>(s.loop, [character](WorkerContext& ctx) {
				return RepairCharacterGet(ctx, character);
			}, reply);
		});
	router.AddSession("POST", "repair/character/move", auth::kPlayersManage | auth::kPlayersRead,
		[&s, holder_dead_s](http::Request& req, http::Reply reply) {
			const auto body = BodyObject(req, reply);
			if (!body) return;
			const auto reason = StringField(*body, "reason").value_or("");
			if (!ReasonText(reason))
				return reply(Invalid("Provide a reason of up to 200 bytes."));
			auto entry = Actor(req, "repair.character.move", "character_data", reason);
			int64_t character = 0;
			const bool valid_id = ReadInt(*body, "character", 1, INT32_MAX, character);
			auto run = [&s, input = std::move(*body), entry, holder_dead_s, reply](bool online) {
				s.workers.Then<Response>(s.loop, [input, entry, holder_dead_s, online](WorkerContext& ctx) {
					return RepairCharacterMove(ctx, input, entry, holder_dead_s, online);
				}, reply);
			};
			if (!valid_id) return run(false);
			AskWorldOnline(s, static_cast<uint32_t>(character), reply, std::move(run));
		});
	router.AddSession("POST", "repair/character/restore", auth::kPlayersManage | auth::kPlayersRead,
		[&s, holder_dead_s](http::Request& req, http::Reply reply) {
			const auto body = BodyObject(req, reply);
			if (!body) return;
			const auto reason = StringField(*body, "reason").value_or("");
			if (!ReasonText(reason))
				return reply(Invalid("Provide a reason of up to 200 bytes."));
			auto entry = Actor(req, "repair.character.restore", "character_data", reason);
			int64_t character = 0;
			const bool valid_id = ReadInt(*body, "character", 1, INT32_MAX, character);
			auto run = [&s, input = std::move(*body), entry, holder_dead_s, reply](bool online) {
				s.workers.Then<Response>(s.loop, [input, entry, holder_dead_s, online](WorkerContext& ctx) {
					return RepairCharacterRestore(ctx, input, entry, holder_dead_s, online);
				}, reply);
			};
			if (!valid_id) return run(false);
			AskWorldOnline(s, static_cast<uint32_t>(character), reply, std::move(run));
		});
}

} // namespace hs::control::api
