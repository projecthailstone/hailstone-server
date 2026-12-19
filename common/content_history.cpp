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
#include "common/content_history.h"

#include "common/content_domains.h"
#include "common/content_validate.h"
#include "common/database.h"
#include "common/json/json.hpp"
#include "common/repositories/base_data_repository.h"
#include "common/repositories/spells_new_repository.h"
#include "common/strings.h"

#include "fmt/format.h"
#include "zlib.h"

#include <algorithm>
#include <cctype>

namespace hs::content {

namespace {

using ojson = nlohmann::ordered_json;

std::string Bare(std::string_view column)
{
	if (column.size() >= 2 && column.front() == '`' && column.back() == '`') {
		column = column.substr(1, column.size() - 2);
	}
	return std::string(column);
}

bool ValidUtf8(std::string_view s)
{
	size_t i = 0;
	while (i < s.size()) {
		const auto c = static_cast<unsigned char>(s[i]);
		size_t     n = 0;
		if (c < 0x80) {
			n = 0;
		}
		else if ((c & 0xE0) == 0xC0 && c >= 0xC2) {
			n = 1;
		}
		else if ((c & 0xF0) == 0xE0) {
			n = 2;
		}
		else if ((c & 0xF8) == 0xF0 && c <= 0xF4) {
			n = 3;
		}
		else {
			return false;
		}
		if (n > 0 && i + n >= s.size()) {
			return false;
		}
		for (size_t k = 1; k <= n; ++k) {
			if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) {
				return false;
			}
		}
		i += n + 1;
	}
	return true;
}

std::string ToHex(std::string_view s)
{
	static const char* digits = "0123456789abcdef";
	std::string        out;
	out.reserve(s.size() * 2);
	for (const auto ch : s) {
		const auto c = static_cast<unsigned char>(ch);
		out.push_back(digits[c >> 4]);
		out.push_back(digits[c & 15]);
	}
	return out;
}

bool FromHex(std::string_view s, std::string& out)
{
	if (s.size() % 2) {
		return false;
	}
	const auto nibble = [](char c) -> int {
		if (c >= '0' && c <= '9') {
			return c - '0';
		}
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		if (c >= 'a' && c <= 'f') {
			return c - 'a' + 10;
		}
		return -1;
	};
	out.clear();
	out.reserve(s.size() / 2);
	for (size_t i = 0; i < s.size(); i += 2) {
		const int a = nibble(s[i]);
		const int b = nibble(s[i + 1]);
		if (a < 0 || b < 0) {
			return false;
		}
		out.push_back(static_cast<char>((a << 4) | b));
	}
	return true;
}

ojson RowObject(const HistoryRow& row)
{
	ojson o = ojson::object();
	for (const auto& [column, value] : row) {
		if (!value) {
			o[column] = nullptr;
		}
		else if (ValidUtf8(*value)) {
			o[column] = *value;
		}
		else {
			o[column] = ojson{{"hex", ToHex(*value)}};
		}
	}
	return o;
}

bool ObjectRow(const ojson& o, HistoryRow& row, std::string& error)
{
	if (!o.is_object()) {
		error = "a history row is not a JSON object";
		return false;
	}
	row.clear();
	for (auto it = o.begin(); it != o.end(); ++it) {
		const auto& v = it.value();
		if (v.is_null()) {
			row.emplace_back(it.key(), std::nullopt);
		}
		else if (v.is_string()) {
			row.emplace_back(it.key(), v.get<std::string>());
		}
		else if (v.is_object() && v.contains("hex") && v["hex"].is_string()) {
			std::string raw;
			if (!FromHex(v["hex"].get<std::string>(), raw)) {
				error = fmt::format("history column {}: bad hex", it.key());
				return false;
			}
			row.emplace_back(it.key(), std::move(raw));
		}
		else if (v.is_number() || v.is_boolean()) {
			row.emplace_back(it.key(), v.dump());
		}
		else {
			error = fmt::format("history column {}: not a text or null", it.key());
			return false;
		}
	}
	return true;
}

const char* Text(const HistoryRow& row, std::string_view column)
{
	const auto* v = FindHistoryValue(row, column);
	return v && *v ? (*v)->c_str() : nullptr;
}

// The row's values in the order of `columns` (a column the row lacks is NULL).
std::vector<const char*> Fields(const HistoryRow& row, const std::vector<std::string>& columns)
{
	std::vector<const char*> fields;
	fields.reserve(columns.size());
	for (const auto& c : columns) {
		fields.push_back(Text(row, c));
	}
	return fields;
}

std::vector<std::string> SplitKey(const std::string& key, size_t parts)
{
	if (parts <= 1) {
		return {key};
	}
	auto out = Strings::Split(key, ':');
	return out;
}

const std::vector<HistoryTable>& Tables()
{
	static const std::vector<HistoryTable> tables = {
		{kDomainStrings, "db_str", {"type", "id"}, "", "", false},
		{kDomainSpells, "spells_new", {"id"}, "", "", false},
		{kDomainBaseData, "base_data", {"level", "class"}, "", "", false},
		{kDomainSkillCaps, "skill_caps", {"class_id", "skill_id"}, "", "`level`", true},
		{kDomainZones, "zone", {"zoneidnumber"}, "`version` = 0", "`id`", true, "id", {"short_name", "long_name", "expansion"}},
		{kDomainItems, "items", {"id"}, "", "", false},
		{kDomainSpellServer, "damageshieldtypes", {"spellid"}, "", "", false},
		{kDomainAaAbility, "aa_ability", {"id"}, "", "", false},
		{kDomainAaRank, "aa_ranks", {"id"}, "", "", false},
		{kDomainAaRankEffect, "aa_rank_effects", {"rank_id"}, "", "`slot`", true},
		{kDomainAaRankPrereq, "aa_rank_prereqs", {"rank_id"}, "", "`aa_id`", true},
	};
	return tables;
}

int64 Int(const char* text)
{
	return text ? Strings::ToBigInt(text) : 0;
}

} // namespace

