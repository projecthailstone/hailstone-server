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
#include "common/fellowship_kit_domains.h"

#include "common/content_domains.h"
#include "common/content_history.h"
#include "common/database.h"
#include "common/strings.h"

#include "fmt/format.h"


namespace hs::content {

namespace fs = hailstone::fellowship;

namespace {

void ValidateCategories(ApplyContext& ctx)
{
	fs::ValidateCategoryDomain(ctx.next, ctx.errors);
}

void ValidateKits(ApplyContext& ctx)
{
	fs::ValidateKitDomain(ctx.next, ctx.errors);
}

void KitStatus(Database&, const State& journal, std::string& out)
{
	const auto kits    = fs::KitsOf(journal);
	size_t     enabled = 0;
	for (const auto& k : kits) {
		enabled += k.enabled ? 1 : 0;
	}
	out += fmt::format(" Fellowship kits: {} offered of {}.", enabled, kits.size());
}

// Journal rows of one domain: key -> version, hash, deleted.
bool ReadJournalDomain(Database& db, uint8 domain, fs::Journal& out, std::string& error)
{
	auto r = db.QueryDatabase(
		fmt::format("SELECT row_key, version, hash, deleted FROM hs_content_feed WHERE domain = {}", domain)
	);
	if (!r.Success()) {
		error = fmt::format("hs_content_feed could not be read: {}", r.ErrorMessage());
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		fs::JournalRow j;
		j.version = Strings::ToUnsignedInt(row[1] ? row[1] : "0");
		j.hash    = Strings::ToUnsignedBigInt(row[2] ? row[2] : "0");
		j.deleted = Strings::ToUnsignedInt(row[3] ? row[3] : "0") != 0;
		out.emplace(row[0] ? row[0] : "", j);
	}
	return true;
}

// History and undo (hailstone-native.md "History and undo", content-registry.md slice R6): one source row per key,
// as JSON; restore writes it back (or deletes the key).
const HistoryTable& CategoryTable()
{
	static const HistoryTable t{kDomainKitCategories, "hs_fellowship_kit_categories", {"id"}, "", "", false};
	return t;
}

const HistoryTable& KitTable()
{
	static const HistoryTable t{kDomainKits, "hs_fellowship_kits", {"kit_id"}, "", "", false};
	return t;
}

bool HistoryOf(
	Database& db, const HistoryTable& t, const std::vector<std::string>& keys, std::map<std::string, std::string>& out,
	std::string& error)
{
	std::map<std::string, SourceRow> rows;
	if (!ReadHistoryRows(db, t, keys, rows, error)) {
		return false;
	}
	for (auto& [key, row] : rows) {
		out[key] = std::move(row.data);
	}
	return true;
}

bool CategoryHistory(
	Database& db, const std::vector<std::string>& keys, std::map<std::string, std::string>& out, std::string& error)
{
	return HistoryOf(db, CategoryTable(), keys, out, error);
}

bool KitHistory(
	Database& db, const std::vector<std::string>& keys, std::map<std::string, std::string>& out, std::string& error)
{
	return HistoryOf(db, KitTable(), keys, out, error);
}

bool CategoryRestore(Database& db, const std::string& key, const std::string* row_data, std::string& error)
{
	return RestoreHistoryRow(db, CategoryTable(), key, row_data, error);
}

bool KitRestore(Database& db, const std::string& key, const std::string* row_data, std::string& error)
{
	return RestoreHistoryRow(db, KitTable(), key, row_data, error);
}

const char* Value(const HistoryRow& row, const char* column)
{
	const auto* v = FindHistoryValue(row, column);
	return v && *v ? (*v)->c_str() : nullptr;
}

bool OneRow(const std::string& row_data, HistoryRow& row, std::string& error)
{
	std::vector<HistoryRow> rows;
	if (!ParseHistoryJson(row_data, rows, error)) {
		return false;
	}
	if (rows.size() != 1) {
		error = "a kit history row does not hold one row";
		return false;
	}
	row = std::move(rows.front());
	return true;
}

// The payloads ReadKitCategoryRows and ReadKitRows build from the same columns.
bool CategoryPayload(const std::string& row_data, std::string& payload, std::string& error)
{
	HistoryRow row;
	if (!OneRow(row_data, row, error)) {
		return false;
	}
	const char* label = Value(row, "label");
	payload           = label ? label : "";
	return true;
}

bool KitPayload(const std::string& row_data, std::string& payload, std::string& error)
{
	HistoryRow row;
	if (!OneRow(row_data, row, error)) {
		return false;
	}
	const auto num = [&](const char* c) { const char* v = Value(row, c); return v ? v : "0"; };
	fs::Kit k;
	k.kit_id           = Strings::ToUnsignedInt(num("kit_id"));
	k.category         = static_cast<uint8>(Strings::ToUnsignedInt(num("category_id")));
	k.spell_id         = Strings::ToUnsignedInt(num("spell_id"));
	k.dbstr_id         = Strings::ToUnsignedInt(num("dbstr_id"));
	k.has_material     = Value(row, "material_item_id") != nullptr;
	k.material_item_id = k.has_material ? Strings::ToUnsignedInt(Value(row, "material_item_id")) : 0;
	k.enabled          = Strings::ToInt(num("enabled")) != 0;
	k.sort             = Strings::ToInt(num("sort"));
	const char* name   = Value(row, "name");
	k.name             = name ? name : "";
	payload            = fs::Encode(k);
	return true;
}

} // namespace

bool ReadKitCategoryRows(Database& db, Rows& rows, std::string& error)
{
	auto r = db.QueryDatabase("SELECT `id`, `label` FROM hs_fellowship_kit_categories ORDER BY `id`");
	if (!r.Success()) {
		error = fmt::format("hs_fellowship_kit_categories could not be read: {}", r.ErrorMessage());
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		rows.push_back({kDomainKitCategories, row[0] ? row[0] : "", row[1] ? row[1] : ""});
	}
	return true;
}

bool ReadKitRows(Database& db, Rows& rows, std::string& error)
{
	auto r = db.QueryDatabase(
		"SELECT `kit_id`, `category_id`, `spell_id`, `dbstr_id`, `material_item_id`, `enabled`, `sort`, `name` "
		"FROM hs_fellowship_kits ORDER BY `kit_id`"
	);
	if (!r.Success()) {
		error = fmt::format("hs_fellowship_kits could not be read: {}", r.ErrorMessage());
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		fs::Kit k;
		k.kit_id           = Strings::ToUnsignedInt(row[0] ? row[0] : "0");
		k.category         = static_cast<uint8>(Strings::ToUnsignedInt(row[1] ? row[1] : "0"));
		k.spell_id         = Strings::ToUnsignedInt(row[2] ? row[2] : "0");
		k.dbstr_id         = Strings::ToUnsignedInt(row[3] ? row[3] : "0");
		k.has_material     = row[4] != nullptr;
		k.material_item_id = row[4] ? Strings::ToUnsignedInt(row[4]) : 0;
		k.enabled          = Strings::ToInt(row[5] ? row[5] : "0") != 0;
		k.sort             = Strings::ToInt(row[6] ? row[6] : "0");
		k.name             = row[7] ? row[7] : "";
		rows.push_back({kDomainKits, std::to_string(k.kit_id), fs::Encode(k)});
	}
	return true;
}

bool RegisterFellowshipKitDomains(std::string* error)
{
	DomainHandler categories{kDomainKitCategories};
	categories.read     = ReadKitCategoryRows;
	categories.validate = ValidateCategories;
	categories.history  = CategoryHistory;
	categories.restore  = CategoryRestore;
	categories.payload  = CategoryPayload;

	DomainHandler kits{kDomainKits};
	kits.read     = ReadKitRows;
	kits.validate = ValidateKits;
	kits.status   = KitStatus;
	kits.history  = KitHistory;
	kits.restore  = KitRestore;
	kits.payload  = KitPayload;

	return RegisterDomainHandler(categories, error) && RegisterDomainHandler(kits, error);
}

fs::ZoneLoadResult LoadZoneKits(Database& db, uint32 told_version, fs::ZoneLoadMode mode)
{
	fs::ZoneLoadInput in;
	in.told_version = told_version;
	in.mode         = mode;

	in.journal_read = ReadJournalDomain(db, kDomainKits, in.kits, in.journal_error) &&
		ReadJournalDomain(db, kDomainKitCategories, in.categories, in.journal_error);

	Rows rows;
	in.table_read = in.journal_read && ReadKitRows(db, rows, in.table_error);
	for (auto& row : rows) {
		in.table.emplace(std::move(row.key), std::move(row.payload));
	}
	return fs::ResolveZoneKits(in);
}

} // namespace hs::content
