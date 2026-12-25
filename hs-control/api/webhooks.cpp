#include "hs-control/api/webhooks.h"
#include "hs-control/api/transactional.h"
#include "hs-control/auth/crypto.h"
#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"
#include "common/hs_live_ops.h"
#include "common/mysql_stmt.h"
#include "fmt/format.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string_view>

namespace hs::control::api {
namespace {

using http::Response;

Response Invalid() { return Response::Error(400, "invalid", "Check the webhook fields and expected current state."); }
Response Conflict() { return Response::Error(409, "conflict", "Webhook changed, was deleted, is in use, or is unchanged. Refresh and review it."); }
Response Unavailable() { return Response::Error(503, "unavailable", "Webhook management unavailable. Check current state before retrying."); }

bool ValidUtf8NoControls(std::string_view text)
{
	for (size_t i = 0; i < text.size();) {
		const auto lead = static_cast<unsigned char>(text[i]);
		unsigned extra = 0;
		uint32_t value = 0;
		if (lead < 0x80) { value = lead; }
		else if ((lead & 0xe0) == 0xc0) { value = lead & 0x1f; extra = 1; }
		else if ((lead & 0xf0) == 0xe0) { value = lead & 0x0f; extra = 2; }
		else if ((lead & 0xf8) == 0xf0) { value = lead & 0x07; extra = 3; }
		else return false;
		if (text.size() - i < extra + 1) return false;
		for (unsigned k = 1; k <= extra; ++k) {
			const auto byte = static_cast<unsigned char>(text[i + k]);
			if ((byte & 0xc0) != 0x80) return false;
			value = (value << 6) | (byte & 0x3f);
		}
		if ((extra == 1 && value < 0x80) || (extra == 2 && value < 0x800) ||
		    (extra == 3 && value < 0x10000) || value > 0x10ffff ||
		    (value >= 0xd800 && value <= 0xdfff) || (value < 0x20) ||
		    (value >= 0x7f && value <= 0x9f)) return false;
		i += extra + 1;
	}
	return true;
}

bool ValidWebhook(const std::string& name, const std::string& url)
{
	if (name.size() > 100 || url.size() > 255 || !ValidUtf8NoControls(name) || !ValidUtf8NoControls(url)) return false;
	if (url.empty()) return true;
	if (url.find_first_of(" \t") != std::string::npos) return false;
	constexpr std::string_view prefixes[] = {
		"https://discord.com/api/webhooks/", "https://discordapp.com/api/webhooks/"
	};
	for (const auto prefix : prefixes) if (url.size() > prefix.size() && url.compare(0, prefix.size(), prefix) == 0) return true;
	return false;
}

struct Snapshot {
	std::string name;
	std::string fingerprint;
	std::string raw_url;
	bool configured = false;
	bool deleted = false;
};

json SnapshotJson(const Snapshot& row)
{
	return {{"name", row.name}, {"fingerprint", row.fingerprint}, {"configured", row.configured}, {"deleted", row.deleted}};
}

bool ReadSnapshot(Database& db, uint32_t id, Snapshot& out, bool lock, bool& found)
{
	auto row = db.QueryDatabase(fmt::format(
		"SELECT COALESCE(webhook_name,''),COALESCE(webhook_url REGEXP '[^[:space:]]',0),"
		"CASE WHEN COALESCE(webhook_url REGEXP '[^[:space:]]',0) THEN SHA2(CAST(webhook_url AS BINARY),256) ELSE '' END,"
		"COALESCE(webhook_url,''),"
		"deleted_at IS NOT NULL FROM discord_webhooks WHERE id={}{}", id, lock ? " FOR UPDATE" : ""), false);
	if (!row.Success()) return false;
	found = row.RowCount() != 0;
	if (!found) return true;
	auto it = row.begin();
	if (!it[0] || !it[1] || !it[2] || !it[3] || !it[4]) return false;
	out.name = it[0];
	out.configured = *it[1] == '1';
	out.fingerprint = it[2];
	out.raw_url = it[3];
	out.deleted = *it[4] == '1';
	return true;
}

hs::audit::Entry CallerAudit(const http::Request& request, const char* action)
{
	hs::audit::Entry entry;
	entry.source = request.caller->AuditSource();
	entry.admin_id = request.caller->admin_id;
	entry.admin_name = request.caller->name;
	entry.role = auth::RoleName(request.caller->role);
	entry.request_id = request.request_id;
	entry.action = action;
	entry.target_type = "discord_webhook";
	return entry;
}

Response FinishMutation(WorkerContext& ctx, hs::audit::Entry& entry, Response response)
{
	if (response.status != 200) {
		ctx.db.TransactionRollbackStrict();
		return response;
	}
	// SqlAuthStore shares this worker's Database connection. The audit row and
	// webhook mutation therefore commit or roll back together in this strict transaction.
	entry.result = "ok";
	if (!ctx.store || !ctx.store->WriteAudit(entry)) {
		ctx.db.TransactionRollbackStrict();
		return Unavailable();
	}
	if (!ctx.db.TransactionCommitStrict().Success()) {
		return Unavailable();
	}
	return response;
}

Response Create(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	if (!ctx.connected || !ctx.store) return Unavailable();
	if (!input.is_object() || input.size() != 2 ||
	    !input.contains("name") || !input["name"].is_string() || !input.contains("url") || !input["url"].is_string()) return Invalid();
	const auto name = input["name"].get<std::string>();
	const auto url = input["url"].get<std::string>();
	if (!ValidWebhook(name, url)) return Invalid();
	if (!ctx.db.TransactionBeginStrict().Success()) return Unavailable();
	if (!Transactional(ctx.db, "discord_webhooks")) { ctx.db.TransactionRollbackStrict(); return Unavailable(); }
	uint64_t id = 0;
	try {
		auto inserted = ctx.db.Prepare(
			"INSERT INTO discord_webhooks(webhook_name,webhook_url,created_at,deleted_at) VALUES(?,?,NOW(),NULL)");
		auto options = inserted.GetOptions(); options.sensitive = true; inserted.SetOptions(options);
		const auto result = inserted.Execute({name, url});
		if (result.RowsAffected() == 1) id = result.LastInsertID();
	} catch (...) { ctx.db.TransactionRollbackStrict(); return Unavailable(); }
	if (!id || id >= MAX_DISCORD_WEBHOOK_ID) { ctx.db.TransactionRollbackStrict(); return Unavailable(); }
	Snapshot saved; bool found = false;
	const auto target_fingerprint = url.empty() ? std::string{} : auth::Hex(auth::Sha256(url));
	if (!ReadSnapshot(ctx.db, id, saved, true, found) || !found || saved.name != name || saved.raw_url != url ||
	    saved.fingerprint != target_fingerprint || saved.configured != !url.empty()) {
		ctx.db.TransactionRollbackStrict(); return Unavailable();
	}
	entry.target_key = std::to_string(id);
	entry.before = Dump(nullptr);
	entry.after = Dump(SnapshotJson(saved));
	return FinishMutation(ctx, entry, Ok({{"id", entry.target_key}, {"row", SnapshotJson(saved)}}));
}

bool Expected(const json& input, Snapshot& expected)
{
	const auto it = input.find("expected");
	if (it == input.end() || !it->is_object() || it->size() != 3 || !it->contains("name") || !it->at("name").is_string() ||
	    !it->contains("fingerprint") || !it->at("fingerprint").is_string() || !it->contains("deleted") || !it->at("deleted").is_boolean()) return false;
	expected.name = it->at("name").get<std::string>();
	expected.fingerprint = it->at("fingerprint").get<std::string>();
	expected.deleted = it->at("deleted").get<bool>();
	expected.configured = !expected.fingerprint.empty();
	return expected.fingerprint.empty() || (expected.fingerprint.size() == 64 &&
		std::all_of(expected.fingerprint.begin(), expected.fingerprint.end(), [](unsigned char c) { return std::isxdigit(c); }));
}

Response Update(WorkerContext& ctx, uint32_t id, const json& input, hs::audit::Entry entry)
{
	Snapshot expected;
	const auto name_field = input.find("name");
	if (!ctx.connected || !ctx.store) return Unavailable();
	if (!input.is_object() || (input.size() != 2 && input.size() != 3) ||
	    !Expected(input, expected) || name_field == input.end() || !name_field->is_string()) return Invalid();
	const auto name = name_field->get<std::string>();
	const auto url_field = input.find("url");
	if (input.size() != (url_field == input.end() ? 2u : 3u)) return Invalid();
	if (url_field != input.end() && !url_field->is_string()) return Invalid();
	if (!ValidUtf8NoControls(name) || name.size() > 100 || (url_field != input.end() && !ValidWebhook(name, url_field->get<std::string>()))) return Invalid();
	if (!ctx.db.TransactionBeginStrict().Success()) return Unavailable();
	if (!Transactional(ctx.db, "discord_webhooks")) { ctx.db.TransactionRollbackStrict(); return Unavailable(); }
	Snapshot current; bool found = false;
	if (!ReadSnapshot(ctx.db, id, current, true, found)) { ctx.db.TransactionRollbackStrict(); return Unavailable(); }
	if (!found || SnapshotJson(current) != SnapshotJson(expected) || current.deleted) { ctx.db.TransactionRollbackStrict(); return Conflict(); }
	const std::string desired_url = url_field == input.end() ? current.raw_url : url_field->get<std::string>();
	if (name == current.name && desired_url == current.raw_url) {
		ctx.db.TransactionRollbackStrict();
		return Conflict();
	}
	const std::string target_fingerprint = url_field == input.end() ? current.fingerprint
		: desired_url.empty() ? std::string{} : auth::Hex(auth::Sha256(desired_url));
	const bool target_configured = url_field == input.end() ? current.configured : !desired_url.empty();
	try {
		uint64_t changed = 0;
		if (url_field == input.end()) {
			auto update = ctx.db.Prepare("UPDATE discord_webhooks SET webhook_name=? WHERE id=? AND deleted_at IS NULL");
			changed = update.Execute({name, id}).RowsAffected();
		} else {
			auto update = ctx.db.Prepare(
				"UPDATE discord_webhooks SET webhook_name=?,webhook_url=? WHERE id=? AND deleted_at IS NULL");
			auto options = update.GetOptions(); options.sensitive = true; update.SetOptions(options);
			changed = update.Execute({name, desired_url, id}).RowsAffected();
		}
		if (changed != 1) {
			ctx.db.TransactionRollbackStrict(); return Conflict();
		}
	} catch (...) { ctx.db.TransactionRollbackStrict(); return Unavailable(); }
	Snapshot saved;
	if (!ReadSnapshot(ctx.db, id, saved, true, found) || !found || saved.name != name || saved.deleted ||
	    saved.raw_url != desired_url || saved.fingerprint != target_fingerprint || saved.configured != target_configured) {
		ctx.db.TransactionRollbackStrict(); return Unavailable();
	}
	entry.target_key = std::to_string(id);
	entry.before = Dump(SnapshotJson(current)); entry.after = Dump(SnapshotJson(saved));
	return FinishMutation(ctx, entry, Ok({{"row", SnapshotJson(saved)}}));
}

Response Delete(WorkerContext& ctx, uint32_t id, const json& input, hs::audit::Entry entry)
{
	Snapshot expected;
	if (!ctx.connected || !ctx.store) return Unavailable();
	if (!input.is_object() || input.size() != 1 || !Expected(input, expected)) return Invalid();
	if (!ctx.db.TransactionBeginStrict().Success()) return Unavailable();
	if (!Transactional(ctx.db, "discord_webhooks") || !Transactional(ctx.db, "logsys_categories") ||
	    !Transactional(ctx.db, "player_event_log_settings")) { ctx.db.TransactionRollbackStrict(); return Unavailable(); }
	Snapshot current; bool found = false;
	if (!ReadSnapshot(ctx.db, id, current, true, found)) { ctx.db.TransactionRollbackStrict(); return Unavailable(); }
	if (!found || SnapshotJson(current) != SnapshotJson(expected)) { ctx.db.TransactionRollbackStrict(); return Conflict(); }
	// Lock both reference sets. A webhook cannot be removed while any configured or disabled route points at it.
	auto categories = ctx.db.QueryDatabase(fmt::format("SELECT log_category_id FROM logsys_categories WHERE discord_webhook_id={} FOR UPDATE", id), false);
	auto events = ctx.db.QueryDatabase(fmt::format("SELECT id FROM player_event_log_settings WHERE discord_webhook_id={} FOR UPDATE", id), false);
	if (!categories.Success() || !events.Success()) { ctx.db.TransactionRollbackStrict(); return Unavailable(); }
	if (categories.RowCount() || events.RowCount()) { ctx.db.TransactionRollbackStrict(); return Conflict(); }
	entry.target_key = std::to_string(id); entry.before = Dump(SnapshotJson(current)); entry.after = Dump(nullptr);
	auto removed = ctx.db.QueryDatabase(fmt::format("DELETE FROM discord_webhooks WHERE id={}", id), false);
	if (!removed.Success() || removed.RowsAffected() != 1) { ctx.db.TransactionRollbackStrict(); return Unavailable(); }
	return FinishMutation(ctx, entry, Ok({{"message", "Webhook deleted."}}));
}

} // namespace

http::Response CreateWebhook(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	return Create(ctx, input, std::move(entry));
}

http::Response UpdateWebhook(WorkerContext& ctx, uint32_t id, const json& input, hs::audit::Entry entry)
{
	return Update(ctx, id, input, std::move(entry));
}

http::Response DeleteWebhook(WorkerContext& ctx, uint32_t id, const json& input, hs::audit::Entry entry)
{
	return Delete(ctx, id, input, std::move(entry));
}

http::Response Webhooks(WorkerContext& ctx)
{
	const auto unavailable = [] {
		return http::Response::Error(503, "unavailable", "Webhook routing inventory unavailable.");
	};
	if (!ctx.connected) return unavailable();

	// One snapshot includes unused hooks and unresolved references, even on
	// disabled routes. Zero is the unassigned route. Names and one-way URL
	// fingerprints support safe administration; raw webhook URLs never leave
	// the database through this read API.
	auto result = ctx.db.QueryDatabase(
		"SELECT CAST(id AS SIGNED) AS hook_id,0 AS kind,0 AS ref_id,"
		"COALESCE(webhook_name,'') AS hook_name,COALESCE(webhook_url REGEXP '[^[:space:]]',0) AS configured,"
		"deleted_at IS NOT NULL AS removed,CASE WHEN COALESCE(webhook_url REGEXP '[^[:space:]]',0) "
		"THEN SHA2(CAST(webhook_url AS BINARY),256) ELSE '' END AS fingerprint "
		"FROM discord_webhooks "
		"UNION ALL SELECT CAST(discord_webhook_id AS SIGNED),1,CAST(log_category_id AS SIGNED),'',0,0,'' "
		"FROM logsys_categories WHERE discord_webhook_id<>0 "
		"UNION ALL SELECT CAST(discord_webhook_id AS SIGNED),2,CAST(id AS SIGNED),'',0,0,'' "
		"FROM player_event_log_settings WHERE discord_webhook_id<>0 "
		"ORDER BY hook_id,kind,ref_id LIMIT 4097");
	if (!result.Success()) return unavailable();
	// Do not present a partial list as a complete set of routing dependencies.
	if (result.RowCount() > 4096)
		return http::Response::Error(503, "capacity", "Webhook inventory exceeds 4096 definitions and references.");

	json rows = json::array();
	for (auto row = result.begin(); row != result.end(); ++row) {
		if (!row[0] || !row[1] || !row[2] || !row[3] || !row[4] || !row[5] || !row[6]) return unavailable();
		const std::string id = row[0];
		if (rows.empty() || rows.back().at("id") != id) {
			uint32_t number = 0;
			const bool valid = live::Number(id, number) && number > 0 && number < MAX_DISCORD_WEBHOOK_ID;
			rows.push_back({{"id", id}, {"name", ""}, {"fingerprint", ""}, {"configured", false},
				{"deleted", false}, {"missing", true},
				{"inRange", valid}, {"categories", json::array()}, {"events", json::array()}});
		}
		auto& hook = rows.back();
		if (*row[1] == '0') {
			hook["missing"] = false;
			hook["name"] = row[3];
			hook["configured"] = *row[4] == '1';
			hook["deleted"] = *row[5] == '1';
			hook["fingerprint"] = row[6];
		} else {
			hook[*row[1] == '1' ? "categories" : "events"].push_back(row[2]);
		}
	}
	return Ok({{"rows", rows}});
}

void RegisterWebhooks(http::Router& router, Services& s)
{
	router.AddSession("GET", "webhooks", auth::kAdminsManage | auth::kLogsRead,
		[&s](http::Request&, http::Reply reply) {
			s.workers.Then<http::Response>(s.loop, [](WorkerContext& ctx) { return Webhooks(ctx); }, reply);
		});
	router.AddSession("POST", "webhooks", auth::kAdminsManage,
		[&s](http::Request& req, http::Reply reply) {
			auto body = BodyObject(req, reply); if (!body) return;
			auto entry = CallerAudit(req, "webhooks.create");
			s.workers.Then<http::Response>(s.loop, [body = std::move(*body), entry = std::move(entry)](WorkerContext& ctx) mutable {
				return CreateWebhook(ctx, body, std::move(entry));
			}, reply);
		});
	router.AddSession("PUT", "webhooks/{id}", auth::kAdminsManage,
		[&s](http::Request& req, http::Reply reply) {
			uint32_t id = 0;
			if (!live::Number(req.params["id"], id) || id == 0 || id >= MAX_DISCORD_WEBHOOK_ID) { reply(Invalid()); return; }
			auto body = BodyObject(req, reply); if (!body) return;
			auto entry = CallerAudit(req, "webhooks.update");
			s.workers.Then<http::Response>(s.loop, [id, body = std::move(*body), entry = std::move(entry)](WorkerContext& ctx) mutable {
				return UpdateWebhook(ctx, id, body, std::move(entry));
			}, reply);
		});
	router.AddSession("DELETE", "webhooks/{id}", auth::kAdminsManage,
		[&s](http::Request& req, http::Reply reply) {
			uint32_t id = 0;
			if (!live::Number(req.params["id"], id) || id == 0 || id >= MAX_DISCORD_WEBHOOK_ID) { reply(Invalid()); return; }
			auto body = BodyObject(req, reply); if (!body) return;
			auto entry = CallerAudit(req, "webhooks.delete");
			s.workers.Then<http::Response>(s.loop, [id, body = std::move(*body), entry = std::move(entry)](WorkerContext& ctx) mutable {
				return DeleteWebhook(ctx, id, body, std::move(entry));
			}, reply);
		});
}

} // namespace hs::control::api