// ---- row data ----

std::string HistoryHex(std::string_view bytes)
{
	return ToHex(bytes);
}

bool HistoryUnhex(std::string_view hex, std::string& bytes)
{
	return FromHex(hex, bytes);
}

std::string PackHistory(std::string_view json)
{
	if (json.empty()) {
		return {};
	}
	uLongf      bound = compressBound(static_cast<uLong>(json.size()));
	std::string out(4 + bound, '\0');
	const auto  n = static_cast<uint32>(json.size());
	out[0]        = static_cast<char>(n & 0xff);
	out[1]        = static_cast<char>((n >> 8) & 0xff);
	out[2]        = static_cast<char>((n >> 16) & 0xff);
	out[3]        = static_cast<char>((n >> 24) & 0x3f);
	if (compress2(
			reinterpret_cast<Bytef*>(out.data() + 4), &bound, reinterpret_cast<const Bytef*>(json.data()),
			static_cast<uLong>(json.size()), Z_DEFAULT_COMPRESSION) != Z_OK) {
		return {};
	}
	out.resize(4 + bound);
	return out;
}

bool UnpackHistory(std::string_view blob, std::string& json, std::string& error)
{
	json.clear();
	if (blob.empty()) {
		return true;
	}
	if (blob.size() < 5) {
		error = "a history row is too short to hold compressed data";
		return false;
	}
	const auto b = [&](size_t i) { return static_cast<uint32>(static_cast<unsigned char>(blob[i])); };
	const uint32 n = (b(0) | (b(1) << 8) | (b(2) << 16) | (b(3) << 24)) & 0x3fffffff;
	if (n > 64u * 1024 * 1024) {
		error = "a history row claims more than 64 MiB";
		return false;
	}
	json.resize(n);
	uLongf got = n;
	if (uncompress(
			reinterpret_cast<Bytef*>(json.data()), &got, reinterpret_cast<const Bytef*>(blob.data() + 4),
			static_cast<uLong>(blob.size() - 4)) != Z_OK ||
		got != n) {
		json.clear();
		error = "a history row could not be uncompressed";
		return false;
	}
	return true;
}

std::string HistoryJson(const std::vector<HistoryRow>& rows, bool multi)
{
	if (!multi) {
		return rows.empty() ? std::string("{}") : RowObject(rows.front()).dump();
	}
	ojson a = ojson::array();
	for (const auto& r : rows) {
		a.push_back(RowObject(r));
	}
	return a.dump();
}

