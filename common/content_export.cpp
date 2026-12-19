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
#include "common/content_export.h"

#include "common/content_apply.h"
#include "common/content_feed.h"
#include "common/content_registry.h"
#include "common/database.h"
#include "common/hs_audit.h"
#include "common/json/json.hpp"
#include "common/strings.h"

#include "fmt/format.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace hs::content {

namespace {

// Every piece, empty ones included (Strings::Split drops a trailing empty piece).
std::vector<std::string> SplitAll(std::string_view s, char delim)
{
	std::vector<std::string> out;
	size_t                   at = 0;
	for (;;) {
		const auto end = s.find(delim, at);
		if (end == std::string_view::npos) {
			out.emplace_back(s.substr(at));
			return out;
		}
		out.emplace_back(s.substr(at, end - at));
		at = end + 1;
	}
}

bool IsDigits(std::string_view s)
{
	if (s.empty() || s.size() > 10) {
		return false;
	}
	for (const auto c : s) {
		if (c < '0' || c > '9') {
			return false;
		}
	}
	return s.size() == 1 || s.front() != '0';
}

// A key part as a file or folder name: [A-Za-z0-9_.] and '-' kept (not '-' in a dashed name, nor a leading '.'),
// every other byte %XX; an empty part is "%".
std::string EncodePart(std::string_view s, bool dashed)
{
	if (s.empty()) {
		return "%";
	}
	static const char* digits = "0123456789ABCDEF";
	std::string        out;
	for (size_t i = 0; i < s.size(); ++i) {
		const auto c    = static_cast<unsigned char>(s[i]);
		const bool keep = std::isalnum(c) || c == '_' || (c == '.' && i > 0) || (c == '-' && !dashed);
		if (keep) {
			out.push_back(static_cast<char>(c));
		}
		else {
			out.push_back('%');
			out.push_back(digits[c >> 4]);
			out.push_back(digits[c & 15]);
		}
	}
	return out;
}

bool DecodePart(std::string_view s, std::string& out)
{
	out.clear();
	if (s == "%") {
		return true;
	}
	if (s.empty()) {
		return false;
	}
	const auto nibble = [](char c) -> int {
		if (c >= '0' && c <= '9') {
			return c - '0';
		}
		if (c >= 'A' && c <= 'F') {
			return c - 'A' + 10;
		}
		if (c >= 'a' && c <= 'f') {
			return c - 'a' + 10;
		}
		return -1;
	};
	for (size_t i = 0; i < s.size(); ++i) {
		if (s[i] != '%') {
			out.push_back(s[i]);
			continue;
		}
		if (i + 2 >= s.size()) {
			return false;
		}
		const int a = nibble(s[i + 1]);
		const int b = nibble(s[i + 2]);
		if (a < 0 || b < 0) {
			return false;
		}
		out.push_back(static_cast<char>((a << 4) | b));
		i += 2;
	}
	return true;
}

// The rows as an import compares them: a table with fed columns (zone) by its key, row id and fed columns only (an
// import writes back only those of a row that is there, as a rollback does).
std::vector<HistoryRow> Comparable(const ExportTable& t, const std::vector<HistoryRow>& rows)
{
	if (t.fed.empty()) {
		return rows;
	}
	std::vector<HistoryRow> out;
	for (const auto& row : rows) {
		HistoryRow r;
		std::vector<std::string> columns(t.keys);
		columns.push_back(t.row_id);
		columns.insert(columns.end(), t.fed.begin(), t.fed.end());
		for (const auto& c : columns) {
			const auto* v = FindHistoryValue(row, c);
			r.emplace_back(c, v ? *v : HistoryValue());
		}
		out.push_back(std::move(r));
	}
	return out;
}

uint64 RowsHash(const ExportTable& t, const std::vector<HistoryRow>& rows)
{
	return Hash(FormatExport(Comparable(t, rows)));
}

bool StartsWith(std::string_view s, std::string_view prefix)
{
	return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

bool HasDotPart(std::string_view rel)
{
	for (const auto& p : SplitAll(rel, '/')) {
		if (!p.empty() && p.front() == '.') {
			return true;
		}
	}
	return false;
}

// A content file read, parsed and checked against its path.
bool LoadFile(
	const std::string& dir, const std::string& rel, const ExportTable& t, const std::vector<std::string>& parts,
	std::vector<HistoryRow>& rows, std::string& error)
{
	std::string text;
	if (!ReadTextFile((fs::path(dir) / rel).string(), text)) {
		error = fmt::format("{}: could not be read", rel);
		return false;
	}
	if (!ParseExport(text, rows, error)) {
		error = fmt::format("{}: {}", rel, error);
		return false;
	}
	if (!t.multi && rows.size() != 1) {
		error = fmt::format("{}: {} holds one row per key, the file has {}", rel, t.table, rows.size());
		return false;
	}
	for (const auto& row : rows) {
		std::vector<std::string> have;
		if (!RowKeyParts(t, row, have)) {
			error = fmt::format("{}: a row lacks a key column ({})", rel, Strings::Join(t.keys, ", "));
			return false;
		}
		if (have != parts) {
			error = fmt::format("{}: the row's key is {}, its path names {}", rel, JoinKey(have), JoinKey(parts));
			return false;
		}
		if (!t.row_id.empty()) {
			const auto* id = FindHistoryValue(row, t.row_id);
			if (!id || !*id) {
				error = fmt::format("{}: a row has no {}", rel, t.row_id);
				return false;
			}
		}
	}
	return true;
}

} // namespace

// ---- tables ----

HistoryTable ExportTable::History() const
{
	HistoryTable h;
	h.domain = domain;
	h.table  = table;
	h.keys   = keys;
	h.filter = filter;
	h.order  = order;
	h.multi  = multi;
	h.row_id = row_id;
	h.fed    = fed;
	return h;
}

const std::vector<ExportTable>& ExportTables()
{
	// the same tables, keys, filters and orders as the history (content_history.cpp Tables(), the handlers' tables)
	static const std::vector<ExportTable> tables = {
		{kDomainStrings, "db_str", "db_str", {"type", "id"}, "", "", false, "", {}, ExportLayout::Nested},
		{kDomainSpells, "spells_new", "spells", {"id"}, "", "", false, "", {}, ExportLayout::Shard},
		{kDomainBaseData, "base_data", "base_data", {"level", "class"}, "", "", false, "", {}, ExportLayout::Dashed},
		{kDomainSkillCaps, "skill_caps", "skill_caps", {"class_id", "skill_id"}, "", "`level`", true, "", {}, ExportLayout::Dashed},
		{kDomainZones, "zone", "zone", {"zoneidnumber"}, "`version` = 0", "`id`", true, "id", {"short_name", "long_name", "expansion"}, ExportLayout::Plain},
		{kDomainPolicy, "hs_client_policy", "hs_client_policy", {"section", "name"}, "", "", false, "", {}, ExportLayout::Nested},
		{kDomainKitCategories, "hs_fellowship_kit_categories", "hs_fellowship_kit_categories", {"id"}, "", "", false, "", {}, ExportLayout::Plain},
		{kDomainItems, "items", "items", {"id"}, "", "", false, "", {}, ExportLayout::ShardPad4},
		{kDomainSpellServer, "damageshieldtypes", "damageshieldtypes", {"spellid"}, "", "", false, "", {}, ExportLayout::Plain},
		{kDomainAaAbility, "aa_ability", "aa_ability", {"id"}, "", "", false, "", {}, ExportLayout::Plain},
		{kDomainAaRank, "aa_ranks", "aa_ranks", {"id"}, "", "", false, "", {}, ExportLayout::Plain},
		{kDomainAaRankEffect, "aa_rank_effects", "aa_rank_effects", {"rank_id"}, "", "`slot`", true, "", {}, ExportLayout::Plain},
		{kDomainAaRankPrereq, "aa_rank_prereqs", "aa_rank_prereqs", {"rank_id"}, "", "`aa_id`", true, "", {}, ExportLayout::Plain},
		{kDomainKits, "hs_fellowship_kits", "hs_fellowship_kits", {"kit_id"}, "", "", false, "", {}, ExportLayout::Plain},
	};
	return tables;
}

const ExportTable* FindExportTable(std::string_view table)
{
	for (const auto& t : ExportTables()) {
		if (t.table == table) {
			return &t;
		}
	}
	return nullptr;
}

const ExportTable* ExportTableOfDomain(uint8 domain)
{
	if (domain == kDomainPolicyServer) {
		domain = kDomainPolicy;
	}
	for (const auto& t : ExportTables()) {
		if (t.domain == domain) {
			return &t;
		}
	}
	return nullptr;
}

// ---- format ----

std::string ExportValue(const HistoryValue& value)
{
	if (!value) {
		return "\\N";
	}
	std::string out;
	out.reserve(value->size());
	for (const auto c : *value) {
		switch (c) {
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default: out.push_back(c); break;
		}
	}
	return out;
}

bool ParseExportValue(std::string_view text, HistoryValue& value, std::string& error)
{
	if (text == "\\N") {
		value.reset();
		return true;
	}
	std::string out;
	out.reserve(text.size());
	for (size_t i = 0; i < text.size(); ++i) {
		if (text[i] != '\\') {
			out.push_back(text[i]);
			continue;
		}
		if (i + 1 >= text.size()) {
			error = "a value ends in a lone backslash";
			return false;
		}
		switch (text[++i]) {
		case '\\': out.push_back('\\'); break;
		case 'n': out.push_back('\n'); break;
		case 'r': out.push_back('\r'); break;
		case 't': out.push_back('\t'); break;
		default:
			error = fmt::format("unknown escape \\{}", text[i]);
			return false;
		}
	}
	value = std::move(out);
	return true;
}

std::string FormatExport(const std::vector<HistoryRow>& rows)
{
	std::string out;
	bool        first = true;
	for (const auto& row : rows) {
		if (row.empty()) {
			continue;
		}
		if (!first) {
			out.push_back('\n');
		}
		first = false;
		for (const auto& [column, value] : row) {
			out += column;
			out += " = ";
			out += ExportValue(value);
			out.push_back('\n');
		}
	}
	return out;
}

bool ParseExport(std::string_view text, std::vector<HistoryRow>& rows, std::string& error)
{
	rows.clear();
	HistoryRow            row;
	std::set<std::string> seen;
	size_t                line_no = 0;
	const auto            close   = [&] {
		if (!row.empty()) {
			rows.push_back(std::move(row));
			row.clear();
			seen.clear();
		}
	};
	size_t at = 0;
	while (at <= text.size()) {
		auto end = text.find('\n', at);
		if (end == std::string_view::npos) {
			end = text.size();
		}
		auto line = text.substr(at, end - at);
		++line_no;
		at = end + 1;
		if (!line.empty() && line.back() == '\r') { // a checkout with CRLF line ends; a value's own \r is escaped
			line.remove_suffix(1);
		}
		if (line.empty()) {
			close();
			if (end == text.size()) {
				break;
			}
			continue;
		}
		std::string_view column;
		std::string_view value;
		const auto       eq = line.find(" = ");
		if (eq != std::string_view::npos) {
			column = line.substr(0, eq);
			value  = line.substr(eq + 3);
		}
		else if (line.size() > 2 && line.substr(line.size() - 2) == " =") { // "column = " with its space trimmed
			column = line.substr(0, line.size() - 2);
		}
		else {
			error = fmt::format("line {}: not `column = value`", line_no);
			return false;
		}
		if (column.empty() || column.find_first_of(" \t`") != std::string_view::npos) {
			error = fmt::format("line {}: bad column name", line_no);
			return false;
		}
		if (!seen.insert(std::string(column)).second) {
			error = fmt::format("line {}: column {} twice in one row", line_no, column);
			return false;
		}
		HistoryValue v;
		if (!ParseExportValue(value, v, error)) {
			error = fmt::format("line {}: {}", line_no, error);
			return false;
		}
		row.emplace_back(std::string(column), std::move(v));
		if (end == text.size()) {
			break;
		}
	}
	close();
	if (rows.empty()) {
		error = "no rows";
		return false;
	}
	return true;
}

// ---- paths ----

std::vector<std::string> KeyParts(const ExportTable& t, const std::string& key)
{
	if (t.keys.size() <= 1) {
		return {key};
	}
	return SplitAll(key, ':');
}

std::string JoinKey(const std::vector<std::string>& parts)
{
	return Strings::Implode(":", parts);
}

bool RowKeyParts(const ExportTable& t, const HistoryRow& row, std::vector<std::string>& parts)
{
	parts.clear();
	for (const auto& k : t.keys) {
		const auto* v = FindHistoryValue(row, k);
		if (!v || !*v) {
			return false;
		}
		parts.push_back(**v);
	}
	return true;
}

bool ExportPath(const ExportTable& t, const std::vector<std::string>& parts, std::string& path, std::string& error)
{
	if (parts.size() != t.keys.size()) {
		error = fmt::format("{} key {} does not have {} parts", t.table, JoinKey(parts), t.keys.size());
		return false;
	}
	if (parts.size() > 1) {
		for (const auto& p : parts) {
			if (p.find(':') != std::string::npos) {
				error = fmt::format("{} key part '{}' holds ':'", t.table, p);
				return false;
			}
		}
	}
	switch (t.layout) {
	case ExportLayout::Plain:
		path = fmt::format("{}/{}.txt", t.folder, EncodePart(parts[0], false));
		return true;
	case ExportLayout::Nested:
		path = fmt::format("{}/{}/{}.txt", t.folder, EncodePart(parts[0], false), EncodePart(parts[1], false));
		return true;
	case ExportLayout::Dashed:
		path = fmt::format("{}/{}-{}.txt", t.folder, EncodePart(parts[0], true), EncodePart(parts[1], true));
		return true;
	case ExportLayout::Shard:
	case ExportLayout::ShardPad4: {
		if (!IsDigits(parts[0])) {
			error = fmt::format("{} key '{}' is not a number", t.table, parts[0]);
			return false;
		}
		const auto n = Strings::ToUnsignedBigInt(parts[0]);
		path         = t.layout == ExportLayout::ShardPad4
			? fmt::format("{}/{:04}/{}.txt", t.folder, n / 1000, parts[0])
			: fmt::format("{}/{}/{}.txt", t.folder, n / 1000, parts[0]);
		return true;
	}
	}
	return false;
}

int ParseExportPath(std::string_view rel, const ExportTable*& t, std::vector<std::string>& parts, std::string& error)
{
	t = nullptr;
	parts.clear();
	if (rel.empty() || HasDotPart(rel)) {
		return 0;
	}
	const auto segs = SplitAll(rel, '/');
	for (const auto& candidate : ExportTables()) {
		if (segs.front() == candidate.folder) {
			t = &candidate;
			break;
		}
	}
	if (!t) {
		return 0;
	}
	const auto bad = [&](const std::string& why) {
		error = fmt::format("{}: {}", rel, why);
		return -1;
	};
	const auto stem = [&](const std::string& name, std::string& out) {
		if (name.size() <= 4 || name.compare(name.size() - 4, 4, ".txt") != 0) {
			return false;
		}
		out = name.substr(0, name.size() - 4);
		return true;
	};
	std::string name;
	std::string a;
	std::string b;
	switch (t->layout) {
	case ExportLayout::Plain:
		if (segs.size() != 2 || !stem(segs[1], name) || !DecodePart(name, a)) {
			return bad(fmt::format("expected {}/<key>.txt", t->folder));
		}
		parts = {a};
		break;
	case ExportLayout::Nested:
		if (segs.size() != 3 || !stem(segs[2], name) || !DecodePart(segs[1], a) || !DecodePart(name, b)) {
			return bad(fmt::format("expected {}/<{}>/<{}>.txt", t->folder, t->keys[0], t->keys[1]));
		}
		parts = {a, b};
		break;
	case ExportLayout::Dashed: {
		const auto dash = segs.size() == 2 && stem(segs[1], name) ? name.find('-') : std::string::npos;
		if (dash == std::string::npos || !DecodePart(name.substr(0, dash), a) || !DecodePart(name.substr(dash + 1), b)) {
			return bad(fmt::format("expected {}/<{}>-<{}>.txt", t->folder, t->keys[0], t->keys[1]));
		}
		parts = {a, b};
		break;
	}
	case ExportLayout::Shard:
	case ExportLayout::ShardPad4:
		if (segs.size() != 3 || !stem(segs[2], name) || !IsDigits(name)) {
			return bad(fmt::format("expected {}/<id / 1000>/<id>.txt", t->folder));
		}
		parts = {name};
		break;
	}
	for (const auto& p : parts) {
		if (parts.size() > 1 && p.find(':') != std::string::npos) {
			return bad("a key part holds ':'");
		}
	}
	std::string expected;
	std::string why;
	if (!ExportPath(*t, parts, expected, why)) {
		return bad(why);
	}
	if (expected != rel) {
		return bad(fmt::format("the key {} belongs at {}", JoinKey(parts), expected));
	}
	return 1;
}

std::string ContentVersionText(uint64 set_id, uint32 version, bool from_tables)
{
	return fmt::format("set {}\nversion {}\n{}", Hex16(set_id), version, from_tables ? "source tables\n" : "");
}

bool ParseContentVersion(std::string_view text, uint64& set_id, uint32& version, bool* from_tables)
{
	bool have_set     = false;
	bool have_version = false;
	if (from_tables) {
		*from_tables = false;
	}
	for (auto line : SplitAll(text, '\n')) {
		const auto& l = Strings::Trim(line);
		if (StartsWith(l, "set ")) {
			auto v   = l.substr(4);
			have_set = ParseHex16(Strings::Trim(v), set_id);
		}
		else if (StartsWith(l, "version ")) {
			auto v = l.substr(8);
			Strings::Trim(v);
			have_version = IsDigits(v);
			version      = have_version ? static_cast<uint32>(Strings::ToUnsignedBigInt(v)) : 0;
		}
		else if (StartsWith(l, "source ") && from_tables) {
			auto v       = l.substr(7);
			*from_tables = Strings::Trim(v) == "tables";
		}
	}
	return have_set && have_version;
}

// ---- folder ----

ExportCounts& ExportCounts::operator+=(const ExportCounts& o)
{
	added += o.added;
	changed += o.changed;
	removed += o.removed;
	same += o.same;
	return *this;
}

bool ReadTextFile(const std::string& path, std::string& text)
{
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		return false;
	}
	std::ostringstream s;
	s << in.rdbuf();
	if (in.bad()) {
		return false;
	}
	text = s.str();
	return true;
}

