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
// Player support repairs: Answer and close petitions.
#include "hs-control/api/repair.h"
#include "hs-control/api/transactional.h"
#include "hs-control/world_link.h"
#include "common/eqemu_config.h"
#include "common/hs_audit.h"
#include "common/hs_live_ops.h"
#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <string_view>

namespace hs::control::api {
namespace {
using http::Response;
using http::Request;
using http::Reply;

Response Invalid(const std::string& message)
{
	return Response::Error(400, "invalid", message);
}

Response Conflict(const std::string& message)
{
	return Response::Error(409, "conflict", message);
}

Response Unavailable(const std::string& message)
{
	return Response::Error(503, "unavailable", message);
}

bool ReasonText(const std::string& s)
{
	return !s.empty() && s.size() <= 200 && s.find_first_not_of(' ') != std::string::npos &&
		std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

bool MessageText(const std::string& s)
{
	return !s.empty() && s.size() <= 1024 && std::none_of(s.begin(), s.end(), [](unsigned char c) {
		return (c < 32 && c != '\n' && c != '\r' && c != '\t') || c == 127;
	});
}

bool U32(const json& value, uint32_t& out)
{
	if (value.is_number_unsigned()) {
		const uint64_t n = value.get<uint64_t>();
		if (n > UINT32_MAX) return false;
		out = static_cast<uint32_t>(n);
		return true;
	}
	if (!value.is_number_integer()) return false;
	const int64_t n = value.get<int64_t>();
	if (n < 0 || n > UINT32_MAX) return false;
	out = static_cast<uint32_t>(n);
	return true;
}

bool TimeValue(const json& value, uint64_t& out)
{
	if (value.is_number_unsigned()) {
		out = value.get<uint64_t>();
		return out <= INT64_MAX;
	}
	if (!value.is_number_integer()) return false;
	const int64_t n = value.get<int64_t>();
	if (n < 0) return false;
	out = static_cast<uint64_t>(n);
	return true;
}

bool DbInt(const char* text, int64_t& out)
{
	if (!text) return false;
	const std::string_view view(text);
	const auto parsed = std::from_chars(view.data(), view.data() + view.size(), out);
	return parsed.ec == std::errc{} && parsed.ptr == view.data() + view.size();
}

std::string MailTo(const std::string& world_short_name, const std::string& character_name)
{
	if (!world_short_name.empty() &&
	    world_short_name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos)
		return "SOE.EQ." + world_short_name + "." + character_name;
	return character_name;
}

bool Parse(const json& input, bool answer, uint32_t& character, uint32_t& petid,
	uint64_t& senttime, std::string& message, std::string& reason)
{
	if (!input.is_object() || input.size() != (answer ? 5u : 4u)) return false;
	for (const char* key : {"character", "petid", "senttime", "reason"}) {
		if (!input.contains(key)) return false;
	}
	if (answer && !input.contains("message")) return false;
	const auto reason_field = StringField(input, "reason");
	if (!reason_field || !ReasonText(*reason_field)) return false;
	std::string body;
	if (answer) {
		const auto message_field = StringField(input, "message");
		if (!message_field || !MessageText(*message_field)) return false;
		body = *message_field;
	}
	if (!U32(input.at("character"), character) || !character ||
	    !U32(input.at("petid"), petid) || !petid ||
	    !TimeValue(input.at("senttime"), senttime)) return false;
	message = std::move(body);
	reason = std::move(*reason_field);
	return true;
}

hs::audit::Entry Actor(const Request& req, const char* action, const std::string& reason)
{
	hs::audit::Entry e;
	e.source = req.caller->AuditSource();
	e.admin_id = req.caller->admin_id;
	e.admin_name = req.caller->name;
	e.role = auth::RoleName(req.caller->role);
	e.request_id = req.request_id;
	e.action = action;
	e.target_type = "petitions";
	e.message = reason;
	return e;
}
} // namespace

http::Response RepairPetitionsList(WorkerContext& ctx, const json& input)
{
	if (!ctx.connected) return Unavailable("Petition lookup unavailable. Refresh before retrying.");
	if (!input.is_object() || input.size() != 1 || !input.contains("character") ||
	    !input.at("character").is_string()) return Invalid("Select a character.");
	uint32_t character = 0;
	const auto selected = input.at("character").get<std::string>();
	if (!live::Number(selected, character) || !character) return Invalid("Select a valid character ID.");

	auto owner = ctx.db.QueryDatabase(fmt::format(
		"SELECT name FROM character_data WHERE id={} AND deleted_at IS NULL", character));
	if (!owner.Success()) return Unavailable("Cannot read character records.");
	if (owner.RowCount() != 1 || !owner.begin()[0])
		return Response::Error(404, "missing", "Active character not found.");

	auto result = ctx.db.QueryDatabase(fmt::format(
		"SELECT dib,petid,petitiontext,zone,senttime,checkouts FROM petitions "
		"WHERE BINARY charname=BINARY '{}' ORDER BY senttime DESC,dib DESC",
		ctx.db.Escape(owner.begin()[0])));
	if (!result.Success()) return Unavailable("Cannot read petitions.");
	json rows = json::array();
	for (auto r = result.begin(); r != result.end(); ++r) {
		rows.push_back({{"dib", r[0] ? r[0] : ""}, {"petid", r[1] ? r[1] : ""},
			{"text", r[2] ? r[2] : ""}, {"zone", r[3] ? r[3] : ""},
			{"senttime", r[4] ? r[4] : ""}, {"checkouts", r[5] ? r[5] : ""}});
	}
	return Ok({{"rows", rows}});
}

namespace {
http::Response Write(WorkerContext& ctx, const json& input, hs::audit::Entry entry, bool answer,
	const std::string& world_short_name)
{
	if (!ctx.connected || !ctx.store)
		return Unavailable("Petition update unavailable. Refresh before retrying.");
	uint32_t character = 0, petid = 0;
	uint64_t senttime = 0;
	std::string message, reason;
	const bool parsed = Parse(input, answer, character, petid, senttime, message, reason) &&
	    entry.admin_id.value_or(0) != 0 && !entry.admin_name.empty();
	entry.action = answer ? "repair.petitions.answer" : "repair.petitions.close";
	entry.target_type = "petitions";
	if (parsed) {
		entry.target_key = fmt::format("{}/{}", petid, senttime);
		entry.message = reason;
	}

	if (!ctx.db.TransactionBeginStrict().Success())
		return Unavailable("Petition update unavailable. Refresh before retrying.");
	const auto change = [&]() -> Response {
		if (!Transactional(ctx.db, "character_data") || !Transactional(ctx.db, "petitions") ||
		    (answer && !Transactional(ctx.db, "mail")))
			return Unavailable("Petition tables are unavailable or not transactional.");
		if (!parsed)
			return Invalid("Check the petition selection, message and reason.");

		auto owner = ctx.db.QueryDatabase(fmt::format(
			"SELECT name FROM character_data WHERE id={} AND deleted_at IS NULL FOR UPDATE", character), false);
		if (!owner.Success()) return Unavailable("Cannot read character records.");
		if (owner.RowCount() != 1 || !owner.begin()[0])
			return Response::Error(404, "missing", "Active character not found.");
		const std::string name = owner.begin()[0];
		const std::string escaped = ctx.db.Escape(name);

		// Game petition numbers can be reused: lock on petid, senttime and the exact character name.
		auto locked = ctx.db.QueryDatabase(fmt::format(
			"SELECT dib,zone,checkouts,ischeckedout,petitiontext FROM petitions "
			"WHERE petid={} AND senttime={} AND BINARY charname=BINARY '{}' FOR UPDATE",
			petid, senttime, escaped), false);
		if (!locked.Success()) return Unavailable("Cannot read petitions.");
		if (!locked.RowCount())
			return Response::Error(404, "missing", "Matching open petition not found for this character.");
		if (locked.RowCount() != 1)
			return Conflict("More than one petition matches this ID and time. Refresh and review it.");
		auto row = locked.begin();
		int64_t dib_num = 0;
		if (!DbInt(row[0], dib_num) || dib_num <= 0)
			return Unavailable("Cannot read petition record.");
		const std::string dib = row[0];

		if (answer) {
			const std::string to = MailTo(world_short_name, name);
			auto sent = ctx.db.QueryDatabase(fmt::format(
				"INSERT INTO mail(`charid`,`timestamp`,`from`,`subject`,`body`,`to`,`status`) "
				"VALUES({},UNIX_TIMESTAMP(),'Support','Re: your petition','{}','{}',1)",
				character, ctx.db.Escape(message), ctx.db.Escape(to)), false);
			if (!sent.Success() || sent.RowsAffected() != 1 || !sent.LastInsertedID())
				return Unavailable("Could not deliver the reply.");
			const uint64_t mail_id = sent.LastInsertedID();
			entry.after = Dump({{"character", character}, {"petid", petid}, {"senttime", senttime},
				{"mail_id", mail_id}, {"from", "Support"}, {"subject", "Re: your petition"}, {"to", to}});
			return Ok({{"message", "Reply sent. The petition remains open."}, {"mail_id", mail_id}});
		}

		int64_t checkouts = 0, ischeckedout = 0;
		if (!DbInt(row[2], checkouts) || !DbInt(row[3], ischeckedout))
			return Unavailable("Cannot read petition checkout state.");
		if (checkouts > 0 || ischeckedout != 0)
			return Conflict("This petition is checked out in game. Close it from the game first.");
		entry.before = Dump({{"dib", dib}, {"petid", std::to_string(petid)}, {"senttime", std::to_string(senttime)},
			{"charname", name}, {"zone", row[1] ? row[1] : ""}, {"checkouts", row[2] ? row[2] : ""},
			{"text", row[4] ? row[4] : ""}});
		auto removed = ctx.db.QueryDatabase(fmt::format("DELETE FROM petitions WHERE dib={}", dib_num), false);
		if (!removed.Success() || removed.RowsAffected() != 1)
			return Unavailable("Could not close the petition.");
		return Ok({{"message", "Petition closed."}});
	};

	auto response = change();
	if (response.status != 200) {
		ctx.db.TransactionRollbackStrict();
		entry.result = response.status >= 500 ? "failed" : "denied";
		entry.before.reset();
		entry.after.reset();
		if (!ctx.store->WriteAudit(entry))
			return Unavailable("Petition update unavailable. Check the audit log before retrying.");
		return response;
	}
	if (!ctx.store->WriteAudit(entry)) {
		ctx.db.TransactionRollbackStrict();
		return Unavailable("Petition update unavailable. Check the audit log before retrying.");
	}
	if (!ctx.db.TransactionCommitStrict().Success())
		return Unavailable("Petition update did not commit. Refresh before retrying.");
	return response;
}
} // namespace

http::Response RepairPetitionsAnswer(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	const std::string& world_short_name)
{
	return Write(ctx, input, std::move(entry), true, world_short_name);
}

http::Response RepairPetitionsClose(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	return Write(ctx, input, std::move(entry), false, "");
}

void RegisterRepairPetitions(http::Router& router, Services& s, const EQEmuConfig* config)
{
	const std::string short_name = config ? config->ShortName : "";
	router.AddSession("GET", "repair/petitions", auth::kPlayersRead, [&s](Request& req, Reply reply) {
		const auto character = req.QueryParam("character");
		if (!character) return reply(Invalid("Select a character."));
		json input = {{"character", *character}};
		s.workers.Then<Response>(s.loop, [input = std::move(input)](WorkerContext& ctx) {
			return RepairPetitionsList(ctx, input);
		}, reply);
	});
	for (bool answer : {true, false}) {
		router.AddSession("POST", answer ? "repair/petitions/answer" : "repair/petitions/close",
			auth::kPlayersManage | auth::kPlayersRead,
			[&s, answer, short_name](Request& req, Reply reply) {
				auto body = BodyObject(req, reply);
				if (!body) return;
				const auto reason = StringField(*body, "reason").value_or("");
				if (!ReasonText(reason))
					return reply(Invalid("Provide a reason of 1 to 200 bytes without control characters."));
				auto entry = Actor(req, answer ? "repair.petitions.answer" : "repair.petitions.close", reason);
				s.workers.Then<Response>(s.loop, [input = std::move(*body), entry, answer, short_name](WorkerContext& ctx) {
					return answer ? RepairPetitionsAnswer(ctx, input, entry, short_name)
					              : RepairPetitionsClose(ctx, input, entry);
				}, [&s, answer, reply](Response result) {
					if (result.status != 200 || answer) return reply(std::move(result));
					const auto note = [reply, body = std::move(result.body)](bool unconfirmed) {
						auto j = json::parse(body, nullptr, false);
						if (!j.is_object()) j = json::object();
						std::string text = j.value("message", std::string("Petition closed."));
						if (unconfirmed) text += " Zones will show the petition until they next re-read.";
						j["message"] = text;
						reply(Ok(j));
					};
					if (!s.world || !s.world->Connected()) return note(true);
					s.world->Request("petitions.refresh", json::object(),
						[note](WorldLink::Result r) {
							note(!r.answered || r.status != protocol::Status::Ok);
						}, 5000);
				});
			});
	}
}

} // namespace hs::control::api