bool ParseHistoryJson(std::string_view json, std::vector<HistoryRow>& rows, std::string& error)
{
	rows.clear();
	const auto j = ojson::parse(json.begin(), json.end(), nullptr, false);
	if (j.is_discarded()) {
		error = "a history row is not JSON";
		return false;
	}
	if (j.is_object()) {
		rows.emplace_back();
		return ObjectRow(j, rows.back(), error);
	}
	if (!j.is_array()) {
		error = "a history row is neither an object nor an array";
		return false;
	}
	for (const auto& o : j) {
		rows.emplace_back();
		if (!ObjectRow(o, rows.back(), error)) {
			return false;
		}
	}
	return true;
}

const HistoryValue* FindHistoryValue(const HistoryRow& row, std::string_view column)
{
	const auto bare = Bare(column);
	for (const auto& [name, value] : row) {
		if (name == bare || Bare(name) == bare) {
			return &value;
		}
	}
	return nullptr;
}

// ---- tables ----

const HistoryTable* FindHistoryTable(uint8 domain)
{
	for (const auto& t : Tables()) {
		if (t.domain == domain) {
			return &t;
		}
	}
	return nullptr;
}

bool HistoryKeysWhere(
	const HistoryTable& t, const std::vector<std::string>& keys,
	const std::function<std::string(const std::string&)>& escape, std::string& where, std::string& error)
{
	std::vector<std::string> tuples;
	tuples.reserve(keys.size());
	for (const auto& key : keys) {
		const auto parts = SplitKey(key, t.keys.size());
		if (parts.size() != t.keys.size()) {
			error = fmt::format("{} key '{}' does not have {} parts", t.table, key, t.keys.size());
			return false;
		}
		std::vector<std::string> quoted;
		for (const auto& p : parts) {
			quoted.push_back(fmt::format("'{}'", escape(p)));
		}
		tuples.push_back(t.keys.size() == 1 ? quoted.front() : fmt::format("({})", Strings::Implode(",", quoted)));
	}
	std::vector<std::string> columns;
	for (const auto& c : t.keys) {
		columns.push_back(fmt::format("`{}`", c));
	}
	where = fmt::format(
		"{} IN ({})",
		columns.size() == 1 ? columns.front() : fmt::format("({})", Strings::Implode(",", columns)),
		tuples.empty() ? std::string("NULL") : Strings::Implode(",", tuples)
	);
	if (!t.filter.empty()) {
		where += " AND " + t.filter;
	}
	return true;
}

bool HistoryRestoreSql(
	const HistoryTable& t, const std::string& key, const std::string* json,
	const std::function<std::string(const std::string&)>& escape, std::vector<std::string>& out, std::string& error,
	const std::vector<std::string>* current)
{
	std::string where;
	if (!HistoryKeysWhere(t, {key}, escape, where, error)) {
		return false;
	}
	const bool merge = !t.fed.empty() && json;
	if (!t.fed.empty() && json && !current) {
		error = fmt::format("{} key {}: a restore of its content columns needs the rows it has now", t.table, key);
		return false;
	}
	if (!merge) {
		out.push_back(fmt::format("DELETE FROM `{}` WHERE {}", t.table, where));
		if (!json) {
			return true;
		}
	}
	std::vector<HistoryRow> rows;
	if (!ParseHistoryJson(*json, rows, error)) {
		return false;
	}
	std::set<std::string> kept;
	if (merge) {
		std::set<std::string> now(current->begin(), current->end());
		for (const auto& row : rows) {
			const auto* id = FindHistoryValue(row, t.row_id);
			if (!id || !*id) {
				error = fmt::format("a {} history row has no {}", t.table, t.row_id);
				return false;
			}
			kept.insert(**id);
		}
		for (const auto& id : now) {
			if (!kept.count(id)) {
				out.push_back(
					fmt::format("DELETE FROM `{}` WHERE {} AND `{}` = '{}'", t.table, where, t.row_id, escape(id))
				);
			}
		}
		kept = std::move(now); // from here: the rows still there (updated, not inserted)
	}
	for (const auto& row : rows) {
		if (row.empty()) {
			continue;
		}
		if (merge) {
			const auto& id = **FindHistoryValue(row, t.row_id);
			if (kept.count(id)) {
				std::vector<std::string> sets;
				for (const auto& c : t.fed) {
					const auto* v = FindHistoryValue(row, c);
					if (!v) {
						error = fmt::format("a {} history row has no {}", t.table, c);
						return false;
					}
					sets.push_back(fmt::format("`{}` = {}", c, *v ? fmt::format("'{}'", escape(**v)) : std::string("NULL")));
				}
				out.push_back(
					fmt::format(
						"UPDATE `{}` SET {} WHERE {} AND `{}` = '{}'",
						t.table,
						Strings::Implode(", ", sets),
						where,
						t.row_id,
						escape(id)
					)
				);
				continue;
			}
		}
		std::vector<std::string> columns;
		std::vector<std::string> values;
		for (const auto& [column, value] : row) {
			columns.push_back(fmt::format("`{}`", Bare(column)));
			values.push_back(value ? fmt::format("'{}'", escape(*value)) : std::string("NULL"));
		}
		out.push_back(
			fmt::format(
				"INSERT INTO `{}` ({}) VALUES ({})", t.table, Strings::Implode(",", columns), Strings::Implode(",", values)
			)
		);
	}
	return true;
}

