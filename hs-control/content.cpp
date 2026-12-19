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
#include "hs-control/content.h"

#include "common/database.h"
#include "common/hs_content_invalidate.h"

#include "fmt/format.h"

#include <algorithm>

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

// The key columns, the label and the zone column, in that order (each once).
std::vector<std::string> ListColumns(const cc::TableInfo& t)
{
	std::vector<std::string> cols = t.key;
	for (const auto* extra : {&t.label, &t.zone_column}) {
		if (!extra->empty() && std::find(cols.begin(), cols.end(), *extra) == cols.end()) {
			cols.push_back(*extra);
		}
	}
	return cols;
}

json ListItem(const cc::TableInfo& t, const std::vector<std::string>& cols, const std::vector<const char*>& fields)
{
	cc::RowValues key;
	json          item = json::object();
	for (size_t i = 0; i < cols.size(); ++i) {
		const auto v = fields[i] ? std::optional<std::string>(fields[i]) : std::nullopt;
		if (std::find(t.key.begin(), t.key.end(), cols[i]) != t.key.end()) {
			key[cols[i]] = v;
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

} // namespace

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
			refs.push_back(json{{"column", r.column}, {"table", r.table}, {"target", r.target}, {"zero_is_none", r.zero_is_none}});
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
	std::string where = "1";
	if (!req.q.empty()) {
		std::string any;
		for (const auto& c : t->search) {
			if (IsTextColumn(*t, c)) {
				any += fmt::format("{}{} LIKE '%{}%'", any.empty() ? "" : " OR ", Quoted(c), Like(db, req.q));
			}
			else if (WholeNumber(req.q)) {
				any += fmt::format("{}{} = '{}'", any.empty() ? "" : " OR ", Quoted(c), db.Escape(req.q));
			}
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
	const auto cols  = ListColumns(*t);
	std::string select, order;
	for (const auto& c : cols) {
		select += (select.empty() ? "" : ", ") + Quoted(c);
	}
	for (const auto& k : t->key) {
		order += (order.empty() ? "" : ", ") + Quoted(k);
	}
	const uint32_t limit = std::clamp<uint32_t>(req.limit ? req.limit : 100, 1, 500);
	auto           r     = db.QueryDatabase(
		fmt::format("SELECT {} FROM {} WHERE {} ORDER BY {} LIMIT {} OFFSET {}", select, Quoted(t->name), where, order, limit + 1, req.after),
		false
	);
	if (!r.Success()) {
		return Answer::Error(500, "db_error", fmt::format("{} could not be searched", t->name));
	}
	json items = json::array();
	bool more  = false;
	for (auto row = r.begin(); row != r.end(); ++row) {
		if (items.size() == limit) {
			more = true;
			break;
		}
		std::vector<const char*> fields;
		for (size_t i = 0; i < cols.size(); ++i) {
			fields.push_back(row[i]);
		}
		items.push_back(ListItem(*t, cols, fields));
	}
	Answer a;
	a.body = json{
		{"table", t->name},
		{"items", items},
		{"next", more ? json(std::to_string(req.after + limit)) : json(nullptr)},
	};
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
		{"editable", t->editable},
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
	json             out = json::array();
	for (const auto* d : cc::Tables()) {
		if (!d->loaded || d->IsDocument()) {
			continue;
		}
		for (const auto& r : d->refs) {
			if (r.table != t->name) {
				continue;
			}
			const auto it = cur.row->find(r.target);
			if (it == cur.row->end() || !it->second || it->second->empty() || (r.zero_is_none && *it->second == "0")) {
				continue;
			}
			const auto& value = *it->second;
			auto        n     = db.QueryDatabase(cc::CountSql(d->name, r.column, value, esc), false);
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
				fmt::format("SELECT {} FROM {} WHERE {} = '{}' ORDER BY {} LIMIT 100", select, Quoted(d->name), Quoted(r.column), db.Escape(value), order),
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
				{"column", r.column},
				{"value", value},
				{"count", count},
				{"at_least", count >= 1000},
				{"items", items},
			});
		}
	}
	Answer a;
	a.body = json{{"table", t->name}, {"key", changesets::RowValuesJson(key)}, {"refs", out}};
	return a;
}

} // namespace hs::control::content
