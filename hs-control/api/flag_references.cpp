#include "hs-control/api/flag_references.h"
#include "hs-control/api/transactional.h"
#include "common/content_apply.h"
#include "common/content_changes.h"
#include "common/hs_live_ops.h"
#include "common/strings.h"
#include "fmt/format.h"

#include <algorithm>
#include <array>
#include <map>
#include <set>

namespace hs::control::api {
namespace {
using http::Response;
namespace cc = hs::content::changes;
constexpr std::array<const char*, 2> columns{"content_flags", "content_flags_disabled"};
constexpr size_t max_rows = 5000;
constexpr size_t max_bytes = 4 * 1024 * 1024;

Response Failed() { return Response::Error(503, "unavailable", "Cannot verify flag references. Refresh before retrying."); }
Response Invalid() { return Response::Error(400, "invalid", "Check the flag, replacement and reviewed snapshot."); }
Response Conflict(const std::string& message) { return Response::Error(409, "conflict", message); }

std::string Quote(Database& db, const std::string& text) { return "'" + db.Escape(text) + "'"; }
bool Identifier(const std::string& name)
{
	return !name.empty() && name.size() <= 64 &&
		name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::string::npos;
}

bool Token(const std::string& name)
{
	return !name.empty() && name.size() <= 64 &&
		name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos;
}

bool Known(const std::string& name)
{
	// Only game content tables support rewrites. Custom columns still block
	// deletion when referenced, without disclosing their keys.
	static const std::set<std::string> known{
		"blocked_spells", "bot_starting_items", "doors", "find_locations", "fishing", "forage", "global_loot", "ground_spawns",
		"lootdrop", "lootdrop_entries", "loottable", "merchantlist", "npc_spells_entries", "object", "spawn2",
		"spawnentry", "start_zones", "starting_items", "tradeskill_recipe", "traps", "zone", "zone_points"
	};
	return known.count(name);
}

struct Table {
	std::string sql;
	std::vector<std::string> keys;
	std::array<bool, 2> fields{};
	bool valid_keys = true;
	bool safe = false;
	bool operator==(const Table&) const = default;
};
using Tables = std::map<std::string, Table>;

// Inspect the actual Content schema, even when the caller uses Player.
// A separate Content user can have different metadata visibility.
std::optional<Tables> Discover(Database& db, const std::string& schema)
{
	auto result = db.QueryDatabase(fmt::format(
		"SELECT c.TABLE_NAME,c.COLUMN_NAME,c.COLUMN_KEY,c.DATA_TYPE,t.ENGINE,t.TABLE_TYPE "
		"FROM information_schema.COLUMNS c JOIN information_schema.TABLES t "
		"ON t.TABLE_SCHEMA=c.TABLE_SCHEMA AND t.TABLE_NAME=c.TABLE_NAME "
		"WHERE c.TABLE_SCHEMA=BINARY {} AND (c.COLUMN_NAME IN ('content_flags','content_flags_disabled') "
		"OR c.COLUMN_KEY='PRI') ORDER BY c.TABLE_NAME,c.ORDINAL_POSITION", Quote(db, schema)), false);
	if (!result.Success()) return std::nullopt;
	Tables tables;
	for (auto r = result.begin(); r != result.end(); ++r) {
		if (!r[0] || !r[1] || !r[2] || !r[3]) return std::nullopt;
		auto& table = tables[r[0]];
		table.safe = r[4] && std::string_view(r[4]) == "InnoDB" && r[5] && std::string_view(r[5]) == "BASE TABLE";
		if (std::string_view(r[2]) == "PRI") {
			static const std::set<std::string> numeric{"tinyint","smallint","mediumint","int","bigint"};
			const bool zone = std::string_view(r[0]) == "find_locations" && std::string_view(r[1]) == "zone" && std::string_view(r[3]) == "varchar";
			table.valid_keys &= (numeric.count(r[3]) != 0 || zone) && Identifier(r[1]);
			table.keys.emplace_back(r[1]);
		}
		for (size_t i = 0; i < columns.size(); ++i) {
			if (Strings::ToLower(r[1]) == columns[i]) table.fields[i] = true;
		}
	}
	std::erase_if(tables, [](const auto& pair) { return !pair.second.fields[0] && !pair.second.fields[1]; });
	if (tables.empty() || tables.size() > 64) return std::nullopt;
	for (auto& [name, table] : tables) {
		if (!Identifier(name)) return std::nullopt;
		table.sql = fmt::format("`{}`.`{}`", schema, name);
	}
	return tables;
}

struct Source {
	std::string schema;
	Tables tables;
	bool writable = false;
};

// Determine authority independently of the Player compatibility views. A
// write must also see the lock held by this very session from Content.
std::optional<Source> Inspect(WorkerContext& ctx, bool lock)
{
	auto& content = ctx.Content();
	const std::string identity = fmt::format("SELECT DATABASE(),@@hostname,@@port,@@server_id,IS_USED_LOCK('{}'),CONNECTION_ID()",
		hs::content::kPublishLock);
	auto r = content.QueryDatabase(identity, false);
	if (!r.Success() || r.RowCount() != 1) return std::nullopt;
	auto c = r.begin();
	if (!c[0] || !Identifier(c[0])) return std::nullopt;
	auto tables = Discover(content, c[0]);
	if (!tables) return std::nullopt;
	Source source{c[0], std::move(*tables)};
	auto id = ctx.db.QueryDatabase(identity, false);
	if (!id.Success() || id.RowCount() != 1) return source;
	auto p = id.begin();
	for (int i : {1, 2, 3}) {
		if (!c[i] || !p[i] || std::string_view(c[i]) != p[i]) return source;
	}
	if (lock && (!c[4] || !p[5] || std::string_view(c[4]) != p[5])) return source;
	if (lock) {
		for (const auto& [name, table] : source.tables) {
			if (!ctx.db.QueryDatabase("SELECT 1 FROM " + table.sql + " WHERE 0", false).Success()) return std::nullopt;
		}
	}
	if (ctx.content_own || lock) {
		auto tables_on_player = Discover(ctx.db, source.schema);
		if (!tables_on_player || *tables_on_player != source.tables) return source;
	}
	source.writable = std::all_of(source.tables.begin(), source.tables.end(), [](const auto& p) { return p.second.safe; });
	return source;
}

struct Use {
	std::string table;
	std::string predicate;
	std::array<std::optional<std::string>, 2> values;
	std::array<bool, 2> matches{};
};

struct Plan {
	std::vector<Use> uses;
	json rows = json::array();
	std::string snapshot;
	bool writable = true;
};

std::string Trim(std::string_view value)
{
	const auto start = value.find_first_not_of(" \t\r\n");
	if (start == std::string_view::npos) return {};
	return std::string(value.substr(start, value.find_last_not_of(" \t\r\n") - start + 1));
}

std::vector<std::string> Tokens(const std::string& value, bool preserve = false)
{
	std::vector<std::string> result;
	size_t start = 0;
	while (start <= value.size()) {
		const auto end = value.find(',', start);
		const auto part = std::string_view(value).substr(start, end - start);
		if (preserve) result.emplace_back(part);
		else if (auto token = Trim(part); !token.empty()) result.emplace_back(std::move(token));
		if (end == std::string::npos) break;
		start = end + 1;
	}
	return result;
}

std::optional<Plan> Scan(Database& db, const Source& source, const std::string& token, bool lock,
                         const std::string& destination = {})
{
	Plan plan;
	plan.writable = source.writable && Token(token);
	std::string canonical = Dump(json::array({source.schema, token}));
	for (const auto& [name, table] : source.tables) {
		const bool keyed = Known(name) && table.valid_keys && !table.keys.empty();
		std::vector<std::string> keys, conditions;
		if (keyed) for (const auto& key : table.keys) keys.push_back("`" + key + "`");
		std::vector<std::string> select = keys;
		for (size_t i = 0; i < columns.size(); ++i) {
			const std::string col = columns[i];
			select.push_back(table.fields[i] ? "HEX(" + col + ")" : "NULL");
			if (!table.fields[i]) continue;
			// A rename must not silently adopt orphaned requirements for
			// its new name, even in an unrelated table or the opposite field.
			for (const auto* candidate : {&token, &destination}) {
				if (candidate->empty()) continue;
				conditions.push_back(fmt::format(
					"FIND_IN_SET(LOWER({}),LOWER(REPLACE(REPLACE(REPLACE(REPLACE({},' ',''),CHAR(9),''),CHAR(10),''),CHAR(13),'')))",
					Quote(db, *candidate), col));
			}
		}
		auto result = db.QueryDatabase(fmt::format("SELECT {} FROM {} WHERE {}{} LIMIT {}{}",
			Strings::Implode(",", select), table.sql, Strings::Implode(" OR ", conditions),
			keyed ? " ORDER BY " + Strings::Implode(",", keys) : "", max_rows + 1 - plan.uses.size(),
			lock ? " FOR UPDATE" : ""), false);
		if (!result.Success() || plan.uses.size() + result.RowCount() > max_rows) return std::nullopt;
		std::array<int, 2> counts{};
		std::array<std::vector<std::string>, 2> examples;
		for (auto r = result.begin(); r != result.end(); ++r) {
			Use use;
			use.table = name;
			std::vector<std::string> where, parts;
			for (size_t i = 0; i < keys.size(); ++i) {
				if (!r[i] || !Token(r[i])) return std::nullopt;
				parts.emplace_back(r[i]);
				where.push_back(keys[i] + "=" + Quote(db, r[i]));
			}
			use.predicate = Strings::Implode(" AND ", where);
			plan.writable &= keyed;
			json values = json::array({name, keys, parts});
			for (size_t i = 0; i < columns.size(); ++i) {
				auto value = r[keys.size() + i];
				if (!value) {
					values.push_back(nullptr);
					continue;
				}
				values.push_back(value);
				use.values[i] = cc::UnhexOf(value);
				if (!use.values[i]) return std::nullopt;
				for (const auto& part : Tokens(*use.values[i])) {
					if (part == token) use.matches[i] = true;
					if (!destination.empty() && Strings::ToLower(part) == Strings::ToLower(destination)) plan.writable = false;
					if (!Token(part) || (part != token && Strings::ToLower(part) == Strings::ToLower(token))) plan.writable = false;
				}
				if (use.matches[i]) {
					++counts[i];
					if (keyed && examples[i].size() < 3) examples[i].push_back(Strings::Implode("/", parts));
				}
			}
			if (!use.matches[0] && !use.matches[1]) plan.writable = false;
			canonical += Dump(values);
			if (canonical.size() > max_bytes) return std::nullopt;
			plan.uses.push_back(std::move(use));
		}
		for (size_t i = 0; i < columns.size(); ++i) {
			if (counts[i]) plan.rows.push_back({{"table", name}, {"column", columns[i]}, {"count", counts[i]}, {"samples", examples[i]}});
		}
	}
	plan.snapshot = cc::HexOf(cc::CanonicalHash(canonical));
	return plan;
}

bool Rewrite(Database& db, const Table& table, const Use& use, const std::string& old_name, const std::string& target)
{
	std::vector<std::string> updates, checks;
	for (size_t i = 0; i < columns.size(); ++i) {
		if (!use.matches[i]) continue;
		std::vector<std::string> result;
		bool added = false;
		for (const auto& raw : Tokens(*use.values[i], true)) {
			const auto token = Trim(raw);
			if (token == old_name || (!target.empty() && token == target)) {
				if (!target.empty() && !added) result.push_back(target);
				added = true;
			} else {
				// Whitespace can affect runtime matching. Never normalize
				// unrelated tokens while editing this requirement.
				if (!target.empty() && Strings::ToLower(token) == Strings::ToLower(target)) return false;
				result.push_back(raw);
			}
		}
		if (!target.empty() && use.values[1-i]) {
			for (const auto& opposite : Tokens(*use.values[1-i])) {
				if (opposite == old_name || Strings::ToLower(opposite) == Strings::ToLower(target)) return false;
			}
		}
		const auto replacement = Strings::Implode(",", result);
		const auto* descriptor = cc::FindTable(use.table);
		if (descriptor && descriptor->loaded) {
			const auto* column = descriptor->Column(columns[i]);
			if (!descriptor->editable || !column || !column->Writable() || !cc::CheckValue(*column, replacement).empty()) return false;
		}
		const auto assignment = columns[i] + std::string("=") + Quote(db, replacement);
		updates.push_back(assignment);
		checks.push_back("BINARY " + assignment);
	}
	if (updates.empty() || use.predicate.empty()) return false;
	const auto changed = db.QueryDatabase("UPDATE " + table.sql + " SET " + Strings::Implode(",", updates) +
		" WHERE " + use.predicate, false);
	if (!changed.Success() || changed.RowsAffected() != 1) return false;
	const auto exact = db.QueryDatabase("SELECT 1 FROM " + table.sql + " WHERE " + use.predicate +
		" AND " + Strings::Implode(" AND ", checks) + " FOR UPDATE", false);
	return exact.Success() && exact.RowCount() == 1;
}

json Flag(MySQLRequestRow& row)
{
	return {{"id",row[0]}, {"flag_name",row[1] ? row[1] : ""}, {"enabled",row[2] ? row[2] : ""},
	        {"notes",row[3] ? row[3] : ""}};
}

bool ValidFlag(const json& flag)
{
	if (!flag.is_object() || flag.size() != 4) return false;
	for (auto key : {"id", "flag_name", "enabled", "notes"}) if (!flag.contains(key) || !flag.at(key).is_string()) return false;
	uint32_t id;
	const auto notes = flag.at("notes").get<std::string>();
	return live::Number(flag.at("id").get<std::string>(), id) && id && id <= INT32_MAX && flag.at("id") == std::to_string(id)
		&& Token(flag.at("flag_name").get<std::string>()) && (flag.at("enabled") == "0" || flag.at("enabled") == "1")
		&& notes.size() <= 255 && std::none_of(notes.begin(), notes.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

struct Publication {
	hs::content::SqlApplyStore store;
	bool held = false;
	~Publication() { if (held) store.Unlock(); }
};
} // namespace

http::Response FlagReferences(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	if (!ctx.connected || !ctx.ContentReady()) return Failed();
	const auto action = StringField(input, "action").value_or("");
	auto& db = ctx.db;
	if (action == "usage") {
		if (!input.contains("id") || !input.at("id").is_number_integer() || input.at("id") <= 0 || input.at("id") > INT32_MAX)
			return Invalid();
		auto current = db.QueryDatabase(fmt::format("SELECT flag_name FROM content_flags WHERE id={}", input.at("id").get<uint32_t>()));
		if (!current.Success()) return Failed();
		if (current.RowCount() != 1 || !current.begin()[0]) return Conflict("Flag no longer exists.");
		auto source = Inspect(ctx, false);
		if (!source) return Failed();
		auto plan = Scan(ctx.Content(), *source, current.begin()[0], false);
		if (!plan) return Failed();
		return Ok({{"rows", plan->rows}, {"snapshot", plan->snapshot}, {"writable", plan->writable}, {"more", false}});
	}

	const bool rename = action == "save" || action == "rename";
	const bool erase = action == "delete";
	const bool replace = action == "replace";
	const bool reviewed = action == "rename" || replace || action == "remove";
	if ((!reviewed && !erase && !rename) || !input.contains("before") || !input.contains("row") ||
	    !ValidFlag(input.at("before")) || !ValidFlag(input.at("row")) || input.contains("replacement") != replace ||
	    (replace && !ValidFlag(input.at("replacement"))) || entry.message.empty()) return Invalid();
	const auto& before = input.at("before");
	const auto& row = input.at("row");
	const auto id = before.at("id").get<std::string>();
	const auto old_name = before.at("flag_name").get<std::string>();
	const auto target = rename ? row.at("flag_name").get<std::string>() :
		replace ? input.at("replacement").at("flag_name").get<std::string>() : "";
	const auto snapshot = StringField(input, "snapshot").value_or("");
	if (row.at("id") != id || (!rename && before != row) || (reviewed && snapshot.size() != 64) ||
	    Strings::ToLower(old_name) == Strings::ToLower(target)) return Invalid();

	// Serialize against reviewed content publications and deployment holds.
	// All mutations, including the Logs audit, use the same Player session.
	Publication publication{hs::content::SqlApplyStore(db)};
	std::string error, hold;
	const int acquired = publication.store.Lock(2, error);
	if (acquired < 0) return Failed();
	if (!acquired) return Conflict("Content publication in progress.");
	publication.held = true;
	if (!ctx.store || !hs::content::SqlApplyStore(ctx.Content()).ReadHold(hold, error)) return Failed();
	if (!hold.empty()) return Conflict("Content publication is on hold.");
	if (!db.QueryDatabase(std::string("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ"), false).Success() ||
	    !db.TransactionBeginStrict().Success()) return Failed();
	auto abort = [&](Response response) {
		db.TransactionRollbackStrict();
		return response;
	};
	if (!publication.store.SameSession(error) || !Transactional(db, "content_flags")) return abort(Failed());
	auto flags = db.QueryDatabase(std::string("SELECT id,flag_name,enabled,notes FROM content_flags ORDER BY id FOR UPDATE"), false);
	if (!flags.Success()) return abort(Failed());
	bool found = false, matched = false;
	for (auto f = flags.begin(); f != flags.end(); ++f) {
		const auto record = Flag(f);
		if (record == before) found = true;
		const auto key = Strings::ToLower(record.at("flag_name").get<std::string>());
		if (record != before && key == Strings::ToLower(old_name)) return abort(Conflict("Ambiguous source flag."));
		if (!target.empty() && key == Strings::ToLower(target)) {
			if (!replace || matched || record != input.at("replacement")) return abort(Conflict("Replacement changed or name already in use."));
			matched = true;
		}
	}
	if (!found || (replace && !matched)) return abort(Conflict("The selected flag changed."));
	auto source = Inspect(ctx, true);
	if (!source || !source->writable) return abort(Conflict("Cannot lock all physical content tables on the same database server."));
	auto plan = Scan(db, *source, old_name, true, rename ? target : "");
	if (!plan) return abort(Failed());
	if (!plan->writable || (reviewed ? plan->uses.empty() || snapshot != plan->snapshot : !plan->uses.empty()))
		return abort(Conflict("References changed or are not safely editable. Refresh and review them."));
	for (const auto& use : plan->uses) {
		if (!Rewrite(db, source->tables.at(use.table), use, old_name, target))
			return abort(Conflict("Cannot preserve the rewritten flags. Check lengths and opposing requirements."));
	}
	if (erase || rename) {
		const auto sql = erase ? "DELETE FROM content_flags WHERE id=" + id :
			"UPDATE content_flags SET flag_name=" + Quote(db, target) + ",enabled=" + row.at("enabled").get<std::string>() +
			",notes=" + Quote(db, row.at("notes").get<std::string>()) + " WHERE id=" + id;
		auto changed = db.QueryDatabase(sql, false);
		if (!changed.Success() || changed.RowsAffected() != 1) return abort(Failed());
		if (rename) {
			auto saved = db.QueryDatabase("SELECT id,flag_name,enabled,notes FROM content_flags WHERE id=" + id + " FOR UPDATE", false);
			if (!saved.Success() || saved.RowCount() != 1 || Flag(saved.begin()) != row) return abort(Failed());
		}
	}
	entry.target_key = id;
	entry.before = Dump({{"flag",before}, {"snapshot",plan->snapshot}, {"usage",plan->rows}});
	if (!erase) entry.after = Dump({{"flag",row}, {"replacement",target}, {"rewritten",plan->uses.size()}});
	if (!ctx.store->WriteAudit(entry)) return abort(Failed());
	if (!db.TransactionCommitStrict().Success()) return Failed();
	return Ok({{"message", "Flag change committed. Reload content flags and refresh affected content separately."}});
}
} // namespace hs::control::api