bool ReadHistoryRows(
	Database& db, const HistoryTable& t, const std::vector<std::string>& keys, std::map<std::string, SourceRow>& out,
	std::string& error, const std::string& hash_expr)
{
	const auto escape = [&](const std::string& s) { return db.Escape(s); };
	for (size_t at = 0; at < keys.size(); at += kHistoryBatch) {
		const std::vector<std::string> batch(keys.begin() + at, keys.begin() + std::min(keys.size(), at + kHistoryBatch));
		std::string                    where;
		if (!HistoryKeysWhere(t, batch, escape, where, error)) {
			return false;
		}
		const auto sql = fmt::format(
			"SELECT {} AS `hs_history_hash`, `{}`.* FROM `{}` WHERE {}{}",
			hash_expr.empty() ? std::string("0") : hash_expr,
			t.table,
			t.table,
			where,
			t.order.empty() ? std::string() : " ORDER BY " + t.order
		);
		auto r = db.QueryDatabase(sql, false);
		if (!r.Success()) {
			error = fmt::format("{} could not be read for history: {}", t.table, r.ErrorMessage());
			return false;
		}
		const int                    columns = static_cast<int>(r.ColumnCount());
		std::vector<std::string>     names;
		for (int i = 0; i < columns; ++i) {
			names.push_back(r.FieldName(i));
		}
		std::map<std::string, std::pair<std::vector<HistoryRow>, std::optional<uint64>>> rows;
		for (auto row = r.begin(); row != r.end(); ++row) {
			HistoryRow h;
			for (int i = 1; i < columns; ++i) {
				h.emplace_back(names[i], row[i] ? HistoryValue(std::string(row[i])) : HistoryValue());
			}
			std::vector<std::string> parts;
			for (const auto& k : t.keys) {
				const char* v = Text(h, k);
				parts.emplace_back(v ? v : "");
			}
			auto& slot = rows[Strings::Implode(":", parts)];
			if (!hash_expr.empty() && !slot.second) {
				slot.second = SqlHash(row[0]);
			}
			slot.first.push_back(std::move(h));
		}
		for (auto& [key, v] : rows) {
			SourceRow s;
			s.data = HistoryJson(v.first, t.multi);
			s.hash = v.second;
			out[key] = std::move(s);
		}
	}
	return true;
}

bool RestoreHistoryRow(Database& db, const HistoryTable& t, const std::string& key, const std::string* json, std::string& error)
{
	const auto escape = [&](const std::string& s) { return db.Escape(s); };
	std::vector<std::string> current;
	if (!t.fed.empty() && json) {
		std::string where;
		if (!HistoryKeysWhere(t, {key}, escape, where, error)) {
			return false;
		}
		auto r = db.QueryDatabase(fmt::format("SELECT `{}` FROM `{}` WHERE {}", t.row_id, t.table, where), false);
		if (!r.Success()) {
			error = fmt::format("{} key {} could not be read: {}", t.table, key, r.ErrorMessage());
			return false;
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			current.emplace_back(row[0] ? row[0] : "");
		}
	}
	std::vector<std::string> statements;
	if (!HistoryRestoreSql(t, key, json, escape, statements, error, t.fed.empty() ? nullptr : &current)) {
		return false;
	}
	for (const auto& sql : statements) {
		auto r = db.QueryDatabase(sql, false);
		if (!r.Success()) {
			error = fmt::format("{} key {} could not be written back: {}", t.table, key, r.ErrorMessage());
			return false;
		}
	}
	return true;
}