ExportWriter::ExportWriter(std::string dir) : m_dir(std::move(dir)) {}

bool ExportWriter::Put(const std::string& rel, const std::string& text, std::string& error, ExportCounts* counts)
{
	m_put.insert(rel);
	const auto  full = fs::path(m_dir) / rel;
	std::string had;
	const bool  exists = ReadTextFile(full.string(), had);
	if (exists && had == text) {
		if (counts) {
			++counts->same;
		}
		return true;
	}
	std::error_code ec;
	fs::create_directories(full.parent_path(), ec);
	if (ec) {
		error = fmt::format("{} could not be made: {}", full.parent_path().string(), ec.message());
		return false;
	}
	// a dot name: never content, even when a crash leaves it (export, sweep, import and git add pass it over)
	const auto tmp = (full.parent_path() / ("." + full.filename().string() + ".tmp")).string();
	{
		std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
		out << text;
		out.close();
		if (!out) {
			error = fmt::format("{} could not be written", tmp);
			fs::remove(tmp, ec);
			return false;
		}
	}
	fs::rename(tmp, full, ec);
	if (ec) {
		error = fmt::format("{} could not be replaced: {}", full.string(), ec.message());
		fs::remove(tmp, ec);
		return false;
	}
	if (counts) {
		++(exists ? counts->changed : counts->added);
	}
	return true;
}

