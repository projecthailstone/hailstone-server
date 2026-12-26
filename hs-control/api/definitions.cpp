#include "hs-control/api/transactional.h"
#include "hs-control/api/definitions.h"
#include "hs-control/api/flag_references.h"
#include "hs-control/world_link.h"
#include "common/eqemu_config.h"
#include "common/hs_live_ops.h"
#include "common/hs_reload_choices.h"
#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>

namespace hs::control::api {
namespace {
using http::Response;
using http::Request;
using http::Reply;

Response Invalid() { return Response::Error(400, "invalid", "Check the selection, fields and reason."); }
Response Unavailable() { return Response::Error(503, "unavailable", "Cannot verify server records. Refresh before retrying."); }
Response Conflict(const std::string& message) { return Response::Error(409, "conflict", message); }

bool Text(const std::string& text, size_t limit)
{
	return text.size() <= limit && std::none_of(text.begin(), text.end(), [](unsigned char c) {
		return c < 32 || c == 127;
	});
}

std::string Quote(Database& db, const std::string& text)
{
	return "'" + db.Escape(text) + "'";
}

Response Characters(WorkerContext& ctx, const json& input)
{
	if (!ctx.connected) return Unavailable();
	const auto q = input.at("q").get<std::string>();
	if (q.empty()) return Invalid();
	auto result = ctx.db.QueryDatabase(fmt::format(
		"SELECT id,name FROM character_data WHERE deleted_at IS NULL AND (LOCATE({},name)>0 OR CAST(id AS CHAR)={}) "
		"ORDER BY id LIMIT 51 OFFSET {}", Quote(ctx.db, q), Quote(ctx.db, q), input.at("offset").get<uint32_t>()));
	if (!result.Success()) return Unavailable();
	json rows = json::array();
	for (auto r = result.begin(); r != result.end() && rows.size() < 50; ++r)
		rows.push_back({{"char_id", r[0]}, {"name", r[1] ? r[1] : ""}});
	return Ok({{"rows", rows}, {"more", result.RowCount() > 50}});
}

template<class Row>
json FlagRow(Row& r)
{
	return {{"id", r[0]}, {"flag_name", r[1] ? r[1] : ""}, {"enabled", r[2] ? r[2] : ""}, {"notes", r[3] ? r[3] : ""}};
}

hs::audit::Entry Actor(const Request& req, const std::string& action, const std::string& target, const std::string& reason)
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

void Reload(Services& s, int id, hs::audit::Entry e, Reply reply)
{
	if (!s.world || !s.world->Connected()) return reply(Unavailable());
	if (!BeginManual(s, reply)) return;
	// Record the request before sending. A missing reply is never retried.
	e.action += ".requested";
	e.target_key = ServerReload::GetName(id);
	s.workers.Then<bool>(s.loop, [e](WorkerContext& ctx) {
		return ctx.connected && ctx.store && ctx.store->WriteAudit(e);
	}, [&s, id, reply](bool ok) {
		if (!ok || !s.world || !s.world->Connected()) return reply(Unavailable());
		s.world->Request("server.reload", {{"id", id}}, [id, reply](WorldLink::Result r) {
			if (!r.answered) return reply(Response::Error(503, "unavailable", "World did not answer. Reload outcome unknown."));
			if (r.status != protocol::Status::Ok || !r.body.is_object() || !r.body.contains("dispatched") || r.body.at("dispatched") != true) return reply(Conflict("World did not accept this reload. Check the world build."));
			const uint64_t generation = r.body.contains("generation") && r.body["generation"].is_number_unsigned()
				? r.body["generation"].get<uint64_t>() : 0;
			const bool receipts = id == static_cast<int>(ServerReload::Type::Rules) ||
				id == static_cast<int>(ServerReload::Type::Logs);
			const bool tracked = r.body.contains("tracked")
				? (r.body["tracked"].is_boolean() && r.body["tracked"].get<bool>())
				: id == static_cast<int>(ServerReload::Type::Rules) && generation != 0; // older World response
			reply(Ok({{"generation", generation}, {"tracked", receipts && tracked && generation != 0},
			          {"message", receipts && tracked && generation ? "Reload dispatched; checking world and zone handler results." :
			           "World dispatched the reload. Verify the result in game."}}));
		}, 10000);
	});
}
} // namespace

Response Flags(WorkerContext& ctx, const json& input, hs::audit::Entry e)
{
	if (!ctx.connected) return Unavailable();
	auto& db = ctx.db;
	const auto action = StringField(input, "action").value_or("");
	if (action == "list") {
		const auto q = Quote(db, input.at("q").get<std::string>());
		const auto enabled = StringField(input, "enabled").value_or("");
		if (!enabled.empty() && enabled != "1" && enabled != "0") return Invalid();
		const auto offset = input.at("offset").get<uint32_t>();
		const auto match = fmt::format("(LOCATE({0},flag_name)>0 OR LOCATE({0},notes)>0 OR CAST(id AS CHAR)={0})",
		                              q) + (enabled.empty() ? "" : " AND enabled=" + enabled);
		auto result = db.QueryDatabase(fmt::format(
			"SELECT p.*, c.total, c.active, c.inactive FROM "
			"(SELECT COUNT(CASE WHEN {0} THEN 1 END) total, COUNT(CASE WHEN enabled=1 THEN 1 END) active, "
			"COUNT(CASE WHEN enabled=0 THEN 1 END) inactive FROM content_flags) c LEFT JOIN "
			"(SELECT id,flag_name,enabled,notes FROM content_flags WHERE {0} ORDER BY id LIMIT 50 OFFSET {1}) p "
			"ON 1 ORDER BY p.id", match, offset));
		if (!result.Success() || !result.RowCount()) return Unavailable();
		json rows = json::array();
		for (auto r = result.begin(); r != result.end(); ++r) if (r[0]) rows.push_back(FlagRow(r));
		const auto count = [&](int i) { return std::strtoull(result.begin()[i], nullptr, 10); };
		return Ok({{"rows",rows},{"more",offset+rows.size()<count(4)},{"total",count(4)},
		           {"enabledCount",count(5)},{"disabledCount",count(6)}});
	}
	if (action == "usage" || action == "rename" || action == "replace" || action == "remove" || action == "delete")
		return FlagReferences(ctx, input, e);
	if (action != "save" || !input.contains("before") || !input.contains("row")) return Invalid();
	const auto& before = input.at("before");
	const auto& row = input.at("row");
	if (!row.is_object() || row.size() != 4) return Invalid();
	for (auto key : {"id", "flag_name", "enabled", "notes"})
		if (!row.contains(key) || !row.at(key).is_string()) return Invalid();
	const auto name = row.at("flag_name").get<std::string>();
	const auto notes = row.at("notes").get<std::string>();
	const auto enabled = row.at("enabled").get<std::string>();
	uint32_t id = 0;
	if (!live::Number(row.at("id").get<std::string>(), id) || id > INT32_MAX || before.is_null() != (id == 0) ||
	    name.empty() || name.size() > 64 ||
	    name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos ||
	    (enabled != "0" && enabled != "1") || !Text(notes, 255)) return Invalid();
	if (id && StringField(before, "flag_name").value_or("") != name)
		return FlagReferences(ctx, input, e);
	if (!ctx.store || !db.TransactionBeginStrict().Success()) return Unavailable();
	auto abort = [&](Response response) {
		db.TransactionRollbackStrict();
		return response;
	};
	if (!Transactional(db, "content_flags")) return abort(Unavailable());
	// Lock the set in ID order to serialize duplicate checks even on old layouts
	// without a unique flag_name index.
	auto flags = db.QueryDatabase(fmt::format(
		"SELECT id,flag_name,enabled,notes,(LOWER(flag_name)=LOWER({})) FROM content_flags ORDER BY id FOR UPDATE",
		Quote(db, name)), false);
	if (!flags.Success()) return abort(Unavailable());
	json current = nullptr;
	for (auto f = flags.begin(); f != flags.end(); ++f) {
		if (row.at("id") == f[0]) current = FlagRow(f);
		else if (f[4] && *f[4] == '1') return abort(Conflict("Flag name already exists."));
	}
	if (current != before) return abort(Conflict("The flag changed. Refresh and review the current record."));
	std::string sql;
	if (!id) sql = fmt::format("INSERT INTO content_flags(flag_name,enabled,notes) VALUES({},{},{})",
		Quote(db, name), enabled, Quote(db, notes));
	else sql = fmt::format("UPDATE content_flags SET flag_name={},enabled={},notes={} WHERE id={}",
		Quote(db, name), enabled, Quote(db, notes), id);
	auto changed = db.QueryDatabase(sql, false);
	if (!changed.Success()) return abort(Unavailable());
	if (!id) id = changed.LastInsertedID();
	if (!id || changed.RowsAffected() != 1) return abort(Conflict("The flag was unchanged."));
	e.target_key = std::to_string(id);
	e.before = Dump(before);
	auto saved = row;
	saved["id"] = e.target_key;
	{
		auto result = db.QueryDatabase(fmt::format("SELECT id,flag_name,enabled,notes FROM content_flags WHERE id={}", id), false);
		if (!result.Success() || result.RowCount() != 1 || FlagRow(result.begin()) != saved)
			return abort(Conflict("Database did not preserve the supplied fields."));
		e.after = Dump(saved);
	}
	if (!ctx.store->WriteAudit(e)) return abort(Unavailable());
	if (!db.TransactionCommitStrict().Success()) return Unavailable();
	return Ok({{"message", "Flag change committed. Reload content flags to refresh runtime state."}});
}

// The stored variable is the fallback. Keep the rule and world cache visible
// separately, including when a refresh cannot be confirmed.
Response Motd(WorkerContext& ctx, const json& input, hs::audit::Entry e)
{
	const bool write = !input.is_null();
	if (!ctx.connected) return Unavailable();
	std::string value;
	if (write) {
		if (!input.is_object() || !input.contains("id") || !input.at("id").is_number_integer() ||
		    input.at("id") < 0 || input.at("id") > INT32_MAX ||
		    !input.contains("before") || !input.at("before").is_string() ||
		    !input.contains("value") || !input.at("value").is_string()) return Invalid();
		value = input.at("value").get<std::string>();
		if (value.size() > 512 || std::any_of(value.begin(), value.end(), [](unsigned char c) {
			return (c < 32 && c != '\n' && c != '\t') || c == 127;
		})) return Invalid();
		if (!ctx.store || !ctx.db.TransactionBeginStrict().Success()) return Unavailable();
	}
	auto abort = [&](Response r) {
		if (write) ctx.db.TransactionRollbackStrict();
		return r;
	};
	if (write && !Transactional(ctx.db, "variables")) return abort(Unavailable());
	const std::string query = "SELECT id,value FROM variables WHERE LOWER(varname)='motd'";
	auto stored = ctx.db.QueryDatabase(query + (write ? " FOR UPDATE" : ""), false);
	if (!stored.Success()) return abort(Unavailable());
	if (stored.RowCount() > 1) return abort(Conflict("More than one MOTD variable exists."));
	const auto id = stored.RowCount() ? std::strtoul(stored.begin()[0], nullptr, 10) : 0;
	const std::string before = stored.RowCount() && stored.begin()[1] ? stored.begin()[1] : "";
	if (!write) return Ok({{"id", id}, {"stored", before}, {"available", false}, {"rule", ""}, {"variable", ""}, {"effective", ""}});
	if (input.at("id") != id || input.at("before") != before)
		return abort(Conflict("The stored greeting changed. Refresh before saving."));
	const auto sql = id ? fmt::format("UPDATE variables SET value={},ts=NOW() WHERE id={}", Quote(ctx.db, value), id)
		: fmt::format("INSERT INTO variables(varname,value,information,ts) VALUES('MOTD',{},'Login greeting',NOW())",
			Quote(ctx.db, value));
	if (!ctx.db.QueryDatabase(sql, false).Success()) return abort(Unavailable());
	auto check = ctx.db.QueryDatabase(query, false);
	if (!check.Success() || check.RowCount() != 1 || !check.begin()[1] || check.begin()[1] != value)
		return abort(Conflict("The database could not preserve the greeting."));
	e.before = before;
	e.after = value;
	e.target_key = "MOTD";
	if (!ctx.store->WriteAudit(e)) return abort(Unavailable());
	if (!ctx.db.TransactionCommitStrict().Success()) return Unavailable();
	return Ok({{"message", "Greeting stored. World refresh unconfirmed. Verify before retrying."}});
}

void RegisterRuntime(http::Router& router, Services& s)
{
	router.AddSession("GET", "reloads", auth::kClusterRead, [&s](Request&, Reply reply) {
		json types = json::array();
		for (auto type : ServerReload::GetTypes()) {
			if (OfferedReload(type)) types.push_back({{"id", static_cast<int>(type)}, {"name", ServerReload::GetName(type)}});
		}
		reply(Ok({{"types", types}, {"available", s.world && s.world->Connected()}}));
	});
	router.AddSession("POST", "reloads", auth::kClusterManage, [&s](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		const auto reason = StringField(*body, "reason").value_or("");
		if (body->size() != 2 || !Text(reason, 200) || reason.find_first_not_of(' ') == std::string::npos ||
		    !body->contains("id") || !body->at("id").is_number_unsigned() || body->at("id") >= static_cast<int>(ServerReload::Max) ||
		    !OfferedReload(body->at("id").get<int>())) return reply(Invalid());
		Reload(s, body->at("id").get<int>(), Actor(req, "server.reload", "reload", reason), reply);
	});
	router.AddSession("GET", "reloads/status", auth::kClusterRead, [&s](Request& req, Reply reply) {
		const auto raw = req.QueryParam("generation");
		uint64_t generation = 0;
		if (!raw || raw->empty()) return reply(Invalid());
		const auto [end, ec] = std::from_chars(raw->data(), raw->data() + raw->size(), generation);
		if (ec != std::errc{} || end != raw->data() + raw->size() || generation == 0) return reply(Invalid());
		if (!s.world || !s.world->Connected()) return reply(Unavailable());
		s.world->Request("server.reload.status", {{"generation", generation}}, [reply](WorldLink::Result r) {
			if (!r.answered || r.status != protocol::Status::Ok || !r.body.is_object()) return reply(Unavailable());
			if (!r.body.value("found", false)) return reply(Response::Error(404, "unknown", "Reload result is no longer available."));
			reply(Ok(r.body));
		}, 5000);
	});
	for (const bool write : {false, true}) {
		router.AddSession(write ? "POST" : "GET", "motd",
			write ? auth::kRulesRead | auth::kClusterManage : auth::kRulesRead,
			[&s, write](Request& req, Reply reply) {
				json input = nullptr;
				hs::audit::Entry entry;
				if (write) {
					const auto body = BodyObject(req, reply);
					if (!body) return;
					input = *body;
					const auto reason = StringField(input, "reason").value_or("");
					if (!Text(reason, 200) || reason.find_first_not_of(' ') == std::string::npos) return reply(Invalid());
					entry = Actor(req, "motd.save", "variables", reason);
				}
				s.workers.Then<Response>(s.loop, [input, entry](WorkerContext& ctx) { return Motd(ctx, input, entry); },
					[&s, reply, write, input](Response result) {
						if (result.status != 200 || !s.world || !s.world->Connected()) return reply(std::move(result));
						s.world->Request(write ? "motd.refresh" : "motd.read", json::object(),
							[reply, write, input, result = std::move(result)](WorldLink::Result r) mutable {
								if (!r.answered || r.status != protocol::Status::Ok || !r.body.contains("rule") ||
								    !r.body.at("rule").is_string() || !r.body.contains("variable") || !r.body.at("variable").is_string())
									return reply(std::move(result));
								const bool override = r.body.at("rule") != "";
								if (write) {
									if (r.body.at("variable") != input.at("value")) return reply(std::move(result));
									return reply(Ok({{"message", override ? "Variable refreshed. World:MOTD still overrides it."
										: "World refreshed the login greeting."}}));
								}
								auto info = json::parse(result.body);
								info["available"] = true;
								info["rule"] = r.body.at("rule");
								info["variable"] = r.body.at("variable");
								info["effective"] = override ? info.at("rule") : info.at("variable");
								reply(Ok(info));
							}, 5000);
					});
			});
	}
}

namespace {
struct SpawnSelection {
	uint32_t point = 0;
	uint32_t instance = 0;
	std::string action;
	std::string reason;
};

std::optional<SpawnSelection> ParseSpawn(const json& input, bool write)
{
	SpawnSelection selection;
	if (!input.is_object()) return std::nullopt;
	if (write) {
		if (input.size() != 3 || !input.contains("before") || !input.at("before").is_object()) return std::nullopt;
		selection.action = StringField(input, "action").value_or("");
		if (selection.action != "disable" && selection.action != "enable" && selection.action != "reset")
			return std::nullopt;
		auto reason = StringField(input, "reason").value_or("");
		auto start = reason.find_first_not_of(' ');
		if (start == std::string::npos) return std::nullopt;
		selection.reason = reason.substr(start, reason.find_last_not_of(' ') - start + 1);
		if (!Text(selection.reason, 200)) return std::nullopt;
	} else if (input.size() != (input.contains("instance") ? 2 : 1)) return std::nullopt;
	const auto& row = write ? input.at("before") : input;
	if (write) {
		if (row.size() != 8 || !row.contains("enabled") || !row.at("enabled").is_boolean()) return std::nullopt;
		for (auto field : {"zone", "version", "group"})
			if (!row.contains(field) || !row.at(field).is_string()) return std::nullopt;
		for (auto field : {"base", "override"}) {
			if (!row.contains(field)) return std::nullopt;
			const auto& value = row.at(field);
			if (!value.is_null() && (!value.is_object() || value.size() != 2 ||
			    !value.contains("id") || !value.at("id").is_string() ||
			    !value.contains("disabled") || !value.at("disabled").is_boolean())) return std::nullopt;
		}
	}
	auto point = StringField(row, "point").value_or("");
	auto instance = row.contains("instance") ? StringField(row, "instance").value_or("") : "0";
	if (!live::Number(point, selection.point) || !selection.point || selection.point > INT32_MAX ||
	    !live::Number(instance, selection.instance) || selection.instance > UINT16_MAX ||
	    point != std::to_string(selection.point) || instance != std::to_string(selection.instance)) return std::nullopt;
	return selection;
}

bool SpawnStorage(Database& db)
{
	if (!Transactional(db, "spawn2_disabled")) return false;
	const auto& schema = hs::db::Schema(hs::db::Role::Runtime);
	auto unique = db.QueryDatabase(
		"SELECT INDEX_NAME FROM information_schema.STATISTICS WHERE TABLE_SCHEMA=BINARY " +
		(schema.empty() ? std::string("DATABASE()") : Quote(db, schema)) +
		" AND TABLE_NAME=BINARY 'spawn2_disabled' AND NON_UNIQUE=0 GROUP BY INDEX_NAME "
		"HAVING COUNT(*)=2 AND GROUP_CONCAT(COLUMN_NAME ORDER BY SEQ_IN_INDEX)='spawn2_id,instance_id'", false);
	return unique.Success() && unique.RowCount();
}

std::optional<json> SpawnPoint(Database& db, uint32_t id, bool lock, const std::string& prefix = "")
{
	auto result = db.QueryDatabase(fmt::format("SELECT zone,version,spawngroupID FROM {}spawn2 WHERE id={}{}",
		prefix, id, lock ? " FOR UPDATE" : ""), false);
	if (!result.Success() || result.RowCount() > 1) return std::nullopt;
	if (!result.RowCount()) return json(nullptr);
	auto row = result.begin();
	if (!row[0] || !row[1] || !row[2]) return std::nullopt;
	return json{{"point", std::to_string(id)}, {"zone", row[0]}, {"version", row[1]}, {"group", row[2]}};
}

// A separate Content connection cannot participate in this transaction.
// Lock through the compatibility view and verify the physical row on the
// same connection. Refuse a player shadow table or a different database host.
bool VerifySpawnPoint(WorkerContext& ctx, uint32_t id, const json& locked)
{
	auto& db = ctx.db;
	if (!ctx.content_own) return Transactional(db, "spawn2");
	const std::string identity = "SELECT DATABASE(),@@hostname,@@port,@@server_id";
	auto origin = ctx.Content().QueryDatabase(identity, false);
	if (!origin.Success() || origin.RowCount() != 1) return false;
	auto r = origin.begin();
	if (!r[0] || !r[1] || !r[2] || !r[3]) return false;
	const std::string schema = r[0];
	if (schema.empty() || schema.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")
	    != std::string::npos) return false;
	const auto physical = SpawnPoint(db, id, true, "`" + schema + "`.");
	if (!physical || *physical != locked) return false;
	auto meta = db.QueryDatabase(fmt::format(
		"SELECT 1 FROM information_schema.TABLES WHERE TABLE_SCHEMA=BINARY {} AND TABLE_NAME=BINARY 'spawn2' "
		"AND TABLE_TYPE='BASE TABLE' AND ENGINE='InnoDB' AND @@hostname={} AND @@port={} AND @@server_id={} "
		"AND (DATABASE()=BINARY {} OR EXISTS (SELECT 1 FROM information_schema.VIEWS WHERE TABLE_SCHEMA=DATABASE() "
		"AND TABLE_NAME=BINARY 'spawn2' AND IS_UPDATABLE='YES'))",
		Quote(db, schema), Quote(db, r[1]), Quote(db, r[2]), Quote(db, r[3]), Quote(db, schema)), false);
	return meta.Success() && meta.RowCount() == 1;
}

std::optional<json> SpawnSettings(Database& db, json point, const SpawnSelection& selected, bool lock)
{
	auto settings = db.QueryDatabase(fmt::format(
		"SELECT id,instance_id,disabled<>0 FROM spawn2_disabled WHERE spawn2_id={} "
		"AND instance_id IN (0,{}) ORDER BY instance_id{}", selected.point, selected.instance, lock ? " FOR UPDATE" : ""), false);
	if (!settings.Success()) return std::nullopt;
	point["instance"] = std::to_string(selected.instance);
	point["base"] = nullptr;
	point["override"] = nullptr;
	point["enabled"] = true;
	for (auto row = settings.begin(); row != settings.end(); ++row) {
		if (!row[0] || !row[1] || !row[2]) return std::nullopt;
		json value = {{"id", row[0]}, {"disabled", *row[2] == '1'}};
		if (std::string_view(row[1]) == "0") {
			if (!point["base"].is_null()) return std::nullopt;
			point["base"] = value;
		}
		if (point["instance"] == row[1]) {
			if (!point["override"].is_null()) return std::nullopt;
			point["override"] = value;
		}
		point["enabled"] = *row[2] == '0';
	}
	return point;
}
} // namespace

Response SpawnStatus(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	const bool write = input.contains("before");
	auto selected = ParseSpawn(input, write);
	if (!selected) return Invalid();
	if (!ctx.connected || !ctx.ContentReady()) return Unavailable();
	auto& db = ctx.db;
	if (!write) {
		const auto point = SpawnPoint(ctx.Content(), selected->point, false);
		if (!point) return Unavailable();
		if (point->is_null()) return Response::Error(404, "missing", "Spawn point not found.");
		auto settings = SpawnSettings(db, *point, *selected, false);
		return settings ? Ok(*settings) : Unavailable();
	}
	if (!ctx.store || !db.TransactionBeginStrict().Success()) return Unavailable();
	auto abort = [&](Response response) {
		db.TransactionRollbackStrict();
		return response;
	};
	if (!SpawnStorage(db)) return abort(Unavailable());
	const auto point = SpawnPoint(db, selected->point, true);
	if (!point || !VerifySpawnPoint(ctx, selected->point, *point)) return abort(Unavailable());
	if (point->is_null()) return abort(Conflict("Spawn point no longer exists."));
	const auto current = SpawnSettings(db, *point, *selected, true);
	if (!current) return abort(Unavailable());
	if (*current != input.at("before")) return abort(Conflict("Spawn settings changed. Refresh before retrying."));
	const auto& exact = current->at("override");
	const bool reset = selected->action == "reset", disabled = selected->action == "disable";
	if (reset ? exact.is_null() : (!exact.is_null() && exact.at("disabled") == disabled))
		return abort(Conflict("That spawn setting is already stored."));
	const auto scope = fmt::format("spawn2_id={} AND instance_id={}", selected->point, selected->instance);
	std::string sql;
	if (reset) sql = "DELETE FROM spawn2_disabled WHERE " + scope;
	else if (exact.is_null()) sql = fmt::format(
		"INSERT INTO spawn2_disabled (spawn2_id,instance_id,disabled) VALUES ({},{},{})",
		selected->point, selected->instance, int(disabled));
	else sql = fmt::format("UPDATE spawn2_disabled SET disabled={} WHERE {}", int(disabled), scope);
	auto changed = db.QueryDatabase(sql, false);
	if (!changed.Success() || changed.RowsAffected() != 1) return abort(Unavailable());
	const auto saved = SpawnSettings(db, *point, *selected, true);
	if (!saved || (selected->instance && saved->at("base") != current->at("base"))) return abort(Unavailable());
	const auto& stored = saved->at("override");
	if (reset != stored.is_null() || (!reset && (stored.at("disabled") != disabled ||
	    (!exact.is_null() && stored.at("id") != exact.at("id"))))) return abort(Unavailable());
	entry.action = "spawn_status." + selected->action;
	entry.target_type = "spawn2_disabled";
	entry.target_key = fmt::format("{}:{}", selected->point, selected->instance);
	entry.message = selected->reason;
	entry.before = Dump(*current);
	entry.after = Dump(*saved);
	if (!ctx.store->WriteAudit(entry)) return abort(Unavailable());
	if (!db.TransactionCommitStrict().Success()) return Unavailable();
	return Ok({{"message", "Spawn setting saved. Loaded zones have not been repopulated."}});
}

void RegisterDefinitions(http::Router& router, Services& s, const EQEmuConfig* config)
{
	const uint32_t holder_dead_s = config ? config->ClusterLease.holder_dead_s : 15;
	RegisterRuntime(router, s);
	for (bool write : {false, true}) {
		router.AddSession(write ? "POST" : "GET", "spawn-status", write ? auth::kChangesPublish : auth::kContentRead,
			[&s, write](Request& req, Reply reply) {
				json input = json::object();
				hs::audit::Entry entry;
				if (write) {
					const auto body = BodyObject(req, reply);
					if (!body) return;
					input = *body;
					entry = Actor(req, "", "", "");
				} else {
					std::string_view query = req.query;
					while (!query.empty()) {
						const auto split = query.find('&');
						const auto param = query.substr(0, split);
						const auto eq = param.find('=');
						if (eq == param.npos) return reply(Invalid());
						const auto key = http::PercentDecode(param.substr(0, eq), true);
						const auto value = http::PercentDecode(param.substr(eq + 1), true);
						if (!key || !value || input.contains(*key)) return reply(Invalid());
						input[*key] = *value;
						if (split == query.npos) break;
						query.remove_prefix(split + 1);
					}
				}
				if (!ParseSpawn(input, write)) return reply(Invalid());
				s.workers.Then<Response>(s.loop, [input = std::move(input), entry](WorkerContext& ctx) {
					return SpawnStatus(ctx, input, entry);
				}, reply);
			});
	}
	for (const std::string kind : {"titles", "flags"}) {
		for (bool write : {false, true}) {
			router.AddSession(write ? "POST" : "GET", kind, write ? auth::kChangesPublish : auth::kContentRead,
				[&s, kind, write, holder_dead_s](Request& req, Reply reply) {
					json input;
					hs::audit::Entry entry;
					const bool titles = kind == "titles";
					if (write) {
						auto body = BodyObject(req, reply);
						if (!body) return;
						input = std::move(*body);
						const auto action = StringField(input, "action").value_or("");
						const bool assignment = titles && (action == "grant" || action == "revoke");
						const bool references = !titles && (action == "rename" || action == "replace" || action == "remove");
						if (!references && !assignment && action != "save" && action != "delete" && action != "reload") return reply(Invalid());
						if (assignment && !(req.caller->perms & auth::kPlayersManage))
							return reply(Response::Error(403, "denied", "Player management required."));
						entry.message = StringField(input, "reason").value_or("");
						if (!Text(entry.message, 200) || entry.message.find_first_not_of(' ') == std::string::npos)
							return reply(Invalid());
						entry = Actor(req, kind + "." + action, assignment ? "player_titlesets" : titles ? "titles" : "content_flags", entry.message);
						if (action == "reload") return Reload(s, titles ? ServerReload::Titles : ServerReload::ContentFlags, entry, reply);
					} else {
						const auto action = req.QueryParam("action").value_or("list");
						const bool player = titles && (action == "grants" || action == "characters");
						if (action != "list" && !player && (titles || action != "usage")) return reply(Invalid());
						if (player && !(req.caller->perms & auth::kPlayersRead))
							return reply(Response::Error(403, "denied", "Player access required."));
						const auto q = req.QueryParam("q").value_or("");
						uint32_t offset = 0, set = 0, id = 0;
						if (!Text(q, 100) || !live::Number(req.QueryParam("offset").value_or("0"), offset) ||
						    !live::Number(req.QueryParam("set").value_or("0"), set) ||
						    !live::Number(req.QueryParam("id").value_or("0"), id) || (action == "usage" && !id))
							return reply(Invalid());
						input = {{"action", action}, {"q", q}, {"offset", offset}, {"set", set}, {"id", id}};
						if (!titles && action == "list") input["enabled"] = req.QueryParam("enabled").value_or("");
						if (titles && action == "list") {
							input["category"] = req.QueryParam("category").value_or("");
							input["player_names"] = (req.caller->perms & auth::kPlayersRead) != 0;
							for (const char* key : {"skill_id", "class"}) {
								const auto field = req.QueryParam(key);
								if (!field || field->empty()) continue;
								uint32_t value;
								if (!live::Number(*field, value)) return reply(Invalid());
								input[key] = value;
							}
						}
					}
					const auto run = [&s, titles, input, entry, holder_dead_s, reply](bool online) {
						s.workers.Then<Response>(s.loop, [titles, input, entry, holder_dead_s, online](WorkerContext& ctx) {
							if (input.at("action") == "characters") return Characters(ctx, input);
							return titles ? Titles(ctx, input, entry, holder_dead_s, online) : Flags(ctx, input, entry);
						}, reply);
					};
					const auto action = StringField(input, "action").value_or("");
					if (!titles || (action != "grant" && action != "revoke")) return run(false);
					const auto id = input.find("char_id");
					if (id == input.end() || !id->is_number_unsigned() || !id->get<uint64_t>()) return run(false); // Titles refuses it
					const auto character = id->get<uint64_t>();
					const auto unknown = Response::Error(503, "unavailable",
						"World cannot say whether the character is online. Nothing was changed.");
					if (!s.world || !s.world->Connected()) return reply(unknown);
					s.world->Request("players.online", {{"id", character}},
						[run, reply, unknown](WorldLink::Result r) {
							if (!r.answered || r.status != protocol::Status::Ok || !r.body.is_object() ||
							    !r.body.contains("online") || !r.body.at("online").is_boolean()) return reply(unknown);
							run(r.body.at("online").get<bool>());
						}, 5000);
				});
		}
	}
}

} // namespace hs::control::api
