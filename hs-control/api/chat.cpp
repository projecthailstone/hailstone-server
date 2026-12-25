#include "hs-control/api/chat.h"
#include "hs-control/api/transactional.h"
#include "common/mysql_stmt.h"
#include "common/hs_live_ops.h"
#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <utility>

namespace hs::control::api {
namespace {
using http::Response;

Response Invalid()
{
	return Response::Error(400, "invalid", "Check the chat selection, fields and reason.");
}

Response Conflict(const json* current = nullptr)
{
	auto response = Response::Error(409, "conflict", "Chat record changed or missing. Refresh and review the selection.");
	if (current) {
		auto body = json::parse(response.body);
		body["error"]["details"]["current"] = *current;
		response.body = body.dump(-1, ' ', false, json::error_handler_t::replace);
	}
	return response;
}

Response Unavailable()
{
	return Response::Error(503, "unavailable", "Chat database operation unavailable. Refresh before retrying.");
}

bool Text(const std::string& value, size_t limit)
{
	return value.size() <= limit && std::none_of(value.begin(), value.end(), [](unsigned char c) {
		return c < 32 || c == 127;
	});
}

constexpr auto letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

bool ValidFields(const json& fields, const std::string& mode)
{
	if (!fields.is_object() || fields.size() != (mode == "channels" ? 3 : 1)) return false;
	if (mode == "saylinks") {
		const auto phrase = StringField(fields, "phrase").value_or("");
		return !phrase.empty() && Text(phrase, 64) && phrase.front() != ' ' && phrase.back() != ' ';
	}
	const auto name = StringField(fields, "name").value_or("");
	if (name.empty() || name.size() > 64 || name.find_first_of(letters) != 0 ||
	    name.find_first_not_of(std::string(letters) + "0123456789_") != std::string::npos) return false;
	if (mode == "reserved") return true;
	const auto owner = StringField(fields, "owner").value_or("");
	if (owner != "*System*" && (owner.empty() || owner.size() > 64 || owner.find_first_not_of(letters) != std::string::npos))
		return false;
	const auto status = StringField(fields, "minstatus").value_or("");
	uint32_t number;
	return status == "-1" || status == "-2" ||
	       (live::Number(status, number) && number <= 250 && status == std::to_string(number));
}

// Passwords stay in the database, even for the optimistic concurrency check.
// Metadata edits never write the password column.
struct Source {
	std::string table;
	std::string key;
	std::string columns;
};

json Row(MySQLRequestResult& result, MySQLRequestRow& row, const Source& source, bool single)
{
	const auto field = [&](int i) -> std::string {
		if (!row[i]) return {};
		// LengthOfColumn caches the first row. Use only for single-row comparisons.
		return single ? std::string(row[i], result.LengthOfColumn(i)) : std::string(row[i]);
	};
	json item = {{"id", field(0)}, {source.key, field(1)}};
	if (source.table == "chatchannels") {
		item["owner"] = field(2);
		item["minstatus"] = field(3);
		item["protected"] = field(4) == "1";
		if (!single) item["ownerId"] = field(5);
	}
	return item;
}

Response Read(Database& db, const Source& source, const json& input)
{
	const auto q = StringField(input, "q");
	const auto page = StringField(input, "offset");
	const auto filter = StringField(input, "filter");
	uint32_t offset = 0;
	if (!filter || !q || !Text(*q, 64) || !page || (!page->empty() && !live::Number(*page, offset))) return Invalid();
	const bool exact = input.contains("exactId");
	uint32_t exactId = 0;
	if (exact) {
		const auto raw = StringField(input, "exactId");
		if (!raw || !live::Number(*raw, exactId) || !exactId || std::to_string(exactId) != *raw ||
		    !q->empty() || !filter->empty() || offset) return Invalid();
	}
	const bool channel = source.table == "chatchannels";
	const bool owners = source.table == "character_data";
	auto columns = source.columns;
	if (channel) {
		// One exact, active character is required by Write. Do not multiply
		// rows or attribute an ambiguous owner to an arbitrary character.
		columns += ",(SELECT CASE WHEN COUNT(*)=1 THEN MIN(c.id) END FROM character_data c "
		           "WHERE c.name=BINARY t.owner AND c.deleted_at IS NULL AND BINARY t.owner<>'*System*') AS owner_id";
	}
	auto sql = fmt::format("SELECT {} FROM {} t WHERE 1", columns, source.table);
	if (owners) {
		if (!filter->empty() || q->find_first_not_of(' ') == std::string::npos) return Invalid();
		sql += " AND t.deleted_at IS NULL";
	} else if (*filter == "duplicates") {
		const auto same = source.table == "saylink" ? "d.phrase=t.phrase" : "LOWER(d.name)=LOWER(t.name)";
		sql += fmt::format(" AND EXISTS(SELECT 1 FROM {} d WHERE {} AND d.id<>t.id)", source.table, same);
	} else if (*filter == "conflicts" && source.table != "saylink") {
		const auto other = channel ? "chatchannel_reserved_names" : "chatchannels";
		sql += fmt::format(" AND EXISTS(SELECT 1 FROM {} d WHERE LOWER(CONVERT(d.name USING utf8mb4))="
		                   "LOWER(CONVERT(t.name USING utf8mb4)))", other);
	} else if (!filter->empty()) {
		if (!channel) return Invalid();
		if (*filter == "secured") sql += " AND OCTET_LENGTH(t.password)>0";
		else if (*filter == "open") sql += " AND COALESCE(OCTET_LENGTH(t.password),0)=0";
		else if (*filter == "system") sql += " AND BINARY t.owner='*System*'";
		else if (*filter == "player" || *filter == "missing") sql += " AND BINARY COALESCE(t.owner,'')<>'*System*'";
		else if (*filter == "staff") sql += " AND t.minstatus>0";
		else return Invalid();
	}
	if (owners) {
		const auto term = db.Escape(*q);
		sql += fmt::format(" AND (LOCATE('{}',t.{})>0", term, source.key);
		uint32_t id;
		if (live::Number(*q, id)) sql += fmt::format(" OR t.id={}", id);
		sql += ")";
	} else {
		const auto space = " \t\n\v\f\r";
		const auto first = q->find_first_not_of(space);
		if (first != std::string::npos) {
			const auto term = db.Escape(q->substr(first, q->find_last_not_of(space) - first + 1));
			sql += fmt::format(" AND (t.{} LIKE '%{}%'", source.key, term);
			if (channel) sql += fmt::format(" OR t.owner LIKE '%{}%'", term);
			sql += fmt::format(" OR CAST(t.id AS CHAR) LIKE '%{}%')", term);
		}
	}
	if (exact) sql += fmt::format(" AND t.id={}", exactId);
	if (*filter == "missing") sql += " HAVING owner_id IS NULL";

	std::string total;
	if (!owners) {
		auto count = db.QueryDatabase(fmt::format("SELECT COUNT(*) FROM ({}) matches", sql));
		if (!count.Success() || count.RowCount() != 1) return Unavailable();
		auto row = count.begin();
		if (!row[0]) return Unavailable();
		total = row[0];
	}

	auto result = db.QueryDatabase(sql + fmt::format(" ORDER BY t.id LIMIT 51 OFFSET {}", offset));
	if (!result.Success()) return Unavailable();
	json rows = json::array();
	for (auto r = result.begin(); r != result.end() && rows.size() < 50; ++r) rows.push_back(Row(result, r, source, false));
	json body = {{"rows", rows}, {"more", result.RowCount() > 50}};
	if (!owners) body["total"] = total;
	return Ok(body);
}

bool SetChannelPassword(Database& db, uint32_t id, const std::string& value)
{
	try
	{
		auto update = db.Prepare("UPDATE chatchannels SET password=? WHERE id=?");
		auto options = update.GetOptions();
		options.sensitive = true;
		update.SetOptions(options);
		update.Execute({value, id});

		auto verify = db.Prepare(
			"SELECT id FROM chatchannels WHERE id=? AND BINARY password=BINARY ?");
		options = verify.GetOptions();
		options.sensitive = true;
		options.buffer_results = true;
		verify.SetOptions(options);
		auto result = verify.Execute({id, value});
		return result.RowCount() == 1;
	}
	catch (...)
	{
		return false;
	}
}

Response Write(WorkerContext& ctx, const Source& source, const json& input, hs::audit::Entry entry)
{
	const bool confirm_system_delete = input.contains("confirmSystemDelete");
	const bool confirm_protected_delete = input.contains("confirmProtectedDelete");
	const bool has_password_mode = input.contains("passwordMode");
	const bool has_new_password = input.contains("newPassword");
	std::string password_mode, new_password;
	if (has_password_mode) {
		if (!input.at("passwordMode").is_string()) return Invalid();
		password_mode = input.at("passwordMode").get<std::string>();
		if (password_mode != "replace" && password_mode != "clear") return Invalid();
	}
	if (has_new_password != (password_mode == "replace")) return Invalid();
	if (has_new_password) {
		if (!input.at("newPassword").is_string()) return Invalid();
		new_password = input.at("newPassword").get<std::string>();
		if (new_password.empty() || !Text(new_password, 64) ||
		    new_password.find(' ') != std::string::npos) return Invalid();
	}
	const size_t expected_size = 4u + (confirm_system_delete ? 1u : 0u) + (confirm_protected_delete ? 1u : 0u) +
		(has_password_mode ? 1u : 0u) + (has_new_password ? 1u : 0u);
	if (input.size() != expected_size || !input.contains("after") ||
	    !entry.admin_id.value_or(0) || entry.admin_name.empty())
		return Invalid();
	const auto& before = input.at("before");
	const auto& after = input.at("after");
	const auto mode = input.at("mode").get<std::string>();
	const auto reason = StringField(input, "reason").value_or("");
	const bool channel = mode == "channels";
	const bool create = before.is_null();
	const bool remove = after.is_null();
	if (confirm_system_delete && (!channel || !remove || !input.at("confirmSystemDelete").is_boolean() ||
	                              !input.at("confirmSystemDelete").get<bool>())) return Invalid();
	if (confirm_protected_delete && (!channel || !remove || !input.at("confirmProtectedDelete").is_boolean() ||
	                                 !input.at("confirmProtectedDelete").get<bool>())) return Invalid();
	if (has_password_mode && (!channel || remove || (create && password_mode == "clear"))) return Invalid();
	if (has_new_password && reason.find(new_password) != std::string::npos) return Invalid();
	uint32_t id = 0;
	if (!Text(reason, 240) || reason.find_first_not_of(' ') == std::string::npos ||
	    (create && remove) || (!remove && !ValidFields(after, mode))) return Invalid();
	if (!create && (!before.is_object() || before.size() != (channel ? 5 : 2) ||
	    !live::Number(StringField(before, "id").value_or(""), id) || !id || id > INT32_MAX ||
	    (channel && (!before.contains("protected") || !before.at("protected").is_boolean())))) return Invalid();

	auto& db = ctx.db;
	if (!ctx.store || !db.TransactionBeginStrict().Success()) return Unavailable();
	const auto abort = [&](Response response) {
		db.TransactionRollbackStrict();
		return response;
	};
	if (!Transactional(db, source.table)) return abort(Unavailable());
	const auto select = [&]() {
		return db.QueryDatabase(fmt::format("SELECT {} FROM {} WHERE id={} FOR UPDATE", source.columns, source.table, id), false);
	};
	if (!create) {
		auto current = select();
		if (!current.Success()) return abort(Unavailable());
		if (current.RowCount() != 1) return abort(Conflict());
		const auto locked = Row(current, current.begin(), source, true);
		if (locked != before) return abort(Conflict(remove ? nullptr : &locked));
		if (password_mode == "clear" && locked.at("protected") != true)
			return abort(Response::Error(409, "password", "Channel is not password-protected."));
		if (remove && channel) {
			if (locked.at("protected") == true) {
				if (!confirm_protected_delete)
					return abort(Response::Error(409, "protected", "Confirm deletion of this password-protected channel."));
			} else if (confirm_protected_delete) return abort(Invalid());
			if (locked.at("owner") == "*System*") {
				if (!confirm_system_delete)
					return abort(Response::Error(400, "confirmation", "Confirm deletion of this system-owned channel."));
			} else if (confirm_system_delete) return abort(Invalid());
		}
	}

	std::string sql;
	json saved = after;
	bool metadata_changed = true;
	if (remove) {
		sql = fmt::format("DELETE FROM {} WHERE id={}", source.table, id);
	} else {
		const auto value = db.Escape(after.at(source.key).get<std::string>());
		// UCS treats channel names case-insensitively. Keep the channel and
		// reservation namespaces disjoint, even on case-sensitive installations.
		// Saylinks use their own phrase collation and index.
		const auto match = mode == "saylinks" ? fmt::format("phrase='{}'", value) :
		                                       fmt::format("LOWER(name)=LOWER('{}')", value);
		auto duplicates = db.QueryDatabase(fmt::format(
			"SELECT id FROM {} WHERE {} AND id<>{} LIMIT 1 FOR UPDATE", source.table, match, id), false);
		if (!duplicates.Success()) return abort(Unavailable());
		if (duplicates.RowCount()) return abort(Response::Error(409, "duplicate", "This name or phrase already exists."));
		if (mode != "saylinks") {
			const std::string other = channel ? "chatchannel_reserved_names" : "chatchannels";
			if (!Transactional(db, other)) return abort(Unavailable());
			auto used = db.QueryDatabase(fmt::format(
				"SELECT id FROM {} WHERE LOWER(name)=LOWER('{}') LIMIT 1 FOR UPDATE", other, value), false);
			if (!used.Success()) return abort(Unavailable());
			if (used.RowCount()) return abort(Response::Error(409, "duplicate", "A channel or reservation already uses this name."));
		}
		auto fields = fmt::format("{}='{}'", source.key, value);
		if (channel) {
			const auto owner = after.at("owner").get<std::string>();
			if (owner != "*System*") {
				if (!Transactional(db, "character_data")) return abort(Unavailable());
				auto character = db.QueryDatabase(fmt::format(
					"SELECT id FROM character_data WHERE name='{}' AND BINARY name='{}' AND deleted_at IS NULL FOR UPDATE",
					owner, owner), false);
				if (!character.Success()) return abort(Unavailable());
				if (character.RowCount() != 1)
					return abort(Response::Error(409, "owner", "Use the exact name of one active character or *System*."));
			}
			fields += fmt::format(",owner='{}',minstatus={}", owner, after.at("minstatus").get<std::string>());
			if (create) fields += ",password=''";
			saved["protected"] = !create && before.at("protected") == true;
		}
		if (!create) {
			saved["id"] = before.at("id");
			metadata_changed = saved != before; // protected still holds the old value here
			if (!metadata_changed && !has_password_mode) return abort(Invalid());
		}
		if (has_password_mode) saved["protected"] = password_mode == "replace";
		sql = create ? fmt::format("INSERT INTO {} SET {}", source.table, fields) :
		               fmt::format("UPDATE {} SET {} WHERE id={}", source.table, fields, id);
	}

	if (metadata_changed) {
		auto result = db.QueryDatabase(sql, false);
		if (!result.Success() || result.RowsAffected() != 1) return abort(Unavailable());
		if (create) {
			if (!result.LastInsertedID() || result.LastInsertedID() > INT32_MAX) return abort(Unavailable());
			id = result.LastInsertedID();
			saved["id"] = std::to_string(id);
		}
	}
	if (has_password_mode && !SetChannelPassword(db, id, new_password)) // empty for clear
		return abort(Unavailable());
	if (!remove) {
		auto check = select();
		if (!check.Success() || check.RowCount() != 1 || Row(check, check.begin(), source, true) != saved)
			return abort(Unavailable());
	}
	if (has_password_mode) saved["passwordAction"] = password_mode;
	entry.action = "chat." + mode + (create ? ".create" : remove ? ".delete" : ".update");
	entry.target_type = source.table;
	entry.target_key = std::to_string(id);
	entry.before = Dump(before);
	entry.after = Dump(saved);
	entry.message = reason;
	if (!ctx.store->WriteAudit(entry)) return abort(Unavailable());
	if (!db.TransactionCommitStrict().Success()) return Unavailable();
	return Ok({{"message", mode == "saylinks" ? "Saylink saved. Verify affected quest links." :
		"Stored chat settings changed. Restart UCS to refresh its cached channels and reservations."}});
}
} // namespace

http::Response Chat(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	if (!ctx.connected) return Unavailable();
	if (!input.is_object()) return Invalid();
	const auto mode = StringField(input, "mode").value_or("");
	if (input.contains("exactId") && !input.contains("before") &&
	    mode != "channels" && mode != "reserved" && mode != "saylinks") return Invalid();
	if (mode == "summary" && !input.contains("before") && !input.contains("after") && !input.contains("reason")) {
		auto result = ctx.db.QueryDatabase(
			"SELECT COUNT(*),COUNT(IF(OCTET_LENGTH(password)>0,1,NULL)),COUNT(IF(BINARY owner='*System*',1,NULL)),"
			"(SELECT COUNT(*) FROM chatchannel_reserved_names),(SELECT COUNT(*) FROM saylink) FROM chatchannels");
		if (!result.Success() || result.RowCount() != 1) return Unavailable();
		auto row = result.begin();
		return Ok({{"channels",row[0]}, {"secured",row[1]}, {"system",row[2]}, {"reserved",row[3]}, {"saylinks",row[4]}});
	}
	Source source;
	if (mode == "channels") source = {"chatchannels", "name", "id,name,owner,minstatus,(OCTET_LENGTH(password)>0)"};
	else if (mode == "reserved") source = {"chatchannel_reserved_names", "name", "id,name"};
	else if (mode == "saylinks") source = {"saylink", "phrase", "id,phrase"};
	else if (mode == "owners" && !input.contains("before")) source = {"character_data", "name", "id,name"};
	else return Invalid();
	if (input.contains("before")) return Write(ctx, source, input, std::move(entry));
	if (input.contains("after") || input.contains("reason")) return Invalid();
	return Read(ctx.db, source, input);
}

http::Response ChatOwnerAccounts(WorkerContext& ctx, const json& input);
// Static review only, not compiled. Row access assumes EQEmu-style r[n] (nullptr = SQL NULL).
//
// Fixed (reproductions refer to the proposed code):
// - `accounts` -> `account`: the join targets the wrong table.
// - Two {} with one argument: q=1 breaks formatting (compile error with checked fmt).
// - q=OwnerAccount found nothing: account.name was not searched.
// - GET without q listed every active character: blank q is now rejected.
// - Result Get<>/IsNull accessors are not shown in this codebase: use row indexing.
Response ChatOwnerAccounts(WorkerContext& ctx, const json& input)
{
	const auto q = StringField(input, "q");
	if (!q || !Text(*q, 64) || q->find_first_not_of(" \t\r\n\f\v") == std::string::npos) return Invalid();
	uint32_t offset = 0;
	if (input.contains("offset")) {
		const auto page = StringField(input, "offset");
		if (!page || (!page->empty() && !live::Number(*page, offset))) return Invalid();
	}
	const auto term = ctx.db.Escape(*q);
	std::string sql = fmt::format(
		"SELECT c.id,c.name,a.id,a.name FROM character_data c"
		" LEFT JOIN account a ON c.account_id=a.id"
		" WHERE c.deleted_at IS NULL"
		" AND (LOCATE('{0}',c.name)>0 OR LOCATE('{0}',a.name)>0", term);
	uint32_t id = 0;
	if (live::Number(*q, id)) sql += fmt::format(" OR c.id={0} OR a.id={0}", id);
	sql += fmt::format(") ORDER BY c.id LIMIT 51 OFFSET {}", offset);
	auto result = ctx.db.QueryDatabase(sql);
	if (!result.Success()) return Unavailable();
	json rows = json::array();
	for (auto r = result.begin(); r != result.end() && rows.size() < 50; ++r) {
		rows.push_back({{"id", r[0] ? r[0] : ""}, {"name", r[1] ? r[1] : ""},
		                {"accountId", r[2] ? r[2] : ""}, {"accountName", r[3] ? r[3] : ""}});
	}
	return Ok({{"rows", rows}, {"more", result.RowCount() > 50}});
}

Response ChatValidate(WorkerContext& ctx, const json& input)
{
	if (!ctx.connected) return Unavailable();
	if (!input.is_object()) return Invalid();
	for (const auto& field : input) if (!field.is_string()) return Invalid();
	const auto mode = StringField(input, "mode").value_or("");
	const auto name = StringField(input, "name").value_or("");
	const auto owner = StringField(input, "owner").value_or("");
	const auto id = StringField(input, "id").value_or("");
	const bool channel = mode == "channels";
	const bool link = mode == "saylinks";
	if (!channel && !link && mode != "reserved") return Invalid();
	json fields = {{link ? "phrase" : "name", name}};
	if (channel) {
		fields["owner"] = owner;
		fields["minstatus"] = "0"; // Draft lookup only checks name and owner.
	} else if (!owner.empty()) return Invalid();
	if (!ValidFields(fields, mode)) return Invalid();

	// Check the selected row and all conflicts in one snapshot. The write
	// path independently repeats the authoritative checks under lock.
	const auto table = channel ? "chatchannels" : link ? "saylink" : "chatchannel_reserved_names";
	std::string selection, exclude;
	if (!id.empty()) {
		uint32_t key;
		if (!live::Number(id, key) || !key || key > INT32_MAX || id != std::to_string(key)) return Invalid();
		selection = fmt::format(" FROM {} WHERE id={}", table, key);
		exclude = fmt::format(" AND id<>{}", key);
	}
	const auto value = ctx.db.Escape(name);
	std::string sql;
	if (link) {
		sql = fmt::format("SELECT 0,0,(SELECT COUNT(*) FROM saylink WHERE phrase='{}'{}),1", value, exclude);
	} else {
		sql = fmt::format("SELECT (SELECT COUNT(*) FROM chatchannels WHERE LOWER(name)=LOWER('{}'){}),"
		                  "(SELECT COUNT(*) FROM chatchannel_reserved_names WHERE LOWER(name)=LOWER('{}'){}),0,",
		                  value, channel ? exclude : "", value, channel ? "" : exclude);
		if (channel && owner != "*System*") {
			sql += fmt::format("(SELECT COUNT(*)=1 FROM character_data WHERE name='{0}' AND BINARY name='{0}' "
			                   "AND deleted_at IS NULL)", ctx.db.Escape(owner));
		} else sql += "1";
	}
	auto result = ctx.db.QueryDatabase(sql + selection);
	if (!result.Success()) return Unavailable();
	if (!result.RowCount()) return Response::Error(404, "missing", "Chat record not found.");
	auto row = result.begin();
	uint32_t channels, reserved, saylinks;
	if (!live::Number(row[0], channels) || !live::Number(row[1], reserved) || !live::Number(row[2], saylinks))
		return Unavailable();
	return Ok({{"channels", channels}, {"reserved", reserved}, {"saylinks", saylinks}, {"ownerValid", row[3][0] == '1'}});
}

http::Response ChatHistory(WorkerContext& ctx, const std::string& mode, const std::string& id, const std::string& before)
{
	if (!ctx.connected) return Unavailable();
	const char* table;
	if (mode == "channels") table = "chatchannels";
	else if (mode == "reserved") table = "chatchannel_reserved_names";
	else if (mode == "saylinks") table = "saylink";
	else return Invalid();
	uint32_t key;
	if (!live::Number(id, key) || !key || key > INT32_MAX) return Invalid();
	std::string cursor;
	if (!before.empty()) {
		uint64_t n;
		const auto end = before.data() + before.size();
		const auto parsed = std::from_chars(before.data(), end, n);
		if (parsed.ec != std::errc{} || parsed.ptr != end || !n) return Invalid();
		cursor = fmt::format(" AND id<{}", n);
	}
	// Match the exact key, including deleted records. Avoid loading either snapshot.
	auto result = ctx.db.QueryDatabase(fmt::format(
		"SELECT id,`at`,admin_name,action,result,message FROM hs_audit_log "
		"WHERE target_type='{0}' AND target_key='{1}' "
		"AND action IN ('chat.{2}.create','chat.{2}.update','chat.{2}.delete'){3} ORDER BY id DESC LIMIT 26",
		table, key, mode, cursor));
	if (!result.Success()) return Unavailable();
	json rows = json::array();
	std::string last;
	for (auto r = result.begin(); r != result.end() && rows.size() < 25; ++r) {
		last = r[0];
		rows.push_back({{"id", last}, {"at", r[1] ? r[1] : ""}, {"actor", r[2] ? r[2] : ""},
		                {"action", r[3]}, {"result", r[4] ? r[4] : ""}, {"reason", r[5] ? r[5] : ""}});
	}
	return Ok({{"rows", rows}, {"next", result.RowCount() > 25 ? last : ""}});
}

http::Response SpireChatHistory(WorkerContext& ctx, const std::string& mode, const std::string& id, const std::string& before)
{
	if (!ctx.connected) return Unavailable();

	const char* events;
	if (mode == "channels") events = "'CHAT_CHANNEL_CREATE','CHAT_CHANNEL_UPDATE','CHAT_CHANNEL_DELETE'";
	else if (mode == "reserved") events = "'CHAT_RESERVED_NAME_CREATE','CHAT_RESERVED_NAME_UPDATE','CHAT_RESERVED_NAME_DELETE'";
	else if (mode == "saylinks") events = "'CHAT_SAYLINK_CREATE','CHAT_SAYLINK_UPDATE','CHAT_SAYLINK_DELETE'";
	else return Invalid();

	uint32_t key;
	if (!live::Number(id, key) || !key || key > INT32_MAX) return Invalid();

	std::string cursor;
	if (!before.empty()) {
		uint64_t n;
		const auto end = before.data() + before.size();
		const auto parsed = std::from_chars(before.data(), end, n);
		if (parsed.ec != std::errc{} || parsed.ptr != end || !n) return Invalid();
		cursor = fmt::format(" AND h.event_id<{}", n);
	}

	// One statement gives the connection check and the page the same snapshot.
	// The aggregate row survives the LEFT JOIN even when no page rows match.
	auto result = ctx.db.QueryDatabase(fmt::format(
		"SELECT g.lo,g.hi,h.event_id,h.user_id,h.event_name,h.created_at,h.reason "
		"FROM (SELECT MIN(connection_id) AS lo,MAX(connection_id) AS hi "
		"FROM hs_spire_chat_history) AS g "
		"LEFT JOIN hs_spire_chat_history AS h ON g.lo=g.hi "
		"AND h.record_kind='{0}' AND h.record_id={1} "
		"AND BINARY h.event_name IN ({2}){3} "
		"ORDER BY h.event_id DESC LIMIT 26",
		mode, key, events, cursor));

	if (!result.Success() || result.RowCount() == 0) return Unavailable();

	json rows = json::array();
	std::string last;
	for (auto r = result.begin(); r != result.end(); ++r) {
		// Both bounds are NULL for an empty archive, which is allowed.
		if (r[0] && r[1] && std::string(r[0]) != r[1]) return Unavailable();
		// A NULL event_id means no page rows; the 26th row only signals another page.
		if (!r[2] || rows.size() >= 25) break;
		last = r[2];
		rows.push_back({{"id", last}, {"at", r[5] ? r[5] : ""},
		                {"actor", fmt::format("Spire user #{}", r[3] ? r[3] : "")},
		                {"action", r[4]}, {"result", "Spire"}, {"reason", r[6] ? r[6] : ""}});
	}

	return Ok({{"rows", rows}, {"next", result.RowCount() > 25 ? last : ""}});
}

void RegisterChat(http::Router& router, Services& s)
{
	constexpr auto read = auth::kPlayersRead | auth::kLogsRead;
	router.AddSession("GET", "chat/owner-accounts", read | auth::kAdminsManage | auth::kAccountsRead,
		[&s](http::Request& req, http::Reply reply) {
			json input = json::object();
			for (const auto* key : {"q", "offset"}) input[key] = req.QueryParam(key).value_or("");
			s.workers.Then<Response>(s.loop, [input = std::move(input)](WorkerContext& ctx) {
				return api::ChatOwnerAccounts(ctx, input);
			}, reply);
		});
	router.AddSession("GET", "chat/validate", read, [&s](http::Request& req, http::Reply reply) {
		json input = json::object();
		for (const auto* key : {"mode", "id", "name", "owner"}) input[key] = req.QueryParam(key).value_or("");
		s.workers.Then<Response>(s.loop, [input = std::move(input)](WorkerContext& ctx) {
			return ChatValidate(ctx, input);
		}, reply);
	});
	router.AddSession("GET", "chat/spire-history", read | auth::kAuditRead, [&s](http::Request& req, http::Reply reply) {
		s.workers.Then<Response>(s.loop, [mode = req.QueryParam("mode").value_or(""),
		                                 id = req.QueryParam("id").value_or(""),
		                                 before = req.QueryParam("before").value_or("")](WorkerContext& ctx) {
			return SpireChatHistory(ctx, mode, id, before);
		}, reply);
	});
	router.AddSession("GET", "chat/history", read | auth::kAuditRead, [&s](http::Request& req, http::Reply reply) {
		s.workers.Then<Response>(s.loop, [mode = req.QueryParam("mode").value_or(""),
		                                 id = req.QueryParam("id").value_or(""),
		                                 before = req.QueryParam("before").value_or("")](WorkerContext& ctx) {
			return ChatHistory(ctx, mode, id, before);
		}, reply);
	});
	for (bool post : {false, true}) {
		router.AddSession(post ? "POST" : "GET", "chat", post ? read | auth::kAdminsManage : read,
			[&s, post](http::Request& req, http::Reply reply) {
				json input = json::object();
				if (post) {
					auto body = BodyObject(req, reply);
					if (!body) return;
					if (!body->contains("before")) return reply(Invalid());
					input = std::move(*body);
				} else {
					for (const auto* key : {"mode", "q", "filter", "offset"}) input[key] = req.QueryParam(key).value_or("");
					if (auto exactId = req.QueryParam("exactId")) input["exactId"] = *exactId;
				}
				hs::audit::Entry entry;
				entry.source = req.caller->AuditSource();
				entry.admin_id = req.caller->admin_id;
				entry.admin_name = req.caller->name;
				entry.role = auth::RoleName(req.caller->role);
				entry.request_id = req.request_id;
				s.workers.Then<Response>(s.loop, [input = std::move(input), entry](WorkerContext& ctx) {
					return Chat(ctx, input, entry);
				}, reply);
			});
	}
}

} // namespace hs::control::api