bool ReadQueryJson(Database& db, const std::string& sql, std::string& json, std::string& error)
{
	auto r = db.QueryDatabase(sql, false);
	if (!r.Success()) {
		error = fmt::format("the rows could not be read for history: {}", r.ErrorMessage());
		return false;
	}
	const int                columns = static_cast<int>(r.ColumnCount());
	std::vector<std::string> names;
	for (int i = 0; i < columns; ++i) {
		names.push_back(r.FieldName(i));
	}
	std::vector<HistoryRow> rows;
	for (auto row = r.begin(); row != r.end(); ++row) {
		HistoryRow h;
		for (int i = 0; i < columns; ++i) {
			h.emplace_back(names[i], row[i] ? HistoryValue(std::string(row[i])) : HistoryValue());
		}
		rows.push_back(std::move(h));
	}
	json = HistoryJson(rows, true);
	return true;
}

bool WriteTableJson(
	Database& db, const std::string& table, const std::string& where, const std::string* json, std::string& error)
{
	std::vector<std::string> statements;
	statements.push_back(
		fmt::format("DELETE FROM `{}`{}", table, where.empty() ? std::string() : " WHERE " + where)
	);
	if (json) {
		std::vector<HistoryRow> rows;
		if (!ParseHistoryJson(*json, rows, error)) {
			return false;
		}
		for (const auto& row : rows) {
			if (row.empty()) {
				continue;
			}
			std::vector<std::string> columns;
			std::vector<std::string> values;
			for (const auto& [column, value] : row) {
				columns.push_back(fmt::format("`{}`", Bare(column)));
				values.push_back(value ? fmt::format("'{}'", db.Escape(*value)) : std::string("NULL"));
			}
			statements.push_back(
				fmt::format(
					"INSERT INTO `{}` ({}) VALUES ({})", table, Strings::Implode(",", columns), Strings::Implode(",", values)
				)
			);
		}
	}
	for (const auto& sql : statements) {
		auto r = db.QueryDatabase(sql, false);
		if (!r.Success()) {
			error = fmt::format("{} could not be written back: {}", table, r.ErrorMessage());
			return false;
		}
	}
	return true;
}

// ---- what a row was ----

bool HistoryPayload(uint8 domain, const std::string& json, std::string& payload, bool& hashed, std::string& error)
{
	payload.clear();
	hashed = false;
	if (domain > kDomainZones) {
		if (HashedDomain(domain)) {
			hashed = true;
			return true;
		}
		const auto* h = FindDomainHandler(domain);
		if (!h) {
			error = fmt::format("domain {} ({}) has no handler to read its history", domain, DomainName(domain));
			return false;
		}
		if (!h->payload) {
			hashed = true;
			return true;
		}
		return h->payload(json, payload, error);
	}

	std::vector<HistoryRow> rows;
	if (!ParseHistoryJson(json, rows, error)) {
		return false;
	}
	if (rows.empty()) {
		error = fmt::format("a {} history row holds no row", DomainName(domain));
		return false;
	}
	const auto& row = rows.front();
	switch (domain) {
	case kDomainStrings: {
		const char* v = Text(row, "value");
		payload       = v ? v : "";
		return true;
	}
	case kDomainSpells:
		payload = FileLine(Fields(row, SpellsNewRepository::Columns()));
		return true;
	case kDomainBaseData:
		payload = FileLine(Fields(row, BaseDataRepository::Columns()));
		return true;
	case kDomainSkillCaps: {
		std::vector<SkillCap> caps;
		for (const auto& r : rows) {
			SkillCap c;
			c.class_id = Int(Text(r, "class_id"));
			c.skill_id = Int(Text(r, "skill_id"));
			c.level    = Int(Text(r, "level"));
			c.cap      = Int(Text(r, "cap"));
			caps.push_back(c);
		}
		Rows built;
		if (!SkillCapRows(caps, built, error)) {
			return false;
		}
		if (built.size() != 1) {
			error = "a skill cap history row does not make one skill cap";
			return false;
		}
		payload = std::move(built.front().payload);
		return true;
	}
	case kDomainZones: {
		const char* s = Text(row, "short_name");
		const char* l = Text(row, "long_name");
		const char* e = Text(row, "expansion");
		payload       = ZoneRow(Int(Text(row, "zoneidnumber")), s ? s : "", l ? l : "", e ? Int(e) : 0).payload;
		return true;
	}
	default: break;
	}
	error = fmt::format("domain {} has no history form", domain);
	return false;
}

