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
#include "common/content_changes.h"

#include "common/database/engine_ddl.h"
#include "common/dbcore.h"
#include "common/json/json.hpp"

#include "fmt/format.h"
#include "sodium.h"

#include <algorithm>
#include <cstdlib>
#include <tuple>

namespace hs::content::changes {

namespace {

std::string Quoted(const std::string& name)
{
	return "`" + name + "`";
}

bool Contains(const std::vector<std::string>& v, const std::string& s)
{
	return std::find(v.begin(), v.end(), s) != v.end();
}

std::string Literal(const std::optional<std::string>& v, const Escape& esc)
{
	return v ? "'" + esc(*v) + "'" : std::string("NULL");
}

std::string WhereKey(const TableInfo& t, const RowValues& key, const Escape& esc)
{
	std::string where;
	for (const auto& k : t.key) {
		const auto it = key.find(k);
		where += fmt::format(
			"{}{} = {}", where.empty() ? "" : " AND ", Quoted(k), it == key.end() ? std::string("NULL") : Literal(it->second, esc)
		);
	}
	return where;
}

// Whether every extra column is one of the descriptor's server-maintained ones.
bool ExtraKnown(const TableInfo& t, const std::map<std::string, std::string>& extra)
{
	for (const auto& [name, value] : extra) {
		(void) value;
		if (!t.server_maintained.count(name)) {
			return false;
		}
	}
	return true;
}

} // namespace

// ---- Canonical rows ----

void AppendJsonString(std::string& out, std::string_view s)
{
	out += '"';
	for (const unsigned char c : s) {
		if (c == '"') {
			out += "\\\"";
		}
		else if (c == '\\') {
			out += "\\\\";
		}
		else if (c < 0x20) {
			out += fmt::format("\\u{:04x}", c);
		}
		else {
			out += static_cast<char>(c);
		}
	}
	out += '"';
}

std::string CanonicalJson(const RowValues& row, const std::set<std::string>& skip)
{
	std::string out = "{";
	bool        first = true;
	for (const auto& [name, value] : row) {
		if (skip.count(name)) {
			continue;
		}
		if (!first) {
			out += ',';
		}
		first = false;
		AppendJsonString(out, name);
		out += ':';
		if (value) {
			AppendJsonString(out, *value);
		}
		else {
			out += "null";
		}
	}
	out += '}';
	return out;
}

std::string CanonicalHash(std::string_view canonical)
{
	std::string out(crypto_hash_sha256_BYTES, '\0');
	crypto_hash_sha256(
		reinterpret_cast<unsigned char*>(out.data()), reinterpret_cast<const unsigned char*>(canonical.data()),
		canonical.size()
	);
	return out;
}

std::string HexOf(std::string_view bytes)
{
	static const char* digits = "0123456789abcdef";
	std::string        out;
	out.reserve(bytes.size() * 2);
	for (const unsigned char c : bytes) {
		out += digits[c >> 4];
		out += digits[c & 15];
	}
	return out;
}

std::optional<std::string> UnhexOf(std::string_view hex)
{
	if (hex.size() % 2) {
		return std::nullopt;
	}
	const auto nibble = [](char c) -> int {
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return c - 'a' + 10;
		if (c >= 'A' && c <= 'F') return c - 'A' + 10;
		return -1;
	};
	std::string out;
	for (size_t i = 0; i < hex.size(); i += 2) {
		const int hi = nibble(hex[i]), lo = nibble(hex[i + 1]);
		if (hi < 0 || lo < 0) {
			return std::nullopt;
		}
		out += static_cast<char>(hi * 16 + lo);
	}
	return out;
}

bool ParseCanonical(std::string_view canonical, RowValues& out)
{
	// the canonical form escapes only \" \\ and \u00XX: a small reader keeps bytes that are not UTF-8 exact (a JSON
	// library would refuse or replace them)
	out.clear();
	size_t     i    = 0;
	const auto ws   = [&] { while (i < canonical.size() && (canonical[i] == ' ')) ++i; };
	const auto text = [&](std::string& s) -> bool {
		if (i >= canonical.size() || canonical[i] != '"') {
			return false;
		}
		++i;
		while (i < canonical.size() && canonical[i] != '"') {
			char c = canonical[i++];
			if (c == '\\') {
				if (i >= canonical.size()) {
					return false;
				}
				const char e = canonical[i++];
				if (e == '"' || e == '\\' || e == '/') {
					s += e;
				}
				else if (e == 'n') s += '\n';
				else if (e == 't') s += '\t';
				else if (e == 'r') s += '\r';
				else if (e == 'b') s += '\b';
				else if (e == 'f') s += '\f';
				else if (e == 'u') {
					if (i + 4 > canonical.size()) {
						return false;
					}
					const auto v = UnhexOf(canonical.substr(i, 4));
					if (!v || (*v)[0] != 0) {
						return false; // only \u00XX is written
					}
					s += (*v)[1];
					i += 4;
				}
				else {
					return false;
				}
			}
			else {
				s += c;
			}
		}
		if (i >= canonical.size()) {
			return false;
		}
		++i;
		return true;
	};
	ws();
	if (i >= canonical.size() || canonical[i++] != '{') {
		return false;
	}
	ws();
	if (i < canonical.size() && canonical[i] == '}') {
		return ++i == canonical.size();
	}
	while (true) {
		std::string name;
		ws();
		if (!text(name)) {
			return false;
		}
		ws();
		if (i >= canonical.size() || canonical[i++] != ':') {
			return false;
		}
		ws();
		if (canonical.substr(i, 4) == "null") {
			out[name] = std::nullopt;
			i += 4;
		}
		else {
			std::string value;
			if (!text(value)) {
				return false;
			}
			out[name] = std::move(value);
		}
		ws();
		if (i >= canonical.size()) {
			return false;
		}
		const char c = canonical[i++];
		if (c == '}') {
			return i == canonical.size();
		}
		if (c != ',') {
			return false;
		}
	}
}

// ---- Table descriptors: common/content_tables.cpp ----

bool KeyValues(const TableInfo& t, const RowValues& given, RowValues& key, std::string& error)
{
	key.clear();
	for (const auto& [name, value] : given) {
		if (!Contains(t.key, name)) {
			error = fmt::format("{} is not a key column of {}", name, t.name);
			return false;
		}
		if (!value || value->empty()) {
			error = fmt::format("key column {} must not be empty", name);
			return false;
		}
		// Deletes skip row validation. Keep every journal selection identical
		// to the decimal type:id key emitted by the string feed.
		if (t.name == "db_str" &&
		    (value->find_first_not_of("0123456789") != std::string::npos ||
		     (value->size() > 1 && value->front() == '0') ||
		     value->size() > 10 || (value->size() == 10 && *value > "2147483647"))) {
			error = fmt::format("db_str.{} needs a nonnegative decimal int32 key", name);
			return false;
		}
		key[name] = value;
	}
	for (const auto& k : t.key) {
		if (!key.count(k)) {
			error = fmt::format("the key of {} needs {}", t.name, k);
			return false;
		}
	}
	return true;
}

std::string KeyJson(const RowValues& key)
{
	return CanonicalJson(key);
}

bool RowFromRequest(const TableInfo& t, const RowValues& key, const RowValues& given, RowValues& row, std::string& error)
{
	row.clear();
	for (const auto& [name, value] : given) {
		if (t.server_maintained.count(name)) {
			error = fmt::format("{}.{} is kept by the server", t.name, name);
			return false;
		}
		if (!Contains(t.columns, name)) {
			error = fmt::format("{} has no column {}", t.name, name);
			return false;
		}
		if (!value && !t.nullable.count(name)) {
			error = fmt::format("{}.{} must not be null", t.name, name);
			return false;
		}
		row[name] = value;
	}
	for (const auto& c : t.columns) {
		if (!row.count(c)) {
			if (Contains(t.key, c) && key.count(c)) {
				row[c] = key.at(c); // the key may be left out of the row
				continue;
			}
			error = fmt::format("the row needs {} (a change set row is a whole row)", c);
			return false;
		}
	}
	for (const auto& k : t.key) {
		if (row[k] != key.at(k)) {
			error = fmt::format("the row's {} differs from the key's", k);
			return false;
		}
	}
	return true;
}

// ---- SQL from descriptors ----

std::string SelectSql(const TableInfo& t, const RowValues& key, const Escape& esc, bool for_update)
{
	std::string cols;
	for (const auto& c : t.columns) {
		if (!cols.empty()) {
			cols += ", ";
		}
		if (Contains(t.binary, c)) {
			cols += fmt::format("LENGTH({0}), {0}", Quoted(c));
		}
		else {
			cols += Quoted(c);
		}
	}
	return fmt::format(
		"SELECT {} FROM {} WHERE {}{}", cols, Quoted(t.name), WhereKey(t, key, esc), for_update ? " FOR UPDATE" : ""
	);
}

RowValues RowFromSelect(const TableInfo& t, const std::vector<const char*>& fields)
{
	RowValues row;
	size_t    at = 0;
	for (const auto& c : t.columns) {
		if (Contains(t.binary, c)) {
			const char* len  = at < fields.size() ? fields[at] : nullptr;
			const char* data = at + 1 < fields.size() ? fields[at + 1] : nullptr;
			at += 2;
			if (!data || !len) {
				row[c] = std::nullopt;
				continue;
			}
			row[c] = std::string(data, std::strtoull(len, nullptr, 10));
		}
		else {
			const char* v = at < fields.size() ? fields[at] : nullptr;
			++at;
			row[c] = v ? std::optional<std::string>(v) : std::nullopt;
		}
	}
	return row;
}

std::string InsertSql(
	const TableInfo& t, const RowValues& row, const std::map<std::string, std::string>& extra, const Escape& esc)
{
	if (!ExtraKnown(t, extra)) {
		return {};
	}
	std::string cols, values;
	for (const auto& c : t.columns) {
		const auto it = row.find(c);
		if (it == row.end()) {
			return {};
		}
		cols += (cols.empty() ? "" : ", ") + Quoted(c);
		values += (values.empty() ? "" : ", ") + Literal(it->second, esc);
	}
	for (const auto& [name, value] : extra) {
		cols += ", " + Quoted(name);
		values += ", " + value;
	}
	return fmt::format("INSERT INTO {} ({}) VALUES ({})", Quoted(t.name), cols, values);
}

std::string UpdateSql(
	const TableInfo& t, const RowValues& key, const RowValues& row, const std::map<std::string, std::string>& extra,
	const Escape& esc)
{
	if (!ExtraKnown(t, extra)) {
		return {};
	}
	std::string set;
	for (const auto& c : t.columns) {
		const auto it = row.find(c);
		if (it == row.end()) {
			return {};
		}
		set += fmt::format("{}{} = {}", set.empty() ? "" : ", ", Quoted(c), Literal(it->second, esc));
	}
	for (const auto& [name, value] : extra) {
		set += fmt::format(", {} = {}", Quoted(name), value);
	}
	return fmt::format("UPDATE {} SET {} WHERE {}", Quoted(t.name), set, WhereKey(t, key, esc));
}

std::string DeleteSql(const TableInfo& t, const RowValues& key, const Escape& esc)
{
	return fmt::format("DELETE FROM {} WHERE {}", Quoted(t.name), WhereKey(t, key, esc));
}

std::optional<RowValues> ReadRow(DBcore& db, const TableInfo& t, const RowValues& key, bool for_update, bool& ok)
{
	const Escape esc = [&db](const std::string& s) { return db.Escape(s); };
	auto         r   = db.QueryDatabase(SelectSql(t, key, esc, for_update), false);
	ok               = r.Success();
	if (!ok || r.RowCount() == 0) {
		return std::nullopt;
	}
	auto                     row = r.begin();
	std::vector<const char*> fields;
	for (uint32 i = 0; i < r.ColumnCount(); ++i) {
		fields.push_back(row[i]);
	}
	return RowFromSelect(t, fields);
}

Current ReadCurrent(DBcore& db, const TableInfo& t, const RowValues& key, bool for_update, bool& ok, std::string& error)
{
	Current c;
	if (t.document) {
		std::optional<std::string> doc;
		ok = t.document->read(db, key, for_update, doc, error);
		if (ok && doc) {
			RowValues row = key;
			row[kDocumentColumn] = *doc;
			c.row       = std::move(row);
			c.canonical = *doc;
			c.hash      = CanonicalHash(*doc);
		}
		return c;
	}
	c.row = ReadRow(db, t, key, for_update, ok);
	if (!ok) {
		error = fmt::format("{} could not be read", t.name);
		return c;
	}
	if (c.row) {
		c.canonical = CanonicalJson(*c.row, t.server_maintained);
		c.hash      = CanonicalHash(*c.canonical);
	}
	return c;
}

// ---- Row changes ----

const char* OpName(Op op)
{
	switch (op) {
	case Op::Insert: return "insert";
	case Op::Update: return "update";
	case Op::Delete: return "delete";
	}
	return "update";
}

std::optional<Op> ParseOp(std::string_view name)
{
	if (name == "insert") return Op::Insert;
	if (name == "update") return Op::Update;
	if (name == "delete") return Op::Delete;
	return std::nullopt;
}

const char* ConflictText(Conflict c)
{
	switch (c) {
	case Conflict::None: return "";
	case Conflict::Changed: return "changed since it was drafted";
	case Conflict::Exists: return "already exists";
	case Conflict::Gone: return "no longer exists";
	}
	return "";
}

Conflict CheckBase(const RowChange& c, const std::optional<std::string>& current_hash)
{
	if (c.op == Op::Insert) {
		return current_hash ? Conflict::Exists : Conflict::None;
	}
	if (!current_hash) {
		return Conflict::Gone;
	}
	return c.base_hash && *c.base_hash == *current_hash ? Conflict::None : Conflict::Changed;
}

BaseChoice ChooseBase(std::optional<Op> drafted, Op op, bool base_given, bool rebase)
{
	BaseChoice c;
	const bool drafted_change = drafted && *drafted != Op::Insert && op != Op::Insert;
	const bool insert_to_update = drafted && *drafted == Op::Insert && op == Op::Update;
	if (rebase) {
		if (!base_given) {
			c.error = "a rebase names the row's current base_hash";
		}
		else if (!drafted_change && !insert_to_update) {
			c.error = "only a row the change set already updates or deletes (or inserts, put as an update of the row "
			          "that now has its key) is rebased";
		}
		return c;
	}
	c.keep_drafted = drafted_change;
	return c;
}

std::optional<RowValues> PartialFillFrom(const std::optional<RowValues>& drafted, const std::optional<RowValues>& now, bool rebase)
{
	if (rebase || !drafted) {
		return now;
	}
	return drafted;
}

bool SameRows(const std::vector<RowChange>& a, const std::vector<RowChange>& b)
{
	if (a.size() != b.size()) {
		return false;
	}
	for (size_t i = 0; i < a.size(); ++i) {
		const auto& x = a[i];
		const auto& y = b[i];
		if (x.table != y.table || x.key != y.key || x.op != y.op || x.base_hash != y.base_hash ||
			x.base_row != y.base_row || x.new_row != y.new_row || x.seq != y.seq) {
			return false;
		}
	}
	return true;
}

RowChange RevertOf(const RowChange& published)
{
	RowChange r;
	r.table = published.table;
	r.key   = published.key;
	r.seq   = published.seq;
	r.op    = published.op == Op::Insert ? Op::Delete : published.op == Op::Delete ? Op::Insert : Op::Update;
	if (r.op != Op::Insert) {
		// the row as the publish left it is the revert's base
		r.base_row = published.new_row;
		if (published.new_row) {
			r.base_hash = CanonicalHash(*published.new_row);
		}
	}
	if (r.op != Op::Delete) {
		r.new_row = published.base_row;
	}
	return r;
}

bool WriteChange(DBcore& db, const TableInfo& t, const RowChange& c, const std::map<std::string, std::string>& extra, std::string& error)
{
	RowValues key;
	if (!ParseCanonical(c.key, key)) {
		error = fmt::format("row {} {}: the key cannot be read back", t.name, c.key);
		return false;
	}
	if (t.document) {
		if (c.op == Op::Delete) {
			return t.document->remove(db, key, error);
		}
		if (!c.new_row) {
			error = fmt::format("row {} {} has no document", t.name, c.key);
			return false;
		}
		return t.document->write(db, key, *c.new_row, c.op == Op::Insert, error);
	}
	RowValues row;
	if (c.new_row && !ParseCanonical(*c.new_row, row)) {
		error = fmt::format("row {} {} cannot be read back", t.name, c.key);
		return false;
	}
	const Escape      esc = [&db](const std::string& s) { return db.Escape(s); };
	const std::string sql = c.op == Op::Delete ? DeleteSql(t, key, esc)
	                      : c.op == Op::Insert ? InsertSql(t, row, extra, esc)
	                                           : UpdateSql(t, key, row, extra, esc);
	if (sql.empty()) {
		error = fmt::format("{} {}: the row does not match the table's columns", t.name, c.key);
		return false;
	}
	auto r = db.QueryDatabase(sql, false);
	if (!r.Success()) {
		error = fmt::format("{} {} could not be written: {}", t.name, c.key, r.ErrorMessage());
		return false;
	}
	return true;
}

// ---- References ----

namespace {

// Whether a reference's value names nothing.
bool NamesNothing(const Reference& r, const std::optional<std::string>& v)
{
	return !v || v->empty() || (r.zero_is_none && *v == "0");
}

std::vector<std::string> ReferenceValues(const Reference& r, const std::optional<std::string>& value)
{
	std::vector<std::string> out;
	if (NamesNothing(r, value)) return out;
	if (!r.list_separator) return {*value};
	for (size_t start = 0;;) {
		const size_t end = value->find(r.list_separator, start);
		const auto token = value->substr(start, end == std::string::npos ? end : end - start);
		if (!token.empty() && !(r.zero_is_none && token == "0")) out.push_back(token);
		if (end == std::string::npos) break;
		start = end + 1;
	}
	return out;
}

std::optional<std::string> ValueOf(const std::optional<std::string>& canonical, const std::string& column)
{
	RowValues row;
	if (!canonical || !ParseCanonical(*canonical, row)) {
		return std::nullopt;
	}
	const auto it = row.find(column);
	return it == row.end() ? std::nullopt : it->second;
}

std::string JoinList(const std::vector<std::string>& items)
{
	std::string out;
	for (const auto& item : items) {
		if (!out.empty()) {
			out += ", ";
		}
		out += item;
	}
	return out;
}

std::string PairsText(const std::vector<std::string>& columns, const std::vector<std::string>& values)
{
	std::string out;
	const size_t n = std::min(columns.size(), values.size());
	for (size_t i = 0; i < n; ++i) {
		if (!out.empty()) {
			out += ", ";
		}
		out += fmt::format("{} = {}", columns[i], values[i]);
	}
	return out;
}

} // namespace

std::vector<RefCheck> ReferencesOf(const std::vector<RowChange>& rows)
{
	std::vector<RefCheck> out;
	for (const auto& c : rows) {
		const auto* t = FindTable(c.table);
		if (!t || c.op == Op::Delete || !c.new_row || t->document) {
			continue;
		}
		RowValues row, before;
		if (!ParseCanonical(*c.new_row, row)) {
			continue;
		}
		if (c.base_row) {
			ParseCanonical(*c.base_row, before);
		}
		for (const auto& r : t->refs) {
			if (r.IsComposite()) {
				if (r.columns.empty() || r.columns.size() != r.targets.size() || r.list_separator) {
					continue;
				}
				const auto* target = FindTable(r.table);
				if (!target || !target->loaded) {
					continue; // a table this database lacks: nothing to check against
				}
				std::vector<std::string> values;
				values.reserve(r.columns.size());
				size_t present   = 0;
				bool   unchanged = c.op == Op::Update;
				for (const auto& col : r.columns) {
					const auto it = row.find(col);
					const std::optional<std::string> val = it == row.end() ? std::nullopt : it->second;
					const auto b = before.find(col);
					if (unchanged && (b == before.end() || b->second != val)) {
						unchanged = false;
					}
					if (!NamesNothing(r, val)) {
						++present;
						values.push_back(*val);
					}
				}
				if (present == 0) {
					continue;
				}
				RefCheck k;
				k.table        = r.table;
				k.columns      = r.targets;
				k.from_table   = c.table;
				k.from_columns = r.columns;
				k.from_key     = c.key;
				k.unchanged    = unchanged;
				if (present != r.columns.size()) {
					k.partial = true;
				}
				else {
					k.values = std::move(values);
				}
				out.push_back(std::move(k));
				continue;
			}
			const auto it = row.find(r.column);
			if (it == row.end()) {
				continue;
			}
			const auto* target = FindTable(r.table);
			if (!target || !target->loaded) {
				continue; // a table this database lacks: nothing to check against
			}
			const auto values = ReferenceValues(r, it->second);
			const auto b = before.find(r.column);
			const bool unchanged = c.op == Op::Update && b != before.end() && b->second == it->second;
			for (const auto& value : values) {
				RefCheck k;
				k.table = r.table;
				k.column = r.target;
				k.value = value;
				k.from_table = c.table;
				k.from_column = r.column;
				k.from_key = c.key;
				k.unchanged = unchanged;
				out.push_back(std::move(k));
			}
		}
	}
	return out;
}

std::vector<RefCheck> OrphansOf(const std::vector<RowChange>& rows)
{
	std::vector<RefCheck> out;
	for (const auto& c : rows) {
		if (c.op != Op::Delete) {
			continue;
		}
		for (const auto* d : Tables()) {
			if (!d->loaded) {
				continue;
			}
			for (const auto& r : d->refs) {
				if (r.table != c.table) {
					continue;
				}
				if (r.IsComposite()) {
					if (r.columns.empty() || r.columns.size() != r.targets.size() || r.list_separator) {
						continue;
					}
					RowValues before;
					const bool parsed = c.base_row && ParseCanonical(*c.base_row, before);
					std::vector<std::string> values;
					values.reserve(r.targets.size());
					size_t present = 0;
					for (const auto& tgt : r.targets) {
						const auto it = parsed ? before.find(tgt) : before.end();
						const std::optional<std::string> val = it == before.end() ? std::nullopt : it->second;
						if (!NamesNothing(r, val)) {
							++present;
							values.push_back(*val);
						}
					}
					if (present == 0) {
						continue;
					}
					RefCheck k;
					k.table        = d->name;
					k.columns      = r.columns;
					k.from_table   = c.table;
					k.from_columns = r.targets;
					k.from_key     = c.key;
					k.orphan       = true;
					if (present != r.targets.size()) {
						k.partial = true;
					}
					else {
						k.values = std::move(values);
					}
					out.push_back(std::move(k));
					continue;
				}
				const auto v = ValueOf(c.base_row, r.target);
				if (NamesNothing(r, v)) {
					continue;
				}
				RefCheck k;
				k.table       = d->name;
				k.column      = r.column;
				k.value       = *v;
				k.from_table  = c.table;
				k.from_column = r.target;
				k.from_key    = c.key;
				k.orphan      = true;
				k.list_separator = r.list_separator;
				out.push_back(std::move(k));
			}
		}
	}
	return out;
}

RefResult CheckReferences(const std::vector<RowChange>& rows, const CountRows& count,
	const CountCompositeRows& count_composite)
{
	RefResult out;
	// a target a new or changed value names is checked once (its error is the same); an unchanged value's check
	// always runs (its warning names its row), and never stands in for a changed one's
	std::set<std::tuple<std::string, std::string, std::string>> seen;
	std::set<std::tuple<std::string, std::vector<std::string>, std::vector<std::string>>> seen_composite;
	for (const auto& k : ReferencesOf(rows)) {
		if (k.IsComposite()) {
			if (k.partial) {
				out.errors.push_back(fmt::format(
					"{} {}: ({}) is a partial reference to {} ({})",
					k.from_table, k.from_key, JoinList(k.from_columns), k.table, JoinList(k.columns)
				));
				continue;
			}
			if (!k.unchanged && !seen_composite.insert({k.table, k.columns, k.values}).second) {
				continue;
			}
			const auto n = count_composite ? count_composite(k.table, k.columns, k.values) : std::nullopt;
			if (!n) {
				out.ok = false;
				out.errors.push_back(fmt::format("{} ({}) could not be read", k.table, JoinList(k.columns)));
				continue;
			}
			if (*n == 0) {
				const auto text = fmt::format(
					"{} {}: ({}) ({}) names {} ({}) ({}), which does not exist",
					k.from_table, k.from_key, JoinList(k.from_columns), JoinList(k.values),
					k.table, JoinList(k.columns), JoinList(k.values)
				);
				(k.unchanged ? out.warnings : out.errors).push_back(k.unchanged ? text + " (it did before this change too)" : text);
			}
			continue;
		}
		if (!k.unchanged && !seen.insert({k.table, k.column, k.value}).second) {
			continue;
		}
		const auto n = count ? count(k.table, k.column, k.value, k.list_separator) : std::nullopt;
		if (!n) {
			out.ok = false;
			out.errors.push_back(fmt::format("{}.{} could not be read", k.table, k.column));
			continue;
		}
		if (*n == 0) {
			const auto text = fmt::format(
				"{} {}: {} {} names {} {} {}, which does not exist", k.from_table, k.from_key, k.from_column, k.value,
				k.table, k.column, k.value
			);
			(k.unchanged ? out.warnings : out.errors).push_back(k.unchanged ? text + " (it did before this change too)" : text);
		}
	}
	for (const auto& k : OrphansOf(rows)) {
		if (k.IsComposite()) {
			if (k.partial) {
				out.errors.push_back(fmt::format(
					"{} {} is deleted, but ({}) is incomplete for checking {} ({})",
					k.from_table, k.from_key, JoinList(k.from_columns), k.table, JoinList(k.columns)
				));
				continue;
			}
			const auto n = count_composite ? count_composite(k.table, k.columns, k.values) : std::nullopt;
			if (!n) {
				out.ok = false;
				out.errors.push_back(fmt::format("{} ({}) could not be read", k.table, JoinList(k.columns)));
				continue;
			}
			if (*n > 0) {
				out.errors.push_back(fmt::format(
					"{} {} is deleted, but {}{} {} row{} still name{} it ({}): delete or change them in this change set too",
					k.from_table, k.from_key, *n >= 1000 ? "at least " : "", *n, k.table, *n == 1 ? "" : "s",
					*n == 1 ? "s" : "", PairsText(k.columns, k.values)
				));
			}
			continue;
		}
		// Zone versions share a zone number: nothing is orphaned while another row still holds it.
		if (k.from_table == "zone" && count) {
			const auto left = count(k.from_table, k.from_column, k.value, '\0');
			if (left && *left > 0) {
				continue;
			}
		}
		const auto n = count ? count(k.table, k.column, k.value, k.list_separator) : std::nullopt;
		if (!n) {
			out.ok = false;
			out.errors.push_back(fmt::format("{}.{} could not be read", k.table, k.column));
			continue;
		}
		if (*n > 0) {
			out.errors.push_back(fmt::format(
				"{} {} is deleted, but {}{} {} row{} still name{} it ({} = {}): delete or change them in this change set too",
				k.from_table, k.from_key, *n >= 1000 ? "at least " : "", *n, k.table, *n == 1 ? "" : "s",
				*n == 1 ? "s" : "", k.column, k.value
			));
		}
	}
	return out;
}

RefResult CheckReferences(const std::vector<RowChange>& rows, const CountRows& count)
{
	return CheckReferences(rows, count, {});
}

std::string ReferencePredicateSql(const std::string& column, const std::string& value, const Escape& esc,
	char list_separator)
{
	if (list_separator) {
		const std::string sep(1, list_separator);
		return fmt::format(
			"FIND_IN_SET('{}', REPLACE(COALESCE({},''),'{}',',')) > 0", esc(value), Quoted(column), esc(sep));
	}
	return fmt::format("{} = '{}'", Quoted(column), esc(value));
}

std::string ReferencePredicateSql(const std::vector<std::string>& columns, const std::vector<std::string>& values,
	const Escape& esc)
{
	if (columns.empty() || columns.size() != values.size()) {
		return {};
	}
	std::string out;
	for (size_t i = 0; i < columns.size(); ++i) {
		if (columns[i].empty()) {
			return {};
		}
		if (!out.empty()) {
			out += " AND ";
		}
		out += fmt::format("{} = '{}'", Quoted(columns[i]), esc(values[i]));
	}
	return out;
}

std::string CountSql(const std::string& table, const std::string& column, const std::string& value, const Escape& esc,
	char list_separator)
{
	return fmt::format("SELECT COUNT(*) FROM (SELECT 1 FROM {} WHERE {} LIMIT 1000) AS matched", Quoted(table),
		ReferencePredicateSql(column, value, esc, list_separator));
}

std::string CountSql(const std::string& table, const std::vector<std::string>& columns,
	const std::vector<std::string>& values, const Escape& esc)
{
	if (table.empty()) {
		return {};
	}
	const auto predicate = ReferencePredicateSql(columns, values, esc);
	if (predicate.empty()) {
		return {};
	}
	return fmt::format("SELECT COUNT(*) FROM (SELECT 1 FROM {} WHERE {} LIMIT 1000) AS matched", Quoted(table),
		predicate);
}

std::string GridSpawnCountSql(const std::string& zoneid, const std::string& grid_id, const Escape& esc)
{
	if (zoneid.empty() || grid_id.empty()) {
		return {};
	}
	return fmt::format(
		"SELECT COUNT(*) FROM (SELECT 1 FROM `spawn2` s WHERE s.`pathgrid` = '{}' AND EXISTS "
		"(SELECT 1 FROM `zone` z WHERE z.`zoneidnumber` = '{}' AND LOWER(z.`short_name`) = LOWER(s.`zone`)) LIMIT 1000) AS matched",
		esc(grid_id), esc(zoneid)
	);
}

RefResult CheckGridSpawns(DBcore& db, const std::vector<RowChange>& rows)
{
	RefResult out;
	const auto* spawn2 = FindTable("spawn2");
	const auto* zone   = FindTable("zone");
	if (!spawn2 || !spawn2->loaded || !zone || !zone->loaded ||
	    !spawn2->Column("pathgrid") || !spawn2->Column("zone") ||
	    !zone->Column("zoneidnumber") || !zone->Column("short_name")) {
		return out;
	}
	const Escape esc = [&db](const std::string& s) { return db.Escape(s); };
	for (const auto& c : rows) {
		if (c.table != "grid" || c.op != Op::Delete) {
			continue;
		}
		const auto zoneid  = ValueOf(c.base_row, "zoneid");
		const auto grid_id = ValueOf(c.base_row, "id");
		if (!zoneid || zoneid->empty() || !grid_id || grid_id->empty()) {
			out.errors.push_back(fmt::format(
				"grid {} is deleted, but (zoneid, id) is incomplete for checking spawn2.pathgrid", c.key
			));
			continue;
		}
		if (*grid_id == "0") {
			continue;
		}
		const auto sql = GridSpawnCountSql(*zoneid, *grid_id, esc);
		auto r = db.QueryDatabase(sql, false);
		if (!r.Success() || !r.RowCount() || !r.begin()[0]) {
			out.ok = false;
			out.errors.emplace_back("spawn2.pathgrid could not be read");
			continue;
		}
		const uint64_t n = std::strtoull(r.begin()[0], nullptr, 10);
		if (n > 0) {
			out.errors.push_back(fmt::format(
				"grid {} is deleted, but {}{} spawn2 row{} still use{} it (zoneid = {}, pathgrid = {}): delete or change them in this change set too",
				c.key, n >= 1000 ? "at least " : "", n, n == 1 ? "" : "s", n == 1 ? "s" : "", *zoneid, *grid_id
			));
		}
	}
	return out;
}

RefResult CheckZoneRows(DBcore& db, const std::vector<RowChange>& rows)
{
	RefResult out;
	for (const auto& c : rows) {
		if (c.table != "zone") {
			continue;
		}
		if (c.op == Op::Update) {
			for (const char* column : {"zoneidnumber", "short_name", "version"}) {
				if (ValueOf(c.base_row, column) != ValueOf(c.new_row, column)) {
					out.errors.push_back(fmt::format(
						"zone {}: {} cannot change; copy the row to a new version instead", c.key, column
					));
				}
			}
			continue;
		}
		if (c.op == Op::Delete) {
			const auto name    = ValueOf(c.base_row, "short_name");
			const auto version = ValueOf(c.base_row, "version");
			if (!name || !version || *version == "0") {
				out.errors.push_back(fmt::format("zone {}: version 0 is the zone itself and cannot be deleted", c.key));
				continue;
			}
			auto r = db.QueryDatabase(fmt::format(
				"SELECT COUNT(*) FROM `spawn2` WHERE LOWER(`zone`) = LOWER('{}') AND `version` = '{}'",
				db.Escape(*name), db.Escape(*version)
			), false);
			if (!r.Success() || !r.RowCount() || !r.begin()[0]) {
				out.ok = false;
				out.errors.emplace_back("spawn2 could not be read");
			}
			else if (std::string(r.begin()[0]) != "0") {
				out.errors.push_back(fmt::format(
					"zone {} is deleted, but {} spawn points use {} version {}: delete or change them in this change set too",
					c.key, r.begin()[0], *name, *version
				));
			}
			continue;
		}
		// An insert is read back, so columns it left to their defaults count too.
		RowValues key;
		if (!ParseCanonical(c.key, key) || !key.count("id") || !key.at("id")) {
			out.errors.push_back(fmt::format("zone {}: the key could not be read", c.key));
			continue;
		}
		auto r = db.QueryDatabase(fmt::format(
			"SELECT COALESCE(SUM(o.`zoneidnumber` = n.`zoneidnumber` AND o.`version` = n.`version`), 0), "
			"COALESCE(SUM(o.`zoneidnumber` = n.`zoneidnumber` AND o.`version` = 0), 0), "
			"COALESCE(SUM((o.`zoneidnumber` = n.`zoneidnumber`) <> (LOWER(o.`short_name`) = LOWER(n.`short_name`))), 0), "
			"MAX(n.`version`) FROM `zone` n JOIN `zone` o ON o.`zoneidnumber` = n.`zoneidnumber` "
			"OR o.`short_name` = n.`short_name` WHERE n.`id` = '{}'",
			db.Escape(*key.at("id"))
		), false);
		if (!r.Success() || !r.RowCount() || !r.begin()[0] || !r.begin()[3]) {
			out.ok = false;
			out.errors.emplace_back("zone rows could not be read");
			continue;
		}
		auto row = r.begin();
		if (std::string(row[2]) != "0") {
			out.errors.push_back(fmt::format("zone {}: its zone number and short name belong to different zones", c.key));
		}
		else if (std::string(row[0]) != "1") {
			out.errors.push_back(fmt::format("zone {}: this zone already has that version", c.key));
		}
		else if (std::string(row[3]) == "0") {
			out.warnings.push_back(fmt::format("zone {} is a new zone: clients need its zone files and a map", c.key));
		}
		else if (std::string(row[1]) == "0") {
			out.errors.push_back(fmt::format("zone {}: add version 0 of this zone first", c.key));
		}
	}
	return out;
}

std::vector<const RowChange*> WriteOrder(const std::vector<RowChange>& rows)
{
	const auto order = [](const std::string& table) {
		const auto* t = FindTable(table);
		return t ? t->order : 1 << 30;
	};
	std::vector<const RowChange*> deletes, writes;
	for (const auto& r : rows) {
		(r.op == Op::Delete ? deletes : writes).push_back(&r);
	}
	std::stable_sort(deletes.begin(), deletes.end(), [&](const RowChange* a, const RowChange* b) {
		const int oa = order(a->table), ob = order(b->table);
		if (oa != ob) {
			return oa > ob; // children first
		}
		return a->table != b->table ? a->table < b->table : a->key < b->key;
	});
	std::stable_sort(writes.begin(), writes.end(), [&](const RowChange* a, const RowChange* b) {
		const int oa = order(a->table), ob = order(b->table);
		if (oa != ob) {
			return oa < ob; // parents first
		}
		return a->table != b->table ? a->table < b->table : a->key < b->key;
	});
	deletes.insert(deletes.end(), writes.begin(), writes.end());
	return deletes;
}

// ---- States and the review rule ----

const char* StateName(State s)
{
	switch (s) {
	case State::Draft: return "draft";
	case State::Submitted: return "submitted";
	case State::Approved: return "approved";
	case State::Rejected: return "rejected";
	case State::Published: return "published";
	case State::Abandoned: return "abandoned";
	case State::Failed: return "failed";
	}
	return "draft";
}

std::optional<State> ParseState(std::string_view name)
{
	for (const auto s : {State::Draft, State::Submitted, State::Approved, State::Rejected, State::Published,
						 State::Abandoned, State::Failed}) {
		if (name == StateName(s)) {
			return s;
		}
	}
	return std::nullopt;
}

const char* ActionName(Action a)
{
	switch (a) {
	case Action::Edit: return "edit";
	case Action::Submit: return "submit";
	case Action::Approve: return "approve";
	case Action::Reject: return "reject";
	case Action::Publish: return "publish";
	case Action::Abandon: return "abandon";
	case Action::Revert: return "revert";
	}
	return "edit";
}

Decision Decide(Action a, const SetInfo& set, const Who& who)
{
	Decision d;
	const auto deny = [&](std::string message) {
		d.allowed = false;
		d.status  = 403;
		d.code    = "forbidden";
		d.message = std::move(message);
		return d;
	};
	const auto conflict = [&](std::string message) {
		d.allowed = false;
		d.status  = 409;
		d.code    = "conflict";
		d.message = std::move(message);
		return d;
	};
	const auto allow = [&](State next) {
		d.allowed = true;
		d.next    = next;
		return d;
	};
	const bool author   = who.id != 0 && who.id == set.created_by;
	const bool editable = set.state == State::Draft || set.state == State::Failed || set.state == State::Rejected;
	const auto state    = std::string(StateName(set.state));
	const char* scripts_need = "it holds quest scripts: quests.edit (owner and admin until the step 5 Lua sandbox)";

	switch (a) {
	case Action::Edit:
		if (!who.edit) {
			return deny("editing change sets needs changes.edit");
		}
		if (set.scripts && !who.quests_edit) {
			return deny(std::string("editing it needs ") + scripts_need);
		}
		if (!author && !who.approve) {
			return deny("only its author or an approver edits a change set");
		}
		if (!editable) {
			return conflict("a " + state + " change set cannot be edited");
		}
		return allow(State::Draft);
	case Action::Submit:
		if (!who.submit) {
			return deny("submitting needs changes.submit");
		}
		if (!author) {
			return deny("only its author submits a change set");
		}
		if (!editable) {
			return conflict("a " + state + " change set cannot be submitted");
		}
		return allow(State::Submitted);
	case Action::Approve:
		if (!who.approve) {
			return deny("approving needs changes.approve (admin or owner)");
		}
		if (set.scripts && !who.quests_edit) {
			return deny(std::string("approving it needs ") + scripts_need);
		}
		if (author) {
			return deny("a change set is approved by someone other than its author (publish your own directly)");
		}
		if (set.state != State::Submitted) {
			return conflict("only a submitted change set can be approved (this one is " + state + ")");
		}
		return allow(State::Approved);
	case Action::Reject:
		if (!who.approve) {
			return deny("rejecting needs changes.approve (admin or owner)");
		}
		if (author) {
			return deny("a change set is rejected by someone other than its author (abandon your own)");
		}
		if (set.state != State::Submitted && set.state != State::Approved) {
			return conflict("only a submitted or approved change set can be rejected (this one is " + state + ")");
		}
		return allow(State::Rejected);
	case Action::Publish:
		if (set.state == State::Approved) {
			if (!who.approve) {
				return deny("publishing an approved change set needs changes.approve (admin or owner)");
			}
			if (set.scripts && !who.quests_edit) {
				return deny(std::string("publishing it needs ") + scripts_need);
			}
			return allow(State::Published);
		}
		if (set.state == State::Submitted) {
			return conflict("the change set waits for review: an admin or owner approves it first");
		}
		if (!editable) {
			return conflict("a " + state + " change set cannot be published");
		}
		if (!author) {
			return deny("only its author publishes a draft; others review it once it is submitted");
		}
		if (set.scripts && !who.quests_edit) {
			return deny(std::string("publishing it needs ") + scripts_need);
		}
		if (who.publish) {
			return allow(State::Published);
		}
		if (who.submit) {
			d.review = true;
			return allow(State::Submitted);
		}
		return deny("publishing needs changes.publish or changes.submit");
	case Action::Abandon:
		if (!who.edit) {
			return deny("abandoning needs changes.edit");
		}
		if (!author && !who.approve) {
			return deny("only its author or an approver abandons a change set");
		}
		if (set.state == State::Published || set.state == State::Abandoned) {
			return conflict("a " + state + " change set cannot be abandoned");
		}
		return allow(State::Abandoned);
	case Action::Revert:
		if (!who.edit) {
			return deny("a revert is a new draft: it needs changes.edit");
		}
		if (set.scripts && !who.quests_edit) {
			return deny(std::string("reverting it needs ") + scripts_need);
		}
		if (set.state != State::Published) {
			return conflict("only a published change set can be reverted (this one is " + state + ")");
		}
		return allow(State::Draft);
	}
	return deny("unknown action");
}

// ---- Effects ----

namespace {

std::optional<uint32_t> IdIn(const std::optional<std::string>& canonical, const std::string& column)
{
	const auto v = ValueOf(canonical, column);
	if (!v || v->empty() || v->size() > 19 || v->find_first_not_of("0123456789") != std::string::npos) {
		return std::nullopt;
	}
	const auto n = std::stoull(*v);
	return n > 0xffffffffull ? std::nullopt : std::optional<uint32_t>(static_cast<uint32_t>(n));
}

// The id in a column of the key, the row before or the row after (a key column is in all three).
void IdsOf(const RowChange& c, const std::string& column, std::set<uint32_t>& out)
{
	if (auto id = IdIn(c.key, column)) {
		out.insert(*id);
	}
	for (const auto* row : {&c.base_row, &c.new_row}) {
		if (auto id = IdIn(*row, column)) {
			out.insert(*id);
		}
	}
}

} // namespace

std::set<uint32_t> RecipeIdsOf(const std::vector<RowChange>& rows)
{
	std::set<uint32_t> out;
	for (const auto& c : rows) {
		if (c.table == "tradeskill_recipe") {
			IdsOf(c, "id", out);
		} else if (c.table == "tradeskill_recipe_entries") {
			IdsOf(c, "recipe_id", out);
		}
	}
	return out;
}

std::string RecipeProblem(bool enabled, bool quest, uint64_t containers, uint64_t components, uint64_t products)
{
	// SendTradeskillDetails carries ten component slots. GetTradeRecipe allows quest-only results.
	if (!enabled) return {};
	if (!containers) return "add a container";
	if (!components || components > 10) return "use 1 to 10 components in total";
	if (!quest && !products) return "add a success product or mark the recipe as a quest";
	return {};
}

std::set<uint32_t> TintIdsOf(const std::vector<RowChange>& rows)
{
	std::set<uint32_t> out;
	for (const auto& c : rows) {
		const auto* t = FindTable(c.table);
		if (t && t->live == Live::NpcTint) {
			IdsOf(c, t->key.empty() ? std::string("id") : t->key[0], out);
		}
	}
	return out;
}

std::set<uint32_t> SpawnGroupIdsOf(const std::vector<RowChange>& rows)
{
	std::set<uint32_t> out;
	for (const auto& c : rows) {
		const auto* t = FindTable(c.table);
		if (t && t->live == Live::SpawnGroups && !t->id_column.empty()) {
			IdsOf(c, t->id_column, out);
		}
	}
	return out;
}

std::vector<std::string> SpawnZonesOf(const std::vector<RowChange>& rows)
{
	std::vector<std::string> out;
	for (const auto& c : rows) {
		const auto* t = FindTable(c.table);
		if (!t || t->live != Live::Spawn2 || t->zone_column.empty()) {
			continue;
		}
		for (const auto* row : {&c.base_row, &c.new_row}) {
			const auto z = ValueOf(*row, t->zone_column);
			if (z && !z->empty() && std::find(out.begin(), out.end(), *z) == out.end()) {
				out.push_back(*z);
			}
		}
	}
	return out;
}

protocol::Published EffectsOf(const std::vector<RowChange>& rows, const EffectOptions& o)
{
	protocol::Published p;
	for (const auto& r : rows) {
		const auto* t = FindTable(r.table);
		if (!t) {
			continue;
		}
		switch (t->live) {
		case Live::Scripts:
			p.quests = true;
			break;
		case Live::NpcTypes:
			if (!t->id_column.empty()) {
				IdsOf(r, t->id_column, p.npc_types);
			}
			break;
		case Live::Reload:
			if (t->reload_type > 0 && t->reload_type < 64) {
				p.reload_mask |= 1ull << t->reload_type;
			}
			break;
		case Live::NpcTint:
		case Live::SpawnGroups:
		case Live::Spawn2:
		case Live::Feed:
		case Live::ZoneBoot:
		case Live::OnDemand:
		case Live::Document:
			break;
		}
	}
	p.spawn_groups = SpawnGroupIdsOf(rows);
	p.npc_types.insert(o.more_npc_types.begin(), o.more_npc_types.end());
	if (o.repop) {
		for (const auto& z : SpawnZonesOf(rows)) {
			p.repop_zones.push_back(z);
		}
		for (const auto& z : o.more_zones) {
			if (std::find(p.repop_zones.begin(), p.repop_zones.end(), z) == p.repop_zones.end()) {
				p.repop_zones.push_back(z);
			}
		}
	}
	if (o.reset_quest_timers) {
		p.quests             = true;
		p.reset_quest_timers = true;
	}
	return p;
}

protocol::Published EffectsOf(const std::vector<RowChange>& rows, bool reset_quest_timers)
{
	EffectOptions o;
	o.reset_quest_timers = reset_quest_timers;
	return EffectsOf(rows, o);
}

std::vector<protocol::Published> MergePending(const std::vector<Pending>& pending)
{
	std::vector<Pending> sorted = pending;
	std::sort(sorted.begin(), sorted.end(), [](const Pending& a, const Pending& b) { return a.id < b.id; });
	std::vector<protocol::Published> out;
	for (const auto& p : sorted) {
		auto one = p.effects;
		one.changesets.insert(static_cast<uint32_t>(p.id));
		one.version = std::max(one.version, p.version);
		if (out.empty() || !protocol::MergePublished(out.back(), one)) {
			out.push_back(std::move(one));
		}
	}
	return out;
}

// ---- Direct edits ----

std::string DirectEditsHash(std::vector<DirectEdit> edits)
{
	std::sort(edits.begin(), edits.end(), [](const DirectEdit& a, const DirectEdit& b) {
		return a.domain != b.domain ? a.domain < b.domain : a.key < b.key;
	});
	std::string text;
	for (const auto& e : edits) {
		// length-prefixed key: no two lists give the same text
		text += fmt::format("{}:{}:{}:{:016x}:{}\n", e.domain, e.key.size(), e.key, e.hash, e.deleted ? 1 : 0);
	}
	return HexOf(CanonicalHash(text));
}

namespace {

void JournalKeysOfRow(const TableInfo& t, const RowChange& c, std::set<std::pair<uint8_t, std::string>>& out)
{
	RowValues key;
	if (t.key.empty() || !ParseCanonical(c.key, key)) {
		return;
	}
	if (t.journal_keys) {
		t.journal_keys(key, out);
		return;
	}
	if (!t.journal_domain) {
		return;
	}
	const auto& columns = t.journal_key.empty() ? t.key : t.journal_key;
	const auto add = [&](const RowValues& image) {
		std::string text;
		for (const auto& column : columns) {
			const std::optional<std::string>* value = nullptr;
			if (const auto it = image.find(column); it != image.end()) value = &it->second;
			else if (const auto it = key.find(column); it != key.end()) value = &it->second;
			if (!value || !*value) return;
			text += (text.empty() ? "" : ":") + **value;
		}
		out.insert({t.journal_domain, std::move(text)});
	};
	bool image = false;
	if (c.base_row) {
		RowValues before;
		if (ParseCanonical(*c.base_row, before)) {
			add(before);
			image = true;
		}
	}
	if (c.new_row) {
		RowValues after;
		if (ParseCanonical(*c.new_row, after)) {
			add(after);
			image = true;
		}
	}
	if (!image) add(key);
}

} // namespace

std::set<std::pair<uint8_t, std::string>> JournalKeysOf(const std::vector<RowChange>& rows)
{
	std::set<std::pair<uint8_t, std::string>> out;
	for (const auto& c : rows) {
		if (const auto* t = FindTable(c.table)) {
			JournalKeysOfRow(*t, c, out);
		}
	}
	return out;
}

std::set<std::pair<uint8_t, std::string>> GroupedJournalKeysOf(const std::vector<RowChange>& rows)
{
	std::set<std::pair<uint8_t, std::string>> out;
	for (const auto& c : rows) {
		const auto* t = FindTable(c.table);
		if (t && t->journal_grouped) {
			JournalKeysOfRow(*t, c, out);
		}
	}
	return out;
}

bool SourceMatchesJournal(const std::optional<uint64_t>& source, bool journal_present, bool journal_deleted, uint64_t journal_hash)
{
	const bool live = journal_present && !journal_deleted;
	if (!source) {
		return !live;
	}
	return live && *source == journal_hash;
}

bool SplitOwnKeys(const std::vector<RowChange>& rows,
	const std::function<bool(const std::pair<uint8_t, std::string>& key, bool& matches)>& check, OwnKeys& out)
{
	out.own = JournalKeysOf(rows);
	out.direct_grouped.clear();
	for (const auto& k : GroupedJournalKeysOf(rows)) {
		bool matches = false;
		if (!check(k, matches)) {
			return false;
		}
		if (!matches) {
			out.own.erase(k);
			out.direct_grouped.push_back(k);
		}
	}
	return true;
}

std::vector<std::pair<uint8_t, std::string>> DirectKeysOf(const std::vector<std::pair<uint8_t, std::string>>& journaled,
	const std::set<std::pair<uint8_t, std::string>>& own)
{
	std::vector<std::pair<uint8_t, std::string>> out;
	for (const auto& k : journaled) {
		if (!own.count(k)) {
			out.push_back(k);
		}
	}
	return out;
}

// ---- Tables ----

bool EnsureTables(DBcore& db, std::string& error)
{
	// the statements are in the engine DDL registry (common/database/engine_ddl.cpp, hot-patch-ops.md 5.4)
	for (const char* name : {"hs_change_sets", "hs_change_set_rows"}) {
		if (std::string why; !hs::db::EnsureEngineDdl(db, name, &why)) {
			error = fmt::format("{} could not be created: {}", name, why);
			return false;
		}
	}
	return true;
}

} // namespace hs::content::changes