void ExportWriter::PruneEmpty(const std::string& rel)
{
	// up to, not including, the table's own folder: git add of a table folder needs it to be there
	auto            p = fs::path(rel).parent_path();
	std::error_code ec;
	while (!p.empty() && p.has_parent_path() && !p.parent_path().empty()) {
		const auto full = fs::path(m_dir) / p;
		if (!fs::is_directory(full, ec) || !fs::is_empty(full, ec)) {
			break;
		}
		fs::remove(full, ec);
		p = p.parent_path();
	}
}

bool ExportWriter::Remove(const std::string& rel, std::string& error, ExportCounts* counts)
{
	const auto      full = fs::path(m_dir) / rel;
	std::error_code ec;
	if (!fs::exists(full, ec)) {
		return true;
	}
	if (!fs::remove(full, ec) || ec) {
		error = fmt::format("{} could not be removed: {}", full.string(), ec.message());
		return false;
	}
	PruneEmpty(rel);
	if (counts) {
		++counts->removed;
	}
	return true;
}

bool ExportWriter::Sweep(const std::string& folder, std::string& error, ExportCounts* counts)
{
	const auto      root = fs::path(m_dir) / folder;
	std::error_code ec;
	if (!fs::is_directory(root, ec)) {
		return true;
	}
	std::vector<std::string> gone;
	for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator();
		 it.increment(ec)) {
		const auto name = it->path().filename().string();
		if (!name.empty() && name.front() == '.') {
			if (it->is_directory(ec)) {
				it.disable_recursion_pending();
			}
			continue;
		}
		if (!it->is_regular_file(ec)) {
			continue;
		}
		const auto rel = fs::path(it->path()).lexically_relative(m_dir).generic_string();
		if (!m_put.count(rel)) {
			gone.push_back(rel);
		}
	}
	if (ec) {
		error = fmt::format("{} could not be read: {}", root.string(), ec.message());
		return false;
	}
	for (const auto& rel : gone) {
		if (!Remove(rel, error, counts)) {
			return false;
		}
	}
	return true;
}

