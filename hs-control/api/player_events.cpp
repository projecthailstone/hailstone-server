#include "hs-control/api/transactional.h"
#include "hs-control/api/definitions.h"
#include "common/eqemu_logsys.h"
#include "common/events/player_events.h"
#include "common/events/etl_storage.h"
#include "common/hs_audit.h"
#include "common/hs_live_ops.h"
#include "fmt/format.h"

#include <algorithm>
#include <map>
#include <utility>

namespace hs::control::api {
namespace {
using http::Response;

Response Invalid()
{
	return Response::Error(400, "invalid", "Check the filters, log settings and reason.");
}

Response Unavailable()
{
	return Response::Error(503, "unavailable", "Log data unavailable. Refresh before retrying.");
}

bool Text(const std::string& value, size_t limit)
{
	return value.size() <= limit && std::none_of(value.begin(), value.end(), [](unsigned char c) {
		return c < 32 || c == 127;
	});
}

// A missing filter is different from an explicit zero (for instance zone 0).
bool Filter(const json& input, const char* key, std::optional<uint32_t>& out)
{
	const auto field = input.find(key);
	if (field == input.end() || *field == "") return true;
	if (field->is_number_integer() && field->get<uint64_t>() <= UINT32_MAX) {
		out = field->get<uint32_t>();
		return true;
	}
	uint32_t value;
	if (!field->is_string() || !live::Number(field->get_ref<const std::string&>(), value)) return false;
	out = value;
	return true;
}

Response Events(WorkerContext& ctx, const json& input)
{
	const auto q = StringField(input, "q");
	std::optional<uint32_t> from, to, offset;
	if (!q || !Text(*q, 100) || !Filter(input, "from", from) || !Filter(input, "to", to) ||
	    !Filter(input, "offset", offset) || (from && to && *from > *to)) return Invalid();

	// Keep the projection explicit. Even the search predicate never touches
	// account IDs, positions, payloads or auxiliary speech and trade tables.
	std::string sql = "SELECT id,character_id,event_type_id,event_type_name,zone_id,instance_id,"
	                  "UNIX_TIMESTAMP(created_at) FROM player_event_logs WHERE 1";
	if (!q->empty()) sql += fmt::format(" AND LOCATE('{}',event_type_name)>0", ctx.db.Escape(*q));
	for (const auto* key : {"character_id", "event_type_id", "zone_id"}) {
		std::optional<uint32_t> value;
		if (!Filter(input, key, value)) return Invalid();
		if (value) sql += fmt::format(" AND {}={}", key, *value);
	}
	if (from) sql += fmt::format(" AND created_at>=FROM_UNIXTIME({})", *from);
	if (to) sql += fmt::format(" AND created_at<=FROM_UNIXTIME({})", *to);
	sql += fmt::format(" ORDER BY created_at DESC,id DESC LIMIT 51 OFFSET {}", offset.value_or(0));

	auto records = ctx.db.QueryDatabase(sql);
	if (!records.Success()) return Unavailable();
	json rows = json::array();
	for (auto r = records.begin(); r != records.end() && rows.size() < 50; ++r) {
		const auto field = [&](int i) { return r[i] ? r[i] : ""; };
		rows.push_back({{"id", field(0)}, {"character_id", field(1)}, {"event_type_id", field(2)},
			{"event_type_name", field(3)}, {"zone_id", field(4)}, {"instance_id", field(5)}, {"created_at", field(6)}});
	}
	return Ok({{"rows", rows}, {"more", records.RowCount() > 50}});
}

const std::string select_settings =
	"SELECT id,event_name,event_enabled,retention_days,etl_enabled FROM player_event_log_settings";

// Match both ProcessBatchQueue's processors and LoadEtlIds. A database
// event label is editable metadata and does not identify a runtime route.
const std::map<uint32_t, std::string> etl_routes = {
	{PlayerEvent::AA_PURCHASE, "player_event_aa_purchase"},
	{PlayerEvent::LOOT_ITEM, "player_event_loot_items"},
	{PlayerEvent::MERCHANT_PURCHASE, "player_event_merchant_purchase"},
	{PlayerEvent::MERCHANT_SELL, "player_event_merchant_sell"},
	{PlayerEvent::NPC_HANDIN, "player_event_npc_handin"},
	{PlayerEvent::TRADE, "player_event_trade"},
	{PlayerEvent::KILLED_NPC, "player_event_killed_npc"},
	{PlayerEvent::KILLED_NAMED_NPC, "player_event_killed_named_npc"},
	{PlayerEvent::KILLED_RAID_NPC, "player_event_killed_raid_npc"},
	{PlayerEvent::SPEECH, "player_event_speech"}
};

bool EtlReady(Database& db, uint32_t id)
{
	const auto& table = etl_routes.at(id);
	std::vector<std::string> targets{"player_event_logs", table};
	if (id == PlayerEvent::NPC_HANDIN || id == PlayerEvent::TRADE) targets.push_back(table + "_entries");
	if (!hs::events::EtlStorageReady(db, targets)) return false;
	const auto next = db.GetNextTableId(table);
	return next && next <= INT64_MAX && (id != PlayerEvent::TRADE || next <= UINT32_MAX);
}

const std::string select_categories = fmt::format(
	"SELECT log_category_id,log_category_description,log_to_console,log_to_file,log_to_gmsay,log_to_discord,discord_webhook_id "
	"FROM logsys_categories WHERE log_category_id>0 AND log_category_id<{}", int(Logs::MaxCategoryID));

json Setting(MySQLRequestRow& r, bool category)
{
	const auto field = [&](int i) { return r[i] ? r[i] : ""; };
	if (category) return {{"log_category_id", field(0)}, {"log_category_description", field(1)},
		{"log_to_console", field(2)}, {"log_to_file", field(3)}, {"log_to_gmsay", field(4)},
		{"log_to_discord", field(5)}, {"discord_webhook_id", field(6)}};
	return {{"id", field(0)}, {"event_name", field(1)}, {"event_enabled", field(2)},
	        {"retention_days", field(3)}, {"etl_enabled", field(4)}};
}

Response Settings(WorkerContext& ctx, bool category = false)
{
	auto records = ctx.db.QueryDatabase(category ? select_categories + " ORDER BY log_category_id" : select_settings + " ORDER BY id");
	if (!records.Success()) return Unavailable();
	json rows = json::array();
	for (auto r = records.begin(); r != records.end(); ++r) rows.push_back(Setting(r, category));
	json response = {{"rows", std::move(rows)}, {"more", false}};
	if (!category) {
		auto& routes = response["etlRoutes"] = json::object();
		for (const auto& [id, table] : etl_routes) routes[std::to_string(id)] = table;
	}
	return Ok(response);
}

Response Save(WorkerContext& ctx, const json& input, hs::audit::Entry entry, bool category = false)
{
	if (!input.contains("before") || !input.contains("row")) return Invalid();
	const auto& before = input.at("before");
	const auto& row = input.at("row");
	const auto reason = StringField(input, "reason").value_or("");
	if (!Text(reason, 200) || reason.find_first_not_of(' ') == std::string::npos ||
	    !before.is_object() || !row.is_object() || before.size() != (category ? 7u : 5u) ||
	    row.size() != (category ? 7u : 5u)) return Invalid();
	for (auto it = row.begin(); it != row.end(); ++it) {
		if (!before.contains(it.key()) || !before.at(it.key()).is_string() || !it.value().is_string()) return Invalid();
	}
	const char* table = category ? "logsys_categories" : "player_event_log_settings";
	const char* key = category ? "log_category_id" : "id";
	uint32_t id;
	if (!row.contains(key) || before.at(key) != row.at(key) ||
	    !live::Number(row.at(key).get<std::string>(), id) || !id) return Invalid();
	std::string selection, update;
	bool enable_etl = false;
	uint32_t webhook_id = 0;
	bool lock_webhook = false;
	if (category) {
		if (id >= Logs::MaxCategoryID || !row.contains("log_category_description") ||
		    row.at("log_category_description") != before.at("log_category_description")) return Invalid();
		for (const auto* field : {"log_to_console", "log_to_file", "log_to_gmsay", "log_to_discord"}) {
			if (!row.contains(field)) return Invalid();
			const auto& level = row.at(field);
			if (level != "0" && level != "1" && level != "2" && !(level == "3" && before.at(field) == "3")) return Invalid();
		}
		if (!row.contains("discord_webhook_id") || !row.at("discord_webhook_id").is_string() ||
		    !live::Number(row.at("discord_webhook_id").get<std::string>(), webhook_id) ||
		    std::to_string(webhook_id) != row.at("discord_webhook_id").get<std::string>() ||
		    webhook_id >= MAX_DISCORD_WEBHOOK_ID) return Invalid();
		const auto discord_level = row.at("log_to_discord").get<std::string>();
		if (discord_level != "0" && webhook_id == 0) return Invalid();
		const uint32_t previous_webhook_id = [&] {
			uint32_t value = 0;
			if (before.contains("discord_webhook_id") && before.at("discord_webhook_id").is_string())
				live::Number(before.at("discord_webhook_id").get<std::string>(), value);
			return value;
		}();
		const bool discord_changed = before.at("log_to_discord") != row.at("log_to_discord") ||
			before.at("discord_webhook_id") != row.at("discord_webhook_id");
		lock_webhook = discord_changed && webhook_id != 0 &&
			(webhook_id != previous_webhook_id || discord_level != "0");
		selection = select_categories + fmt::format(" AND log_category_id={} FOR UPDATE", id);
		update = fmt::format("UPDATE logsys_categories SET log_to_console={},log_to_file={},log_to_gmsay={},"
			"log_to_discord={},discord_webhook_id={} WHERE log_category_id={}",
			row.at("log_to_console").get<std::string>(), row.at("log_to_file").get<std::string>(),
			row.at("log_to_gmsay").get<std::string>(), discord_level, webhook_id, id);
	} else {
		if (!row.contains("event_name") || before.at("event_name") != row.at("event_name") ||
		    !row.contains("event_enabled") || !row.contains("retention_days") || !row.contains("etl_enabled"))
			return Invalid();
		std::string etl_update;
		if (before.at("etl_enabled") != row.at("etl_enabled")) {
			const auto etl = row.at("etl_enabled").get<std::string>();
			if (!etl_routes.contains(id) || (etl != "0" && etl != "1")) return Invalid();
			enable_etl = etl == "1";
			etl_update = ",etl_enabled=" + etl;
		}
		const auto enabled = row.at("event_enabled").get<std::string>();
		uint32_t days;
		if (!live::Number(row.at("retention_days").get<std::string>(), days) || days > 3650 ||
		    row.at("retention_days") != std::to_string(days) || (enabled != "0" && enabled != "1")) return Invalid();
		selection = select_settings + fmt::format(" WHERE id={} FOR UPDATE", id);
		update = fmt::format("UPDATE player_event_log_settings SET event_enabled={},retention_days={}{} WHERE id={}",
			enabled, days, etl_update, id);
	}

	if (!ctx.store || !ctx.db.TransactionBeginStrict().Success()) return Unavailable();
	const auto abort = [&](Response response) {
		ctx.db.TransactionRollbackStrict();
		return response;
	};
	if (!Transactional(ctx.db, table)) return abort(Unavailable());
	if (lock_webhook) {
		if (!Transactional(ctx.db, "discord_webhooks")) return abort(Unavailable());
		auto destination = ctx.db.QueryDatabase(fmt::format(
			"SELECT deleted_at IS NULL,COALESCE(webhook_url REGEXP '[^[:space:]]',0) "
			"FROM discord_webhooks WHERE id={} FOR UPDATE", webhook_id), false);
		if (!destination.Success()) return abort(Unavailable());
		if (!destination.RowCount() || !destination.begin()[0] || !destination.begin()[1] ||
		    *destination.begin()[0] != '1' || *destination.begin()[1] != '1') {
			return abort(Response::Error(409, "conflict", "The selected webhook is missing, deleted or unconfigured. Refresh and choose another."));
		}
	}
	auto current = ctx.db.QueryDatabase(selection, false);
	if (!current.Success()) return abort(Unavailable());
	if (!current.RowCount() || Setting(current.begin(), category) != before || before == row)
		return abort(Response::Error(409, "conflict", "Setting changed, missing or unchanged. Refresh and review it."));
	if (enable_etl && !EtlReady(ctx.db, id)) return abort(Unavailable());

	auto result = ctx.db.QueryDatabase(update, false);
	if (!result.Success() || result.RowsAffected() != 1) return abort(Unavailable());
	auto saved = ctx.db.QueryDatabase(selection, false);
	if (!saved.Success() || !saved.RowCount() || Setting(saved.begin(), category) != row) return abort(Unavailable());

	entry.action = category ? "log_settings.save" : "player_events.save";
	entry.target_type = table;
	entry.target_key = std::to_string(id);
	entry.message = reason;
	entry.before = Dump(before);
	entry.after = Dump(row);
	if (!ctx.store->WriteAudit(entry)) return abort(Unavailable());
	if (!ctx.db.TransactionCommitStrict().Success()) return Unavailable();
	return Ok({{"message", "Log settings saved. Use Server reloads → Logs to refresh running servers."}});
}
} // namespace

http::Response PlayerEvents(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	if (!ctx.connected) return Unavailable();
	const auto action = StringField(input, "action", input.contains("row") ? "save" : "events").value_or("");
	if (action == "events") return Events(ctx, input);
	if (action == "settings") return Settings(ctx);
	if (action == "save") return Save(ctx, input, std::move(entry));
	return Invalid();
}

http::Response LogSettings(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	if (!ctx.connected) return Unavailable();
	return input.is_null() ? Settings(ctx, true) : Save(ctx, input, std::move(entry), true);
}

void RegisterPlayerEvents(http::Router& router, Services& s)
{
	router.AddSession("GET", "log-settings", auth::kLogsRead, [&s](http::Request&, http::Reply reply) {
		s.workers.Then<Response>(s.loop, [](WorkerContext& ctx) { return LogSettings(ctx, nullptr, {}); }, reply);
	});
	router.AddSession("GET", "player-events", auth::kLogsRead | auth::kPlayersRead,
		[&s](http::Request& req, http::Reply reply) {
			const auto action = req.QueryParam("action").value_or("events");
			if (action != "events" && action != "settings") return reply(Invalid());
			json input = {{"action", action}};
			for (const auto* key : {"q", "character_id", "event_type_id", "zone_id", "from", "to", "offset"})
				input[key] = req.QueryParam(key).value_or("");
			s.workers.Then<Response>(s.loop, [input](WorkerContext& ctx) { return PlayerEvents(ctx, input, {}); }, reply);
		});
	for (bool category : {false, true}) {
		router.AddSession("POST", category ? "log-settings" : "player-events", auth::kLogsRead | auth::kClusterManage,
		[&s, category](http::Request& req, http::Reply reply) {
			auto body = BodyObject(req, reply);
			if (!body) return;
			if (body->size() != 3 || !body->contains("before") || !body->contains("row") || !body->contains("reason"))
				return reply(Invalid());
			hs::audit::Entry entry;
			entry.source = req.caller->AuditSource();
			entry.admin_id = req.caller->admin_id;
			entry.admin_name = req.caller->name;
			entry.role = auth::RoleName(req.caller->role);
			entry.request_id = req.request_id;
			s.workers.Then<Response>(s.loop, [input = std::move(*body), entry, category](WorkerContext& ctx) {
				return category ? LogSettings(ctx, input, entry) : PlayerEvents(ctx, input, entry);
			}, reply);
		});
	}
}

} // namespace hs::control::api
