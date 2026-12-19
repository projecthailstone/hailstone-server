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
#include "hs-control/quest_data.h"

#include "common/database.h"
#include "common/database/script_store.h"
#include "common/quest_data_compile.h"
#include "common/quest_data_edit.h"
#include "common/quest_data_kinds.h"
#include "common/quest_data_store.h"

#include "fmt/format.h"

#include <algorithm>

namespace hs::control::questdata {

namespace {

namespace qd = hs::quests::data;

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

json Strings(const std::vector<std::string>& list)
{
	json out = json::array();
	for (const auto& s : list) {
		out.push_back(s);
	}
	return out;
}

bool TableExists(Database& db, const char* table)
{
	auto r = db.QueryDatabase(fmt::format("SHOW TABLES LIKE '{}'", table), false);
	return r.Success() && r.RowCount() > 0;
}

} // namespace

Answer CheckDocument(std::string_view document, qd::RefLookup* lookup)
{
	Answer a;
	if (document.size() > kMaxDocumentBytes) {
		return Answer::Error(413, "too_large", fmt::format("a quest document is at most {} bytes", kMaxDocumentBytes));
	}
	std::string canonical;
	std::string error;
	if (!qd::Canonicalize(document, canonical, error)) {
		a.body = json{
			{"name", nullptr}, {"ok", false}, {"canonical", nullptr}, {"base_hash", nullptr},
			{"errors", json::array({"structure: " + error})}, {"warnings", json::array()}, {"has_say", false},
			{"has_trade", false}, {"hooks", json::array()}, {"compiled_bytes", 0}, {"references", false},
		};
		return a;
	}
	std::vector<qd::CompileResult> results{qd::Compile(canonical)};
	bool checked = false;
	if (lookup) {
		if (!qd::CheckReferences(results, *lookup, error)) {
			return Answer::Error(500, "db_error", "the references could not be checked: " + error);
		}
		checked = true;
	}
	const auto& r = results.front();
	a.body = json{
		{"name", r.name},
		{"ok", r.ok()},
		{"canonical", canonical},
		{"base_hash", qd::BaseHash(canonical)},
		{"errors", Strings(r.errors)},
		{"warnings", Strings(r.warnings)},
		{"has_say", r.has_say},
		{"has_trade", r.has_trade},
		{"hooks", Strings(r.hooks)},
		{"compiled_bytes", r.body.size()},
		{"references", checked},
	};
	return a;
}

Answer ScriptsNaming(Database& db, const std::string& name, std::vector<std::string>& out)
{
	out.clear();
	if (!qd::ValidName(name)) {
		return Answer{};
	}
	auto r = db.QueryDatabase(
		fmt::format(
			"SELECT path, body FROM quest_scripts WHERE body LIKE '%quest.data%' AND body LIKE '%{}%' ORDER BY path LIMIT 100",
			Like(db, name)
		),
		false
	);
	if (!r.Success()) {
		return Answer::Error(500, "db_error", "quest_scripts could not be read");
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		if (row[0] && row[1] && hs::quests::ScriptStore::DataName(row[1]) == name) {
			out.emplace_back(row[0]);
		}
	}
	return Answer{};
}

Answer Check(Database& db, const std::string& document)
{
	qd::DbRefLookup lookup(db);
	auto            a = CheckDocument(document, &lookup);
	if (!a.ok()) {
		return a;
	}
	std::vector<std::string> scripts;
	if (a.body["name"].is_string()) {
		auto s = ScriptsNaming(db, a.body["name"].get<std::string>(), scripts);
		if (!s.ok()) {
			return s;
		}
	}
	a.body["scripts"] = Strings(scripts);
	return a;
}

Answer List(Database& db, const std::string& q, uint32_t limit, uint64_t after)
{
	limit = std::clamp<uint32_t>(limit ? limit : 500, 1, 5000);
	std::string where = "1";
	if (!q.empty()) {
		// hs_quest is utf8mb4_bin: LOWER() on both sides, so "tillin" finds qeynos/Captain_Tillin
		where = fmt::format("(LOWER(q.name) LIKE LOWER('%{0}%') OR LOWER(q.title) LIKE LOWER('%{0}%'))", Like(db, q));
	}
	auto r = db.QueryDatabase(
		fmt::format(
			"SELECT q.name, q.title, q.enabled, "
			"(SELECT COUNT(*) FROM hs_quest_rule r WHERE r.quest_id = q.id AND r.event = 'say'), "
			"(SELECT COUNT(*) FROM hs_quest_rule r WHERE r.quest_id = q.id AND r.event = 'trade'), "
			"UNIX_TIMESTAMP(q.updated_at), q.updated_by "
			"FROM hs_quest q WHERE {} ORDER BY q.name LIMIT {} OFFSET {}",
			where, limit + 1, after
		),
		false
	);
	Answer a;
	json   items = json::array();
	if (!r.Success()) {
		// no draft tables yet (world makes them when it first needs them): no quest data
		if (!TableExists(db, qd::kQuestTable)) {
			a.body = json{{"items", items}, {"next", nullptr}};
			return a;
		}
		return Answer::Error(500, "db_error", "hs_quest could not be read");
	}
	bool more = false;
	for (auto row = r.begin(); row != r.end(); ++row) {
		if (items.size() == limit) {
			more = true;
			break;
		}
		items.push_back(json{
			{"name", row[0] ? row[0] : ""},
			{"title", row[1] ? row[1] : ""},
			{"enabled", row[2] && std::string(row[2]) != "0"},
			{"say", row[3] ? std::strtoull(row[3], nullptr, 10) : 0},
			{"trade", row[4] ? std::strtoull(row[4], nullptr, 10) : 0},
			{"updated_at", row[5] ? json(std::strtoll(row[5], nullptr, 10)) : json(nullptr)},
			{"updated_by", row[6] ? json(row[6]) : json(nullptr)},
		});
	}
	a.body = json{{"items", items}, {"next", more ? json(std::to_string(after + limit)) : json(nullptr)}};
	return a;
}

Answer Schema()
{
	auto j = json::parse(qd::kinds::SchemaJson(), nullptr, false);
	if (j.is_discarded()) {
		return Answer::Error(500, "internal", "the quest data schema is not JSON");
	}
	Answer a;
	a.body = std::move(j);
	return a;
}

} // namespace hs::control::questdata