// ---- export ----

ExportCounts ExportReport::Total() const
{
	ExportCounts c;
	for (const auto& [_, t] : tables) {
		c += t;
	}
	return c;
}

ExportCounts ImportReport::Total() const
{
	ExportCounts c;
	for (const auto& [_, t] : tables) {
		c += t;
	}
	return c;
}

bool RunExport(ContentTables& tables, const std::string& dir, ExportReport& report, std::string& error)
{
	report = {};
	std::error_code ec;
	fs::create_directories(dir, ec);
	if (ec) {
		error = fmt::format("{} could not be made: {}", dir, ec.message());
		return false;
	}
	if (!tables.BeginRead(error)) {
		return false;
	}
	struct End {
		ContentTables& t;
		~End() { t.EndRead(); }
	} end{tables};

	if (!tables.Meta(report.set_id, report.version, error)) {
		return false;
	}
	ExportWriter writer(dir);
	for (const auto& t : ExportTables()) {
		bool exists = false;
		if (!tables.Exists(t, exists, error)) {
			return false;
		}
		if (!exists) {
			report.missing.push_back(t.table);
			continue;
		}
		auto&                    counts = report.tables[t.table];
		std::vector<std::string> keys;
		if (!tables.Keys(t, keys, error)) {
			return false;
		}
		if (!writer.Put(t.folder + "/.gitkeep", "", error)) {
			return false;
		}
		for (size_t at = 0; at < keys.size(); at += kExportBatch) {
			const std::vector<std::string> batch(keys.begin() + at, keys.begin() + std::min(keys.size(), at + kExportBatch));
			std::map<std::string, std::vector<HistoryRow>> rows;
			if (!tables.Rows(t, batch, rows, error)) {
				return false;
			}
			for (const auto& key : batch) {
				const auto it = rows.find(key);
				if (it == rows.end()) {
					continue; // gone between the two reads (not in a snapshot: the unit tests' store)
				}
				std::string path;
				if (!ExportPath(t, KeyParts(t, key), path, error) || !writer.Put(path, FormatExport(it->second), error, &counts)) {
					return false;
				}
			}
		}
		if (!writer.Sweep(t.folder, error, &counts)) {
			return false;
		}
	}
	if (!writer.Put(kContentVersionFile, ContentVersionText(report.set_id, report.version, true), error)) {
		return false;
	}
	return true;
}

// ---- import ----

bool ImportScope::Has(const std::string& rel) const
{
	if (all || files.count(rel)) {
		return true;
	}
	for (const auto& f : folders) {
		if (StartsWith(rel, f)) {
			return true;
		}
	}
	return false;
}

bool ImportScope::Touches(const std::string& folder) const
{
	if (all) {
		return true;
	}
	const auto prefix = folder + "/";
	for (const auto& f : files) {
		if (StartsWith(f, prefix)) {
			return true;
		}
	}
	for (const auto& f : folders) {
		if (StartsWith(f, prefix) || StartsWith(prefix, f)) {
			return true;
		}
	}
	return false;
}

