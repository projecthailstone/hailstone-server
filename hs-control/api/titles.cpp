#include "hs-control/api/transactional.h"
#include "hs-control/api/common.h"
#include "common/hs_audit.h"
#include "common/hs_world_warm.h"
#include "common/skills.h"
#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <iterator>
#include <map>
#include <string_view>

namespace hs::control::api {
namespace {
using http::Response;

constexpr const char* columns[] = {
	"id", "skill_id", "min_skill_value", "max_skill_value", "min_aa_points", "max_aa_points",
	"class", "gender", "char_id", "status", "item_id", "prefix", "suffix", "title_set"
};

std::string Fields()
{
	std::string sql;
	for (auto key : columns) {
		if (!sql.empty()) sql += ",";
		sql += fmt::format("`{}`", key);
	}
	return sql;
}

json TitleRow(MySQLRequestRow& r)
{
	json row = json::object();
	for (size_t i = 0; i < std::size(columns); ++i) row[columns[i]] = r[i] ? r[i] : "";
	return row;
}

Response Invalid(const std::string& message) { return Response::Error(400, "invalid", message); }
Response Conflict(const std::string& message) { return Response::Error(409, "conflict", message); }
Response Unavailable() { return Response::Error(503, "unavailable", "Title management unavailable. Refresh before retrying."); }

bool Text(const std::string& s, size_t limit)
{
	return s.size() <= limit && std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

bool Number(const json& input, const char* key, uint32_t& out)
{
	const auto i = input.find(key);
	if (i == input.end() || !i->is_number_integer() || i->get<uint64_t>() > UINT32_MAX) return false;
	out = i->get<uint32_t>();
	return true;
}

// All SQL row values are strings on the wire. Reject coercions and noncanonical
// IDs so exact snapshots remain comparable across reads and writes.
bool Integer(const json& row, const char* key, int64_t& out)
{
	const auto i = row.find(key);
	if (i == row.end() || !i->is_string()) return false;
	const auto& text = i->get_ref<const std::string&>();
	const auto end = text.data() + text.size();
	const auto parsed = std::from_chars(text.data(), end, out);
	return parsed.ec == std::errc{} && parsed.ptr == end && std::to_string(out) == text;
}

Response Browse(WorkerContext& ctx, const json& input, bool grants)
{
	auto query = StringField(input, "q");
	uint32_t offset = 0, set = 0;
	if (!query || !Text(*query, 100) || !Number(input, "offset", offset) ||
	    (grants && (!Number(input, "set", set) || set > INT32_MAX))) return Invalid("Check search and pagination.");
	const auto q = ctx.db.Escape(*query);
	if (grants) {
		auto result = ctx.db.QueryDatabase(fmt::format(
			"SELECT p.char_id,c.name,p.title_set FROM player_titlesets p LEFT JOIN character_data c ON c.id=p.char_id "
			"WHERE ({}=0 OR p.title_set={}) AND (LOCATE('{}',c.name)>0 OR LOCATE('{}',p.char_id)>0) "
			"ORDER BY p.id LIMIT 51 OFFSET {}", set, set, q, q, offset));
		if (!result.Success()) return Unavailable();
		json rows = json::array();
		for (auto r = result.begin(); r != result.end() && rows.size() < 50; ++r)
			rows.push_back({{"char_id",r[0]}, {"name",r[1] ? r[1] : ""}, {"title_set",r[2]}});
		return Ok({{"rows",rows}, {"more",result.RowCount() > 50}});
	}

	const auto category = StringField(input, "category").value_or("");
	std::string filter = "1";
	if (!category.empty()) {
		if (category != "linked" && category != "progression" && category != "special")
			return Invalid("Unknown title category.");
		filter += fmt::format(
			" AND CASE WHEN char_id>=0 OR item_id>0 THEN 'linked' "
			"WHEN skill_id>=0 OR min_aa_points>=0 OR max_aa_points>=0 THEN 'progression' "
			"WHEN title_set>0 OR status>=0 THEN 'special' ELSE '' END='{}'", category);
	}
	for (const char* field : {"skill_id","class"}) {
		if (!input.contains(field)) continue;
		uint32_t value;
		if (!Number(input,field,value) || (std::string_view(field)=="class" ?
		    value < 1 || value > 16 : value > EQ::skills::Skill2HPiercing))
			return Invalid("Check class and skill filters.");
		filter += fmt::format(" AND `{}`={}",field,value);
	}

	// Resolve only items referenced by titles, using the Content connection.
	// Character names must affect neither search nor totals without players.read.
	const bool names = input.value("player_names",false);
	std::string match = fmt::format(
		"LOCATE('{0}',prefix)>0 OR LOCATE('{0}',suffix)>0 OR LOCATE('{0}',id)>0 "
		"OR LOCATE('{0}',item_id)>0 OR LOCATE('{0}',title_set)>0 OR LOCATE('{0}',char_id)>0",q);
	if (names && !q.empty())
		match += fmt::format(" OR EXISTS(SELECT 1 FROM character_data c WHERE c.id=titles.char_id "
		                     "AND c.deleted_at IS NULL AND LOCATE('{}',c.name)>0)",q);
	if (!q.empty() && ctx.ContentReady()) {
		auto refs = ctx.db.QueryDatabase("SELECT DISTINCT item_id FROM titles WHERE item_id>0");
		if (!refs.Success()) return Unavailable();
		std::string ids = "0";
		for (auto row : refs) ids += "," + std::to_string(std::strtoul(row[0],nullptr,10));
		auto found = ctx.Content().QueryDatabase(fmt::format(
			"SELECT id FROM items WHERE id IN ({}) AND LOCATE('{}',Name)>0",ids,ctx.Content().Escape(*query)));
		if (!found.Success()) return Unavailable();
		for (auto row : found) match += " OR item_id=" + std::to_string(std::strtoul(row[0],nullptr,10));
	}
	if (!q.empty()) filter += " AND (" + match + ")";
	auto result = ctx.db.QueryDatabase(fmt::format(
		"SELECT p.*,c.n FROM (SELECT COUNT(*) n FROM titles WHERE {0}) c LEFT JOIN "
		"(SELECT {1} FROM titles WHERE {0} ORDER BY id LIMIT 50 OFFSET {2}) p ON 1 ORDER BY p.id",
		filter, Fields(), offset));
	if (!result.Success() || !result.RowCount()) return Unavailable();
	const uint64_t total = std::strtoull(result.begin()[std::size(columns)],nullptr,10);
	json rows = json::array();
	std::string item_ids = "0", characters = "0";
	for (auto r = result.begin(); r != result.end(); ++r) {
		if (!r[0]) continue;
		auto row = TitleRow(r);
		int64_t id;
		if (Integer(row,"item_id",id) && id>0) item_ids += "," + std::to_string(id);
		if (names && Integer(row,"char_id",id) && id>0) characters += "," + std::to_string(id);
		rows.push_back(std::move(row));
	}
	json page = {{"rows",rows}, {"more",offset+rows.size()<total}, {"total",total},
	             {"sets",json::array()}, {"items",json::object()}};
	auto groups = ctx.db.QueryDatabase(
		"SELECT t.title_set,g.n,TRIM(CONCAT_WS(' ',t.prefix,t.suffix)) FROM titles t "
		"JOIN (SELECT MIN(id) first_id, COUNT(*) n FROM titles WHERE title_set>0 GROUP BY title_set) g "
		"ON g.first_id=t.id ORDER BY t.title_set");
	if (!groups.Success()) return Unavailable();
	for (auto row : groups)
		page["sets"].push_back({{"id",row[0]}, {"count",row[1]}, {"sample",row[2] ? row[2] : ""}});
	if (item_ids != "0" && ctx.ContentReady()) {
		auto labels = ctx.Content().QueryDatabase("SELECT id,Name FROM items WHERE id IN ("+item_ids+") AND id>0");
		if (!labels.Success()) return Unavailable();
		for (auto row : labels) if (row[1]) page["items"][row[0]]=row[1];
	}
	if (names) {
		page["characters"]=json::object();
		auto labels = ctx.db.QueryDatabase("SELECT id,name FROM character_data WHERE deleted_at IS NULL AND id>0 AND id IN ("+characters+")");
		if (!labels.Success()) return Unavailable();
		for (auto row : labels) if (row[1]) page["characters"][row[0]]=row[1];
	}
	return Ok(page);
}

std::string Validate(const json& row)
{
	if (!row.is_object() || row.size() != std::size(columns)) return "Expected one complete title row.";
	for (auto key : columns) {
		if (!row.contains(key) || !row[key].is_string()) return fmt::format("Missing text field {}.", key);
	}
	const auto prefix = row["prefix"].get<std::string>();
	const auto suffix = row["suffix"].get<std::string>();
	// RoF2 profile fields have 32 bytes including the terminator.
	if (!Text(prefix, 31) || !Text(suffix, 31) || (prefix + suffix).find_first_not_of(' ') == std::string::npos)
		return "Supply a prefix or suffix. Each may contain up to 31 bytes without controls.";
	std::map<std::string, int64_t> n;
	for (auto key : columns) {
		if (std::string_view(key) == "prefix" || std::string_view(key) == "suffix" || std::string_view(key) == "id") continue;
		auto& value = n[key];
		if (!Integer(row, key, value) || value < -1 || value > INT32_MAX) return fmt::format("Invalid {}.", key);
	}
	if (n["class"] == 0 || n["class"] > 16 || n["gender"] > 2 || n["status"] > 255 ||
	    n["skill_id"] > EQ::skills::Skill2HPiercing || n["char_id"] == 0 || n["title_set"] < 0)
		return "Invalid class, gender, status, skill, character or title set.";
	if (n["skill_id"] == -1 && (n["min_skill_value"] >= 0 || n["max_skill_value"] >= 0))
		return "Select a skill before setting skill bounds.";
	if ((n["max_skill_value"] >= 0 && n["min_skill_value"] > n["max_skill_value"]) ||
	    (n["max_aa_points"] >= 0 && n["min_aa_points"] > n["max_aa_points"]))
		return "Minimum skill or AA points exceed the maximum.";
	return {};
}

Response Membership(WorkerContext& ctx, const json& input, bool grant, hs::audit::Entry& entry, uint32_t holder_dead_s,
	bool online_in_world)
{
	uint32_t set = 0, character = 0;
	if (!Number(input, "set", set) || !set || set > INT32_MAX || !Number(input, "char_id", character) || !character)
		return Invalid("Select a title set and character.");
	entry.target_key = fmt::format("{}/{}", set, character);
	auto titles = ctx.db.QueryDatabase(fmt::format("SELECT id FROM titles WHERE title_set={} LIMIT 1 FOR UPDATE", set));
	if (!titles.Success()) return Unavailable();
	if (!titles.RowCount()) return Conflict("No title uses this set.");
	auto owner = ctx.db.QueryDatabase(fmt::format(
		"SELECT id FROM character_data WHERE id={} AND deleted_at IS NULL FOR UPDATE", character));
	if (!owner.Success()) return Unavailable();
	if (!owner.RowCount()) return Conflict("Character is unavailable.");
	const auto lease = hs::warm::ReadLease(ctx.db, character, holder_dead_s, true);
	if (lease.error) return Unavailable();
	if (online_in_world || lease.Live()) return Conflict("The character is online. Log them out before changing title sets.");
	const auto where = fmt::format("char_id={} AND title_set={}", character, set);
	auto found = ctx.db.QueryDatabase("SELECT id FROM player_titlesets WHERE " + where + " FOR UPDATE");
	if (!found.Success()) return Unavailable();
	if (bool(found.RowCount()) == grant) return Conflict("Grant status changed. Refresh grants.");
	auto result = ctx.db.QueryDatabase(grant ? "INSERT INTO player_titlesets SET " +
		fmt::format("char_id={}, title_set={}", character, set) : "DELETE FROM player_titlesets WHERE " + where);
	if (!result.Success() || result.RowsAffected() != (grant ? 1 : found.RowCount())) return Unavailable();
	const auto assignment = Dump({{"char_id", character}, {"title_set", set}});
	if (grant) entry.after = assignment;
	else entry.before = assignment;
	return Ok({{"message", grant ? "Title set granted." : "Title set revoked."}});
}

Response Save(WorkerContext& ctx, const json& input, bool remove, hs::audit::Entry& entry)
{
	if (!input.contains("row") || !input.contains("before")) return Invalid("Missing title selection.");
	const auto& row = input["row"];
	const auto& before = input["before"];
	int64_t id = 0;
	if (!Integer(row, "id", id) || id < 0 || id > UINT32_MAX ||
	    (id == 0 ? (!before.is_null() || remove) : !before.is_object()) || (remove && before != row))
		return Invalid("Invalid title selection.");
	entry.target_key = std::to_string(id);
	if (!remove) {
		const auto error = Validate(row);
		if (!error.empty()) return Invalid(error);
	}
	if (id) {
		auto locked = ctx.db.QueryDatabase(fmt::format("SELECT {} FROM titles WHERE id={} FOR UPDATE", Fields(), id));
		if (!locked.Success()) return Unavailable();
		if (!locked.RowCount() || TitleRow(locked.begin()) != before) return Conflict("Title changed. Refresh before editing.");
		entry.before = Dump(before);
		int64_t old_set = 0;
		if (Integer(before, "title_set", old_set) && old_set > 0 && (remove || row["title_set"] != before["title_set"])) {
			auto other = ctx.db.QueryDatabase(fmt::format(
				"SELECT id FROM titles WHERE title_set={} AND id<>{} LIMIT 1 FOR UPDATE", old_set, id));
			if (!other.Success()) return Unavailable();
			if (!other.RowCount()) {
				auto grants = ctx.db.QueryDatabase(fmt::format(
					"SELECT id FROM player_titlesets WHERE title_set={} LIMIT 1 FOR UPDATE", old_set));
				if (!grants.Success()) return Unavailable();
				if (grants.RowCount()) return Conflict("Revoke grants before removing the last title in this set.");
			}
		}
	}
	if (remove) {
		auto changed = ctx.db.QueryDatabase(fmt::format("DELETE FROM titles WHERE id={}", id));
		if (!changed.Success() || changed.RowsAffected() != 1) return Unavailable();
		return Ok({{"message", "Title deleted."}});
	}
	int64_t item = 0, character = 0;
	Integer(row, "item_id", item);
	Integer(row, "char_id", character);
	if (item > 0) {
		if (!ctx.ContentReady()) return Unavailable();
		auto found = ctx.Content().QueryDatabase(fmt::format("SELECT id FROM items WHERE id={}", item));
		if (!found.Success()) return Unavailable();
		if (!found.RowCount()) return Invalid("Item not found.");
	}
	if (character > 0) {
		auto found = ctx.db.QueryDatabase(fmt::format(
			"SELECT id FROM character_data WHERE id={} AND deleted_at IS NULL FOR UPDATE", character));
		if (!found.Success()) return Unavailable();
		if (!found.RowCount()) return Invalid("Character not found.");
	}
	std::string assignments;
	for (auto key : columns) {
		if (std::string_view(key) == "id") continue;
		if (!assignments.empty()) assignments += ",";
		assignments += fmt::format("`{}`='{}'", key, ctx.db.Escape(row[key].get<std::string>()));
	}
	auto result = ctx.db.QueryDatabase(id ? fmt::format("UPDATE titles SET {} WHERE id={}", assignments, id) :
		"INSERT INTO titles SET " + assignments);
	if (!result.Success()) return Unavailable();
	if (!id) id = result.LastInsertedID();
	if (!id) return Unavailable();
	entry.target_key = std::to_string(id);
	auto saved = ctx.db.QueryDatabase(fmt::format("SELECT {} FROM titles WHERE id={} FOR UPDATE", Fields(), id));
	if (!saved.Success() || !saved.RowCount()) return Unavailable();
	auto expected = row;
	expected["id"] = entry.target_key;
	if (TitleRow(saved.begin()) != expected) return Invalid("The database cannot represent these title fields.");
	entry.after = Dump(expected);
	return Ok({{"message", fmt::format("Title #{} saved.", id)}});
}

} // namespace

http::Response Titles(WorkerContext& ctx, const json& input, hs::audit::Entry entry, uint32_t holder_dead_s,
	bool online_in_world)
{
	if (!ctx.connected) return Unavailable();
	const auto action = StringField(input, "action").value_or("");
	if (action == "list" || action == "grants") return Browse(ctx, input, action == "grants");
	if (!ctx.store || !ctx.db.TransactionBeginStrict().Success()) return Unavailable();
	const auto reason = StringField(input, "reason").value_or("");
	const auto change = [&]() -> Response {
		if (!Transactional(ctx.db, action == "grant" || action == "revoke" ? "player_titlesets" : "titles")) return Unavailable();
		if (action == "grant" || action == "revoke") {
			if (!Transactional(ctx.db, "hs_character_online")) return Unavailable();
		}
		if (!Text(reason, 200) || reason.find_first_not_of(' ') == std::string::npos)
			return Invalid("Provide a reason of up to 200 bytes.");
		entry.message = reason;
		if (action == "grant" || action == "revoke") return Membership(ctx, input, action == "grant", entry, holder_dead_s, online_in_world);
		if (action == "save" || action == "delete") return Save(ctx, input, action == "delete", entry);
		return Invalid("Unknown title action.");
	};
	auto response = change();
	if (response.status != 200) {
		ctx.db.TransactionRollbackStrict();
		entry.result = response.status >= 500 ? "failed" : "denied";
		if (!ctx.store->WriteAudit(entry)) return Unavailable();
		return response;
	}
	if (!ctx.store->WriteAudit(entry)) {
		ctx.db.TransactionRollbackStrict();
		return Unavailable();
	}
	if (!ctx.db.TransactionCommitStrict().Success()) return Unavailable();
	return response;
}

} // namespace hs::control::api
