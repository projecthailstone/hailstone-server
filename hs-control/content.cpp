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
#include "hs-control/aura_sql.h"
#include "hs-control/content.h"

#include "common/database.h"
#include "common/emu_constants.h"
#include "common/bodytypes.h"
#include "common/classes.h"
#include "common/races.h"
#include "common/content/world_content_service.h"
#include "common/hs_content_invalidate.h"
#include "common/hs_control_protocol.h"
#include "common/hs_live_ops.h"

#include "fmt/format.h"

#include <algorithm>
#include <set>
#include <string_view>

namespace hs::control::content {

namespace {

namespace cc = hs::content::changes;

std::string Quoted(const std::string& name)
{
	return "`" + name + "`";
}

std::string Like(Database& db, const std::string& s)
{
	std::string out;
	for (const char c : s) {
		if (c == '%' || c == '_' || c == '\\') {
			out += '\\';
		}
		out += c;
	}
	return db.Escape(out);
}

bool IsTextColumn(const cc::TableInfo& t, const std::string& name)
{
	const auto* c = t.Column(name);
	if (!c) {
		return !t.from_schema; // quest_scripts: path
	}
	const auto& d = c->data_type;
	return d == "char" || d == "varchar" || d.find("text") != std::string::npos || d == "enum" || d == "set";
}

bool WholeNumber(const std::string& s)
{
	return !s.empty() && s.size() <= 20 && s.find_first_not_of("0123456789") == std::string::npos;
}

// Additional fields displayed by specialized lists. These names are fixed, never request input.
const std::vector<std::string>& ListDetails(const cc::TableInfo& t)
{
	static const std::vector<std::string> auras{
		"npc_type", "spell_id", "distance", "aura_type", "spawn_type", "movement", "duration", "icon", "cast_time"
	};
	if (t.name == "auras") return auras;
	static const std::vector<std::string> evolving{
		"item_evo_id", "item_evolve_level", "item_id", "type", "sub_type", "required_amount"
	};
	if (t.name == "items_evolving_details") return evolving;
	static const std::vector<std::string> bots{
		"npc_spells_id", "type", "minlevel", "maxlevel", "priority", "manacost", "recast_delay",
		"resist_adjust", "min_hp", "max_hp", "bucket_name", "bucket_value", "bucket_comparison"
	};
	if (t.name == "bot_spells_entries") return bots;
	static const std::vector<std::string> npc_spells{
		"npc_spells_id", "spellid", "type", "minlevel", "maxlevel", "priority", "manacost", "recast_delay",
		"resist_adjust", "min_hp", "max_hp", "min_expansion", "max_expansion", "content_flags", "content_flags_disabled"
	};
	if (t.name == "npc_spells_entries") return npc_spells;
	static const std::vector<std::string> emotes{"emoteid", "event_", "type"};
	static const std::vector<std::string> recipes{"tradeskill", "trivial", "enabled", "quest"};
	static const std::vector<std::string> entries{
		"recipe_id", "iscontainer", "componentcount", "successcount", "failcount", "salvagecount"
	};
	static const std::vector<std::string> none;
	if (t.name == "npc_emotes") return emotes;
	if (t.name == "tradeskill_recipe") return recipes;
	if (t.name == "tradeskill_recipe_entries") return entries;
	return none;
}

std::vector<std::string> ListColumns(const cc::TableInfo& t)
{
	std::vector<std::string> cols = t.key;
	for (const auto* extra : {&t.label, &t.zone_column}) {
		if (!extra->empty() && std::find(cols.begin(), cols.end(), *extra) == cols.end()) {
			cols.push_back(*extra);
		}
	}
	for (const auto& field : ListDetails(t)) {
		if (t.Column(field) && std::find(cols.begin(), cols.end(), field) == cols.end()) {
			cols.push_back(field);
		}
	}
	return cols;
}

json ListItem(const cc::TableInfo& t, const std::vector<std::string>& cols, const std::vector<const char*>& fields)
{
	cc::RowValues key;
	json          item = json::object();
	const auto&   details = ListDetails(t);
	for (size_t i = 0; i < cols.size(); ++i) {
		const auto v = fields[i] ? std::optional<std::string>(fields[i]) : std::nullopt;
		if (std::find(t.key.begin(), t.key.end(), cols[i]) != t.key.end()) {
			key[cols[i]] = v;
		}
		if (std::find(details.begin(), details.end(), cols[i]) != details.end()) {
			item[cols[i]] = v ? json(*v) : json(nullptr);
		}
		if (cols[i] == t.label) {
			item["label"] = v ? json(*v) : json(nullptr);
		}
		if (cols[i] == t.zone_column) {
			item["zone"] = v ? json(*v) : json(nullptr);
		}
	}
	item["key"] = changesets::RowValuesJson(key);
	return item;
}

const cc::TableInfo* Readable(const std::string& name, Answer& refused)
{
	const auto* t = cc::FindTable(name);
	if (!t) {
		refused = Answer::Error(404, "not_found", fmt::format("{} is not a content table (GET content/tables lists them)", name));
		return nullptr;
	}
	if (!t->loaded) {
		refused = Answer::Error(409, "not_available", fmt::format("{} is not in the content database", name));
		return nullptr;
	}
	return t;
}

bool KeyOf(const cc::TableInfo& t, const json& j, cc::RowValues& key, Answer& refused)
{
	cc::RowValues given;
	std::string   error;
	if (!changesets::RowValuesFrom(j, given, error) || !cc::KeyValues(t, given, key, error)) {
		refused = Answer::Error(400, "invalid", error.empty() ? "key is a JSON object of the key columns" : error);
		return false;
	}
	return true;
}

json NpcSearchColumns(const cc::TableInfo& table)
{
	static const std::set<std::string> numbers = {
		"tinyint", "smallint", "mediumint", "int", "bigint", "float", "double", "decimal"
	};
	json columns = json::object();
	for (const auto& c : table.info) {
		if (c.generated || c.Binary() || c.name.empty() ||
		    c.name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos)
			continue;
		if (numbers.contains(c.data_type)) columns[c.name] = "number";
		else if (IsTextColumn(table, c.name)) columns[c.name] = "text";
	}
	return columns;
}

const json& NpcNames()
{
	static const auto names = [] {
		json classes = json::object(), races = json::object(), bodies = json::object();
		classes["0"] = GetClassIDName(0);
		races["0"] = GetRaceIDName(0);
		bodies["0"] = BodyType::GetName(0);
		for (uint32_t id = 1; id <= UINT8_MAX; ++id) {
			const auto* name = GetClassIDName(id);
			if (name && std::string_view(name) != "Unknown") classes[std::to_string(id)] = name;
		}
		for (uint32_t id = 1; id <= UINT16_MAX; ++id) {
			const auto* name = GetRaceIDName(id);
			if (name && std::string_view(name) != "UNKNOWN RACE") races[std::to_string(id)] = name;
		}
		for (uint32_t id = 0; id <= UINT8_MAX; ++id) {
			if (BodyType::IsValid(id)) bodies[std::to_string(id)] = BodyType::GetName(id);
		}
		return json{{"classes",std::move(classes)}, {"races",std::move(races)}, {"bodytypes",std::move(bodies)}};
	}();
	return names;
}

} // namespace

Answer NpcSearch(Database& db, const json& input)
{
	static const std::set<std::string> params = {"q","level","levelOp","classes","races","bodytype","sort",
	                                             "direction","offset","limit","options","filters","zone","version"};
	static const std::vector<std::string> fields = {"id","name","level","class","race","bodytype","hp","mindmg","maxdmg"};
	static const std::map<std::string,std::string> ops = {
		{"eq","="}, {"ne","<>"}, {"lt","<"}, {"le","<="}, {"gt",">"}, {"ge",">="}
	};
	const auto invalid = [] { return Answer::Error(400, "invalid", "Check NPC filters, sorting and page size."); };
	if (!input.is_object()) return invalid();
	for (auto it = input.begin(); it != input.end(); ++it)
		if (!params.contains(it.key()) || !it.value().is_string()) return invalid();
	const auto get = [&](const char* key, const std::string& fallback = "") {
		const auto value = input.value(key, "");
		return value.empty() ? fallback : value;
	};
	const auto q = get("q"), op = get("levelOp","eq"), sort = get("sort","id");
	const auto direction = get("direction","asc"), options = get("options","0");
	uint32_t offset, limit;
	if (q.size() > 80 || std::any_of(q.begin(), q.end(), [](unsigned char c) { return c < 32 || c == 127; }) ||
	    !ops.contains(op) || (sort != "zone_name" && std::find(fields.begin(), fields.end(), sort) == fields.end()) ||
	    (direction != "asc" && direction != "desc") || (options != "0" && options != "1") ||
	    !live::Number(get("offset","0"), offset) || !live::Number(get("limit","50"), limit) || !limit || limit > 500)
		return invalid();

	std::string where = "1";
	const auto zone = get("zone"), version = get("version");
	if (!zone.empty() || !version.empty()) {
		uint32_t positive;
		if (!protocol::ValidShortName(zone) ||
		    (version != "-1" && (!live::Number(version, positive) || positive > INT16_MAX ||
		                         version != std::to_string(positive)))) return invalid();
		// The editor shows one exact placement version, including -1 only
		// when requested. Multiple points or groups must not duplicate NPCs.
		where += fmt::format(" AND id IN (SELECT e.npcID FROM spawnentry e JOIN spawn2 s "
		                     "ON s.spawngroupID=e.spawngroupID WHERE s.zone='{}' AND s.version={})", zone, version);
	}
	if (!q.empty()) {
		if (q.find_first_not_of("0123456789") == std::string::npos) {
			uint32_t id;
			if (!live::Number(q, id) || id > INT32_MAX) return invalid();
			where += fmt::format(" AND id={}", id);
		} else where += fmt::format(" AND LOCATE('{}',name)>0", db.Escape(q));
	}
	uint32_t number;
	if (const auto level = get("level"); !level.empty()) {
		if (!live::Number(level, number) || number > UINT8_MAX) return invalid();
		where += fmt::format(" AND level{}{}", ops.at(op), number);
	}
	if (const auto body = get("bodytype"); !body.empty()) {
		if (!live::Number(body, number) || number > INT32_MAX) return invalid();
		where += fmt::format(" AND bodytype={}", number);
	}
	const auto add_set = [&](const char* key, const char* column, uint32_t maximum) {
		const auto raw = get(key);
		if (raw.empty()) return true;
		if (raw.size() > 4096) return false;
		std::string_view list = raw;
		std::set<uint32_t> ids;
		std::string values;
		for (;;) {
			const auto pos = list.find(',');
			uint32_t id;
			if (!live::Number(list.substr(0, pos), id) || id > maximum || !ids.insert(id).second) return false;
			if (!values.empty()) values += ",";
			values += std::to_string(id);
			if (pos == list.npos) break;
			list.remove_prefix(pos + 1);
		}
		where += fmt::format(" AND `{}` IN ({})", column, values);
		return true;
	};
	if (!add_set("classes","class",UINT8_MAX) || !add_set("races","race",UINT16_MAX)) return invalid();
	Answer answer;
	const auto* table = Readable("npc_types", answer);
	if (!table) return answer;
	// Combine advanced predicates with AND. Only the loaded descriptor can
	// supply a column, and each type accepts a fixed set of operators.
	if (const auto raw = get("filters"); !raw.empty()) {
		if (raw.size() > 4096) return invalid();
		const auto clauses = json::parse(raw, nullptr, false);
		if (!clauses.is_array() || clauses.size() > 8) return invalid();
		const auto available = NpcSearchColumns(*table);
		for (const auto& clause : clauses) {
			if (!clause.is_object() || clause.size() != 3) return invalid();
			for (const auto* key : {"field","op","value"})
				if (!clause.contains(key) || !clause.at(key).is_string()) return invalid();
			const auto field = clause.at("field").get<std::string>();
			const auto comparison = clause.at("op").get<std::string>();
			const auto value = clause.at("value").get<std::string>();
			if (!available.contains(field) || value.size() > 100 ||
			    std::any_of(value.begin(),value.end(),[](unsigned char c) { return c < 32 || c == 127; }))
				return invalid();
			if (available.at(field) == "number") {
				if (!ops.contains(comparison) || value.empty()) return invalid();
				std::string_view digits(value);
				if (digits.front() == '-') digits.remove_prefix(1);
				const auto dot = digits.find('.');
				if (digits.empty() || digits.front() == '.' || digits.back() == '.' ||
				    digits.find_first_not_of("0123456789.") != digits.npos ||
				    (dot != digits.npos && digits.find('.',dot + 1) != digits.npos)) return invalid();
				where += fmt::format(" AND {}{}{}", Quoted(field), ops.at(comparison), value);
			} else if (comparison == "eq" || comparison == "ne") {
				where += fmt::format(" AND {}{}'{}'", Quoted(field), ops.at(comparison), db.Escape(value));
			} else if ((comparison == "contains" || comparison == "lacks") && !value.empty()) {
				where += fmt::format(" AND LOCATE('{}',{}){}0", db.Escape(value), Quoted(field),
				                     comparison == "contains" ? ">" : "=");
			} else return invalid();
		}
	}

	auto projection = fields;
	std::string columns = "id,name,level,`class`,race,bodytype,hp,mindmg,maxdmg";
	for (const auto* extra : {"mana","assistradius","npc_spells_id","npc_faction_id","texture","helmtexture","gender"}) {
		projection.emplace_back(extra);
		columns += table->Column(extra) ? "," + Quoted(extra) : ",NULL AS " + Quoted(extra);
	}
	auto order = Quoted(sort) + " " + direction + (sort == "id" ? "" : ",id ASC");
	if (sort == "zone_name") {
		// Compare the first character independent of case-insensitive name
		// collations. The beta groups A-Z and U+00C0 through U+00DC first.
		order = fmt::format(
			"(HEX(CONVERT(LEFT(COALESCE(name,''),1) USING utf8mb4)) BETWEEN '41' AND '5A' OR "
			"HEX(CONVERT(LEFT(COALESCE(name,''),1) USING utf8mb4)) BETWEEN 'C380' AND 'C39C') {},name {},id ASC",
			direction == "asc" ? "DESC" : "ASC", direction);
	}
	// Scoped browsing includes the filtered total even past the last page.
	// A single statement keeps counts and rows on the same snapshot.
	const auto query = zone.empty() ? fmt::format(
		"SELECT {} FROM npc_types WHERE {} ORDER BY {} LIMIT {} OFFSET {}", columns, where, order, limit + 1, offset)
		: fmt::format("WITH matched AS (SELECT {} FROM npc_types WHERE {}) "
		              "SELECT p.*,counts.total FROM (SELECT COUNT(*) AS total FROM matched) counts "
		              "LEFT JOIN (SELECT * FROM matched ORDER BY {} LIMIT {} OFFSET {}) p ON 1 ORDER BY {}",
		              columns, where, order, limit + 1, offset, order);
	auto result = db.QueryDatabase(query);
	uint32_t total = 0;
	if (!result.Success() || (!zone.empty() &&
	    (!result.RowCount() || !live::Number(result.begin()[projection.size()], total))))
		return Answer::Error(503, "db_error", "Cannot load NPCs.");
	const auto& names = NpcNames();
	json rows = json::array();
	for (auto r = result.begin(); r != result.end() && rows.size() < limit; ++r) {
		if (!r[0]) continue;
		json row = json::object();
		for (size_t i = 0; i < projection.size(); ++i) row[projection[i]] = r[i] ? r[i] : "";
		row["className"] = names.at("classes").value(row.at("class").get<std::string>(), "Unknown");
		row["raceName"] = names.at("races").value(row.at("race").get<std::string>(), "UNKNOWN RACE");
		row["bodytypeName"] = names.at("bodytypes").value(row.at("bodytype").get<std::string>(), "UNKNOWN BODY TYPE");
		rows.push_back(std::move(row));
	}
	answer.body = {{"rows",std::move(rows)}, {"more",result.RowCount() > limit}};
	if (!zone.empty()) answer.body["total"] = total;
	if (options == "1") {
		answer.body["options"] = names;
		answer.body["options"]["columns"] = NpcSearchColumns(*table);
	}
	return answer;
}

namespace {
Answer LootTree(Database& db, const json& input, bool direct)
{
	const auto invalid = [] { return Answer::Error(400, "invalid", "Choose one positive ID."); };
	if (!input.is_object() || input.size() != 1 || !input.contains("id") || !input.at("id").is_string()) return invalid();
	const auto key = input.at("id").get<std::string>();
	uint32_t id;
	if (!live::Number(key,id) || !id || (!direct && id > INT32_MAX) || key != std::to_string(id)) return invalid();

	const auto unavailable = [] { return Answer::Error(503, "db_error", "Cannot load loot details."); };
	const auto too_large = [] { return Answer::Error(422, "too_large", "Loot details exceed 256 links, 5,000 items or 5,000 NPCs."); };
	const auto fields = [](auto& result, auto& row, uint32_t first, uint32_t end) {
		json values = json::object();
		for (auto i = first; i < end; ++i) values[result.FieldName(i)] = row[i] ? json(row[i]) : json(nullptr);
		return values;
	};
	// These are published configuration values, including disabled and
	// expansion-specific entries. Do not estimate effective drop rates.
	if (!db.TransactionBeginStrict().Success()) return unavailable();
	const auto read = [&]() -> Answer {
		const auto source = direct ?
			"t.id,(SELECT COUNT(*) FROM global_loot WHERE loottable_id=t.id),t.id" :
			"n.id,n.name,COALESCE(n.loottable_id,0)";
		const auto from = direct ? "loottable t WHERE t.id" :
			"npc_types n LEFT JOIN loottable t ON t.id=n.loottable_id AND n.loottable_id<>0 WHERE n.id";
		auto root = db.QueryDatabase(fmt::format(
			"SELECT {},t.id,t.name,t.mincash,t.maxcash,t.avgcoin,t.done,t.min_expansion,t.max_expansion,"
			"t.content_flags,t.content_flags_disabled FROM {}={}", source, from, id), false);
		if (!root.Success() || root.RowCount() > 1) return unavailable();
		if (!root.RowCount()) return Answer::Error(404, "missing", direct ? "Loot table not found." : "NPC not found.");
		auto n = root.begin();
		uint32_t table;
		if (!n[2] || !live::Number(n[2],table)) return unavailable();
		Answer answer;
		answer.body = {{"id",key}, {"loottable",n[3] ? fields(root,n,3,root.ColumnCount()) : json(nullptr)}, {"drops",json::array()}};
		if (direct) {
			answer.body["globals"] = n[1];
			answer.body["npcs"] = json::array();
			auto npcs = db.QueryDatabase(fmt::format(
				"SELECT id,name,level,race FROM npc_types WHERE loottable_id={} ORDER BY id LIMIT 5001",table),false);
			if (!npcs.Success()) return unavailable();
			if (npcs.RowCount() > 5000) return too_large();
			for (auto r = npcs.begin(); r != npcs.end(); ++r)
				answer.body["npcs"].push_back({{"id",r[0]}, {"name",r[1] ? r[1] : ""},
				                              {"level",r[2] ? r[2] : ""}, {"race",r[3] ? r[3] : ""}});
		} else {
			answer.body["name"] = n[1] ? n[1] : "";
			answer.body["loottable_id"] = n[2];
		}
		if (!table) return answer;

		auto links = db.QueryDatabase(fmt::format(
			"SELECT e.loottable_id,e.lootdrop_id,e.multiplier,e.droplimit,e.mindrop,e.probability,"
			"d.id,d.name,d.min_expansion,d.max_expansion,d.content_flags,d.content_flags_disabled "
			"FROM loottable_entries e LEFT JOIN lootdrop d ON d.id=e.lootdrop_id WHERE e.loottable_id={} "
			"ORDER BY e.lootdrop_id,e.probability,e.multiplier,e.droplimit,e.mindrop LIMIT 257", table), false);
		if (!links.Success()) return unavailable();
		if (links.RowCount() > 256) return too_large();
		auto& drops = answer.body["drops"];
		std::map<std::string,std::vector<size_t>> indices;
		std::string ids;
		for (auto r = links.begin(); r != links.end(); ++r) {
			uint32_t drop;
			if (!r[1] || !live::Number(r[1],drop)) return unavailable();
			auto& positions = indices[r[1]];
			if (positions.empty()) {
				if (!ids.empty()) ids += ",";
				ids += std::to_string(drop);
			}
			positions.push_back(drops.size());
			drops.push_back({{"entry",fields(links,r,0,6)}, {"lootdrop",r[6] ? fields(links,r,6,links.ColumnCount()) : json(nullptr)},
			                 {"items",json::array()}});
		}
		if (ids.empty()) return answer;
		if (direct) {
			auto uses = db.QueryDatabase("SELECT lootdrop_id,COUNT(DISTINCT loottable_id) FROM loottable_entries "
				"WHERE lootdrop_id IN (" + ids + ") GROUP BY lootdrop_id", false);
			if (!uses.Success() || uses.RowCount() != indices.size()) return unavailable();
			for (auto r = uses.begin(); r != uses.end(); ++r) {
				if (!r[0] || !indices.contains(r[0])) return unavailable();
				for (auto index : indices.at(r[0])) drops[index]["uses"] = r[1];
			}
		}

		// Fetch each drop once. A repeated link still counts toward the
		// response cap for every copy of its items.
		auto items = db.QueryDatabase(
			"SELECT e.lootdrop_id,e.item_id,e.item_charges,e.equip_item,e.chance,e.disabled_chance,"
			"e.trivial_min_level,e.trivial_max_level,e.multiplier,e.npc_min_level,e.npc_max_level,"
			"e.min_expansion,e.max_expansion,e.content_flags,e.content_flags_disabled,i.Name,i.icon "
			"FROM lootdrop_entries e LEFT JOIN items i ON i.id=e.item_id WHERE e.lootdrop_id IN (" + ids + ") "
			"ORDER BY e.lootdrop_id,e.item_id,e.item_charges,e.equip_item,e.chance,e.disabled_chance,"
			"e.trivial_min_level,e.trivial_max_level,e.multiplier,e.npc_min_level,e.npc_max_level,"
			"e.min_expansion,e.max_expansion,BINARY e.content_flags,BINARY e.content_flags_disabled LIMIT 5001", false);
		if (!items.Success()) return unavailable();
		if (items.RowCount() > 5000) return too_large();
		size_t count = 0;
		for (auto r = items.begin(); r != items.end(); ++r) {
			if (!r[0]) return unavailable();
			auto found = indices.find(r[0]);
			if (found == indices.end()) return unavailable();
			count += found->second.size();
			if (count > 5000) return too_large();
			const json item = {{"entry",fields(items,r,0,15)}, {"name",r[15] ? json(r[15]) : json(nullptr)},
			                   {"icon",r[16] ? json(r[16]) : json(nullptr)}};
			for (auto index : found->second) drops[index]["items"].push_back(item);
		}
		return answer;
	};
	auto answer = read();
	db.TransactionRollbackStrict();
	return answer;
}

// The selector supplies fixed SQL identifiers, never user-supplied column names.
std::optional<std::string> LootMatch(Database& db, const std::string& q, const char* id, const char* name, bool item)
{
	if (q.empty()) return "1";
	if (q.size() > 80 || std::any_of(q.begin(),q.end(),[](unsigned char c){ return c < 32 || c == 127; }))
		return std::nullopt;
	if (q.find_first_not_of("0123456789") != std::string::npos)
		return fmt::format("LOCATE('{}',{})>0",db.Escape(q),name);
	uint32_t number;
	if (!live::Number(q,number) || !number || (item && number > INT32_MAX)) return std::nullopt;
	return fmt::format("{}={}",id,number);
}

bool LootPage(const json& input, bool choices, uint32_t& start, uint32_t& limit)
{
	if (!input.is_object()) return false;
	for (auto it = input.begin(); it != input.end(); ++it) {
		if (!it.value().is_string()) return false;
		if (it.key() == "q" || it.key() == "offset" || it.key() == "limit") continue;
		if (choices ? it.key() != "kind" : (it.key() != "item" && it.key() != "drop")) return false;
	}
	return live::Number(input.value("offset","0"),start) && live::Number(input.value("limit",choices ? "20" : "50"),limit)
	       && limit && limit <= 100;
}
} // namespace

Answer NpcLoot(Database& db, const json& input) { return LootTree(db,input,false); }
Answer LootTable(Database& db, const json& input) { return LootTree(db,input,true); }

Answer LootTables(Database& db, const json& input)
{
	const auto invalid = [] { return Answer::Error(400,"invalid","Check loot filters and page size."); };
	uint32_t start, limit;
	if (!LootPage(input,false,start,limit)) return invalid();
	auto where = LootMatch(db,input.value("q",""),"t.id","t.name",false);
	const auto drop = LootMatch(db,input.value("drop",""),"l.lootdrop_id","d.name",false);
	const auto item = LootMatch(db,input.value("item",""),"e.item_id","i.Name",true);
	if (!where || !drop || !item) return invalid();
	// Both filters must match the same linked drop. Numeric lookups also
	// resolve broken references, where the linked label no longer exists.
	if (*drop != "1" || *item != "1") {
		*where += " AND t.id IN (SELECT l.loottable_id FROM loottable_entries l LEFT JOIN lootdrop d ON d.id=l.lootdrop_id";
		if (*item != "1") *where += " JOIN lootdrop_entries e ON e.lootdrop_id=l.lootdrop_id LEFT JOIN items i ON i.id=e.item_id";
		*where += " WHERE " + *drop + " AND " + *item + ")";
	}
	auto result = db.QueryDatabase(fmt::format(
		"WITH matched AS (SELECT t.id,t.name,t.mincash,t.maxcash FROM loottable t WHERE t.id>0 AND {}) "
		"SELECT counts.total,p.id,p.name,COALESCE(l.links,0),COALESCE(n.npcs,0),"
		"GREATEST(0,COALESCE((SELECT MAX(id) FROM loottable),0),COALESCE((SELECT MAX(loottable_id) FROM loottable_entries),0),"
		"COALESCE((SELECT MAX(loottable_id) FROM npc_types),0),COALESCE((SELECT MAX(loottable_id) FROM global_loot),0)),"
		"GREATEST(0,COALESCE((SELECT MAX(id) FROM lootdrop),0),COALESCE((SELECT MAX(lootdrop_id) FROM loottable_entries),0),"
		"COALESCE((SELECT MAX(lootdrop_id) FROM lootdrop_entries),0)),p.mincash,p.maxcash FROM (SELECT COUNT(*) AS total FROM matched) counts "
		"LEFT JOIN (SELECT * FROM matched ORDER BY id LIMIT {} OFFSET {}) p ON 1 "
		"LEFT JOIN (SELECT loottable_id,COUNT(*) AS links FROM loottable_entries GROUP BY loottable_id) l ON l.loottable_id=p.id "
		"LEFT JOIN (SELECT loottable_id,COUNT(*) AS npcs FROM npc_types GROUP BY loottable_id) n ON n.loottable_id=p.id "
		"ORDER BY p.id",*where,limit,start));
	uint32_t total, last, last_drop;
	if (!result.Success() || !result.RowCount() || !live::Number(result.begin()[0],total) ||
	    !live::Number(result.begin()[5],last) || !live::Number(result.begin()[6],last_drop))
		return Answer::Error(503,"db_error","Cannot load loot tables.");
	json items = json::array();
	for (auto r = result.begin(); r != result.end(); ++r)
		if (r[1]) items.push_back({{"id",r[1]}, {"name",r[2] ? r[2] : ""}, {"drops",r[3]}, {"npcs",r[4]},
		                           {"mincash",r[7] ? r[7] : "0"}, {"maxcash",r[8] ? r[8] : "0"}});
	Answer answer;
	answer.body = {{"total",total}, {"nextId",last == UINT32_MAX ? "" : std::to_string(last+1)},
	               {"nextDrop",last_drop == UINT32_MAX ? "" : std::to_string(last_drop+1)}, {"items",std::move(items)}};
	return answer;
}

Answer LootChoices(Database& db, const json& input)
{
	const auto invalid = [] { return Answer::Error(400,"invalid","Choose item or drop and a valid page."); };
	uint32_t start, limit;
	if (!LootPage(input,true,start,limit)) return invalid();
	const auto kind = input.value("kind","");
	if (kind != "item" && kind != "drop") return invalid();
	const bool item = kind == "item";
	const auto where = LootMatch(db,input.value("q",""),"id","name",item);
	if (!where) return invalid();
	auto result = db.QueryDatabase(fmt::format(
		"WITH matched AS (SELECT id,name,{} AS icon FROM {} WHERE id>0 AND {}) "
		"SELECT counts.total,p.id,p.name,p.icon,COUNT(DISTINCT e.{}) FROM (SELECT COUNT(*) AS total FROM matched) counts "
		"LEFT JOIN (SELECT * FROM matched ORDER BY id LIMIT {} OFFSET {}) p ON 1 LEFT JOIN {} e ON e.{}=p.id "
		"GROUP BY counts.total,p.id,p.name,p.icon ORDER BY p.id",
		item ? "icon" : "NULL", item ? "items" : "lootdrop", *where, item ? "lootdrop_id" : "loottable_id", limit,start,
		item ? "lootdrop_entries" : "loottable_entries", item ? "item_id" : "lootdrop_id"));
	uint32_t total;
	if (!result.Success() || !result.RowCount() || !live::Number(result.begin()[0],total))
		return Answer::Error(503,"db_error","Cannot load loot choices.");
	json items = json::array();
	for (auto r = result.begin(); r != result.end(); ++r)
		if (r[1]) items.push_back({{"id",r[1]}, {"name",r[2] ? r[2] : ""}, {"icon",r[3] ? json(r[3]) : json(nullptr)}, {"uses",r[4]}});
	Answer answer;
	answer.body = {{"total",total}, {"items",std::move(items)}};
	return answer;
}

namespace {
Answer FactionError()
{
	return Answer::Error(503,"db_error","Cannot load faction records.");
}

Answer FactionPage(Database& db, const json& input, bool detail)
{
	const auto invalid = [] { return Answer::Error(400,"invalid","Check faction kind, search and page."); };
	if (!input.is_object()) return invalid();
	for (auto it = input.begin(); it != input.end(); ++it) {
		if (!it.value().is_string()) return invalid();
		if (it.key() == "kind") continue;
		if (detail ? it.key() != "id" : (it.key() != "q" && it.key() != "offset" && it.key() != "limit")) return invalid();
	}
	const auto kind = input.value("kind","");
	if (kind != "player" && kind != "npc") return invalid();
	const bool npc = kind == "npc";
	const auto table = npc ? "npc_faction" : "faction_list";
	const uint32_t max_id = npc ? INT32_MAX : INT16_MAX;
	const auto q = input.value(detail ? "id" : "q","");
	uint32_t start, limit, id = 0;
	if (!live::Number(input.value("offset","0"),start) || !live::Number(input.value("limit","25"),limit) ||
	    !limit || limit > 100 || q.size() > 80 ||
	    std::any_of(q.begin(),q.end(),[](unsigned char c){ return c < 32 || c == 127; })) return invalid();
	const bool numeric = !q.empty() && q.find_first_not_of("0123456789") == std::string::npos;
	if (numeric && !live::Number(q,id)) return invalid();
	std::string where = "id>0";
	if (detail) {
		if (!numeric || !id || id > max_id || q != std::to_string(id)) return invalid();
		where = fmt::format("id={}",id);
	} else if (!q.empty()) {
		where += fmt::format(" AND (LOCATE('{}',name)>0{})",db.Escape(q),numeric ? fmt::format(" OR id={}",id) : "");
	}

	// Task rewards with a zero amount name an NPC template. Otherwise
	// they apply to a player faction (TaskClientState::RewardTask).
	const auto task_filter = npc ? "COALESCE(faction_amount,0)=0" : "COALESCE(faction_amount,0)<>0";
	const auto columns = npc ? "id,name,primaryfaction,ignore_primary_assist" : "id,name,base";
	const auto totals = npc ?
		"COALESCE(f.name,''),COALESCE(e.n,0),COALESCE(n.n,0)" :
		"'',COALESCE(m.n,0),COALESCE(n.n,0),COALESCE(e.n,0),COALESCE(i.n,0)";
	const auto joins = npc ?
		"LEFT JOIN faction_list f ON f.id=p.primaryfaction AND f.id>0 "
		"LEFT JOIN (SELECT npc_faction_id,COUNT(*) n FROM npc_faction_entries GROUP BY npc_faction_id) e ON e.npc_faction_id=p.id "
		"LEFT JOIN (SELECT npc_faction_id,COUNT(*) n FROM npc_types GROUP BY npc_faction_id) n ON n.npc_faction_id=p.id " :
		"LEFT JOIN (SELECT faction_id,COUNT(*) n FROM faction_list_mod GROUP BY faction_id) m ON m.faction_id=p.id "
		"LEFT JOIN (SELECT primaryfaction,COUNT(*) n FROM npc_faction GROUP BY primaryfaction) n ON n.primaryfaction=p.id "
		"LEFT JOIN (SELECT faction_id,COUNT(*) n FROM npc_faction_entries GROUP BY faction_id) e ON e.faction_id=p.id "
		"LEFT JOIN (SELECT fid,COUNT(DISTINCT id) n FROM ("
		"SELECT id,factionmod1 AS fid FROM items WHERE factionmod1>0 UNION ALL "
		"SELECT id,factionmod2 FROM items WHERE factionmod2>0 UNION ALL "
		"SELECT id,factionmod3 FROM items WHERE factionmod3>0 UNION ALL "
		"SELECT id,factionmod4 FROM items WHERE factionmod4>0) refs GROUP BY fid) i ON i.fid=p.id ";
	if (!db.TransactionBeginStrict().Success()) return FactionError();
	const auto read = [&]() -> Answer {
		auto page = db.QueryDatabase(fmt::format(
			"WITH matched AS (SELECT {} FROM {} WHERE {}) SELECT c.total,p.*,{},COALESCE(t.n,0) "
			"FROM (SELECT COUNT(*) total FROM matched) c LEFT JOIN "
			"(SELECT * FROM matched ORDER BY name,id LIMIT {} OFFSET {}) p ON 1 {}"
			"LEFT JOIN (SELECT faction_reward,COUNT(*) n FROM tasks WHERE {} GROUP BY faction_reward) t ON t.faction_reward=p.id "
			"ORDER BY p.name,p.id",columns,table,where,totals,limit,start,joins,task_filter),false);
		uint32_t total;
		if (!page.Success() || !page.RowCount() || !live::Number(page.begin()[0],total)) return FactionError();
		const auto fields = [](auto& rows, auto& row, uint32_t first, uint32_t end) {
			json values = json::object();
			for (auto i = first; i < end; ++i) values[rows.FieldName(i)] = row[i] ? json(row[i]) : json(nullptr);
			return values;
		};
		json items = json::array();
		for (auto r = page.begin(); r != page.end(); ++r) {
			if (!r[1]) continue;
			const auto end = npc ? 5 : 4;
			json counts = npc ? json{{"entries",r[6]},{"npcs",r[7]},{"tasks",r[8]}} :
				json{{"modifiers",r[5]},{"primary",r[6]},{"standings",r[7]},{"items",r[8]},{"tasks",r[9]}};
			items.push_back({{"row",fields(page,r,1,end)}, {"counts",std::move(counts)}, {"primaryName",r[end]}});
		}
		Answer answer;
		if (!detail) {
			// First positive gap, including 1. Never suggest the zero sentinel.
			auto next = db.QueryDatabase(fmt::format(
				"SELECT MIN(candidate.id+1),{} FROM (SELECT 0 AS id UNION ALL SELECT id FROM {} WHERE id>0 AND id<{}) candidate "
				"LEFT JOIN {} existing ON existing.id=candidate.id+1 WHERE existing.id IS NULL",
				npc ? "NULL" : "(SELECT COALESCE(MAX(id),0) FROM faction_list_mod)",table,max_id,table),false);
			if (!next.Success() || !next.RowCount()) return FactionError();
			auto row = next.begin();
			uint32_t last = 0;
			if (!npc && (!row[1] || !live::Number(row[1],last))) return FactionError();
			answer.body = {{"items",std::move(items)}, {"total",total}, {"nextId",row[0] ? row[0] : ""},
			               {"nextMod",npc || last == UINT32_MAX ? "" : std::to_string(last+1)}};
			return answer;
		}
		if (items.empty()) return Answer::Error(404,"missing","Faction record not found.");
		answer.body = std::move(items.front());
		auto& body = answer.body;
		const auto too_large = [] { return Answer::Error(422,"too_large","Faction exceeds 10,000 assigned NPCs, 5,000 standings or 5,000 modifiers."); };
		const auto refs = [&](const char* key, const std::string& sql) {
			auto result = db.QueryDatabase(sql + " ORDER BY 2,1 LIMIT 50",false);
			if (!result.Success()) return false;
			body[key] = json::array();
			for (auto r = result.begin(); r != result.end(); ++r)
				body[key].push_back({{"id",r[0]},{"name",r[1] ? r[1] : ""},{"extra",r[2] ? r[2] : ""}});
			return true;
		};
		if (!refs("tasks",fmt::format("SELECT id,title,'' FROM tasks WHERE faction_reward={} AND {}",id,task_filter)))
			return FactionError();
		if (npc) {
			auto entries = db.QueryDatabase(fmt::format(
				"SELECT e.npc_faction_id,e.faction_id,e.value,e.npc_value,e.temp,f.name FROM npc_faction_entries e "
				"LEFT JOIN faction_list f ON f.id=e.faction_id WHERE e.npc_faction_id={} ORDER BY f.name,e.faction_id LIMIT 5001",id),false);
			auto assigned = db.QueryDatabase(fmt::format(
				"SELECT id,name,level,race,`class` FROM npc_types WHERE npc_faction_id={} ORDER BY name,id LIMIT 10001",id),false);
			if (!entries.Success() || !assigned.Success()) return FactionError();
			if (entries.RowCount() > 5000 || assigned.RowCount() > 10000) return too_large();
			body["entries"] = json::array();
			body["npcs"] = json::array();
			for (auto r = entries.begin(); r != entries.end(); ++r)
				body["entries"].push_back({{"row",fields(entries,r,0,5)},{"name",r[5] ? json(r[5]) : json(nullptr)}});
			for (auto r = assigned.begin(); r != assigned.end(); ++r) {
				json row = json::object();
				for (int i = 0; i < 5; ++i) row[assigned.FieldName(i)] = r[i] ? r[i] : "";
				body["npcs"].push_back(std::move(row));
			}
		} else {
			if (!refs("items",fmt::format("SELECT id,name,'' FROM items WHERE {} IN (factionmod1,factionmod2,factionmod3,factionmod4)",id)) ||
			    !refs("templates",fmt::format(
				"SELECT n.id,n.name,CASE WHEN n.primaryfaction={0} THEN IF(e.faction_id IS NULL,'primary','both') ELSE 'standing' END "
				"FROM npc_faction n LEFT JOIN npc_faction_entries e ON e.npc_faction_id=n.id AND e.faction_id={0} "
				"WHERE n.primaryfaction={0} OR e.faction_id IS NOT NULL",id))) return FactionError();
			auto base = db.QueryDatabase(fmt::format(
				"SELECT client_faction_id,`min`,`max`,unk_hero1,unk_hero2,unk_hero3 FROM faction_base_data WHERE client_faction_id={}",id),false);
			auto mods = db.QueryDatabase(fmt::format(
				"SELECT id,faction_id,mod_name,`mod` FROM faction_list_mod WHERE faction_id={} ORDER BY mod_name,id LIMIT 5001",id),false);
			auto associations = db.QueryDatabase(fmt::format(
				"SELECT COUNT(*) FROM faction_association WHERE {} IN (id,id_1,id_2,id_3,id_4,id_5,id_6,id_7,id_8,id_9,id_10)",id),false);
			if (!base.Success() || base.RowCount() > 1 || !mods.Success() || !associations.Success() || !associations.RowCount())
				return FactionError();
			if (mods.RowCount() > 5000) return too_large();
			body["base"] = nullptr;
			for (auto r = base.begin(); r != base.end(); ++r) body["base"] = fields(base,r,0,6);
			body["modifiers"] = json::array();
			for (auto r = mods.begin(); r != mods.end(); ++r) body["modifiers"].push_back(fields(mods,r,0,4));
			body["counts"]["associations"] = associations.begin()[0];
		}
		return answer;
	};
	auto answer = read();
	db.TransactionRollbackStrict();
	return answer;
}
} // namespace

namespace {
Answer RecipeUnavailable()
{
	return Answer::Error(503, "db_error", "Cannot read published recipes.");
}

// Suggestions and data share one content snapshot. They reserve nothing:
// the changeset insert still checks that each selected key is unused.
template <typename Read>
Answer RecipeSnapshot(Database& db, Read read)
{
	if (!db.TransactionBeginStrict().Success()) return RecipeUnavailable();
	auto answer = read();
	if (answer.ok()) {
		auto maxima = db.QueryDatabase(std::string(
			"SELECT COALESCE((SELECT MAX(id) FROM tradeskill_recipe),0),"
			"COALESCE((SELECT MAX(id) FROM tradeskill_recipe_entries),0)"), false);
		uint32_t recipe, entry;
		if (!maxima.Success() || maxima.RowCount() != 1 ||
		    !live::Number(maxima.begin()[0], recipe) || !live::Number(maxima.begin()[1], entry)) {
			answer = RecipeUnavailable();
		} else {
			answer.body["nextId"] = recipe >= INT32_MAX ? "" : std::to_string(recipe + 1);
			answer.body["nextEntry"] = entry >= INT32_MAX ? "" : std::to_string(entry + 1);
		}
	}
	db.TransactionRollbackStrict();
	return answer;
}
} // namespace

Answer Recipes(Database& db, const json& input)
{
	const auto invalid = [] { return Answer::Error(400, "invalid", "Check recipe filters, sorting and page size."); };
	if (!input.is_object()) return invalid();
	static const std::set<std::string> params{"q","skill","maxTrivial","sort","direction","offset","limit"};
	for (auto it = input.begin(); it != input.end(); ++it) {
		if (!params.contains(it.key()) || !it.value().is_string()) return invalid();
	}
	const auto q = input.value("q","");
	const auto sort = input.value("sort","name");
	const auto direction = input.value("direction","asc");
	uint32_t start, limit;
	if ((sort != "id" && sort != "name" && sort != "trivial" && sort != "skillneeded") ||
	    (direction != "asc" && direction != "desc") ||
	    !live::Number(input.value("offset","0"),start) || !live::Number(input.value("limit","25"),limit) ||
	    !limit || limit > 100 || q.size() > 80 ||
	    std::any_of(q.begin(),q.end(),[](unsigned char c){ return c < 32 || c == 127; })) return invalid();

	std::string filter = "id>0";
	for (const auto* key : {"skill","maxTrivial"}) {
		const auto text = input.value(key,"");
		if (text.empty()) continue;
		uint32_t number;
		if (!live::Number(text,number) || number > INT16_MAX) return invalid();
		filter += (std::string_view(key) == "skill" ? " AND tradeskill=" : " AND trivial<=") + std::to_string(number);
	}
	if (!q.empty()) {
		uint32_t id = 0;
		if (q.find_first_not_of("0123456789") == std::string::npos && !live::Number(q,id)) return invalid();
		filter += fmt::format(" AND (LOCATE('{}',name)>0 OR id={})",db.Escape(q),id);
	}

	return RecipeSnapshot(db, [&]() -> Answer {
		auto skills = db.QueryDatabase(
			std::string("SELECT tradeskill,COUNT(*) FROM tradeskill_recipe WHERE id>0 GROUP BY tradeskill"), false);
		if (!skills.Success()) return RecipeUnavailable();
		json counts = json::object();
		for (auto r = skills.begin(); r != skills.end(); ++r) {
			uint32_t count;
			if (!r[0] || !live::Number(r[1],count)) return RecipeUnavailable();
			counts[r[0]] = count;
		}

		// Count entries only for the requested page. An empty page still
		// returns the filtered total, even after the last recipe is deleted.
		auto page = db.QueryDatabase(fmt::format(
			"WITH matched AS (SELECT id,name,tradeskill,skillneeded,trivial,enabled,quest "
			"FROM tradeskill_recipe WHERE {0}) "
			"SELECT t.n,p.*,(SELECT COUNT(*) FROM tradeskill_recipe_entries WHERE recipe_id=p.id) AS entries "
			"FROM (SELECT COUNT(*) n FROM matched) t LEFT JOIN "
			"(SELECT * FROM matched ORDER BY {1} {2},id ASC LIMIT {3} OFFSET {4}) p ON 1 "
			"ORDER BY p.{1} {2},p.id ASC",filter,Quoted(sort),direction,limit,start),false);
		uint32_t total;
		if (!page.Success() || !page.RowCount() || !live::Number(page.begin()[0],total)) return RecipeUnavailable();
		json items = json::array();
		for (auto r = page.begin(); r != page.end(); ++r) {
			if (!r[1]) continue;
			json row = json::object();
			for (uint32_t i = 1; i < page.ColumnCount(); ++i) row[page.FieldName(i)] = r[i] ? r[i] : "";
			items.push_back(std::move(row));
		}
		Answer answer;
		answer.body = {{"total",total},{"counts",std::move(counts)},{"items",std::move(items)}};
		return answer;
	});
}

Answer Recipe(Database& db, const json& input)
{
	const auto invalid = [] { return Answer::Error(400, "invalid", "Choose one positive recipe ID."); };
	if (!input.is_object() || input.size() != 1 || !input.contains("id") || !input.at("id").is_string()) return invalid();
	uint32_t id;
	const auto key = input.at("id").get<std::string>();
	if (!live::Number(key,id) || !id || id > INT32_MAX || key != std::to_string(id)) return invalid();

	return RecipeSnapshot(db, [&]() -> Answer {
		Answer answer;
		answer.body = {{"items",json::object()},{"entries",json::array()}};
		for (const bool entries : {false,true}) {
			const auto sql = entries ?
				fmt::format("SELECT e.*,i.id,i.Name,i.icon FROM tradeskill_recipe_entries e "
				            "LEFT JOIN items i ON i.id=e.item_id WHERE e.recipe_id={} ORDER BY e.id LIMIT 5001",id) :
				fmt::format("SELECT r.*,i.id,i.Name,i.icon FROM tradeskill_recipe r "
				            "LEFT JOIN items i ON i.id=r.learned_by_item_id WHERE r.id={}",id);
			auto result = db.QueryDatabase(sql,false);
			if (!result.Success() || result.ColumnCount() < 4 || (!entries && result.RowCount() > 1))
				return RecipeUnavailable();
			if (!entries && !result.RowCount()) return Answer::Error(404,"missing","Recipe not found.");
			if (result.RowCount() > 5000)
				return Answer::Error(422,"too_large","Recipe exceeds 5,000 entries.");
			const auto end = result.ColumnCount() - 3;
			for (auto r = result.begin(); r != result.end(); ++r) {
				json row = json::object();
				for (uint32_t i = 0; i < end; ++i) row[result.FieldName(i)] = r[i] ? json(r[i]) : json(nullptr);
				if (r[end]) {
					answer.body["items"][r[end]] = {{"name",r[end+1] ? r[end+1] : ""},{"icon",r[end+2] ? r[end+2] : ""}};
				}
				if (entries) answer.body["entries"].push_back(std::move(row));
				else answer.body["row"] = std::move(row);
			}
		}
		return answer;
	});
}

namespace {
Answer TaskUnavailable()
{
	return Answer::Error(503, "db_error", "Cannot read published tasks.");
}

Answer TaskPage(Database& db, const json& input, bool choices)
{
	const auto invalid = [] { return Answer::Error(400, "invalid", "Check the task search, selector and page size."); };
	if (!input.is_object()) return invalid();
	for (auto it = input.begin(); it != input.end(); ++it) {
		if (!it.value().is_string() || (it.key() != "q" && it.key() != "offset" &&
		    it.key() != "limit" && !(choices && it.key() == "kind"))) return invalid();
	}
	const auto q = input.value("q", "");
	const auto kind = input.value("kind", "");
	uint32_t start, limit;
	if (!live::Number(input.value("offset", "0"), start) ||
	    !live::Number(input.value("limit", choices ? "20" : "25"), limit) || !limit || limit > 100 ||
	    q.size() > 80 || std::any_of(q.begin(), q.end(), [](unsigned char c) { return c < 32 || c == 127; })) {
		return invalid();
	}
	std::string filter = "id>0";
	if (!q.empty()) {
		uint32_t id = 0;
		if (q.find_first_not_of("0123456789") == std::string::npos && !live::Number(q, id)) return invalid();
		filter += fmt::format(" AND (LOCATE('{}',name)>0 OR id={})", db.Escape(q), id);
	}
	std::string source = "SELECT id,title AS name,type,enabled FROM tasks";
	if (choices) {
		if (kind == "npc") source = "SELECT id,name,NULL AS icon,0 AS uses_count FROM npc_types";
		else if (kind == "item") source = "SELECT id,Name AS name,icon,0 AS uses_count FROM items";
		else if (kind == "zone") {
			source = "SELECT zoneidnumber AS id,MIN(CONCAT(long_name,' (',short_name,')')) AS name,"
			         "NULL AS icon,0 AS uses_count FROM zone GROUP BY zoneidnumber";
		} else if (kind == "request" || kind == "replay") {
			source = fmt::format(
				"SELECT g.id,t.title AS name,NULL AS icon,g.uses_count FROM "
				"(SELECT {0}_timer_group AS id,MIN(id) AS first_id,COUNT(*) AS uses_count FROM tasks "
				"WHERE {0}_timer_group>0 GROUP BY {0}_timer_group) g JOIN tasks t ON t.id=g.first_id", kind);
		} else return invalid();
	}
	const auto extra = choices ? "p.icon,p.uses_count" :
		"p.type,p.enabled,(SELECT COUNT(*) FROM task_activities WHERE taskid=p.id),"
		"(SELECT COALESCE(MAX(id),0) FROM tasks)";
	auto results = db.QueryDatabase(fmt::format(
		"WITH matched AS (SELECT * FROM ({}) records WHERE {}) SELECT totals.n,p.id,p.name,{} "
		"FROM (SELECT COUNT(*) n FROM matched) totals LEFT JOIN "
		"(SELECT * FROM matched ORDER BY id LIMIT {} OFFSET {}) p ON 1 ORDER BY p.id",
		source, filter, extra, limit, start), false);
	uint32_t total;
	if (!results.Success() || !results.RowCount() || !live::Number(results.begin()[0], total)) return TaskUnavailable();
	Answer response;
	response.body = {{"total",total},{"items",json::array()}};
	if (!choices) {
		uint32_t last;
		if (!live::Number(results.begin()[6], last)) return TaskUnavailable();
		response.body["nextId"] = last >= INT32_MAX ? "" : std::to_string(last + 1);
	}
	for (auto r = results.begin(); r != results.end(); ++r) {
		if (!r[1]) continue;
		json item = {{"id",r[1]}};
		item[choices ? "name" : "title"] = r[2] ? r[2] : "";
		if (choices) {
			item["icon"] = r[3] ? json(r[3]) : json(nullptr);
			item["uses"] = r[4];
		} else {
			item["type"] = r[3] ? r[3] : "";
			item["enabled"] = r[4] ? r[4] : "";
			item["activities"] = r[5];
		}
		response.body["items"].push_back(std::move(item));
	}
	return response;
}
} // namespace

Answer TaskList(Database& db, const json& input) { return TaskPage(db, input, false); }
Answer TaskChoices(Database& db, const json& input) { return TaskPage(db, input, true); }

Answer TaskDetail(Database& db, const json& input)
{
	uint32_t id;
	if (!input.is_object() || input.size() != 1 || !input.contains("id") || !input.at("id").is_string() ||
	    !live::Number(input.at("id").get<std::string>(), id) || !id || id > INT32_MAX || input.at("id") != std::to_string(id)) {
		return Answer::Error(400, "invalid", "Choose one positive task ID.");
	}
	if (!db.TransactionBeginStrict().Success()) return TaskUnavailable();
	const auto read = [&]() -> Answer {
		Answer response;
		response.body = {{"classRestrictions",false}};
		const std::pair<const char*,std::string> queries[] = {
			{"row",fmt::format("SELECT * FROM tasks WHERE id={}", id)},
			{"activities",fmt::format("SELECT * FROM task_activities WHERE taskid={} ORDER BY activityid LIMIT 5001", id)},
			{"sets",fmt::format("SELECT * FROM tasksets WHERE taskid={} ORDER BY id LIMIT 5001", id)}
		};
		for (const auto& [name, query] : queries) {
			auto result = db.QueryDatabase(query, false);
			if (!result.Success()) return TaskUnavailable();
			if (result.RowCount() > 5000) return Answer::Error(422, "too_large", "Task links exceed the display limit.");
			auto rows = json::array();
			for (auto r = result.begin(); r != result.end(); ++r) {
				json item = json::object();
				for (uint32_t i = 0; i < result.ColumnCount(); ++i) {
					item[result.FieldName(i)] = r[i] ? json(r[i]) : json(nullptr);
				}
				rows.push_back(std::move(item));
			}
			if (std::string_view(name) == "row") {
				if (rows.empty()) return Answer::Error(404, "missing", "Task not found.");
				response.body[name] = std::move(rows[0]);
			} else response.body[name] = std::move(rows);
		}
		return response;
	};
	auto answer = read();
	db.TransactionRollbackStrict();
	return answer;
}

Answer Factions(Database& db, const json& input) { return FactionPage(db,input,false); }
Answer Faction(Database& db, const json& input) { return FactionPage(db,input,true); }

Answer SpawnNpcs(Database& db, const json& input)
{
	const auto invalid = [] { return Answer::Error(400, "invalid", "Check the NPC, zone short names and page size."); };
	static const std::set<std::string> params = {"q","zones","spawned","offset","limit"};
	if (!input.is_object()) return invalid();
	for (auto it = input.begin(); it != input.end(); ++it)
		if (!params.contains(it.key()) || !it.value().is_string()) return invalid();
	const auto q = input.value("q",""), zones = input.value("zones",""), spawned = input.value("spawned","1");
	uint32_t start, limit;
	if (!live::Number(input.value("offset","0"), start) || !live::Number(input.value("limit","25"), limit) ||
	    !limit || limit > 100 || (spawned != "0" && spawned != "1") ||
	    q.size() > 80 || std::any_of(q.begin(), q.end(), [](unsigned char c) { return c < 32 || c == 127; }))
		return invalid();

	std::string where = "1";
	if (!q.empty()) {
		if (q.find_first_not_of("0123456789") == std::string::npos) {
			uint32_t id;
			if (!live::Number(q,id) || id > INT32_MAX) return invalid();
			where = fmt::format("n.id={}", id);
		} else where = fmt::format("LOCATE('{}',n.name)>0", db.Escape(q));
	}
	if (spawned == "1" || !zones.empty()) {
		where += " AND n.id IN (SELECT e.npcID FROM spawnentry e JOIN spawn2 s ON s.spawngroupID=e.spawngroupID";
		if (!zones.empty()) {
			std::string_view rest(zones);
			std::set<std::string_view> seen;
			where += " WHERE LOWER(s.zone) IN (";
			for (;;) {
				const auto split = rest.find(',');
				const auto zone = rest.substr(0, split);
				if (!protocol::ValidShortName(zone) || !seen.insert(zone).second || seen.size() > 32) return invalid();
				if (seen.size() > 1) where += ",";
				where += fmt::format("'{}'", zone);
				if (split == rest.npos) break;
				rest.remove_prefix(split + 1);
			}
			where += ")";
		}
		where += ")";
	}

	// Zone filters select NPCs across versions. After paging, show every
	// assignment so shared groups and points outside the filter are visible.
	auto result = db.QueryDatabase(fmt::format(
		"WITH matched AS (SELECT n.id,n.name,n.level,n.race,n.`class` FROM npc_types n WHERE {}) "
		"SELECT DISTINCT counts.total,p.id,p.name,p.level,p.race,p.`class`,e.spawngroupID,BINARY LOWER(s.zone) AS short_name "
		"FROM (SELECT COUNT(*) AS total FROM matched) counts "
		"LEFT JOIN (SELECT * FROM matched ORDER BY id LIMIT {} OFFSET {}) p ON 1 "
		"LEFT JOIN spawnentry e ON e.npcID=p.id LEFT JOIN spawn2 s ON s.spawngroupID=e.spawngroupID "
		"ORDER BY p.id,e.spawngroupID,short_name LIMIT 25001", where, limit, start));
	uint32_t total;
	if (!result.Success() || !result.RowCount() || !live::Number(result.begin()[0], total))
		return Answer::Error(503, "db_error", "Cannot load spawn assignments.");
	if (result.RowCount() > 25000)
		return Answer::Error(422, "too_large", "Too many spawn assignments. Reduce the page size.");
	json items = json::array();
	std::set<std::string> names;
	for (auto r = result.begin(); r != result.end(); ++r) {
		if (!r[1]) continue;
		if (items.empty() || items.back().at("id") != r[1]) {
			if (!items.empty()) items.back()["zones"] = names;
			names.clear();
			items.push_back({{"id",r[1]}, {"name",r[2] ? r[2] : ""}, {"level",r[3] ? r[3] : ""},
			                 {"race",r[4] ? r[4] : ""}, {"class",r[5] ? r[5] : ""}, {"groups",json::array()}});
		}
		auto& groups = items.back()["groups"];
		if (r[6] && (groups.empty() || groups.back() != r[6])) groups.push_back(r[6]);
		if (r[7] && *r[7]) names.insert(r[7]);
	}
	if (!items.empty()) items.back()["zones"] = names;
	Answer answer;
	answer.body = {{"total",total}, {"items",std::move(items)}};
	return answer;
}

Answer SpawnGroups(Database& db, const json& input)
{
	const auto invalid = [] { return Answer::Error(400, "invalid", "Choose one NPC or spawn group ID."); };
	if (!input.is_object() || input.size() != 1 || (!input.contains("npc") && !input.contains("group")) ||
	    !input.begin()->is_string()) return invalid();
	const auto key = input.begin()->get<std::string>();
	uint32_t id;
	if (!live::Number(key,id) || !id || id > INT32_MAX || key != std::to_string(id)) return invalid();
	const auto where = input.contains("npc") ?
		fmt::format("g.id IN (SELECT spawngroupID FROM spawnentry WHERE npcID={})", id) : fmt::format("g.id={}", id);

	// Use separate, bounded queries in one snapshot. Joining points to
	// entries directly would multiply both, losing distinct sibling rows.
	const auto unavailable = [] { return Answer::Error(503, "db_error", "Cannot load spawn group details."); };
	if (!db.TransactionBeginStrict().Success()) return unavailable();
	const auto read = [&]() -> Answer {
		json items = json::array();
		std::map<std::string, size_t> index;
		std::string ids;
		for (const auto* kind : {"group","entries","points"}) {
			const bool group = std::string_view(kind) == "group";
			const bool entries = std::string_view(kind) == "entries";
			if (!group && ids.empty()) break;
			std::string sql;
			if (group) sql = "SELECT g.id,g.* FROM spawngroup g WHERE " + where + " ORDER BY g.id LIMIT 257";
			else if (entries) sql =
				"SELECT e.spawngroupID,e.*,n.name FROM spawnentry e LEFT JOIN npc_types n ON n.id=e.npcID "
				"WHERE e.spawngroupID IN (" + ids + ") ORDER BY e.spawngroupID,e.npcID LIMIT 5001";
			else sql = "SELECT s.spawngroupID,s.* FROM spawn2 s WHERE s.spawngroupID IN (" + ids +
			           ") ORDER BY s.spawngroupID,s.id LIMIT 5001";
			auto result = db.QueryDatabase(sql, false);
			if (!result.Success()) return unavailable();
			if (result.RowCount() > (group ? 256u : 5000u))
				return Answer::Error(422, "too_large", "Spawn details exceed 256 groups, 5,000 entries or 5,000 points.");
			const auto end = result.ColumnCount() - (entries ? 1 : 0);
			for (auto r = result.begin(); r != result.end(); ++r) {
				if (!r[0]) return unavailable();
				json row = json::object();
				for (uint32_t i = 1; i < end; ++i) row[result.FieldName(i)] = r[i] ? json(r[i]) : json(nullptr);
				if (group) {
					uint32_t group_id;
					if (!live::Number(r[0],group_id) || !index.emplace(r[0],items.size()).second) return unavailable();
					if (!ids.empty()) ids += ",";
					ids += std::to_string(group_id);
					items.push_back({{"group",std::move(row)}, {"entries",json::array()}, {"points",json::array()}});
				} else {
					const auto it = index.find(r[0]);
					if (it == index.end()) return unavailable();
					if (entries) row = {{"row",std::move(row)}, {"name",r[end] ? json(r[end]) : json(nullptr)}};
					items[it->second][kind].push_back(std::move(row));
				}
			}
		}
		Answer answer;
		answer.body = {{"items",std::move(items)}};
		return answer;
	};
	auto answer = read();
	db.TransactionRollbackStrict();
	return answer;
}

Answer EmoteIds(Database& db)
{
	// Suggest the next published IDs without reserving them. A group can
	// already be assigned to an NPC even when it has no lines.
	auto ids = db.QueryDatabase(
		"SELECT GREATEST(0,COALESCE(MAX(id),0)),GREATEST(0,COALESCE(MAX(emoteid),0),"
		"COALESCE((SELECT MAX(emoteid) FROM npc_types),0)) FROM npc_emotes");
	if (!ids.Success() || ids.RowCount() != 1)
		return Answer::Error(503, "db_error", "Cannot load emote IDs.");
	const auto next = [](const char* value, uint32_t limit) -> std::string {
		uint32_t highest;
		if (!value || !live::Number(value, highest) || highest >= limit) return {};
		return std::to_string(highest + 1);
	};
	Answer answer;
	answer.body = {{"id",next(ids.begin()[0], INT32_MAX)}, {"emoteid",next(ids.begin()[1], UINT32_MAX)}};
	return answer;
}

namespace {
bool NpcPage(const json& input, const char* selector, uint32_t& start, uint32_t& limit)
{
	if (!input.is_object()) return false;
	for (auto it = input.begin(); it != input.end(); ++it) {
		if (!it.value().is_string() || (it.key() != selector && it.key() != "offset" && it.key() != "limit")) return false;
	}
	return live::Number(input.value("offset","0"), start) && live::Number(input.value("limit","25"), limit) &&
	       limit > 0 && limit <= 100;
}

Answer NpcUsers(Database& db, bool spells, uint32_t id, uint32_t start, uint32_t limit)
{
	// Page NPCs before joining their spawn groups. A single statement keeps
	// the count, names and zones consistent even beyond the last page.
	auto result = db.QueryDatabase(fmt::format(
		"SELECT DISTINCT counts.total,p.id,p.name,p.lvl,BINARY LOWER(s.zone) AS short_name "
		"FROM (SELECT COUNT(*) AS total FROM npc_types WHERE {0}={1}) counts "
		"LEFT JOIN (SELECT id,name,{2} AS lvl FROM npc_types WHERE {0}={1} ORDER BY id LIMIT {3} OFFSET {4}) p ON 1 "
		"LEFT JOIN spawnentry e ON e.npcID=p.id LEFT JOIN spawn2 s ON s.spawngroupID=e.spawngroupID "
		"ORDER BY p.id,short_name LIMIT 25001", spells ? "npc_spells_id" : "emoteid", id,
		spells ? "level" : "NULL", limit, start));
	uint32_t total;
	if (!result.Success() || !result.RowCount() || !live::Number(result.begin()[0], total))
		return Answer::Error(503, "db_error", "Cannot load the NPCs.");
	if (result.RowCount() > 25000)
		return Answer::Error(422, "too_large", "This page exceeds 25,000 NPC and zone combinations.");

	json rows = json::array();
	for (auto r = result.begin(); r != result.end(); ++r) {
		if (!r[1]) continue;
		if (rows.empty() || rows.back().at("id") != r[1]) {
			rows.push_back({{"id",r[1]}, {"name",r[2] ? r[2] : ""}, {"zones",json::array()}});
			if (spells) rows.back()["level"] = r[3] ? r[3] : "";
		}
		if (r[4] && *r[4]) rows.back()["zones"].push_back(r[4]);
	}
	Answer answer;
	if (spells) answer.body = {{"total",total}, {"items",std::move(rows)}};
	else answer.body = {{"total",std::to_string(total)}, {"more",uint64_t(start) + limit < total}, {"rows",std::move(rows)}};
	return answer;
}
} // namespace

Answer EmoteGroups(Database& db, const std::string& group, const std::string& offset)
{
	uint32_t id, start = 0;
	if (!live::Number(group, id) || !id || group != std::to_string(id) ||
	    (!offset.empty() && (!live::Number(offset, start) || offset != std::to_string(start))))
		return Answer::Error(400, "invalid", "Choose a positive emote group and a nonnegative offset.");
	return NpcUsers(db, false, id, start, 25);
}

Answer NpcSpellUsers(Database& db, const json& input)
{
	uint32_t id, start, limit;
	if (!NpcPage(input, "id", start, limit) || !live::Number(input.value("id",""), id) || !id)
		return Answer::Error(400, "invalid", "Choose a positive NPC spell list ID and a valid page.");
	return NpcUsers(db, true, id, start, limit);
}

Answer NpcChoices(Database& db, const json& input)
{
	const auto invalid = [] { return Answer::Error(400, "invalid", "Check the NPC assignment, search and page."); };
	if (!input.is_object() || !input.contains("field") || !input.at("field").is_string()) return invalid();
	const auto field = input.at("field").get<std::string>();
	auto page = input;
	page.erase("field");
	uint32_t offset, limit;
	if (!NpcPage(page,"q",offset,limit)) return invalid();
	const auto q = input.value("q","");
	if (q.size() > 80 || std::any_of(q.begin(), q.end(), [](unsigned char c) { return c < 32 || c == 127; }))
		return invalid();
	const bool numeric = !q.empty() && q.find_first_not_of("0123456789") == std::string::npos;
	uint32_t id = 0;
	if (numeric && !live::Number(q,id)) return invalid();
	const auto matches = [&](const char* column) {
		return q.empty() || numeric ? std::string("1") : fmt::format("LOCATE('{}',{})>0", db.Escape(q), column);
	};
	const auto ids = [&](const char* column) {
		return numeric ? fmt::format("{0}>0 AND {0}={1}", column, id) : fmt::format("{}>0", column);
	};

	// Use only fixed sources and keys. Effect lists are independent of spell
	// lists even if a definition in each table happens to have the same ID.
	struct Source { const char* table; const char* entries; const char* key; };
	static const std::map<std::string,Source> sources = {
		{"loottable_id", {"loottable","loottable_entries","loottable_id"}},
		{"npc_faction_id", {"npc_faction","npc_faction_entries","npc_faction_id"}},
		{"npc_spells_id", {"npc_spells","npc_spells_entries","npc_spells_id"}},
		{"npc_spells_effects_id", {"npc_spells_effects","npc_spells_effects_entries","npc_spells_effects_id"}}
	};
	std::string choices;
	if (const auto it = sources.find(field); it != sources.end()) {
		const auto& src = it->second;
		choices = fmt::format(
			"SELECT d.id,d.name,COALESCE(e.n,0) AS linked FROM {} d LEFT JOIN "
			"(SELECT {} AS list_id,COUNT(*) AS n FROM {} GROUP BY {}) e ON e.list_id=d.id WHERE {} AND {}",
			src.table, src.key, src.entries, src.key, ids("d.id"), matches("d.name"));
	} else if (field == "alt_currency_id") {
		choices = fmt::format(
			"SELECT c.id,COALESCE(i.Name,CONCAT('Unknown #',c.item_id)) AS name,(i.id IS NOT NULL) AS linked "
			"FROM alternate_currency c LEFT JOIN items i ON i.id=c.item_id WHERE {} AND {}", ids("c.id"), matches("i.Name"));
	} else if (field == "merchant_id") {
		// Count all slots even when only one item matches. Group NPC names
		// separately to avoid multiplying the inventory of shared merchants.
		choices = fmt::format(
			"SELECT m.id,COALESCE(a.matched_name,a.name,'') AS name,m.linked FROM "
			"(SELECT l.merchantid AS id,COUNT(*) AS linked,MAX({}) AS item_match "
			"FROM merchantlist l LEFT JOIN items i ON i.id=l.item WHERE {} GROUP BY l.merchantid) m "
			"LEFT JOIN (SELECT merchant_id,MIN(name) AS name,MIN(CASE WHEN {} THEN name END) AS matched_name "
			"FROM npc_types WHERE {} GROUP BY merchant_id) a ON a.merchant_id=m.id "
			"WHERE m.item_match OR a.matched_name IS NOT NULL",
			matches("i.Name"), ids("l.merchantid"), matches("name"), ids("merchant_id"));
	} else return invalid();

	auto result = db.QueryDatabase(fmt::format(
		"WITH choices AS ({}) SELECT counts.total,p.id,p.name,p.linked FROM "
		"(SELECT COUNT(*) AS total FROM choices) counts "
		"LEFT JOIN (SELECT * FROM choices ORDER BY id LIMIT {} OFFSET {}) p ON 1 ORDER BY p.id",
		choices,limit,offset));
	uint32_t total;
	if (!result.Success() || !result.RowCount() || !live::Number(result.begin()[0],total))
		return Answer::Error(503, "db_error", "Cannot load NPC assignment choices.");
	json items = json::array();
	for (auto r = result.begin(); r != result.end(); ++r) {
		if (r[1]) items.push_back({{"id",r[1]}, {"name",r[2] ? r[2] : ""}, {"count",r[3]}});
	}
	Answer answer;
	answer.body = {{"total",total}, {"items",std::move(items)}};
	return answer;
}

namespace {
Answer MerchantUnavailable()
{
	return Answer::Error(503, "db_error", "Cannot load merchant records.");
}

Answer MerchantTooLarge()
{
	return Answer::Error(422, "too_large", "Merchant results exceed 5,000 slots or NPC placements. Narrow the selection.");
}

// Attach every associated NPC, even when only one matched the filter. Keep
// unspawned NPCs and collapse repeated placements in the same short name.
void MerchantNpcs(Database& db, const std::string& ids, std::map<std::string,json*>& lists, Answer& answer)
{
	if (ids.empty()) return;
	auto result = db.QueryDatabase(
		"SELECT DISTINCT n.merchant_id,n.id,n.name,BINARY LOWER(s.zone) AS short_name FROM npc_types n "
		"LEFT JOIN spawnentry e ON e.npcID=n.id LEFT JOIN spawn2 s ON s.spawngroupID=e.spawngroupID "
		"WHERE n.merchant_id IN (" + ids + ") ORDER BY n.merchant_id,n.id,short_name LIMIT 5001", false);
	if (!result.Success() || result.RowCount() > 5000) {
		answer = result.Success() ? MerchantTooLarge() : MerchantUnavailable();
		return;
	}
	for (auto r = result.begin(); r != result.end(); ++r) {
		if (!r[0] || !r[1] || !lists.contains(r[0])) {
			answer = MerchantUnavailable();
			return;
		}
		auto& npcs = *lists.at(r[0]);
		if (npcs.empty() || npcs.back().at("id") != r[1])
			npcs.push_back({{"id",r[1]}, {"name",r[2] ? r[2] : ""}, {"zones",json::array()}});
		if (r[3] && *r[3]) npcs.back()["zones"].push_back(r[3]);
	}
}
} // namespace

Answer Merchants(Database& db, const json& input)
{
	const auto invalid = [] { return Answer::Error(400, "invalid", "Check merchant filters and page size."); };
	static const std::set<std::string> params{"q","item","zone","version","offset","limit"};
	if (!input.is_object()) return invalid();
	for (auto it = input.begin(); it != input.end(); ++it)
		if (!it.value().is_string() || !params.contains(it.key())) return invalid();
	const auto q = input.value("q",""), item = input.value("item","");
	const auto zone = input.value("zone",""), version = input.value("version","");
	uint32_t offset, limit;
	if (!live::Number(input.value("offset","0"),offset) || !live::Number(input.value("limit","25"),limit) ||
	    !limit || limit > 100) return invalid();
	std::string where = "l.merchantid>0", npc;
	for (const auto* term : {&q,&item}) {
		if (term->empty()) continue;
		if (term->size() > 80 || std::any_of(term->begin(),term->end(),[](unsigned char c) { return c < 32 || c == 127; }))
			return invalid();
		const bool numeric = term->find_first_not_of("0123456789") == std::string::npos;
		uint32_t id = 0;
		if (numeric && (!live::Number(*term,id) || !id || id > INT32_MAX)) return invalid();
		if (term == &q) {
			if (numeric) where += fmt::format(" AND l.merchantid={}", id);
			else npc += fmt::format(" AND LOCATE('{}',n.name)>0", db.Escape(q));
		} else {
			where += " AND l.merchantid IN (SELECT m.merchantid FROM merchantlist m ";
			where += numeric ? fmt::format("WHERE m.item={})",id) :
				fmt::format("JOIN items i ON i.id=m.item WHERE LOCATE('{}',i.Name)>0)",db.Escape(item));
		}
	}
	if (!zone.empty() || !version.empty()) {
		uint32_t selected;
		if (!protocol::ValidShortName(zone) || (version != "-1" && (!live::Number(version,selected) ||
		    selected > INT16_MAX || version != std::to_string(selected)))) return invalid();
		// The beta merchant browser uses -1 for all placement versions.
		npc += fmt::format(" AND n.id IN (SELECT e.npcID FROM spawnentry e JOIN spawn2 s "
		                   "ON s.spawngroupID=e.spawngroupID WHERE s.zone='{}' AND s.version{})",zone,
		                   version == "-1" ? ">=-1" : "=" + version);
	}
	if (!npc.empty()) where += " AND l.merchantid IN (SELECT n.merchant_id FROM npc_types n WHERE n.merchant_id>0" + npc + ")";
	if (!db.TransactionBeginStrict().Success()) return MerchantUnavailable();
	const auto read = [&]() -> Answer {
		auto result = db.QueryDatabase(fmt::format(
			"WITH matched AS (SELECT l.merchantid AS id,COUNT(*) AS slots FROM merchantlist l WHERE {} GROUP BY l.merchantid) "
			"SELECT counts.total,p.id,p.slots,GREATEST(0,COALESCE((SELECT MAX(merchantid) FROM merchantlist),0),"
			"COALESCE((SELECT MAX(merchant_id) FROM npc_types),0)) FROM (SELECT COUNT(*) AS total FROM matched) counts "
			"LEFT JOIN (SELECT * FROM matched ORDER BY id LIMIT {} OFFSET {}) p ON 1 ORDER BY p.id",where,limit,offset),false);
		uint32_t total, last;
		if (!result.Success() || !result.RowCount() || !live::Number(result.begin()[0],total) ||
		    !live::Number(result.begin()[3],last)) return MerchantUnavailable();
		Answer answer;
		answer.body = {{"total",total}, {"nextId",last < INT32_MAX ? std::to_string(last + 1) : ""}, {"items",json::array()}};
		std::string ids;
		auto& items = answer.body["items"];
		for (auto r = result.begin(); r != result.end(); ++r) {
			if (!r[1]) continue;
			uint32_t id;
			if (!live::Number(r[1],id) || !id || id > INT32_MAX) return MerchantUnavailable();
			if (!ids.empty()) ids += ",";
			ids += std::to_string(id);
			items.push_back({{"id",r[1]}, {"count",r[2]}, {"npcs",json::array()}});
		}
		std::map<std::string,json*> lists;
		for (auto& item : items) lists.emplace(item.at("id").get<std::string>(), &item.at("npcs"));
		MerchantNpcs(db,ids,lists,answer);
		return answer;
	};
	auto answer = read();
	db.TransactionRollbackStrict();
	return answer;
}

Answer Merchant(Database& db, const json& input)
{
	const auto invalid = [] { return Answer::Error(400, "invalid", "Choose one positive merchant ID."); };
	if (!input.is_object() || input.size() != 1 || !input.contains("id") || !input.at("id").is_string()) return invalid();
	const auto key = input.at("id").get<std::string>();
	uint32_t id;
	if (!live::Number(key,id) || !id || id > INT32_MAX || key != std::to_string(id)) return invalid();
	if (!db.TransactionBeginStrict().Success()) return MerchantUnavailable();
	const auto read = [&]() -> Answer {
		auto result = db.QueryDatabase(fmt::format(
			"SELECT l.*,i.Name,i.price,i.icon,i.stacksize,i.id FROM merchantlist l LEFT JOIN items i ON i.id=l.item "
			"WHERE l.merchantid={} ORDER BY l.slot LIMIT 5001",id), false);
		if (!result.Success() || result.ColumnCount() < 8) return MerchantUnavailable();
		if (!result.RowCount()) return Answer::Error(404, "missing", "Merchant list not found.");
		if (result.RowCount() > 5000) return MerchantTooLarge();
		Answer answer;
		answer.body = {{"id",key}, {"items",json::array()}, {"npcs",json::array()}};
		const auto* descriptor = cc::FindTable("merchantlist");
		if (!descriptor) return MerchantUnavailable();
		uint32_t last = 0;
		const auto end = result.ColumnCount() - 5;
		for (auto r = result.begin(); r != result.end(); ++r) {
			json row = json::object();
			cc::RowValues stored;
			for (uint32_t i = 0; i < end; ++i) {
				const auto name = result.FieldName(i);
				row[name] = r[i] ? json(r[i]) : json(nullptr);
				stored[name] = r[i] ? std::optional<std::string>(r[i]) : std::nullopt;
			}
			uint32_t slot;
			if (row["merchantid"] != key || !row["slot"].is_string() ||
			    !live::Number(row.at("slot").get<std::string>(),slot) ||
			    (!answer.body["items"].empty() && slot <= last)) return MerchantUnavailable();
			last = slot;
			json entry = {{"row",std::move(row)}, {"readOnly",!r[end + 4] || !cc::CheckRow(*descriptor,stored).empty()}};
			auto i = end;
			for (const auto* label : {"name","price","icon","stacksize"}) {
				entry[label] = r[i] ? json(r[i]) : json(nullptr);
				++i;
			}
			answer.body["items"].push_back(std::move(entry));
		}
		answer.body["nextSlot"] = last < EQ::invtype::MERCHANT_SIZE ? std::to_string(last + 1) : "";
		std::map<std::string,json*> lists{{key,&answer.body.at("npcs")}};
		MerchantNpcs(db,key,lists,answer);
		return answer;
	};
	auto answer = read();
	db.TransactionRollbackStrict();
	return answer;
}

Answer AuraDirectory(Database& db, const json& input)
{
	if (!input.is_object() || !input.empty()) return Answer::Error(400, "invalid", "Aura directory takes no parameters.");
	auto result = db.QueryDatabase(fmt::format(
		"SELECT a.type,a.name,a.npc_type,a.spell_id,a.distance,a.aura_type,a.spawn_type,a.movement,"
		"a.duration,a.icon,a.cast_time,s.name,e.name,n.name,e.new_icon,{},{} FROM auras a "
		"LEFT JOIN spells_new s ON s.id=a.type LEFT JOIN spells_new e ON e.id=a.spell_id "
		"LEFT JOIN npc_types n ON n.id=a.npc_type ORDER BY a.type LIMIT 5001",
		HasPersistentEffect(AuraSpell::Cast), HasPersistentEffect(AuraSpell::Effect)), false);
	if (!result.Success()) return Answer::Error(503, "db_error", "Cannot read auras.");
	if (result.RowCount() > 5000) return Answer::Error(422, "invalid", "Use the paged content search for more than 5000 auras.");

	json rows = json::array();
	for (auto row = result.begin(); row != result.end(); ++row) {
		json entry = json::object();
		int i = 0;
		for (const char* key : {"type", "name", "npc_type", "spell_id", "distance", "aura_type", "spawn_type",
		     "movement", "duration", "icon", "cast_time", "casting_name", "spell_name", "npc_name", "new_icon",
		     "cast_persistent", "effect_persistent"}) {
			entry[key] = row[i] ? json(row[i]) : json(nullptr);
			++i;
		}
		rows.push_back(std::move(entry));
	}
	Answer answer;
	answer.body = {{"rows",std::move(rows)}};
	return answer;
}

Answer BotSpellLists(Database& db, const json& input)
{
	if (!input.is_object() || !input.empty())
		return Answer::Error(400,"invalid","Bot spell lists take no parameters.");

	// Only classes 1–16 have bot headers. Keep custom parent lists in the
	// global entry ID calculation, but count direct spells per class only.
	auto rows = db.QueryDatabase(std::string(
		"SELECT ids.last_id,n.id,n.name,n.parent_list,COALESCE(b.direct_count,0) "
		"FROM (SELECT COALESCE(MAX(id),0) AS last_id FROM bot_spells_entries) ids "
		"LEFT JOIN npc_spells n ON n.id BETWEEN 3001 AND 3016 "
		"LEFT JOIN (SELECT npc_spells_id,COUNT(*) AS direct_count FROM bot_spells_entries "
		"WHERE npc_spells_id BETWEEN 3001 AND 3016 GROUP BY npc_spells_id) b ON b.npc_spells_id=n.id "
		"ORDER BY n.id"), false);
	uint32_t last;
	if (!rows.Success() || !rows.RowCount() || !live::Number(rows.begin()[0],last))
		return Answer::Error(503,"db_error","Cannot read bot spell lists.");

	json items = json::array();
	for (auto r = rows.begin(); r != rows.end(); ++r) {
		if (!r[1]) continue;
		items.push_back({{"id",r[1]}, {"name",r[2] ? r[2] : ""}, {"parent_list",r[3] ? r[3] : "0"},
		                 {"spell_count",r[4]}});
	}
	Answer answer;
	answer.body = {{"items",std::move(items)}, {"nextId",last == UINT32_MAX ? "" : std::to_string(last + 1)}};
	return answer;
}

Answer NpcSpellLists(Database& db, const json& input)
{
	uint32_t start, limit;
	if (!NpcPage(input, "q", start, limit))
		return Answer::Error(400, "invalid", "Choose an offset and a page size of 1 to 100.");
	const auto q = input.value("q","");
	if (q.size() > 80 || std::any_of(q.begin(), q.end(), [](unsigned char c) { return c < 32 || c == 127; }))
		return Answer::Error(400, "invalid", "Search for a spell list by ID or name up to 80 bytes.");
	std::string where = "1";
	if (!q.empty()) {
		if (q.find_first_not_of("0123456789") == std::string::npos) {
			uint32_t id;
			if (!live::Number(q,id)) return Answer::Error(400, "invalid", "Invalid NPC spell list ID.");
			where = fmt::format("id={}", id);
		} else where = fmt::format("LOCATE('{}',name)>0", db.Escape(q));
	}
	// Aggregate direct assignments independently before joining the page.
	// npc_types can lack an index on npc_spells_id, so avoid a scan per list.
	auto result = db.QueryDatabase(fmt::format(
		"SELECT counts.total,p.id,p.name,p.parent_list,COALESCE(e.spell_count,0),COALESCE(n.npc_count,0) "
		"FROM (SELECT COUNT(*) AS total FROM npc_spells WHERE {0}) counts "
		"LEFT JOIN (SELECT id,name,parent_list FROM npc_spells WHERE {0} ORDER BY id LIMIT {1} OFFSET {2}) p ON 1 "
		"LEFT JOIN (SELECT npc_spells_id,COUNT(*) AS spell_count FROM npc_spells_entries "
		"GROUP BY npc_spells_id) e ON e.npc_spells_id=p.id "
		"LEFT JOIN (SELECT npc_spells_id,COUNT(*) AS npc_count FROM npc_types "
		"GROUP BY npc_spells_id) n ON n.npc_spells_id=p.id "
		"ORDER BY p.id", where, limit, start));
	uint32_t total;
	if (!result.Success() || !result.RowCount() || !live::Number(result.begin()[0], total))
		return Answer::Error(503, "db_error", "Cannot load NPC spell lists.");
	json items = json::array();
	for (auto r = result.begin(); r != result.end(); ++r) {
		if (r[1]) items.push_back({{"id",r[1]}, {"name",r[2] ? r[2] : ""}, {"parent_list",r[3] ? r[3] : ""},
		                           {"spell_count",r[4]}, {"npc_count",r[5]}});
	}
	Answer answer;
	answer.body = {{"total",total}, {"items",std::move(items)}};
	return answer;
}

Answer EvolutionOptions(Database& db, const std::string& kind)
{
	Answer result;
	json options = json::array();
	if (kind == "race") {
		static const auto races = [] {
			json entries = json::array();
			for (uint32_t id = 1; id <= UINT16_MAX; ++id) {
				const auto* name = GetRaceIDName(static_cast<uint16_t>(id));
				if (name && std::string_view(name) != "UNKNOWN RACE")
					entries.push_back({{"id",std::to_string(id)}, {"name",name}});
			}
			return entries;
		}();
		options = races;
	} else if (kind == "zone") {
		auto zones = db.QueryDatabase(
			"SELECT zoneidnumber,MIN(COALESCE(NULLIF(long_name,''),short_name)) FROM zone "
			"WHERE zoneidnumber BETWEEN 1 AND 65535 GROUP BY zoneidnumber ORDER BY zoneidnumber");
		if (!zones.Success()) return Answer::Error(503, "db_error", "Cannot load zone names.");
		for (auto row = zones.begin(); row != zones.end(); ++row)
			options.push_back({{"id",row[0]}, {"name",row[1] ? row[1] : ""}});
	} else {
		return Answer::Error(400, "invalid", "Choose race or zone.");
	}
	result.body = {{"options",std::move(options)}};
	return result;
}

Answer NextStringId(Database& db, const std::string& type)
{
	Answer result;
	const auto* table = Readable("db_str", result);
	if (!table) return result;
	cc::RowValues key;
	std::string error;
	if (!cc::KeyValues(*table, {{"id","1"},{"type",type}}, key, error))
		return Answer::Error(400, "invalid", error);
	// A gap starts at 1 or immediately after an occupied ID. Do the
	// comparison in one snapshot. Drafting still checks for collisions.
	auto id = db.QueryDatabase(fmt::format(
		"SELECT CASE WHEN NOT EXISTS (SELECT 1 FROM db_str WHERE type={0} AND id=1) THEN 1 "
		"ELSE (SELECT MIN(d.id+1) FROM db_str d LEFT JOIN db_str n ON n.type=d.type AND n.id=d.id+1 "
		"WHERE d.type={0} AND d.id BETWEEN 1 AND 2147483646 AND n.id IS NULL) END", db.Escape(type)), false);
	if (!id.Success() || !id.RowCount()) return Answer::Error(503, "db_error", "Cannot check string IDs.");
	if (!id.begin()[0]) return Answer::Error(409, "exhausted", "All positive IDs in this type are occupied.");
	result.body = {{"id",id.begin()[0]}, {"type",type}};
	return result;
}

Answer ExpansionStats(Database& db)
{
	// Only count known content tables in this connection's schema. This also
	// covers tables without a row editor, without exposing arbitrary DB names.
	auto columns = db.QueryDatabase(
		"SELECT TABLE_NAME FROM information_schema.COLUMNS WHERE TABLE_SCHEMA=DATABASE() AND COLUMN_NAME='min_expansion'");
	if (!columns.Success()) return Answer::Error(503, "db_error", "Cannot check expansion columns.");
	std::set<std::string> available;
	for (auto row = columns.begin(); row != columns.end(); ++row) {
		if (row[0]) available.insert(row[0]);
	}
	json rows = json::array(), names = json::array();
	for (const auto* name : Expansion::ExpansionName) names.push_back(name);
	for (const auto* table : {
		"blocked_spells", "bot_starting_items", "doors", "fishing", "forage", "global_loot", "ground_spawns",
		"lootdrop", "lootdrop_entries", "loottable", "merchantlist", "npc_spells_entries", "object", "spawn2",
		"spawnentry", "start_zones", "starting_items", "tradeskill_recipe", "traps", "zone", "zone_points"
	}) {
		if (!available.contains(table)) continue;
		auto grouped = db.QueryDatabase(fmt::format(
			"SELECT min_expansion,COUNT(*) FROM `{}` WHERE min_expansion>=0 GROUP BY min_expansion", table), false);
		if (!grouped.Success()) return Answer::Error(503, "db_error", "Cannot count expansion rows.");
		json counts = json::object();
		for (auto row = grouped.begin(); row != grouped.end(); ++row) {
			if (row[0] && row[1]) counts[row[0]] = row[1];
		}
		rows.push_back({{"table", table}, {"counts", counts}});
	}
	Answer result;
	result.body = {{"rows", rows}, {"names", names}};
	return result;
}

Answer TablesJson()
{
	json list = json::array();
	for (const auto* t : cc::Tables()) {
		json cols = json::array();
		if (t->from_schema) {
			for (const auto& c : t->info) {
				json col{
					{"name", c.name},
					{"type", c.column_type},
					{"data_type", c.data_type},
					{"nullable", c.nullable},
					{"writable", c.Writable()},
					{"hashed", std::find(t->columns.begin(), t->columns.end(), c.name) != t->columns.end()},
					{"has_default", c.has_default},
					{"default", c.default_value ? json(*c.default_value) : json(nullptr)},
					{"auto_increment", c.auto_increment},
				};
				if (c.max_length) {
					col["max_length"] = *c.max_length;
				}
				// what the GUI's row form checks as you type (slice M8), as CheckValue does
				col["unsigned"] = c.is_unsigned;
				col["utf8"]     = c.utf8;
				if (c.octet_length) {
					col["octet_length"] = *c.octet_length;
				}
				if (c.precision) {
					col["precision"] = c.precision;
					col["scale"]     = c.scale;
				}
				if (!c.values.empty()) {
					col["values"] = c.values;
				}
				cols.push_back(std::move(col));
			}
		}
		else {
			for (const auto& c : t->columns) {
				cols.push_back(json{{"name", c}, {"writable", true}, {"hashed", true}});
			}
		}
		json refs = json::array();
		for (const auto& r : t->refs) {
			json ref{{"column", r.column}, {"table", r.table}, {"target", r.target}, {"zero_is_none", r.zero_is_none}};
			if (r.list_separator) ref["list_separator"] = std::string(1, r.list_separator);
			if (r.IsComposite()) {
				ref["columns"] = r.columns;
				ref["targets"] = r.targets;
			}
			refs.push_back(std::move(ref));
		}
		json item{
			{"name", t->name},
			{"section", t->section},
			{"key", t->key},
			{"label", t->label.empty() ? json(nullptr) : json(t->label)},
			{"search", t->search},
			{"refs", refs},
			{"live", cc::LiveName(t->live)},
			{"editable", t->editable && t->loaded},
			{"loaded", t->loaded},
			{"document", t->IsDocument()},
			{"columns", cols},
		};
		if (t->live == cc::Live::Reload) {
			item["reload"] = hs::content::invalidate::ReloadName(t->reload_type);
		}
		if (!t->zone_column.empty()) {
			item["zone_column"] = t->zone_column;
		}
		if (!t->editable) {
			item["read_only_why"] = t->read_only_why;
		}
		list.push_back(std::move(item));
	}
	Answer a;
	a.body = json{{"tables", list}};
	return a;
}

Answer Search(Database& db, const SearchRequest& req)
{
	Answer refused;
	const auto* t = Readable(req.table, refused);
	if (!t) {
		return refused;
	}
	if (t->IsDocument()) {
		return Answer::Error(400, "invalid", fmt::format("{} holds documents: read them by key", t->name));
	}
	// Only fixed descriptor names enter these expressions. Reuse the same
	// links for searching and displaying a page without per-row requests.
	std::vector<std::pair<std::string, std::string>> labels;
	const auto link = [&](const char* field, const char* table, const char* label, const char* output) {
		const auto* target = cc::FindTable(table);
		if (!t->Column(field) || !target || !target->loaded || !target->Column("id") || !target->Column(label)) return;
		labels.emplace_back(output, fmt::format("(SELECT r.{} FROM {} r WHERE r.id={}.{})",
			Quoted(label), Quoted(table), Quoted(t->name), Quoted(field)));
	};
	if (t->name == "bot_spells_entries" || t->name == "auras") link("spell_id", "spells_new", "name", "spell_name");
	if (t->name == "npc_spells_entries") link("spellid", "spells_new", "name", "spell_name");
	if (t->name == "auras") {
		link("type", "spells_new", "name", "casting_name");
		link("npc_type", "npc_types", "name", "npc_name");
	}
	if (t->name == "alternate_currency" || t->name == "items_evolving_details") link("item_id", "items", "Name", "item_name");
	std::string where = "1";
	if (!req.q.empty()) {
		std::string any;
		for (const auto& c : t->search) {
			if (IsTextColumn(*t, c)) {
				any += fmt::format("{}{} LIKE '%{}%'", any.empty() ? "" : " OR ", Quoted(c), Like(db, req.q));
			}
			else if (t->name == "npc_emotes" && (c == "id" || c == "emoteid") && WholeNumber(req.q)) {
				// The beta searches parts of line and group IDs. Field filters still match exactly.
				any += fmt::format("{}LOCATE('{}',CAST({} AS CHAR))>0", any.empty() ? "" : " OR ", db.Escape(req.q), Quoted(c));
			}
			else if (WholeNumber(req.q)) {
				any += fmt::format("{}{} = '{}'", any.empty() ? "" : " OR ", Quoted(c), db.Escape(req.q));
			}
		}
		for (const auto& [field, expression] : labels) {
			any += fmt::format("{}{} LIKE '%{}%'", any.empty() ? "" : " OR ", expression, Like(db, req.q));
		}
		where += any.empty() ? " AND 0" : " AND (" + any + ")";
	}
	for (const auto& [col, value] : req.filters) {
		if (std::find(t->columns.begin(), t->columns.end(), col) == t->columns.end()) {
			return Answer::Error(400, "invalid", fmt::format("{} has no column {} to filter on", t->name, col));
		}
		where += fmt::format(" AND {} = '{}'", Quoted(col), db.Escape(value));
	}
	if (!req.zone.empty()) {
		if (t->zone_column.empty()) {
			return Answer::Error(400, "invalid", fmt::format("{} has no zone column", t->name));
		}
		where += fmt::format(" AND {} = '{}'", Quoted(t->zone_column), db.Escape(req.zone));
	}
	// Resolve inherited mana and recast defaults for the preview only.
	// These numbers must not broaden a search for a spell name or ID.
	if (t->name == "bot_spells_entries") {
		link("spell_id", "spells_new", "mana", "spell_mana");
		link("spell_id", "spells_new", "recast_time", "spell_recast");
	}
	const auto cols  = ListColumns(*t);
	std::string select, order;
	for (const auto& c : cols) {
		select += (select.empty() ? "" : ", ") + Quoted(c);
	}
	for (const auto& [field, expression] : labels) select += ", " + expression;
	for (const auto& k : t->key) {
		order += (order.empty() ? "" : ", ") + Quoted(k);
	}
	const uint32_t limit = std::clamp<uint32_t>(req.limit ? req.limit : 100, 1, 500);
	auto sql = fmt::format("SELECT {} FROM {} WHERE {} ORDER BY {} LIMIT {} OFFSET {}",
	                       select, Quoted(t->name), where, order, limit + 1, req.after);
	const bool strings = t->name == "db_str";
	if (strings) {
		// Count and page share one read snapshot, even past the final page.
		sql = fmt::format("SELECT page.*, totals.n FROM (SELECT COUNT(*) n FROM db_str WHERE {}) totals "
		                  "LEFT JOIN ({}) page ON 1 ORDER BY {}", where, sql, order);
	}
	auto r = db.QueryDatabase(sql, false);
	if (!r.Success()) {
		return Answer::Error(500, "db_error", fmt::format("{} could not be searched", t->name));
	}
	json items = json::array();
	bool more  = false;
	uint64_t total = 0;
	for (auto row = r.begin(); row != r.end(); ++row) {
		if (strings) {
			total = std::strtoull(row[cols.size()], nullptr, 10);
			if (!row[0]) continue; // No matching non-null composite key.
		}
		if (items.size() == limit) {
			more = true;
			break;
		}
		std::vector<const char*> fields;
		for (size_t i = 0; i < cols.size(); ++i) {
			fields.push_back(row[i]);
		}
		auto item = ListItem(*t, cols, fields);
		for (size_t i = 0; i < labels.size(); ++i) {
			if (const auto* value = row[cols.size() + i]) item[labels[i].first] = value;
		}
		items.push_back(std::move(item));
	}
	Answer a;
	a.body = json{
		{"table", t->name},
		{"items", items},
		{"next", more ? json(std::to_string(req.after + limit)) : json(nullptr)},
	};
	if (strings) a.body["total"] = total;
	return a;
}

Answer Row(Database& db, const std::string& table, const json& key_json)
{
	Answer refused;
	const auto* t = Readable(table, refused);
	if (!t) {
		return refused;
	}
	cc::RowValues key;
	if (!KeyOf(*t, key_json, key, refused)) {
		return refused;
	}
	bool        ok = false;
	std::string error;
	const auto  cur = cc::ReadCurrent(db, *t, key, false, ok, error);
	if (!ok) {
		return Answer::Error(500, "db_error", error);
	}
	if (!cur.row) {
		return Answer::Error(404, "not_found", fmt::format("no {} {}", t->name, cc::KeyJson(key)));
	}
	Answer a;
	a.body = json{
		{"table", t->name},
		{"key", changesets::RowValuesJson(key)},
		{"row", changesets::RowValuesJson(*cur.row)},
		{"base_hash", cc::HexOf(*cur.hash)},
		{"editable", t->editable && (table != "merchantlist" || changesets::MerchantRestorable(db, *t, *cur.row, false)) &&
		             (t->section != "loot" || changesets::LootRestorable(db, *t, *cur.row, false)) &&
		             (t->section != "factions" || cc::CheckRow(*t, *cur.row).empty())},
	};
	return a;
}

Answer Refs(Database& db, const std::string& table, const json& key_json)
{
	Answer refused;
	const auto* t = Readable(table, refused);
	if (!t) {
		return refused;
	}
	cc::RowValues key;
	if (!KeyOf(*t, key_json, key, refused)) {
		return refused;
	}
	bool        ok = false;
	std::string error;
	const auto  cur = cc::ReadCurrent(db, *t, key, false, ok, error);
	if (!ok) {
		return Answer::Error(500, "db_error", error);
	}
	if (!cur.row) {
		return Answer::Error(404, "not_found", fmt::format("no {} {}", t->name, cc::KeyJson(key)));
	}
	const cc::Escape esc = [&db](const std::string& s) { return db.Escape(s); };
	const auto join_tuple = [](const std::vector<std::string>& items) {
		std::string s = "(";
		for (size_t i = 0; i < items.size(); ++i) {
			if (i) s += ", ";
			s += items[i];
		}
		s += ")";
		return s;
	};
	json out = json::array();
	for (const auto* d : cc::Tables()) {
		if (!d->loaded || d->IsDocument()) {
			continue;
		}
		for (const auto& r : d->refs) {
			if (r.table != t->name) {
				continue;
			}
			std::string count_sql, pred_sql, col_label, val_label;
			if (r.IsComposite()) {
				if (r.columns.empty() || r.columns.size() != r.targets.size() || r.list_separator) {
					continue;
				}
				std::vector<std::string> values;
				values.reserve(r.targets.size());
				bool complete = true;
				for (const auto& tgt : r.targets) {
					const auto it = cur.row->find(tgt);
					if (it == cur.row->end() || !it->second || it->second->empty() || (r.zero_is_none && *it->second == "0")) {
						complete = false;
						break;
					}
					values.push_back(*it->second);
				}
				if (!complete) {
					continue;
				}
				count_sql = cc::CountSql(d->name, r.columns, values, esc);
				pred_sql  = cc::ReferencePredicateSql(r.columns, values, esc);
				col_label = join_tuple(r.columns);
				val_label = join_tuple(values);
			}
			else {
				const auto it = cur.row->find(r.target);
				if (it == cur.row->end() || !it->second || it->second->empty() || (r.zero_is_none && *it->second == "0")) {
					continue;
				}
				const auto& value = *it->second;
				count_sql = cc::CountSql(d->name, r.column, value, esc, r.list_separator);
				pred_sql  = cc::ReferencePredicateSql(r.column, value, esc, r.list_separator);
				col_label = r.column;
				val_label = value;
			}
			if (count_sql.empty() || pred_sql.empty()) {
				continue;
			}
			auto n = db.QueryDatabase(count_sql, false);
			const uint64_t count = n.Success() && n.RowCount() && n.begin()[0] ? std::strtoull(n.begin()[0], nullptr, 10) : 0;
			if (!count) {
				continue;
			}
			const auto  cols = ListColumns(*d);
			std::string select, order;
			for (const auto& c : cols) {
				select += (select.empty() ? "" : ", ") + Quoted(c);
			}
			for (const auto& k : d->key) {
				order += (order.empty() ? "" : ", ") + Quoted(k);
			}
			auto rows = db.QueryDatabase(
				fmt::format("SELECT {} FROM {} WHERE {} ORDER BY {} LIMIT 100", select, Quoted(d->name), pred_sql, order),
				false
			);
			json items = json::array();
			for (auto row = rows.begin(); rows.Success() && row != rows.end(); ++row) {
				std::vector<const char*> fields;
				for (size_t i = 0; i < cols.size(); ++i) {
					fields.push_back(row[i]);
				}
				items.push_back(ListItem(*d, cols, fields));
			}
			out.push_back(json{
				{"table", d->name},
				{"column", col_label},
				{"value", val_label},
				{"count", count},
				{"at_least", count >= 1000},
				{"items", items},
			});
		}
	}
	if (t->name == "grid") {
		const auto* spawn2 = cc::FindTable("spawn2");
		const auto* zone   = cc::FindTable("zone");
		const auto  zit    = cur.row->find("zoneid");
		const auto  gid    = cur.row->find("id");
		if (spawn2 && spawn2->loaded && !spawn2->IsDocument() && zone && zone->loaded &&
		    spawn2->Column("pathgrid") && spawn2->Column("zone") &&
		    zone->Column("zoneidnumber") && zone->Column("short_name") &&
		    zit != cur.row->end() && zit->second && !zit->second->empty() &&
		    gid != cur.row->end() && gid->second && !gid->second->empty() && *gid->second != "0") {
			auto n = db.QueryDatabase(cc::GridSpawnCountSql(*zit->second, *gid->second, esc), false);
			const uint64_t count = n.Success() && n.RowCount() && n.begin()[0] ? std::strtoull(n.begin()[0], nullptr, 10) : 0;
			if (count) {
				const auto  cols = ListColumns(*spawn2);
				std::string select, order;
				for (const auto& c : cols) {
					select += std::string(select.empty() ? "" : ", ") + "s." + Quoted(c);
				}
				for (const auto& k : spawn2->key) {
					order += std::string(order.empty() ? "" : ", ") + "s." + Quoted(k);
				}
				auto rows = db.QueryDatabase(
					fmt::format(
						"SELECT {} FROM `spawn2` s WHERE s.`pathgrid` = '{}' AND EXISTS "
						"(SELECT 1 FROM `zone` z WHERE z.`zoneidnumber` = '{}' AND LOWER(z.`short_name`) = LOWER(s.`zone`)) "
						"ORDER BY {} LIMIT 100",
						select, esc(*gid->second), esc(*zit->second), order
					),
					false
				);
				json items = json::array();
				for (auto row = rows.begin(); rows.Success() && row != rows.end(); ++row) {
					std::vector<const char*> fields;
					for (size_t i = 0; i < cols.size(); ++i) {
						fields.push_back(row[i]);
					}
					items.push_back(ListItem(*spawn2, cols, fields));
				}
				out.push_back(json{
					{"table", spawn2->name},
					{"column", "pathgrid"},
					{"value", *gid->second},
					{"count", count},
					{"at_least", count >= 1000},
					{"items", items},
				});
			}
		}
	}
	Answer a;
	a.body = json{{"table", t->name}, {"key", changesets::RowValuesJson(key)}, {"refs", out}};
	return a;
}

} // namespace hs::control::content