bool ImportScopeOf(const std::string& dir, const std::vector<std::string>& paths, ImportScope& scope, std::string& error)
{
	scope = {};
	if (paths.empty()) {
		return true;
	}
	scope.all = false;
	std::error_code ec;
	const auto      base = fs::absolute(dir, ec).lexically_normal();
	for (const auto& p : paths) {
		fs::path rel = fs::path(p);
		if (rel.is_absolute()) {
			rel = rel.lexically_normal().lexically_relative(base);
		}
		else {
			rel = rel.lexically_normal();
		}
		auto text = rel.generic_string();
		while (!text.empty() && text.back() == '/') {
			text.pop_back();
		}
		if (text.empty() || text == "." ) {
			scope.all = true;
			continue;
		}
		if (StartsWith(text, "..") || fs::path(text).is_absolute()) {
			error = fmt::format("{} is outside {}", p, dir);
			return false;
		}
		const auto full = base / text;
		if (fs::is_directory(full, ec)) {
			bool table_folder = false;
			for (const auto& t : ExportTables()) {
				if (StartsWith(t.folder + "/", text + "/") || StartsWith(text + "/", t.folder + "/")) {
					table_folder = true;
				}
			}
			if (!table_folder) {
				error = fmt::format("{} holds no content table folder", p);
				return false;
			}
			scope.folders.push_back(text + "/");
			continue;
		}
		if (text == kContentVersionFile) {
			continue;
		}
		const ExportTable*       t = nullptr;
		std::vector<std::string> parts;
		std::string              why;
		const int                r = ParseExportPath(text, t, parts, why);
		if (r != 1) {
			error = r < 0 ? why : fmt::format("{} is not a content file of {}", p, dir);
			return false;
		}
		scope.files.insert(text); // a missing file removes its key
	}
	if (scope.all) {
		scope.files.clear();
		scope.folders.clear();
	}
	return true;
}

bool RunImport(
	ContentTables& tables, const std::string& dir, const std::vector<std::string>& paths, const std::string& who,
	ImportReport& report, std::string& error)
{
	report        = {};
	report.folder = dir;
	report.paths  = paths;
	report.who    = who;

	std::error_code ec;
	if (!fs::is_directory(dir, ec)) {
		error = fmt::format("{} is not a folder", dir);
		return false;
	}
	ImportScope scope;
	if (!ImportScopeOf(dir, paths, scope, error)) {
		return false;
	}

	// 1. every file in scope, read and checked before anything is written
	struct FileKey {
		std::string path;
		uint64      hash = 0;
	};
	std::map<std::string, std::map<std::string, FileKey>> files; // table -> key -> file
	for (const auto& t : ExportTables()) {
		if (!scope.Touches(t.folder)) {
			continue;
		}
		const auto root = fs::path(dir) / t.folder;
		if (!fs::exists(root, ec)) {
			continue; // not in this export: the table is left as it is (below)
		}
		if (!fs::is_directory(root, ec)) {
			error = fmt::format("{} is not a folder", t.folder);
			return false;
		}
		auto& mine = files[t.table];
		for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator();
			 it.increment(ec)) {
			const auto name = it->path().filename().string();
			if (!name.empty() && name.front() == '.') {
				if (it->is_directory(ec)) {
					it.disable_recursion_pending();
				}
				continue;
			}
			if (it->is_directory(ec)) {
				continue;
			}
			const auto rel = fs::path(it->path()).lexically_relative(dir).generic_string();
			if (!scope.Has(rel)) {
				continue;
			}
			if (!it->is_regular_file(ec)) {
				error = fmt::format("{}: not a regular file", rel);
				return false;
			}
			const ExportTable*       pt = nullptr;
			std::vector<std::string> parts;
			std::string              why;
			const int                r = ParseExportPath(rel, pt, parts, why);
			if (r != 1 || pt != &t) {
				error = r < 0 ? why : fmt::format("{}: not a content file of {}", rel, t.table);
				return false;
			}
			std::vector<HistoryRow> rows;
			if (!LoadFile(dir, rel, t, parts, rows, error)) {
				return false;
			}
			mine[JoinKey(parts)] = FileKey{rel, RowsHash(t, rows)};
			++report.files;
		}
		if (ec) {
			error = fmt::format("{} could not be read: {}", root.string(), ec.message());
			return false;
		}
	}

	// 2. under the publish lock, in one transaction
	const int got = tables.Lock(error);
	if (got != 1) {
		if (got == 0) {
			error = kBeingPublished;
		}
		return false;
	}
	struct Unlock {
		ContentTables& t;
		~Unlock() { t.Unlock(); }
	} unlock{tables};
	if (!tables.Begin(error)) {
		return false;
	}
	const auto fail = [&](const std::string& why) {
		tables.Rollback();
		error = why;
		report.tables.clear();
		report.keys.clear();
		return false;
	};

	for (const auto& t : ExportTables()) {
		if (!scope.Touches(t.folder)) {
			continue;
		}
		const auto& mine   = files[t.table];
		bool        exists = false;
		if (!tables.Exists(t, exists, error)) {
			return fail(error);
		}
		if (!exists) {
			if (!mine.empty()) {
				return fail(fmt::format("{} has files but this database has no table {}", t.folder, t.table));
			}
			continue;
		}
		if (!fs::is_directory(fs::path(dir) / t.folder, ec)) {
			report.absent.push_back(t.table);
			continue;
		}
		std::vector<std::string> db_keys;
		if (!tables.Keys(t, db_keys, error)) {
			return fail(error);
		}
		std::set<std::string> in_db;
		for (const auto& key : db_keys) {
			std::string path;
			std::string why;
			if (!ExportPath(t, KeyParts(t, key), path, why)) {
				continue; // not a key a folder can hold: left as it is
			}
			if (scope.Has(path)) {
				in_db.insert(key);
			}
		}
		std::set<std::string> all(in_db);
		for (const auto& [key, _] : mine) {
			all.insert(key);
		}
		auto&                          counts = report.tables[t.table];
		const std::vector<std::string> keys(all.begin(), all.end());
		for (size_t at = 0; at < keys.size(); at += kExportBatch) {
			std::vector<std::string> batch;
			for (size_t i = at; i < std::min(keys.size(), at + kExportBatch); ++i) {
				if (in_db.count(keys[i])) {
					batch.push_back(keys[i]);
				}
			}
			std::map<std::string, std::vector<HistoryRow>> rows;
			if (!batch.empty() && !tables.Rows(t, batch, rows, error)) {
				return fail(error);
			}
			for (size_t i = at; i < std::min(keys.size(), at + kExportBatch); ++i) {
				const auto& key  = keys[i];
				const auto  file = mine.find(key);
				const auto  have = rows.find(key);
				if (file == mine.end()) {
					if (have == rows.end()) {
						continue;
					}
					if (!tables.Write(t, key, nullptr, error)) {
						return fail(error);
					}
					++counts.removed;
					report.keys.emplace_back(t.table, key);
					continue;
				}
				if (have != rows.end() && RowsHash(t, have->second) == file->second.hash) {
					++counts.same;
					continue;
				}
				std::vector<HistoryRow> next;
				if (!LoadFile(dir, file->second.path, t, KeyParts(t, key), next, error)) {
					return fail(error);
				}
				if (!tables.Write(t, key, &next, error)) {
					return fail(error);
				}
				++(have == rows.end() ? counts.added : counts.changed);
				report.keys.emplace_back(t.table, key);
			}
		}
	}

	if (!tables.Audit(report, error)) {
		return fail(fmt::format("the audit row could not be written: {}", error));
	}
	if (!tables.Commit(error)) {
		return fail(error);
	}
	return true;
}