bool HistoryHash(uint8 domain, const std::string& json, uint64& hash, std::string& error)
{
	if (domain >= kDomainItems && domain <= kDomainAaRankPrereq) {
		error = fmt::format("{} rows are hashed in SQL", DomainName(domain));
		return false;
	}
	std::string payload;
	bool        hashed = false;
	if (!HistoryPayload(domain, json, payload, hashed, error)) {
		return false;
	}
	hash = Hash(hashed ? std::string_view(json) : std::string_view(payload));
	return true;
}

bool HistoryItem(const std::string& json, ItemsRepository::Items& out, std::string& error)
{
	std::vector<HistoryRow> rows;
	if (!ParseHistoryJson(json, rows, error)) {
		return false;
	}
	if (rows.size() != 1) {
		error = "an item history row does not hold one row";
		return false;
	}
	out = ItemsRepository::NewEntity();
	for (const auto& [column, value] : rows.front()) {
		const auto* c = FindItemColumn(Bare(column));
		if (!c || !c->set) {
			continue; // a column the build does not know (added since): BuildItem would not read it either
		}
		c->set(out, value ? *value : std::string());
	}
	return true;
}

bool HistoryShield(const std::string& json, uint8& type, std::string& error)
{
	std::vector<HistoryRow> rows;
	if (!ParseHistoryJson(json, rows, error)) {
		return false;
	}
	if (rows.size() != 1) {
		error = "a damage shield history row does not hold one row";
		return false;
	}
	type = static_cast<uint8>(Int(Text(rows.front(), "type")));
	return true;
}

// ---- reading ----

std::optional<HistoryEntry> NewestAtOrBelow(const std::vector<HistoryEntry>& entries, uint32 version, bool live_only)
{
	const HistoryEntry* best = nullptr;
	for (const auto& e : entries) {
		if (e.version > version || (live_only && e.op != kHistoryUpsert)) {
			continue;
		}
		if (!best || e.version > best->version) {
			best = &e;
		}
	}
	if (!best) {
		return std::nullopt;
	}
	return *best;
}

// ---- undo and rollback ----

std::vector<RowKey> KeysChangedAfter(const State& journal, uint32 target)
{
	std::vector<RowKey> keys;
	for (const auto& [key, row] : journal.rows) {
		if (row.version > target) {
			keys.push_back(key);
		}
	}
	return keys;
}

std::vector<RowKey> UnappliedKeys(const State& journal, const Rows& source)
{
	std::vector<RowKey> out;
	std::set<RowKey>    seen;
	for (const auto& row : source) {
		const RowKey key{row.domain, row.key};
		seen.insert(key);
		const auto it = journal.rows.find(key);
		if (it == journal.rows.end() || it->second.deleted || it->second.hash != RowHash(row)) {
			out.push_back(key);
		}
	}
	for (const auto& [key, row] : journal.rows) {
		if (!row.deleted && !seen.count(key)) {
			out.push_back(key);
		}
	}
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return out;
}

bool PlanRollback(
	const State& journal, uint32 target, uint32 floor, const std::map<RowKey, HistoryEntry>& at,
	const std::function<bool(uint8)>& restorable, RollbackPlan& plan, std::string& error)
{
	plan = RollbackPlan{};
	if (journal.set_id == 0 || journal.version == 0) {
		error = "nothing has been applied";
		return false;
	}
	if (target == 0 || target >= journal.version) {
		error = fmt::format("version {} is not an older version (the content is at version {})", target, journal.version);
		return false;
	}
	if (floor == 0) {
		error = "there is no content history yet (it starts with the next version an apply writes)";
		return false;
	}
	if (target < floor) {
		error = fmt::format(
			"history reaches back to version {} (Content:HistoryDays, or the first version written with history)", floor
		);
		return false;
	}
	plan.target = target;
	std::set<uint8> refused;
	for (const auto& key : KeysChangedAfter(journal, target)) {
		if (restorable && !restorable(key.first)) {
			refused.insert(key.first);
			continue;
		}
		RestoreStep step;
		step.key = key;
		if (const auto it = at.find(key); it != at.end()) {
			step.from     = it->second.version;
			step.has_data = it->second.has_data && (it->second.op == kHistoryUpsert || !it->second.data.empty());
			if (step.has_data) {
				step.data = it->second.data;
			}
		}
		plan.steps.push_back(std::move(step));
	}
	if (!refused.empty()) {
		std::vector<std::string> names;
		for (const auto d : refused) {
			names.push_back(fmt::format("{} ({})", d, DomainName(d)));
		}
		error = fmt::format("no way back for domain {}: rows of it changed after version {}", Strings::Join(names, ", "), target);
		plan  = RollbackPlan{};
		return false;
	}
	return true;
}

