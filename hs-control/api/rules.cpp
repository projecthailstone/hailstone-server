#include "hs-control/api/transactional.h"
#include "hs-control/api/definitions.h"
#include "hs-control/world_link.h"
#include "common/hs_live_ops.h"
#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <string_view>

namespace hs::control::api {
namespace {
using http::Response;

struct Rule {
	const char* name;
	const char* type;
	const char* notes;
};

// Use the exact rules compiled into this build. Never offer arbitrary rule
// configuration through the dashboard, even if an older world sends it.
constexpr Rule catalog[] = {
#define RULE_INT(cat, name, value, notes) {#cat ":" #name, "int", notes},
#define RULE_REAL(cat, name, value, notes) {#cat ":" #name, "real", notes},
#define RULE_BOOL(cat, name, value, notes) {#cat ":" #name, "bool", notes},
#define RULE_STRING(cat, name, value, notes) {#cat ":" #name, "string", notes},
#include "common/ruletypes.h"
};

constexpr size_t kMaxStringRuleBytes = 65535; // rule_values.rule_value is TEXT

Response InvalidRule() { return Response::Error(400, "invalid", "Check rule type, active set, selection and reason."); }
Response Offline() { return Response::Error(503, "unavailable", "Rule state unavailable. Refresh before retrying."); }
Response Changed() { return Response::Error(409, "conflict", "Rule or ruleset changed. Refresh and review the current value."); }

bool TypedValue(std::string_view type, std::string_view value)
{
	if (type == "string") {
		return value.size() <= kMaxStringRuleBytes &&
			std::none_of(value.begin(), value.end(), [](unsigned char c) {
				return (c < 32 && c != '\n' && c != '\r' && c != '\t') || c == 127;
			});
	}
	if (value.empty() || value.size() > 48) return false;
	if (type == "bool") return value == "true" || value == "false";
	const auto end = value.data() + value.size();
	if (type == "int") {
		int32_t n = 0;
		auto r = std::from_chars(value.data(), end, n);
		return r.ec == std::errc{} && r.ptr == end;
	}
	if (type != "real") return false;
	float n = 0;
	auto r = std::from_chars(value.data(), end, n);
	return r.ec == std::errc{} && r.ptr == end && std::isfinite(n);
}

bool IsCompiledStringRule(std::string_view name)
{
	return std::any_of(std::begin(catalog), std::end(catalog), [&](const Rule& rule) {
		return name == rule.name && std::string_view(rule.type) == "string";
	});
}

bool ValidRule(const json& body)
{
	if ((body.size() != 5 && body.size() != 6) || !body.contains("id") || !body.at("id").is_number_integer() ||
	    body.at("id") < 0 || body.at("id") > 255 || !body.contains("before") ||
	    (!body.at("before").is_null() && !body.at("before").is_string()) ||
	    (body.contains("confirm") && (!body.at("confirm").is_boolean() || body.at("confirm") != true))) return false;
	const auto name = StringField(body, "name").value_or("");
	const auto value = StringField(body, "value").value_or("");
	const auto reason = StringField(body, "reason").value_or("");
	if (reason.size() > 200 || reason.find_first_not_of(' ') == std::string::npos ||
	    std::any_of(reason.begin(), reason.end(), [](unsigned char c) { return c < 32 || c == 127; })) return false;
	for (const auto& spec : catalog) {
		if (name == spec.name) return TypedValue(spec.type, value);
	}
	return false;
}

Response InvalidCatalog()
{
	return Response::Error(400, "invalid", "Check the rule search, ruleset ID and offset.");
}

bool CatalogFilter(const json& input)
{
	if (!input.is_object()) return false;
	for (auto it = input.begin(); it != input.end(); ++it) {
		if (!it.value().is_string()) return false;
		const auto& text = it.value().get_ref<const std::string&>();
		if (it.key() == "q") {
			if (text.size() > 80 || std::any_of(text.begin(), text.end(),
				[](unsigned char c) { return c < 32 || c == 127; })) return false;
		} else if (it.key() == "set" || it.key() == "offset") {
			uint32_t value = 0;
			if (!text.empty() && (!live::Number(text, value) || text != std::to_string(value) ||
				value > (it.key() == "set" ? 255u : 1000000u))) return false;
		} else return false;
	}
	return true;
}
} // namespace

Response RuleCatalog(WorkerContext& ctx, const json& input)
{
	if (!CatalogFilter(input)) return InvalidCatalog();
	if (!ctx.connected) return Offline();
	const auto query = input.value("q", "");
	const auto set = input.value("set", "");
	const auto page = input.value("offset", "");
	// Only exact compiled identifiers. The macro arguments are C++ identifiers;
	// a binary comparison excludes custom case variants.
	static const std::string allowed = [] {
		std::string names;
		for (const auto& rule : catalog) {
			if (!names.empty()) names += ',';
			names += fmt::format("'{}'", rule.name);
		}
		return names;
	}();
	static const std::string allowed_strings = [] {
		std::string names;
		for (const auto& rule : catalog) {
			if (std::string_view(rule.type) != "string") continue;
			if (!names.empty()) names += ',';
			names += fmt::format("'{}'", rule.name);
		}
		return names;
	}();
	// Apply the same projection to search and display. Do not let a search
	// match text that was suppressed. The set list includes empty sets and
	// stored IDs without a rule_sets row, without returning custom labels.
	std::string sql =
		"WITH visible AS (SELECT ruleset_id,rule_name,"
		"CASE WHEN BINARY rule_name IN (" + allowed_strings + ") AND OCTET_LENGTH(rule_value)<=65535 THEN rule_value "
		"WHEN OCTET_LENGTH(rule_value)<=48 AND (rule_value NOT REGEXP '[^0-9eE.+-]' "
		"OR BINARY rule_value IN ('true','false')) "
		"THEN rule_value END AS candidate,"
		"CASE WHEN notes IS NULL THEN '' WHEN OCTET_LENGTH(notes)<=1024 AND LOWER(notes) NOT REGEXP "
		"'[[:cntrl:]]|://|@|pass(word|wd|phrase)|secret|credential|webhook|bearer|authorization|"
		"(api|private|access|shared)[ _-]*key|token|(^|[^a-z])(pwd|key|auth|user(name)?)[[:space:]]*[:=]|"
		"[a-z0-9_+/=-]{32,}|private[ _-]' "
		"THEN notes END AS description FROM rule_values WHERE ruleset_id BETWEEN 0 AND 255 "
		"AND BINARY rule_name IN (" + allowed + ")";
	if (!set.empty()) sql += " AND ruleset_id=" + set;
	sql += "), matched AS (SELECT * FROM visible";
	if (!query.empty()) {
		const auto q = ctx.db.Escape(query);
		sql += fmt::format(" WHERE LOCATE(LOWER('{}'),LOWER(rule_name))>0 OR LOCATE(LOWER('{}'),LOWER(description))>0", q, q);
	}
	sql += " ORDER BY ruleset_id,rule_name LIMIT 51 OFFSET " + (page.empty() ? std::string("0") : page) +
		") SELECT ruleset_id, NULL AS rule_name,NULL AS candidate,NULL AS description FROM "
		"(SELECT ruleset_id FROM rule_sets UNION SELECT ruleset_id FROM rule_values) AS ids "
		"WHERE ruleset_id BETWEEN 0 AND 255 UNION ALL SELECT * FROM matched ORDER BY ruleset_id,rule_name";
	auto result = ctx.db.QueryDatabase(sql);
	if (!result.Success()) return Offline();
	json sets = json::array(), rows = json::array();
	bool more = false;
	for (auto row = result.begin(); row != result.end(); ++row) {
		if (!row[1]) {
			sets.push_back(row[0]);
			continue;
		}
		if (rows.size() >= 50) {
			more = true;
			continue;
		}
		const std::string_view name(row[1]);
		const auto spec = std::find_if(std::begin(catalog), std::end(catalog), [&](const Rule& r) { return name == r.name; });
		if (spec == std::end(catalog)) return Offline();
		const std::string_view value(row[2] ? row[2] : "");
		const bool boolean = std::string_view(spec->type) == "bool" && (value == "1" || value == "0");
		const bool valid_value = row[2] && (boolean || TypedValue(spec->type, value));
		rows.push_back({{"id", row[0]}, {"name", spec->name}, {"type", spec->type},
			{"value", valid_value ? json(row[2]) : json(nullptr)},
			{"notes", row[3] ? row[3] : ""}, {"notesHidden", !row[3]}});
	}
	return Ok({{"sets", sets}, {"rows", rows}, {"more", more}});
}

void DescribeRules(json& body)
{
	json types = json::object(), notes = json::object(), values = json::object();
	for (const auto& rule : catalog) {
		// Runtime rule values can contain free-form text. World reports their
		// compiled names separately so they can be validated without exposing
		// the stored or active text through this projection.
		if (std::string_view(rule.type) == "string") continue;
		const auto current = body.at("values").find(rule.name);
		if (current == body.at("values").end()) continue;
		types[rule.name] = rule.type;
		notes[rule.name] = rule.notes;
		values[rule.name] = *current;
	}
	const auto strings = body.find("string_names");
	if (strings != body.end() && strings->is_array()) {
		for (const auto& name : *strings) {
			if (!name.is_string()) continue;
			const auto found = std::find_if(std::begin(catalog), std::end(catalog), [&](const Rule& rule) {
				return name.get_ref<const std::string&>() == rule.name && std::string_view(rule.type) == "string";
			});
			if (found == std::end(catalog)) continue;
			types[found->name] = found->type;
			notes[found->name] = found->notes;
		}
	}
	body["types"] = std::move(types);
	body["notes"] = std::move(notes);
	body["values"] = std::move(values);
}

Response SaveRule(WorkerContext& ctx, const json& body, const std::string& active, int active_id,
	              hs::audit::Entry entry)
{
	if (!ValidRule(body)) return InvalidRule();
	auto& db = ctx.db;
	if (!ctx.connected || !ctx.store || !db.TransactionBeginStrict().Success()) return Offline();
	auto abort = [&](Response r) { db.TransactionRollbackStrict(); return r; };
	if (!Transactional(db, "rule_values")) return abort(Offline());
	const auto id = body.at("id").get<int>();
	const auto name = body.at("name").get<std::string>();
	const auto value = body.at("value").get<std::string>();
	auto set = db.QueryDatabase(fmt::format("SELECT name FROM rule_sets WHERE ruleset_id={} FOR UPDATE", id), false);
	if (!set.Success()) return abort(Offline());
	if (set.RowCount() != 1 || !set.begin()[0] ||
	    (id == active_id && active != set.begin()[0]) ||
	    (id != active_id && (body.at("before").is_null() || !body.contains("confirm") || body.at("confirm") != true)))
		return abort(Changed());
	const auto where = fmt::format("ruleset_id={} AND rule_name='{}'", id, db.Escape(name));
	const auto query = "SELECT rule_value FROM rule_values WHERE " + where + " FOR UPDATE";
	auto current = db.QueryDatabase(query, false);
	if (!current.Success()) return abort(Offline());
	if (current.RowCount() > 1 || (current.RowCount() && !current.begin()[0])) return abort(Changed());
	const json before = current.RowCount() ? json(current.begin()[0]) : json(nullptr);
	if (before != body.at("before") || before == value) return abort(Changed());
	const auto sql = before.is_null()
		? fmt::format("INSERT INTO rule_values(ruleset_id,rule_name,rule_value,notes) VALUES({},'{}','{}','')", id, db.Escape(name), db.Escape(value))
		: fmt::format("UPDATE rule_values SET rule_value='{}' WHERE {}", db.Escape(value), where);
	if (!db.QueryDatabase(sql, false).Success()) return abort(Offline());
	auto saved = db.QueryDatabase(query, false);
	if (!saved.Success() || saved.RowCount() != 1 || !saved.begin()[0] || value != saved.begin()[0]) return abort(Offline());
	entry.target_type = "rule_values";
	entry.target_key = fmt::format("{}/{}", id, name);
	entry.before = Dump(before);
	entry.after = Dump(body.at("value"));
	entry.message = body.at("reason").get<std::string>();
	if (!ctx.store->WriteAudit(entry)) return abort(Offline());
	if (!db.TransactionCommitStrict().Success()) return Offline();
	const bool startup = name == "World:ExpansionSettings" || name == "World:UseClientBasedExpansionSettings";
	return Ok({{"message", startup ? "Stored. This expansion rule requires a restart." :
		"Stored. Use Cluster → Server reloads → Rules and verify the runtime value."}});
}

void RegisterRuleWrites(http::Router& router, Services& s)
{
	router.AddSession("GET", "rule-zones", auth::kRulesRead, [&s](http::Request&, http::Reply reply) {
		if (!s.world || !s.world->Connected()) return reply(Offline());
		s.world->Request(protocol::op::kResumeMetrics, json::object(), [reply](WorldLink::Result r) {
			if (!r.answered || r.status != protocol::Status::Ok || !r.body.contains("zones") || !r.body["zones"].is_array())
				return reply(Offline());
			json zones = json::array();
			for (const auto& z : r.body["zones"]) {
				if (!z.is_object()) continue;
				zones.push_back(json{
					{"zone", z.value("zone", "")}, {"zone_id", z.value("zone_id", 0)},
					{"instance_id", z.value("instance_id", 0)},
					{"ruleset_id", z.value("ruleset_id", json(nullptr))},
					{"age_s", z.value("age_s", 0)},
				});
			}
			reply(Ok(json{{"zones", std::move(zones)}}));
		}, 5000);
	});
	router.AddSession("GET", "rule-catalog", auth::kRulesRead, [&s](http::Request& req, http::Reply reply) {
		json input = json::object();
		std::string_view query = req.query;
		while (!query.empty()) {
			const auto split = query.find('&');
			const auto param = query.substr(0, split);
			const auto eq = param.find('=');
			const auto key = http::PercentDecode(param.substr(0, eq), true);
			const auto value = http::PercentDecode(eq == param.npos ? "" : param.substr(eq + 1), true);
			if (!key || !value || input.contains(*key)) return reply(InvalidCatalog());
			input[*key] = *value;
			if (split == query.npos) break;
			query.remove_prefix(split + 1);
		}
		if (!CatalogFilter(input)) return reply(InvalidCatalog());
		s.workers.Then<Response>(s.loop, [input = std::move(input)](WorkerContext& ctx) {
			return RuleCatalog(ctx, input);
		}, reply);
	});
	router.AddSession("POST", "rules", auth::kRulesRead | auth::kClusterManage, [&s](http::Request& req, http::Reply reply) {
		const auto input = BodyObject(req, reply);
		if (!input) return;
		if (!ValidRule(*input)) return reply(InvalidRule());
		if (!s.world || !s.world->Connected()) return reply(Offline());
		hs::audit::Entry entry;
		entry.source = req.caller->AuditSource();
		entry.admin_id = req.caller->admin_id;
		entry.admin_name = req.caller->name;
		entry.role = auth::RoleName(req.caller->role);
		entry.request_id = req.request_id;
		entry.action = "rules.save";
		s.world->Request("rules.list", json::object(), [&s, entry, body = *input, reply](WorldLink::Result r) {
			if (!r.answered || r.status != protocol::Status::Ok || !r.body.contains("id") ||
			    !r.body.contains("values") || !r.body.contains("name") || !r.body.at("name").is_string()) return reply(Offline());
			if (!r.body.at("id").is_number_integer()) return reply(Offline());
			const int active_id = r.body.at("id").get<int>();
			const auto rule_name = body.at("name").get<std::string>();
			bool world_reports_string = false;
			const auto strings = r.body.find("string_names");
			if (IsCompiledStringRule(rule_name) && strings != r.body.end() && strings->is_array()) {
				world_reports_string = std::find(strings->begin(), strings->end(), rule_name) != strings->end();
			}
			if ((active_id == body.at("id") && !r.body.at("values").contains(rule_name) && !world_reports_string) ||
			    (active_id != body.at("id") &&
			     (!body.contains("confirm") || body.at("confirm") != true || body.at("before").is_null())))
				return reply(Changed());
			auto save = [&s, body, entry, reply](std::string active, int active_id) {
				s.workers.Then<Response>(s.loop, [body, entry, active = std::move(active), active_id](WorkerContext& ctx) {
					return SaveRule(ctx, body, active, active_id, entry);
				}, reply);
			};
			// Recheck the active set after the database worker is ready. If world changes rulesets
			// between this response and the transaction, the previous confirmation is no longer valid.
			if (active_id != body.at("id").get<int>()) {
				const auto first_world_since = s.world->GetState().since;
				s.world->Request("rules.list", json::object(), [&s, body, save, reply, first_world_since](WorldLink::Result latest) {
					if (!latest.answered || latest.status != protocol::Status::Ok ||
					    !latest.body.contains("id") || !latest.body.at("id").is_number_integer() ||
					    !latest.body.contains("name") || !latest.body.at("name").is_string() ||
					    latest.body.at("id") == body.at("id") || !s.world->Connected() ||
					    s.world->GetState().since != first_world_since) return reply(Changed());
					save(latest.body.at("name").get<std::string>(), latest.body.at("id").get<int>());
				}, 5000);
				return;
			}
			save(r.body.at("name").get<std::string>(), active_id);
		}, 5000);
	});
}
} // namespace hs::control::api
