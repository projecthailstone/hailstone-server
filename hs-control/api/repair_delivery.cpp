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
// Player support repairs: Send a parcel or a mail message to a character.
// Parcels and mail are rows the game reads later, so the character may be online: no offline check. The
// character row is locked FOR UPDATE, which also serialises HS Control sends to the same character.
#include "hs-control/api/repair.h"
#include "hs-control/api/transactional.h"
#include "common/content_feed.h"
#include "common/eqemu_config.h"
#include "common/hs_audit.h"
#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <string_view>
#include <vector>

namespace hs::control::api {
namespace {
using http::Response;

// money parcel: item 99990 (PARCEL_MONEY_ITEM_ID), quantity is copper (zone/parcels.cpp, zone/gm_commands/parcels.cpp).
constexpr uint32_t kParcelMoneyItemId = 99990;
constexpr int64_t kParcelBeginSlot = 1; // PARCEL_BEGIN_SLOT
constexpr int64_t kParcelDefaultLimit = 50; // Parcel:ParcelMaxItems rule default (common/ruletypes.h)

Response Invalid(const std::string& message) { return Response::Error(400, "invalid", message); }
Response Conflict(const std::string& message) { return Response::Error(409, "conflict", message); }
Response NotFound(const std::string& message) { return Response::Error(404, "missing", message); }
Response ParcelUnavailable() { return Response::Error(503, "unavailable", "Parcel delivery unavailable. Refresh before retrying."); }
Response MailUnavailable() { return Response::Error(503, "unavailable", "Mail delivery unavailable. Refresh before retrying."); }

bool ReasonText(const std::string& s)
{
	return !s.empty() && s.size() <= 200 && s.find_first_not_of(' ') != std::string::npos &&
		std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

// 1..max bytes (or 0..max when min is 0), printable plus spaces, not blank when min is 1.
bool ShortText(const std::string& s, size_t min, size_t max)
{
	return s.size() >= min && s.size() <= max &&
		(min == 0 || s.find_first_not_of(' ') != std::string::npos) &&
		std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

// Mail body: newlines (and tab) are allowed here, nowhere else. Other controls are refused.
bool BodyText(const std::string& s)
{
	return !s.empty() && s.size() <= 1024 &&
		std::none_of(s.begin(), s.end(), [](unsigned char c) {
			return (c < 32 && c != '\n' && c != '\r' && c != '\t') || c == 127;
		});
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

bool DbInt(const char* text, int64_t& out)
{
	if (!text) return false;
	const std::string_view view(text);
	const auto parsed = std::from_chars(view.data(), view.data() + view.size(), out);
	return parsed.ec == std::errc{} && parsed.ptr == view.data() + view.size();
}

std::string Quote(Database& db, const std::string& text)
{
	return "'" + db.Escape(text) + "'";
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

// Lock the character row in the transaction. nullptr (no refusal) fills name_out for the mail "to" field.
std::optional<Response> LockCharacter(WorkerContext& ctx, uint32_t character, Response unavailable,
	std::string* name_out = nullptr)
{
	auto owner = ctx.db.QueryDatabase(fmt::format(
		"SELECT name FROM character_data WHERE id={} AND deleted_at IS NULL FOR UPDATE", character), false);
	if (!owner.Success()) return unavailable;
	if (!owner.RowCount()) return NotFound("Character not found.");
	if (owner.RowCount() != 1 || !owner.begin()[0]) return unavailable;
	if (name_out) *name_out = owner.begin()[0];
	return std::nullopt;
}

struct ParcelRequest {
	uint32_t character = 0;
	uint32_t item_id = 0;
	int64_t quantity = 0; // copper for money parcels, stack count or charges otherwise
	bool money = false;
	std::string from;
	std::string note;
	std::string reason;
};

std::string ParseParcel(const json& input, ParcelRequest& req)
{
	if (!input.is_object()) return "Check the character, parcel fields and reason.";
	for (auto it = input.begin(); it != input.end(); ++it) {
		const auto& key = it.key();
		if (key != "character" && key != "item_id" && key != "quantity" && key != "platinum" &&
		    key != "from" && key != "note" && key != "reason")
			return "Unknown parcel field. Check the parcel fields.";
	}
	int64_t character = 0;
	if (!ReadInt(input, "character", 1, INT32_MAX, character)) return "Check the character.";
	req.character = static_cast<uint32_t>(character);
	const auto reason = StringField(input, "reason");
	if (!reason || !ReasonText(*reason)) return "Provide a reason of up to 200 bytes.";
	req.reason = *reason;
	const auto from = StringField(input, "from");
	if (!from || !ShortText(*from, 1, 64)) return "Check the sender name (1 to 64 bytes, no line breaks).";
	req.from = *from;
	const auto note = StringField(input, "note");
	if (!note || !ShortText(*note, 0, 1024)) return "Check the parcel note (up to 1024 bytes).";
	req.note = *note;
	if (input.contains("platinum")) {
		// Money by platinum: no item fields beside it, 1 platinum is 1000 copper.
		if (input.contains("item_id") || input.contains("quantity"))
			return "Send money with platinum alone, or an item with its ID and quantity.";
		int64_t platinum = 0;
		if (!ReadInt(input, "platinum", 1, INT32_MAX / 1000, platinum))
			return "Check the platinum amount.";
		req.item_id = kParcelMoneyItemId;
		req.quantity = platinum * 1000;
		req.money = true;
		return {};
	}
	int64_t item_id = 0, quantity = 0;
	if (!ReadInt(input, "item_id", 1, INT32_MAX, item_id) ||
	    !ReadInt(input, "quantity", 1, INT32_MAX, quantity))
		return "Check the item and quantity.";
	req.item_id = static_cast<uint32_t>(item_id);
	req.quantity = quantity;
	req.money = req.item_id == kParcelMoneyItemId;
	return {};
}

struct ContentItem {
	bool readable = false;
	bool found = false;
	bool retired = false;
	int64_t stackable = 0;
	int64_t stacksize = 0;
	int64_t maxcharges = 0;
};

// Read through the content database, before the player transaction (docs/server/databases.md). A retired
// item has no row in items any more: the content journal (hs_content_feed, domain 16 = items) keeps its
// tombstone, which is how the refusal below recognises it instead of reporting it as merely unknown.
ContentItem ReadContentItem(WorkerContext& ctx, uint32_t item_id)
{
	ContentItem item;
	if (!ctx.ContentReady()) return item;
	auto& content = ctx.Content();
	auto found = content.QueryDatabase(fmt::format(
		"SELECT stackable,stacksize,maxcharges FROM items WHERE id={} LIMIT 2", item_id), false);
	if (!found.Success() || found.RowCount() > 1) return item;
	if (found.RowCount() == 1) {
		auto row = found.begin();
		if (!DbInt(row[0], item.stackable) || !DbInt(row[1], item.stacksize) || !DbInt(row[2], item.maxcharges))
			return item;
		item.readable = true;
		item.found = true;
		return item;
	}
	auto feed = content.QueryDatabase(fmt::format(
		"SELECT deleted FROM hs_content_feed WHERE domain={} AND row_key='{}' LIMIT 2",
		static_cast<int>(hs::content::kDomainItems), item_id), false);
	if (!feed.Success() || feed.RowCount() > 1) return item;
	if (feed.RowCount() == 1) {
		if (!feed.begin()[0]) return item;
		if (std::string_view(feed.begin()[0]) == "1") {
			item.readable = true;
			item.retired = true;
		}
		return item; // a live journal row with no item row cannot be reconciled here: unreadable
	}
	item.readable = true;
	return item;
}

struct ParcelLimit {
	bool readable = false;
	int64_t limit = kParcelDefaultLimit;
};

// Parcel:ParcelMaxItems, read the way other handlers read rules (the smallest stored value, as in the
// mercenary handler); the rule default applies when no ruleset stores it.
ParcelLimit ReadParcelLimit(WorkerContext& ctx)
{
	ParcelLimit limit;
	auto rows = ctx.db.QueryDatabase(
		std::string("SELECT rule_value FROM rule_values WHERE rule_name='Parcel:ParcelMaxItems'"), false);
	if (!rows.Success()) return limit;
	if (!rows.RowCount()) {
		limit.readable = true;
		return limit;
	}
	int64_t smallest = INT64_MAX;
	for (auto row = rows.begin(); row != rows.end(); ++row) {
		int64_t value = 0;
		if (!DbInt(row[0], value)) return limit;
		smallest = std::min(smallest, value);
	}
	limit.readable = true;
	limit.limit = smallest;
	return limit;
}

struct MailRequest {
	uint32_t character = 0;
	std::string from;
	std::string subject;
	std::string body;
	std::string reason;
};

std::string ParseMail(const json& input, MailRequest& req)
{
	if (!input.is_object()) return "Check the character, mail fields and reason.";
	for (auto it = input.begin(); it != input.end(); ++it) {
		const auto& key = it.key();
		if (key != "character" && key != "from" && key != "subject" && key != "body" && key != "reason")
			return "Unknown mail field. Check the mail fields.";
	}
	int64_t character = 0;
	if (!ReadInt(input, "character", 1, INT32_MAX, character)) return "Check the character.";
	req.character = static_cast<uint32_t>(character);
	const auto reason = StringField(input, "reason");
	if (!reason || !ReasonText(*reason)) return "Provide a reason of up to 200 bytes.";
	req.reason = *reason;
	const auto from = StringField(input, "from");
	if (!from || !ShortText(*from, 1, 64)) return "Check the sender name (1 to 64 bytes, no line breaks).";
	req.from = *from;
	const auto subject = StringField(input, "subject");
	if (!subject || !ShortText(*subject, 1, 100)) return "Check the subject (1 to 100 bytes, no line breaks).";
	req.subject = *subject;
	const auto body = StringField(input, "body");
	if (!body || !BodyText(*body)) return "Check the message (1 to 1024 bytes).";
	req.body = *body;
	return {};
}

// The "to" a UCS client mail row carries: "SOE.EQ.<world short name>.<character name>" (ucs/clientlist.cpp
// ProcessMailTo, with GetMailPrefix()), from the locked character row's own name. Without a usable short
// name the plain character name is stored, as quest mail reaches UCS with no recipient string at all.
std::string MailTo(const std::string& world_short_name, const std::string& character_name)
{
	if (!world_short_name.empty() &&
	    world_short_name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos)
		return "SOE.EQ." + world_short_name + "." + character_name;
	return character_name;
}
} // namespace

http::Response RepairParcel(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	if (!ctx.connected || !ctx.store) return ParcelUnavailable();
	ParcelRequest req;
	const std::string error = ParseParcel(input, req);
	const bool parsed = error.empty();
	ContentItem item;
	ParcelLimit limit;
	if (parsed) {
		entry.target_key = std::to_string(req.character);
		entry.message = fmt::format("character {} item {} quantity {}: {}",
			req.character, req.item_id, req.quantity, req.reason);
		// Content and the limit rule are read before the player transaction takes any lock.
		item = ReadContentItem(ctx, req.item_id);
		limit = ReadParcelLimit(ctx);
	}
	if (!ctx.db.TransactionBeginStrict().Success()) return ParcelUnavailable();
	const auto change = [&]() -> Response {
		if (!Transactional(ctx.db, "character_data") || !Transactional(ctx.db, "character_parcels"))
			return ParcelUnavailable();
		if (!parsed) return Invalid(error);
		if (!item.readable || !limit.readable) return ParcelUnavailable();
		if (item.retired)
			return Response::Error(400, "invalid_item", "That item has been retired and cannot be sent.");
		if (!item.found) return NotFound("Item not found.");
		if (req.money) {
			if (req.quantity < 1 || req.quantity > INT32_MAX)
				return Invalid("Check the money amount (1 copper to 2147483647 copper).");
		} else if (item.stackable != 0) {
			if (item.stacksize < 1) return ParcelUnavailable();
			if (req.quantity > item.stacksize)
				return Invalid(fmt::format("That item stacks to at most {}. Send no more than that.", item.stacksize));
		} else if (item.maxcharges > 0) {
			if (req.quantity > item.maxcharges)
				return Invalid(fmt::format("That item holds at most {} charges. Send no more than that.", item.maxcharges));
		} else if (req.quantity != 1) {
			return Invalid("That item cannot be stacked or charged. Send a quantity of 1.");
		}
		if (auto refused = LockCharacter(ctx, req.character, ParcelUnavailable())) return *refused;
		auto slots = ctx.db.QueryDatabase(fmt::format(
			"SELECT slot_id FROM character_parcels WHERE char_id={} ORDER BY slot_id FOR UPDATE", req.character), false);
		if (!slots.Success()) return ParcelUnavailable();
		std::vector<int64_t> used;
		for (auto row = slots.begin(); row != slots.end(); ++row) {
			int64_t slot = 0;
			if (!DbInt(row[0], slot)) return ParcelUnavailable();
			used.push_back(slot);
		}
		if (limit.limit < kParcelBeginSlot || static_cast<int64_t>(used.size()) >= limit.limit)
			return Conflict("That character's mailbox is full. Ask them to collect a parcel first.");
		// The next free slot in 1..limit, as GetNextFreeParcelSlot finds it (zone/parcels.cpp).
		int64_t slot = kParcelBeginSlot;
		for (const int64_t taken : used) {
			if (taken < slot) continue;
			if (taken > slot) break;
			++slot;
		}
		if (slot > limit.limit)
			return Conflict("That character's mailbox is full. Ask them to collect a parcel first.");
		auto inserted = ctx.db.QueryDatabase(fmt::format(
			"INSERT INTO character_parcels(char_id,item_id,aug_slot_1,aug_slot_2,aug_slot_3,aug_slot_4,aug_slot_5,"
			"aug_slot_6,slot_id,quantity,evolve_amount,from_name,note,sent_date) VALUES({},{},0,0,0,0,0,0,{},{},0,{},{},NOW())",
			req.character, req.item_id, slot, req.quantity, Quote(ctx.db, req.from), Quote(ctx.db, req.note)), false);
		if (!inserted.Success()) {
			const bool duplicate = inserted.ErrorNumber() == 1062 ||
				inserted.ErrorMessage().find("Duplicate entry") != std::string::npos;
			if (duplicate) return Conflict("That parcel slot was just taken. Try again.");
			return ParcelUnavailable();
		}
		if (inserted.RowsAffected() != 1 || !inserted.LastInsertedID()) return ParcelUnavailable();
		const uint64_t parcel_id = inserted.LastInsertedID();
		auto saved = ctx.db.QueryDatabase(fmt::format(
			"SELECT char_id,item_id,slot_id,quantity,from_name,note FROM character_parcels WHERE id={}", parcel_id), false);
		if (!saved.Success() || saved.RowCount() != 1) return ParcelUnavailable();
		auto row = saved.begin();
		int64_t saved_character = 0, saved_item = 0, saved_slot = 0, saved_quantity = 0;
		if (!DbInt(row[0], saved_character) || !DbInt(row[1], saved_item) || !DbInt(row[2], saved_slot) ||
		    !DbInt(row[3], saved_quantity) || !row[4] || !row[5] ||
		    saved_character != req.character || saved_item != req.item_id || saved_slot != slot ||
		    saved_quantity != req.quantity || std::string(row[4]) != req.from || std::string(row[5]) != req.note)
			return ParcelUnavailable();
		entry.after = Dump({{"character", req.character}, {"item_id", req.item_id}, {"quantity", req.quantity},
			{"slot_id", slot}, {"parcel_id", parcel_id}});
		entry.message = fmt::format("character {} item {} quantity {} slot {} parcel {}: {}",
			req.character, req.item_id, req.quantity, slot, parcel_id, req.reason);
		const std::string message = req.money
			? fmt::format("Parcel sent: {} copper to character #{} in slot {}. The character will see it at a parcel merchant.",
				req.quantity, req.character, slot)
			: fmt::format("Parcel sent: item #{} x{} to character #{} in slot {}. The character will see it at a parcel merchant.",
				req.item_id, req.quantity, req.character, slot);
		return Ok({{"message", message}, {"character", req.character}, {"item_id", req.item_id},
			{"quantity", req.quantity}, {"slot_id", slot}, {"parcel_id", parcel_id}});
	};
	auto response = change();
	if (response.status != 200) {
		ctx.db.TransactionRollbackStrict();
		entry.result = response.status >= 500 ? "failed" : "denied";
		entry.after.reset();
		if (!ctx.store->WriteAudit(entry)) return ParcelUnavailable();
		return response;
	}
	if (!ctx.store->WriteAudit(entry)) {
		ctx.db.TransactionRollbackStrict();
		return ParcelUnavailable();
	}
	if (!ctx.db.TransactionCommitStrict().Success()) return ParcelUnavailable();
	return response;
}

http::Response RepairMail(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	const std::string& world_short_name)
{
	if (!ctx.connected || !ctx.store) return MailUnavailable();
	MailRequest req;
	const std::string error = ParseMail(input, req);
	const bool parsed = error.empty();
	if (parsed) {
		entry.target_key = std::to_string(req.character);
		entry.message = fmt::format("character {}: {}", req.character, req.reason);
	}
	if (!ctx.db.TransactionBeginStrict().Success()) return MailUnavailable();
	const auto change = [&]() -> Response {
		if (!Transactional(ctx.db, "character_data") || !Transactional(ctx.db, "mail"))
			return MailUnavailable();
		if (!parsed) return Invalid(error);
		std::string name;
		if (auto refused = LockCharacter(ctx, req.character, MailUnavailable(), &name)) return *refused;
		const std::string to = MailTo(world_short_name, name);
		// The row ucs/database.cpp SendMail writes: charid, timestamp, from, subject, body, to, status 1.
		auto inserted = ctx.db.QueryDatabase(fmt::format(
			"INSERT INTO mail (`charid`,`timestamp`,`from`,`subject`,`body`,`to`,`status`) "
			"VALUES({},UNIX_TIMESTAMP(),{},{},{},{},1)",
			req.character, Quote(ctx.db, req.from), Quote(ctx.db, req.subject),
			Quote(ctx.db, req.body), Quote(ctx.db, to)), false);
		if (!inserted.Success() || inserted.RowsAffected() != 1 || !inserted.LastInsertedID())
			return MailUnavailable();
		const uint64_t mail_id = inserted.LastInsertedID();
		auto saved = ctx.db.QueryDatabase(fmt::format(
			"SELECT charid,`from`,subject,body,`to`,status FROM mail WHERE msgid={}", mail_id), false);
		if (!saved.Success() || saved.RowCount() != 1) return MailUnavailable();
		auto row = saved.begin();
		int64_t saved_character = 0, saved_status = 0;
		if (!DbInt(row[0], saved_character) || !DbInt(row[5], saved_status) || !row[1] || !row[2] || !row[3] || !row[4] ||
		    saved_character != req.character || std::string(row[1]) != req.from ||
		    std::string(row[2]) != req.subject || std::string(row[3]) != req.body ||
		    std::string(row[4]) != to || saved_status != 1)
			return MailUnavailable();
		// The audit entry holds ids and the reason; the mail body is never written to it.
		entry.after = Dump({{"character", req.character}, {"mail_id", mail_id},
			{"from", req.from}, {"subject", req.subject}, {"to", to}});
		entry.message = fmt::format("character {} mail {}: {}", req.character, mail_id, req.reason);
		return Ok({{"message", fmt::format("Mail sent to character #{}. If the player is online, they will see it when they next open their mailbox.", req.character)},
			{"character", req.character}, {"mail_id", mail_id}, {"to", to}});
	};
	auto response = change();
	if (response.status != 200) {
		ctx.db.TransactionRollbackStrict();
		entry.result = response.status >= 500 ? "failed" : "denied";
		entry.after.reset();
		if (!ctx.store->WriteAudit(entry)) return MailUnavailable();
		return response;
	}
	if (!ctx.store->WriteAudit(entry)) {
		ctx.db.TransactionRollbackStrict();
		return MailUnavailable();
	}
	if (!ctx.db.TransactionCommitStrict().Success()) return MailUnavailable();
	return response;
}

void RegisterRepairDelivery(http::Router& router, Services& s, const EQEmuConfig* config)
{
	const std::string short_name = config ? config->ShortName : "";
	router.AddSession("POST", "repair/parcel", auth::kPlayersManage | auth::kPlayersRead,
		[&s](http::Request& req, http::Reply reply) {
			const auto body = BodyObject(req, reply);
			if (!body) return;
			const auto reason = StringField(*body, "reason").value_or("");
			if (!ReasonText(reason))
				return reply(Invalid("Provide a reason of up to 200 bytes."));
			auto entry = Actor(req, "repair.parcel.send", "character_parcels", reason);
			s.workers.Then<Response>(s.loop, [input = std::move(*body), entry](WorkerContext& ctx) {
				return RepairParcel(ctx, input, entry);
			}, reply);
		});
	router.AddSession("POST", "repair/mail", auth::kPlayersManage | auth::kPlayersRead,
		[&s, short_name](http::Request& req, http::Reply reply) {
			const auto body = BodyObject(req, reply);
			if (!body) return;
			const auto reason = StringField(*body, "reason").value_or("");
			if (!ReasonText(reason))
				return reply(Invalid("Provide a reason of up to 200 bytes."));
			auto entry = Actor(req, "repair.mail.send", "mail", reason);
			s.workers.Then<Response>(s.loop, [input = std::move(*body), entry, short_name](WorkerContext& ctx) {
				return RepairMail(ctx, input, entry, short_name);
			}, reply);
		});
}

} // namespace hs::control::api