// ---- retention ----

uint32 RetentionCut(const std::vector<std::pair<uint32, int64>>& versions, int64 now, uint32 days)
{
	if (days == 0) {
		return 0;
	}
	const int64 limit = now - static_cast<int64>(days) * 86400;
	uint32      cut   = 0;
	for (const auto& [version, at] : versions) {
		if (at < limit && version > cut) {
			cut = version;
		}
	}
	return cut;
}

std::vector<HistoryMark> RetentionDeletes(const std::vector<HistoryMark>& marks, uint32 cut)
{
	std::map<RowKey, std::vector<const HistoryMark*>> by_key;
	for (const auto& m : marks) {
		if (m.version <= cut) {
			by_key[m.key].push_back(&m);
		}
	}
	std::vector<HistoryMark> out;
	for (auto& [key, list] : by_key) {
		std::sort(list.begin(), list.end(), [](const HistoryMark* a, const HistoryMark* b) { return a->version > b->version; });
		uint32 keep_live = 0; // the record a retired key keeps
		if (list.front()->op == kHistoryDelete) {
			for (const auto* m : list) {
				if (m->op == kHistoryUpsert) {
					keep_live = m->version;
					break;
				}
			}
		}
		for (size_t i = 1; i < list.size(); ++i) {
			if (list[i]->version == keep_live && list[i]->op == kHistoryUpsert) {
				continue;
			}
			out.push_back(*list[i]);
		}
	}
	return out;
}

// ---- selective apply ----

bool Selection::Has(const RowKey& key) const
{
	if (whole.count(key.first)) {
		return true;
	}
	const auto it = keys.find(key.first);
	return it != keys.end() && it->second.count(key.second);
}

size_t Selection::Count() const
{
	size_t n = whole.size();
	for (const auto& [d, k] : keys) {
		n += k.size();
	}
	return n;
}

std::string Selection::Text() const
{
	std::map<uint8, std::string> parts;
	for (const auto d : whole) {
		parts[d] = "*";
	}
	for (const auto& [d, k] : keys) {
		if (whole.count(d)) {
			continue;
		}
		parts[d] = Strings::Implode(",", std::vector<std::string>(k.begin(), k.end()));
	}
	std::vector<std::string> out;
	for (const auto& [d, text] : parts) {
		out.push_back(fmt::format("{}:{}", d, text));
	}
	return Strings::Join(out, " ");
}

bool ParseDomain(std::string_view text, uint8& domain)
{
	if (text.empty()) {
		return false;
	}
	if (std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; })) {
		if (text.size() > 2) {
			return false;
		}
		const auto d = static_cast<uint8>(Strings::ToUnsignedInt(std::string(text)));
		if (!KnownDomain(d)) {
			return false;
		}
		domain = d;
		return true;
	}
	auto want = Strings::ToLower(std::string(text));
	std::replace(want.begin(), want.end(), '_', ' ');
	for (uint8 d = 1; d <= kLastDomain; ++d) {
		if (!KnownDomain(d)) {
			continue;
		}
		const auto name = Strings::ToLower(DomainName(d));
		if (want == name || want == name + "s") {
			domain = d;
			return true;
		}
	}
	return false;
}