std::string ImportAuditAfter(const ImportReport& report)
{
	using nlohmann::json;
	json tables = json::object();
	for (const auto& [name, c] : report.tables) {
		tables[name] = json{{"added", c.added}, {"changed", c.changed}, {"removed", c.removed}, {"same", c.same}};
	}
	json keys = json::array();
	for (size_t i = 0; i < report.keys.size() && i < kImportAuditKeysMax; ++i) {
		keys.push_back(json::array({report.keys[i].first, report.keys[i].second}));
	}
	const auto total = report.Total();
	json       after{
		{"folder", report.folder},
		{"paths", report.paths},
		{"files", report.files},
		{"added", total.added},
		{"changed", total.changed},
		{"removed", total.removed},
		{"same", total.same},
		{"tables", tables},
		{"keys", keys},
		{"keys_total", report.keys.size()},
	};
	return after.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::string ImportAuditMessage(const ImportReport& report)
{
	const auto total = report.Total();
	return fmt::format(
		"content:import {}{} by {}: {} added, {} changed, {} removed, {} unchanged (not applied)",
		report.folder,
		report.paths.empty() ? std::string() : fmt::format(" ({} paths)", report.paths.size()),
		report.who.empty() ? std::string("?") : report.who,
		total.added,
		total.changed,
		total.removed,
		total.same
	);
}

// ---- export from history ----

bool ExportHistory(
	HistorySource& source, const std::string& dir, uint64 set_id, uint32 version, HistoryExportResult& result,
	std::string& error)
{
	result = {};
	std::string text;
	bool        from_tables = false;
	const bool  have        = ReadTextFile((fs::path(dir) / kContentVersionFile).string(), text) &&
		ParseContentVersion(text, result.from_set, result.from_version, &from_tables);
	if (have && !from_tables && result.from_set == set_id && result.from_version == version) {
		// the version's note still: a commit that failed last time is made now
		if (!source.Versions(version > 0 ? version - 1 : 0, version, result.versions, error)) {
			return false;
		}
		result.done    = true;
		result.already = true;
		result.note    = fmt::format("already at version {}", version);
		return true;
	}
	uint32 floor = 0;
	if (!source.Floor(floor, error)) {
		return false;
	}
	if (floor == 0) {
		result.note = "no content history yet (content:export writes the folder from the tables)";
		return true;
	}
	// content:export read the tables, unapplied edits and all: only history says what the version holds
	result.full        = !have || from_tables || result.from_set != set_id || result.from_version > version;
	const uint32 above = result.full ? 0 : result.from_version;

	ExportWriter                writer(dir);
	std::set<const ExportTable*> seen;
	std::optional<HistoryEntry>  policy;
	bool                         failed = false;
	const auto                   each   = [&](const HistoryEntry& e) {
		if (WholeTableDomain(e.domain)) {
			if (!policy || e.version > policy->version || (e.version == policy->version && e.has_data && !policy->has_data)) {
				policy = e;
			}
			return true;
		}
		const auto* t = ExportTableOfDomain(e.domain);
		if (!t) {
			++result.skipped;
			return true;
		}
		seen.insert(t);
		std::string path;
		if (!ExportPath(*t, KeyParts(*t, e.key), path, error)) {
			failed = true;
			return false;
		}
		std::vector<HistoryRow> rows;
		if (e.op == kHistoryUpsert && e.has_data) {
			if (!ParseHistoryJson(e.data, rows, error)) {
				error  = fmt::format("the history of {} {} at version {}: {}", DomainName(e.domain), e.key, e.version, error);
				failed = true;
				return false;
			}
		}
		const auto body = FormatExport(rows);
		const bool ok   = body.empty() ? writer.Remove(path, error, &result.counts) : writer.Put(path, body, error, &result.counts);
		if (!ok) {
			failed = true;
		}
		return ok;
	};
	if (!source.Entries(above, version, each, error) || failed) {
		return false;
	}
	if (policy) {
		const auto& t = *ExportTableOfDomain(kDomainPolicy);
		std::vector<HistoryRow> rows;
		if (policy->has_data && !ParseHistoryJson(policy->data, rows, error)) {
			return false;
		}
		for (const auto& row : rows) {
			std::vector<std::string> parts;
			std::string              path;
			if (row.empty()) {
				continue;
			}
			if (!RowKeyParts(t, row, parts) || !ExportPath(t, parts, path, error)) {
				error = error.empty() ? "a policy history row has no section or name" : error;
				return false;
			}
			if (!writer.Put(path, FormatExport({row}), error, &result.counts)) {
				return false;
			}
		}
		if (!writer.Sweep(t.folder, error, &result.counts)) {
			return false;
		}
	}
	if (result.full) {
		for (const auto* t : seen) {
			if (!writer.Sweep(t->folder, error, &result.counts)) {
				return false;
			}
		}
	}
	const uint32 notes_from = result.full ? (version > 0 ? version - 1 : 0) : result.from_version;
	if (!source.Versions(notes_from, version, result.versions, error)) {
		return false;
	}
	if (!writer.Put(kContentVersionFile, ContentVersionText(set_id, version), error)) {
		return false;
	}
	result.done = true;
	return true;
}

std::string ExportCommitMessage(uint32 version, const std::vector<VersionNote>& versions)
{
	const auto line = [](const VersionNote& v, bool head) {
		std::string s = head ? fmt::format("content v{}", v.version) : fmt::format("v{}", v.version);
		if (!v.note.empty()) {
			s += ": " + v.note;
		}
		if (!v.who.empty()) {
			s += fmt::format(" ({})", v.who);
		}
		return s;
	};
	std::vector<VersionNote> newest(versions.rbegin(), versions.rend());
	std::string              out;
	if (!newest.empty() && newest.front().version == version) {
		out = line(newest.front(), true);
	}
	else {
		out = fmt::format("content v{}", version);
	}
	out += "\n";
	if (newest.size() > 1) {
		out += "\n";
		for (const auto& v : newest) {
			out += line(v, false) + "\n";
		}
	}
	return out;
}

std::string ExportDirOf(const std::string& configured, const std::string& quests_dir)
{
	if (!configured.empty()) {
		return configured;
	}
	if (quests_dir.empty()) {
		return "content";
	}
	auto q = fs::path(quests_dir).lexically_normal();
	if (!q.has_filename()) {
		q = q.parent_path();
	}
	const auto parent = q.parent_path();
	return (parent.empty() ? fs::path("content") : parent / "content").string();
}

std::string GitRoot(const std::string& path)
{
	std::error_code ec;
	auto            p = fs::absolute(path, ec).lexically_normal();
	for (;;) {
		if (fs::exists(p / ".git", ec)) {
			auto s = p.generic_string();
			while (s.size() > 1 && s.back() == '/') {
				s.pop_back();
			}
			return s;
		}
		const auto parent = p.parent_path();
		if (parent == p || parent.empty()) {
			return {};
		}
		p = parent;
	}
}

bool InQuestsRepository(const std::string& export_dir, const std::string& quests_dir)
{
	if (quests_dir.empty()) {
		return false;
	}
	std::error_code ec;
	auto            e = fs::absolute(export_dir, ec).lexically_normal().generic_string();
	auto            q = fs::absolute(quests_dir, ec).lexically_normal().generic_string();
	while (e.size() > 1 && e.back() == '/') {
		e.pop_back();
	}
	while (q.size() > 1 && q.back() == '/') {
		q.pop_back();
	}
	if (e == q || StartsWith(e, q + "/")) {
		return true;
	}
	const auto qroot = GitRoot(quests_dir);
	return !qroot.empty() && GitRoot(export_dir) == qroot;
}

// ---- SQL ----

bool SqlContentTables::Exists(const ExportTable& t, bool& exists, std::string& error)
{
	auto r = m_db.QueryDatabase(fmt::format("SHOW TABLES LIKE '{}'", m_db.Escape(t.table)), false);
	if (!r.Success()) {
		error = fmt::format("{} could not be looked up: {}", t.table, r.ErrorMessage());
		return false;
	}
	exists = r.RowCount() > 0;
	return true;
}

bool SqlContentTables::Keys(const ExportTable& t, std::vector<std::string>& keys, std::string& error)
{
	std::vector<std::string> columns;
	for (const auto& k : t.keys) {
		columns.push_back(fmt::format("`{}`", k));
	}
	const auto list = Strings::Implode(", ", columns);
	auto       r    = m_db.QueryDatabase(
		fmt::format(
			"SELECT {} FROM `{}`{} GROUP BY {} ORDER BY {}",
			list,
			t.table,
			t.filter.empty() ? std::string() : " WHERE " + t.filter,
			list,
			list
		),
		false
	);
	if (!r.Success()) {
		error = fmt::format("{} could not be read: {}", t.table, r.ErrorMessage());
		return false;
	}
	keys.clear();
	keys.reserve(r.RowCount());
	const int n = static_cast<int>(t.keys.size());
	for (auto row = r.begin(); row != r.end(); ++row) {
		std::vector<std::string> parts;
		bool                     null = false;
		for (int i = 0; i < n; ++i) {
			null = null || !row[i];
			parts.emplace_back(row[i] ? row[i] : "");
		}
		if (!null) {
			keys.push_back(JoinKey(parts));
		}
	}
	return true;
}

bool SqlContentTables::Rows(
	const ExportTable& t, const std::vector<std::string>& keys, std::map<std::string, std::vector<HistoryRow>>& out,
	std::string& error)
{
	std::map<std::string, SourceRow> rows;
	if (!ReadHistoryRows(m_db, t.History(), keys, rows, error)) {
		return false;
	}
	for (auto& [key, row] : rows) {
		std::vector<HistoryRow> parsed;
		if (!ParseHistoryJson(row.data, parsed, error)) {
			return false;
		}
		out[key] = std::move(parsed);
	}
	return true;
}

bool SqlContentTables::Write(const ExportTable& t, const std::string& key, const std::vector<HistoryRow>* rows, std::string& error)
{
	if (!rows) {
		return RestoreHistoryRow(m_db, t.History(), key, nullptr, error);
	}
	const auto json = HistoryJson(*rows, t.multi);
	return RestoreHistoryRow(m_db, t.History(), key, &json, error);
}

bool SqlContentTables::Meta(uint64& set_id, uint32& version, std::string& error)
{
	set_id  = 0;
	version = 0;
	auto t  = m_db.QueryDatabase(std::string("SHOW TABLES LIKE 'hs_content_meta'"), false);
	if (!t.Success()) {
		error = fmt::format("hs_content_meta could not be looked up: {}", t.ErrorMessage());
		return false;
	}
	if (t.RowCount() == 0) {
		return true;
	}
	auto r = m_db.QueryDatabase(std::string("SELECT set_id, version FROM hs_content_meta WHERE id = 1"), false);
	if (!r.Success()) {
		error = fmt::format("hs_content_meta could not be read: {}", r.ErrorMessage());
		return false;
	}
	if (r.RowCount() > 0) {
		auto row = r.begin();
		set_id   = Strings::ToUnsignedBigInt(row[0] ? row[0] : "0");
		version  = static_cast<uint32>(Strings::ToUnsignedBigInt(row[1] ? row[1] : "0"));
	}
	return true;
}

bool SqlContentTables::BeginRead(std::string& error)
{
	auto r = m_db.QueryDatabase(std::string("START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY"), false);
	if (!r.Success()) {
		error = fmt::format("the export's snapshot could not start: {}", r.ErrorMessage());
		return false;
	}
	return true;
}

void SqlContentTables::EndRead()
{
	m_db.QueryDatabase(std::string("COMMIT"), false);
}

int SqlContentTables::Lock(std::string& error)
{
	auto r = m_db.QueryDatabase(fmt::format("SELECT GET_LOCK('{}', 10)", kPublishLock), false);
	if (!r.Success() || r.RowCount() == 0) {
		error = fmt::format("the publish lock could not be asked for: {}", r.ErrorMessage());
		return -1;
	}
	auto row = r.begin();
	if (!row[0]) {
		error = "the publish lock could not be taken";
		return -1;
	}
	m_locked = std::string(row[0]) == "1";
	return m_locked ? 1 : 0;
}

void SqlContentTables::Unlock()
{
	if (m_locked) {
		m_db.QueryDatabase(fmt::format("SELECT RELEASE_LOCK('{}')", kPublishLock), false);
		m_locked = false;
	}
}

bool SqlContentTables::Begin(std::string& error)
{
	if (!m_db.TransactionBeginStrict().Success()) {
		error = "the import's transaction could not start";
		return false;
	}
	// GET_LOCK belongs to the session that took it: a reconnect since would have lost it
	auto held = m_db.QueryDatabase(fmt::format("SELECT IS_USED_LOCK('{}') = CONNECTION_ID()", kPublishLock), false);
	if (!held.Success() || held.RowCount() == 0 || !held.begin()[0] || std::string(held.begin()[0]) != "1") {
		m_db.TransactionRollbackStrict();
		error = fmt::format("the connection was lost after taking lock {}: try again", kPublishLock);
		return false;
	}
	return true;
}

bool SqlContentTables::Commit(std::string& error)
{
	auto r = m_db.TransactionCommitStrict();
	if (!r.Success()) {
		error = fmt::format("the import could not be committed: {}", r.ErrorMessage());
		return false;
	}
	return true;
}

void SqlContentTables::Rollback()
{
	m_db.TransactionRollbackStrict();
}

bool SqlContentTables::Audit(const ImportReport& report, std::string& error)
{
	hs::audit::Entry e;
	e.source      = "cli-local";
	e.admin_name  = report.who;
	e.action      = "content.import";
	e.result      = "ok";
	e.target_type = "content";
	e.target_key  = report.folder;
	e.after       = ImportAuditAfter(report);
	e.message     = ImportAuditMessage(report);
	return hs::audit::Write(m_db, e, &error);
}

bool SqlHistorySource::Floor(uint32& floor, std::string& error)
{
	floor  = 0;
	auto r = m_db.QueryDatabase(std::string("SELECT history_from FROM hs_content_meta WHERE id = 1"), false);
	if (!r.Success()) {
		error = fmt::format("hs_content_meta.history_from could not be read: {}", r.ErrorMessage());
		return false;
	}
	if (r.RowCount() > 0 && r.begin()[0]) {
		floor = static_cast<uint32>(Strings::ToUnsignedBigInt(r.begin()[0]));
	}
	return true;
}

bool SqlHistorySource::Entries(
	uint32 above, uint32 upto, const std::function<bool(const HistoryEntry&)>& each, std::string& error)
{
	constexpr uint32 kPage = 1000;
	int              last_domain = -1;
	std::string      last_key;
	for (;;) {
		const auto after = last_domain < 0
			? std::string()
			: fmt::format(
				" AND (domain > {} OR (domain = {} AND row_key > '{}'))", last_domain, last_domain, m_db.Escape(last_key)
			);
		auto r = m_db.QueryDatabase(
			fmt::format(
				"SELECT h.domain, h.row_key, h.version, h.op, HEX(h.row_data), h.row_data IS NULL FROM hs_content_history h "
				"JOIN (SELECT domain, row_key, MAX(version) AS v FROM hs_content_history WHERE version > {} AND "
				"version <= {} AND domain <> {}{} GROUP BY domain, row_key ORDER BY domain, row_key LIMIT {}) m "
				"ON h.domain = m.domain AND h.row_key = m.row_key AND h.version = m.v ORDER BY h.domain, h.row_key",
				above,
				upto,
				kDomainQuests,
				after,
				kPage
			),
			false
		);
		if (!r.Success()) {
			error = fmt::format("hs_content_history could not be read: {}", r.ErrorMessage());
			return false;
		}
		size_t n = 0;
		for (auto row = r.begin(); row != r.end(); ++row, ++n) {
			HistoryEntry e;
			e.domain   = static_cast<uint8>(Strings::ToUnsignedInt(row[0] ? row[0] : "0"));
			e.key      = row[1] ? row[1] : "";
			e.version  = Strings::ToUnsignedInt(row[2] ? row[2] : "0");
			e.op       = static_cast<uint8>(Strings::ToUnsignedInt(row[3] ? row[3] : "0"));
			e.has_data = !(row[5] && Strings::ToInt(row[5]) != 0);
			if (e.has_data) {
				std::string packed;
				if (!HistoryUnhex(row[4] ? row[4] : "", packed) || !UnpackHistory(packed, e.data, error)) {
					error = fmt::format("the history of {} {} at version {} is damaged: {}", e.domain, e.key, e.version, error);
					return false;
				}
			}
			last_domain = e.domain;
			last_key    = e.key;
			if (!each(e)) {
				return false;
			}
		}
		if (n < kPage) {
			return true;
		}
	}
}

bool SqlHistorySource::Versions(uint32 above, uint32 upto, std::vector<VersionNote>& out, std::string& error)
{
	out.clear();
	auto r = m_db.QueryDatabase(
		fmt::format(
			"SELECT version, applied_by, note, kind FROM hs_content_versions WHERE version > {} AND version <= {} "
			"ORDER BY version",
			above,
			upto
		),
		false
	);
	if (!r.Success()) {
		error = fmt::format("hs_content_versions could not be read: {}", r.ErrorMessage());
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		VersionNote v;
		v.version = Strings::ToUnsignedInt(row[0] ? row[0] : "0");
		v.who     = row[1] ? row[1] : "";
		v.note    = row[2] ? row[2] : "";
		v.kind    = static_cast<uint8>(Strings::ToUnsignedInt(row[3] ? row[3] : "0"));
		out.push_back(std::move(v));
	}
	return true;
}

} // namespace hs::content