namespace {

// One "<domain>:<keys>" word; false (nothing added) when the word is not one.
bool SelectionWord(std::string_view word, Selection& out, bool& is_selection, std::string& error)
{
	is_selection    = false;
	const auto colon = word.find(':');
	if (colon == std::string_view::npos || colon == 0) {
		return true;
	}
	uint8 domain = 0;
	if (!ParseDomain(word.substr(0, colon), domain)) {
		// a number before the colon that is not a domain is a mistake, not the start of the note
		const auto head = word.substr(0, colon);
		if (std::all_of(head.begin(), head.end(), [](char c) { return c >= '0' && c <= '9'; })) {
			error = fmt::format("'{}' is not a content domain", head);
			return false;
		}
		return true;
	}
	is_selection    = true;
	const auto list = std::string(word.substr(colon + 1));
	if (list == "*") {
		out.whole.insert(domain);
		return true;
	}
	for (const auto& key : Strings::Split(list, ',')) {
		if (key.empty() || key.size() > kMaxKeyLength) {
			error = fmt::format("'{}': an empty or too long key", word);
			return false;
		}
		out.keys[domain].insert(key);
	}
	if (!out.keys.count(domain)) {
		error = fmt::format("'{}' names no key", word);
		return false;
	}
	return true;
}

} // namespace

bool ParseSelection(std::string_view text, Selection& out, std::string& note, std::string& error)
{
	out = Selection{};
	note.clear();
	size_t at = 0;
	while (at < text.size()) {
		while (at < text.size() && text[at] == ' ') {
			++at;
		}
		if (at >= text.size()) {
			break;
		}
		const auto end  = text.find(' ', at);
		const auto word = text.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at);
		bool       is   = false;
		if (!SelectionWord(word, out, is, error)) {
			out = Selection{};
			return false;
		}
		if (!is) {
			note = std::string(text.substr(at));
			break;
		}
		at = end == std::string_view::npos ? text.size() : end;
	}
	if (out.Empty()) {
		error = "name what to apply: <domain>:<key>[,<key>...] or <domain>:*";
		return false;
	}
	return true;
}

bool ParseSelectionText(std::string_view text, Selection& out, std::string& error)
{
	std::string note;
	if (!ParseSelection(text, out, note, error)) {
		return false;
	}
	if (!note.empty()) {
		error = fmt::format("'{}' is not a selection", note);
		out   = Selection{};
		return false;
	}
	return true;
}

void SelectSource(const State& journal, const Rows& source, const Selection& only, Rows& out, std::vector<RowKey>& held)
{
	out.clear();
	held.clear();
	std::map<RowKey, const Row*> by_key;
	for (const auto& row : source) {
		const RowKey key{row.domain, row.key};
		by_key.emplace(key, &row);
		if (only.Has(key)) {
			out.push_back(row);
		}
	}
	for (const auto& [key, st] : journal.rows) {
		if (st.deleted || only.Has(key)) {
			continue;
		}
		const auto it = by_key.find(key);
		if (it != by_key.end() && RowHash(*it->second) == st.hash) {
			out.push_back(*it->second);
			continue;
		}
		held.push_back(key);
	}
}

// ---- #content history ----

std::string KeyHistoryText(uint8 domain, const std::string& key, const std::vector<KeyHistoryLine>& lines, uint32 floor)
{
	if (lines.empty()) {
		return fmt::format(
			"Content history of {} {} ({}): none{}", domain, key, DomainName(domain),
			floor ? fmt::format(" since version {}", floor) : std::string(" (history starts with the next version)")
		);
	}
	std::vector<std::string> parts;
	for (const auto& l : lines) {
		std::string text = fmt::format("v{} {}", l.version, l.op == kHistoryDelete ? "removed" : "set");
		if (l.known) {
			static const char* kinds[] = {"", "apply", "boot", "undo", "rollback", "import", "publish"};
			text += fmt::format(" by {} {}", l.applied_by.empty() ? "?" : l.applied_by, l.applied_at);
			if (l.kind < 7 && l.kind > 1) {
				text += fmt::format(" ({}{})", kinds[l.kind], l.rollback_to ? fmt::format(" to v{}", l.rollback_to) : "");
			}
			if (!l.note.empty()) {
				text += fmt::format(": {}", l.note);
			}
		}
		else {
			text += " (no version record)";
		}
		parts.push_back(text);
	}
	return fmt::format(
		"Content history of {} {} ({}), newest first: {}{}", domain, key, DomainName(domain), Strings::Join(parts, "; "),
		lines.size() >= kKeyHistoryShown ? "; older versions not shown" : ""
	);
}

} // namespace hs::content
