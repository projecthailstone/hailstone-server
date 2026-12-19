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
// The table descriptors of change sets (docs/server/management.md "Table descriptors", slice M6): which tables a
// change set may hold, how each goes live, its references, and its columns as information_schema gives them, with
// the value checks of "Validation before the registry". Declared in common/content_changes.h.

#include "common/content_changes.h"

#include "common/content_feed.h"
#include "common/hailstone/client_policy.h"

#include "common/dbcore.h"
#include "common/eqemu_logsys.h"
#include "common/server_reload_types.h"

#include "fmt/format.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <deque>

namespace hs::content::changes {

namespace {

std::string Lower(std::string s)
{
	for (auto& c : s) {
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	return s;
}

bool Has(const std::vector<std::string>& v, const std::string& s)
{
	return std::find(v.begin(), v.end(), s) != v.end();
}

bool AllDigits(std::string_view s)
{
	return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::optional<uint64_t> U64Of(const std::optional<std::string>& s)
{
	if (!s || !AllDigits(*s) || s->size() > 19) {
		return std::nullopt;
	}
	return std::strtoull(s->c_str(), nullptr, 10);
}

// The members of enum('a','b''c') or set(...): quotes doubled inside a member.
std::vector<std::string> MembersOf(const std::string& column_type)
{
	std::vector<std::string> out;
	const auto open = column_type.find('(');
	if (open == std::string::npos) {
		return out;
	}
	size_t i = open + 1;
	while (i < column_type.size()) {
		if (column_type[i] != '\'') {
			++i;
			continue;
		}
		std::string m;
		++i;
		while (i < column_type.size()) {
			if (column_type[i] == '\'' && i + 1 < column_type.size() && column_type[i + 1] == '\'') {
				m += '\'';
				i += 2;
			}
			else if (column_type[i] == '\\' && i + 1 < column_type.size()) {
				m += column_type[i + 1];
				i += 2;
			}
			else if (column_type[i] == '\'') {
				++i;
				break;
			}
			else {
				m += column_type[i++];
			}
		}
		out.push_back(std::move(m));
	}
	return out;
}

int IntBits(const std::string& t)
{
	if (t == "tinyint") return 8;
	if (t == "smallint") return 16;
	if (t == "mediumint") return 24;
	if (t == "int" || t == "integer") return 32;
	if (t == "bigint") return 64;
	return 0;
}

bool IsText(const std::string& t)
{
	return t == "tinytext" || t == "text" || t == "mediumtext" || t == "longtext";
}

bool IsBlob(const std::string& t)
{
	return t == "tinyblob" || t == "blob" || t == "mediumblob" || t == "longblob";
}

bool Known(const std::string& t)
{
	return IntBits(t) || t == "decimal" || t == "numeric" || t == "float" || t == "double" || t == "real" ||
		t == "char" || t == "varchar" || IsText(t) || IsBlob(t) || t == "binary" || t == "varbinary" || t == "enum" ||
		t == "set" || t == "date" || t == "datetime" || t == "timestamp" || t == "time" || t == "year";
}

// Code points of valid UTF-8; nullopt when it is not.
std::optional<size_t> Utf8Length(std::string_view s)
{
	size_t n = 0;
	for (size_t i = 0; i < s.size(); ++n) {
		const auto c = static_cast<unsigned char>(s[i]);
		size_t     len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
		if (!len || i + len > s.size()) {
			return std::nullopt;
		}
		for (size_t k = 1; k < len; ++k) {
			if ((static_cast<unsigned char>(s[i + k]) & 0xc0) != 0x80) {
				return std::nullopt;
			}
		}
		i += len;
	}
	return n;
}

// d{n} at s[i], moving i.
bool Digits(std::string_view s, size_t& i, size_t n)
{
	for (size_t k = 0; k < n; ++k, ++i) {
		if (i >= s.size() || s[i] < '0' || s[i] > '9') {
			return false;
		}
	}
	return true;
}

bool DateShape(std::string_view s, size_t& i)
{
	return Digits(s, i, 4) && i < s.size() && s[i++] == '-' && Digits(s, i, 2) && i < s.size() && s[i++] == '-' &&
		Digits(s, i, 2);
}

bool TimeShape(std::string_view s, size_t& i, size_t hour_digits)
{
	if (!Digits(s, i, hour_digits) || i >= s.size() || s[i++] != ':' || !Digits(s, i, 2) || i >= s.size() ||
		s[i++] != ':' || !Digits(s, i, 2)) {
		return false;
	}
	if (i < s.size() && s[i] == '.') {
		++i;
		size_t f = 0;
		while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
			++i;
			++f;
		}
		return f >= 1 && f <= 6;
	}
	return true;
}

// ---- The descriptors ----

Reference Ref(std::string column, std::string table, std::string target = "id", bool zero_is_none = true)
{
	return Reference{std::move(column), std::move(table), std::move(target), zero_is_none};
}

TableInfo Content(
	std::string name, std::string section, std::string label, std::vector<std::string> search, int order, Live live,
	std::vector<Reference> refs = {})
{
	TableInfo t;
	t.name        = std::move(name);
	t.section     = std::move(section);
	t.label       = std::move(label);
	t.search      = std::move(search);
	t.order       = order;
	t.live        = live;
	t.refs        = std::move(refs);
	t.from_schema = true;
	return t;
}

TableInfo Reloads(
	std::string name, std::string section, std::string label, std::vector<std::string> search, int order, int reload,
	std::vector<Reference> refs = {})
{
	auto t        = Content(std::move(name), std::move(section), std::move(label), std::move(search), order, Live::Reload, std::move(refs));
	t.reload_type = reload;
	return t;
}

// ---- The client policy's rows (slice M6b) ----

std::string ValueOf(const RowValues& row, const char* column)
{
	const auto it = row.find(column);
	return it != row.end() && it->second ? *it->second : std::string();
}

// The client form (domain 6) holds every key but the server's own; the server form (domain 24) its two keys.
void PolicyJournalKeys(const RowValues& key, std::set<std::pair<uint8_t, std::string>>& out)
{
	const auto section = ValueOf(key, "section");
	const auto name    = ValueOf(key, "name");
	if (!hs::policy::ServerKey(section, name)) {
		out.insert({kDomainPolicy, "1"});
	}
	if (!hs::policy::RenderServer({hs::policy::Entry{section, name, "on"}}).empty()) {
		out.insert({kDomainPolicyServer, "1"});
	}
}

// One key judged alone (hs::policy::Validate): its name and value. The whole policy (a key set twice cannot happen
// here, the 16 KiB client form) is judged in the publish.
void PolicyCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>& warnings)
{
	hs::policy::Report report;
	hs::policy::Validate({hs::policy::Entry{ValueOf(row, "section"), ValueOf(row, "name"), ValueOf(row, "value")}}, report);
	for (auto& e : report.errors) {
		errors.push_back("client policy: " + e);
	}
	for (auto& w : report.warnings) {
		warnings.push_back("client policy: " + w);
	}
}

std::deque<TableInfo> Build()
{
	std::deque<TableInfo> t;

	TableInfo scripts;
	scripts.name              = "quest_scripts";
	scripts.section           = "quests";
	scripts.key               = {"path"};
	scripts.columns           = {"body", "path"};
	// the zone and the publish write these (management.md "Canonical row"); Q6 adds data_name
	scripts.server_maintained = {"attach", "attach_sum", "checksum", "data_name", "handlers", "updated_at", "updated_by"};
	scripts.order             = 100;
	scripts.scripts           = true;
	scripts.binary            = {"body"};
	scripts.label             = "path";
	scripts.search            = {"path"};
	scripts.live              = Live::Scripts;
	scripts.loaded            = true;
	t.push_back(std::move(scripts));

	// NPCs: new spawns load the new row; NPCs already up keep theirs until they respawn
	auto npc      = Content("npc_types", "npcs", "name", {"name", "id"}, 30, Live::NpcTypes, {
		Ref("loottable_id", "loottable"), Ref("npc_spells_id", "npc_spells"), Ref("npc_faction_id", "npc_faction"),
		Ref("armortint_id", "npc_types_tint"),
	});
	npc.id_column = "id";
	t.push_back(std::move(npc));
	t.push_back(Content("npc_types_tint", "npcs", "tint_set_name", {"tint_set_name", "id"}, 10, Live::NpcTint));
	t.push_back(Reloads("npc_spells", "npcs", "name", {"name", "id"}, 15, ServerReload::NPCSpells, {Ref("parent_list", "npc_spells")}));
	t.push_back(Reloads("npc_spells_entries", "npcs", "", {"npc_spells_id", "spellid"}, 20, ServerReload::NPCSpells, {
		Ref("npc_spells_id", "npc_spells"), Ref("spellid", "spells_new"),
	}));

	// Spells, items: journaled (the feed, the registry's segments built by world's adopt)
	auto spells           = Content("spells_new", "spells", "name", {"name", "id"}, 10, Live::Feed);
	spells.journal_domain = kDomainSpells;
	t.push_back(std::move(spells));
	auto items            = Content("items", "items", "Name", {"Name", "id"}, 10, Live::Feed);
	items.journal_domain  = kDomainItems;
	t.push_back(std::move(items));
	// AAs (content-registry.md R5): domains 18-21, the registry's AA file built by world's adopt; CheckAa judges them
	// in the publish (RunApply). A rank's effects and prerequisites are one journal row each (keyed by rank_id).
	auto ranks           = Content("aa_ranks", "aas", "", {"id"}, 10, Live::Feed);
	ranks.journal_domain = kDomainAaRank;
	t.push_back(std::move(ranks));
	auto ability           = Content("aa_ability", "aas", "name", {"name", "id"}, 15, Live::Feed);
	ability.journal_domain = kDomainAaAbility;
	t.push_back(std::move(ability));
	auto effects            = Content("aa_rank_effects", "aas", "", {"rank_id", "effect_id"}, 20, Live::Feed, {
		Ref("rank_id", "aa_ranks", "id", false),
	});
	effects.journal_domain  = kDomainAaRankEffect;
	effects.journal_key     = {"rank_id"};
	effects.journal_grouped = true;
	t.push_back(std::move(effects));
	auto prereqs            = Content("aa_rank_prereqs", "aas", "", {"rank_id", "aa_id"}, 20, Live::Feed, {
		Ref("rank_id", "aa_ranks", "id", false), Ref("aa_id", "aa_ability", "id", false),
	});
	prereqs.journal_domain  = kDomainAaRankPrereq;
	prereqs.journal_key     = {"rank_id"};
	prereqs.journal_grouped = true;
	t.push_back(std::move(prereqs));

	// The client policy (hailstone-native.md section 1, management.md slice 6b): every key is one row; the rows
	// render to one client form (domain 6, key "1", fed) and one server form (domain 24, key "1"), judged by
	// hs::policy::Validate in the publish (the domain handler, through RunApply)
	auto policy              = Content("hs_client_policy", "policy", "name", {"name", "section", "value"}, 10, Live::Feed);
	policy.journal_domain    = kDomainPolicy;
	policy.journal_keys      = &PolicyJournalKeys;
	policy.journal_grouped   = true;
	policy.maintained        = {"updated_by"};
	policy.updated_by_column = "updated_by";
	policy.check_row         = &PolicyCheckRow;
	t.push_back(std::move(policy));

	// Fellowship kits (hailstone-native.md N7a): domains 7 (to clients) and 23 (to zones)
	auto categories           = Content("hs_fellowship_kit_categories", "fellowship", "label", {"label", "id"}, 10, Live::Feed);
	categories.journal_domain = kDomainKitCategories;
	t.push_back(std::move(categories));
	auto kits           = Content("hs_fellowship_kits", "fellowship", "name", {"name", "kit_id"}, 20, Live::Feed, {
		Ref("category_id", "hs_fellowship_kit_categories", "id", false), Ref("spell_id", "spells_new"),
		Ref("material_item_id", "items"),
	});
	kits.journal_domain = kDomainKits;
	t.push_back(std::move(kits));

	// Loot: drops rolled from then on
	t.push_back(Reloads("loottable", "loot", "name", {"name", "id"}, 10, ServerReload::Loot));
	t.push_back(Reloads("lootdrop", "loot", "name", {"name", "id"}, 10, ServerReload::Loot));
	t.push_back(Reloads("loottable_entries", "loot", "", {"loottable_id", "lootdrop_id"}, 20, ServerReload::Loot, {
		Ref("loottable_id", "loottable", "id", false), Ref("lootdrop_id", "lootdrop", "id", false),
	}));
	t.push_back(Reloads("lootdrop_entries", "loot", "", {"lootdrop_id", "item_id"}, 20, ServerReload::Loot, {
		Ref("lootdrop_id", "lootdrop", "id", false), Ref("item_id", "items", "id", false),
	}));

	// Merchants
	t.push_back(Reloads("merchantlist", "merchants", "", {"merchantid", "item"}, 20, ServerReload::Merchants, {
		Ref("item", "items", "id", false),
	}));

	// Factions
	t.push_back(Reloads("faction_list", "factions", "name", {"name", "id"}, 10, ServerReload::Factions));
	t.push_back(Reloads("faction_base_data", "factions", "", {"client_faction_id"}, 20, ServerReload::Factions, {
		Ref("client_faction_id", "faction_list"),
	}));
	t.push_back(Reloads("faction_list_mod", "factions", "mod_name", {"mod_name", "faction_id"}, 20, ServerReload::Factions, {
		Ref("faction_id", "faction_list"),
	}));
	t.push_back(Reloads("npc_faction", "factions", "name", {"name", "id"}, 15, ServerReload::Factions, {
		Ref("primaryfaction", "faction_list"),
	}));
	t.push_back(Reloads("npc_faction_entries", "factions", "", {"npc_faction_id", "faction_id"}, 20, ServerReload::Factions, {
		Ref("npc_faction_id", "npc_faction", "id", false), Ref("faction_id", "faction_list"),
	}));
	t.push_back(Reloads("faction_association", "factions", "", {"id"}, 20, ServerReload::Factions, {Ref("id", "faction_list")}));

	// Tasks: the reload saves and reloads client task state
	t.push_back(Reloads("tasks", "tasks", "title", {"title", "id"}, 10, ServerReload::Tasks));
	t.push_back(Reloads("task_activities", "tasks", "", {"taskid"}, 20, ServerReload::Tasks, {Ref("taskid", "tasks", "id", false)}));
	t.push_back(Reloads("tasksets", "tasks", "", {"id", "taskid"}, 20, ServerReload::Tasks, {Ref("taskid", "tasks", "id", false)}));

	// Spawns: groups re-read (next respawn); spawn points at a repop of their zone, or the zone's next boot
	auto group      = Content("spawngroup", "spawns", "name", {"name", "id"}, 10, Live::SpawnGroups);
	group.id_column = "id";
	t.push_back(std::move(group));
	auto entry      = Content("spawnentry", "spawns", "", {"spawngroupID", "npcID"}, 40, Live::SpawnGroups, {
		Ref("spawngroupID", "spawngroup", "id", false), Ref("npcID", "npc_types", "id", false),
	});
	entry.id_column = "spawngroupID";
	t.push_back(std::move(entry));
	auto point        = Content("spawn2", "spawns", "", {"id", "spawngroupID", "zone"}, 40, Live::Spawn2, {
		Ref("spawngroupID", "spawngroup", "id", false),
	});
	point.zone_column = "zone";
	t.push_back(std::move(point));
	return t;
}

std::deque<TableInfo>& Registry()
{
	static std::deque<TableInfo> tables = Build();
	return tables;
}

TableInfo* FindMutable(std::string_view name)
{
	for (auto& t : Registry()) {
		if (t.name == name) {
			return &t;
		}
	}
	return nullptr;
}

} // namespace

const char* LiveName(Live l)
{
	switch (l) {
	case Live::Scripts: return "scripts";
	case Live::Feed: return "feed";
	case Live::NpcTypes: return "npc_types";
	case Live::NpcTint: return "npc_tint";
	case Live::SpawnGroups: return "spawn_groups";
	case Live::Spawn2: return "spawn2";
	case Live::Reload: return "reload";
	case Live::Document: return "document";
	}
	return "feed";
}

// ---- Columns ----

bool ColumnInfo::Writable() const
{
	return !generated && !on_update && Known(data_type);
}

bool ColumnInfo::Binary() const
{
	return IsBlob(data_type) || data_type == "binary" || data_type == "varbinary";
}

ColumnInfo ColumnFromSchema(
	const std::string& name, const std::string& data_type, const std::string& column_type, const std::string& is_nullable,
	const std::optional<std::string>& charset, const std::optional<std::string>& max_length,
	const std::optional<std::string>& octet_length, const std::optional<std::string>& precision,
	const std::optional<std::string>& scale, const std::optional<std::string>& column_default, const std::string& extra)
{
	ColumnInfo c;
	c.name         = name;
	c.data_type    = Lower(data_type);
	c.column_type  = column_type;
	c.nullable     = Lower(is_nullable) == "yes";
	const auto ct  = Lower(column_type);
	c.is_unsigned  = ct.find("unsigned") != std::string::npos;
	c.utf8         = charset && Lower(*charset).rfind("utf8", 0) == 0;
	c.max_length   = U64Of(max_length);
	c.octet_length = U64Of(octet_length);
	c.precision    = static_cast<uint32_t>(U64Of(precision).value_or(0));
	c.scale        = static_cast<uint32_t>(U64Of(scale).value_or(0));
	const auto ex  = Lower(extra);
	c.auto_increment = ex.find("auto_increment") != std::string::npos;
	c.on_update      = ex.find("on update") != std::string::npos;
	c.generated      = (ex.find("generated") != std::string::npos && ex.find("default_generated") == std::string::npos) ||
		ex.find("virtual") != std::string::npos || ex.find("persistent") != std::string::npos ||
		ex.find("stored") != std::string::npos;
	if (c.data_type == "enum" || c.data_type == "set") {
		c.values = MembersOf(column_type);
	}
	if (column_default) {
		const auto& d = *column_default;
		if (d == "NULL") {
			c.has_default = true; // DEFAULT NULL
		}
		else if (d.size() >= 2 && d.front() == '\'' && d.back() == '\'') {
			std::string v;
			for (size_t i = 1; i + 1 < d.size(); ++i) {
				if (d[i] == '\'' && i + 2 < d.size() && d[i + 1] == '\'') {
					v += '\'';
					++i;
				}
				else if (d[i] == '\\' && i + 2 < d.size()) {
					v += d[++i];
				}
				else {
					v += d[i];
				}
			}
			c.has_default   = true;
			c.default_value = std::move(v);
		}
		else {
			// a number is a literal; anything else (current_timestamp(), b'0', an expression) is not
			char*        end = nullptr;
			const double v   = std::strtod(d.c_str(), &end);
			(void) v;
			if (!d.empty() && end && *end == '\0' && !std::isspace(static_cast<unsigned char>(d[0]))) {
				c.has_default   = true;
				c.default_value = d;
			}
		}
	}
	return c;
}

std::string CheckValue(const ColumnInfo& c, const std::optional<std::string>& v)
{
	if (!v) {
		return c.nullable ? std::string() : std::string("must not be NULL");
	}
	const std::string& s = *v;
	const auto&        t = c.data_type;
	if (const int bits = IntBits(t)) {
		std::string_view digits = s;
		const bool       neg    = !digits.empty() && digits[0] == '-';
		if (neg) {
			digits.remove_prefix(1);
		}
		if (!AllDigits(digits)) {
			return fmt::format("'{}' is not a whole number", s);
		}
		while (digits.size() > 1 && digits[0] == '0') {
			digits.remove_prefix(1);
		}
		const bool zero = digits == "0";
		if (digits.size() > 20) {
			return fmt::format("{} is out of range", s);
		}
		unsigned __int128 n = 0;
		for (const char ch : digits) {
			n = n * 10 + static_cast<unsigned>(ch - '0');
		}
		if (c.is_unsigned) {
			const unsigned __int128 max = (static_cast<unsigned __int128>(1) << bits) - 1;
			if (neg && !zero) {
				return fmt::format("{} is below 0", s);
			}
			if (n > max) {
				return fmt::format("{} is above {}", s, static_cast<uint64_t>(max));
			}
		}
		else {
			const unsigned __int128 max = (static_cast<unsigned __int128>(1) << (bits - 1)) - 1;
			if (!neg && n > max) {
				return fmt::format("{} is above {}", s, static_cast<uint64_t>(max));
			}
			if (neg && n > max + 1) {
				return fmt::format("{} is below -{}", s, static_cast<uint64_t>(max + 1));
			}
		}
		return {};
	}
	if (t == "decimal" || t == "numeric") {
		std::string_view d = s;
		if (!d.empty() && d[0] == '-') {
			d.remove_prefix(1);
		}
		const auto dot   = d.find('.');
		auto       whole = d.substr(0, dot);
		const auto frac  = dot == std::string_view::npos ? std::string_view() : d.substr(dot + 1);
		if (!AllDigits(whole) || (dot != std::string_view::npos && !AllDigits(frac))) {
			return fmt::format("'{}' is not a decimal number", s);
		}
		while (whole.size() > 1 && whole[0] == '0') {
			whole.remove_prefix(1);
		}
		const size_t int_digits = whole == "0" ? 0 : whole.size();
		if (c.precision && int_digits > c.precision - c.scale) {
			return fmt::format("{} has more than {} digits before the point", s, c.precision - c.scale);
		}
		if (frac.size() > c.scale) {
			return fmt::format("{} has more than {} digits after the point", s, c.scale);
		}
		return {};
	}
	if (t == "float" || t == "double" || t == "real") {
		if (s.empty() || std::isspace(static_cast<unsigned char>(s[0]))) {
			return fmt::format("'{}' is not a number", s);
		}
		char*        end = nullptr;
		const double d   = std::strtod(s.c_str(), &end);
		if (!end || *end != '\0' || !std::isfinite(d)) {
			return fmt::format("'{}' is not a number", s);
		}
		if (t == "float" && std::fabs(d) > 3.402823466e38) {
			return fmt::format("{} is out of a FLOAT's range", s);
		}
		return {};
	}
	if (t == "char" || t == "varchar") {
		if (c.utf8) {
			const auto n = Utf8Length(s);
			if (!n) {
				return "is not valid UTF-8";
			}
			if (c.max_length && *n > *c.max_length) {
				return fmt::format("is {} characters, longer than {}", *n, *c.max_length);
			}
			return {};
		}
		if (c.max_length && s.size() > *c.max_length) {
			return fmt::format("is {} bytes, longer than {}", s.size(), *c.max_length);
		}
		return {};
	}
	if (IsText(t) || IsBlob(t) || t == "binary" || t == "varbinary") {
		if (IsText(t) && c.utf8 && !Utf8Length(s)) {
			return "is not valid UTF-8";
		}
		const auto limit = c.octet_length ? c.octet_length : c.max_length;
		if (limit && s.size() > *limit) {
			return fmt::format("is {} bytes, longer than {}", s.size(), *limit);
		}
		return {};
	}
	if (t == "enum") {
		if (!Has(c.values, s)) {
			std::string list;
			for (const auto& m : c.values) {
				list += (list.empty() ? "'" : ", '") + m + "'";
			}
			return fmt::format("'{}' is not one of {}", s, list);
		}
		return {};
	}
	if (t == "set") {
		size_t from = 0;
		while (!s.empty() && from <= s.size()) {
			auto       comma = s.find(',', from);
			const auto part  = s.substr(from, comma == std::string::npos ? std::string::npos : comma - from);
			if (!Has(c.values, part)) {
				return fmt::format("'{}' is not a member of the set", part);
			}
			if (comma == std::string::npos) {
				break;
			}
			from = comma + 1;
		}
		return {};
	}
	if (t == "date") {
		size_t i = 0;
		return DateShape(s, i) && i == s.size() ? std::string() : fmt::format("'{}' is not a date (YYYY-MM-DD)", s);
	}
	if (t == "datetime" || t == "timestamp") {
		size_t i = 0;
		bool   ok = DateShape(s, i);
		if (ok && i < s.size()) {
			ok = s[i++] == ' ' && TimeShape(s, i, 2);
		}
		return ok && i == s.size() ? std::string() : fmt::format("'{}' is not a date and time (YYYY-MM-DD HH:MM:SS)", s);
	}
	if (t == "time") {
		std::string_view d = s;
		if (!d.empty() && d[0] == '-') {
			d.remove_prefix(1);
		}
		const auto colon = d.find(':');
		size_t     i     = 0;
		const bool ok    = colon != std::string_view::npos && colon >= 1 && colon <= 3 && TimeShape(d, i, colon) && i == d.size();
		return ok ? std::string() : fmt::format("'{}' is not a time (HH:MM:SS)", s);
	}
	if (t == "year") {
		return AllDigits(s) && (s.size() == 4 || s.size() == 2) ? std::string() : fmt::format("'{}' is not a year", s);
	}
	return "the column's type cannot be written";
}

// ---- The registry ----

const ColumnInfo* TableInfo::Column(std::string_view name) const
{
	for (const auto& c : info) {
		if (c.name == name) {
			return &c;
		}
	}
	return nullptr;
}

std::vector<const TableInfo*> Tables()
{
	std::vector<const TableInfo*> out;
	for (const auto& t : Registry()) {
		out.push_back(&t);
	}
	return out;
}

const TableInfo* FindTable(std::string_view name)
{
	return FindMutable(name);
}

bool RegisterTable(TableInfo t, std::string& error)
{
	if (t.name.empty() || FindMutable(t.name)) {
		error = fmt::format("a descriptor for table '{}' exists already", t.name);
		return false;
	}
	if (t.document) {
		if (!t.document->read || !t.document->canonical || !t.document->write || !t.document->remove) {
			error = fmt::format("the document descriptor '{}' lacks a hook", t.name);
			return false;
		}
		if (t.key.empty()) {
			error = fmt::format("the document descriptor '{}' has no key", t.name);
			return false;
		}
		t.live        = Live::Document;
		t.from_schema = false;
		t.loaded      = true;
		t.columns     = t.key;
		t.columns.push_back(kDocumentColumn);
		std::sort(t.columns.begin(), t.columns.end());
	}
	Registry().push_back(std::move(t));
	return true;
}

bool InstallColumns(std::string_view table, std::vector<ColumnInfo> columns, const std::vector<std::string>& primary_key, std::string& error)
{
	auto* t = FindMutable(table);
	if (!t || !t->from_schema) {
		error = fmt::format("{} is not a content table of change sets", table);
		return false;
	}
	t->loaded = false;
	t->columns.clear();
	t->server_maintained.clear();
	t->binary.clear();
	t->nullable.clear();
	std::sort(columns.begin(), columns.end(), [](const ColumnInfo& a, const ColumnInfo& b) { return a.name < b.name; });
	t->info = std::move(columns);
	for (const auto& c : t->info) {
		if (!c.Writable() || t->maintained.count(c.name)) {
			t->server_maintained.insert(c.name);
			continue;
		}
		t->columns.push_back(c.name);
		if (c.nullable) {
			t->nullable.insert(c.name);
		}
		if (c.Binary()) {
			t->binary.push_back(c.name);
		}
	}
	if (primary_key.empty()) {
		error = fmt::format("{} has no primary key: it cannot be edited through change sets", t->name);
		return false;
	}
	for (const auto& k : primary_key) {
		if (!Has(t->columns, k)) {
			error = fmt::format("{}'s key column {} cannot be written", t->name, k);
			return false;
		}
	}
	t->key = primary_key;
	// what the descriptor names but this table lacks is dropped (an older or newer schema); from the declared
	// descriptor each time, so installing again restores what a newer schema has
	static const std::deque<TableInfo> declared = Build();
	for (const auto& d : declared) {
		if (d.name == t->name) {
			t->refs        = d.refs;
			t->search      = d.search;
			t->label       = d.label;
			t->id_column   = d.id_column;
			t->zone_column = d.zone_column;
		}
	}
	t->refs.erase(std::remove_if(t->refs.begin(), t->refs.end(), [&](const Reference& r) { return !Has(t->columns, r.column); }), t->refs.end());
	t->search.erase(std::remove_if(t->search.begin(), t->search.end(), [&](const std::string& c) { return !Has(t->columns, c); }), t->search.end());
	if (!t->label.empty() && !t->Column(t->label)) {
		t->label.clear();
	}
	if (!t->id_column.empty() && !Has(t->columns, t->id_column)) {
		t->id_column.clear();
	}
	if (!t->zone_column.empty() && !Has(t->columns, t->zone_column)) {
		t->zone_column.clear();
	}
	t->loaded = true;
	return true;
}

bool LoadColumns(DBcore& db, std::string& error)
{
	for (const auto* t : Tables()) {
		if (!t->from_schema) {
			continue;
		}
		const std::string name = t->name;
		auto              r    = db.QueryDatabase(
			fmt::format(
				"SELECT COLUMN_NAME, DATA_TYPE, COLUMN_TYPE, IS_NULLABLE, CHARACTER_SET_NAME, CHARACTER_MAXIMUM_LENGTH, "
				"CHARACTER_OCTET_LENGTH, NUMERIC_PRECISION, NUMERIC_SCALE, COLUMN_DEFAULT, EXTRA FROM "
				"information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = '{}' ORDER BY ORDINAL_POSITION",
				name
			),
			false
		);
		if (!r.Success()) {
			error = fmt::format("the columns of {} could not be read: {}", name, r.ErrorMessage());
			return false;
		}
		const auto opt = [](const char* v) { return v ? std::optional<std::string>(v) : std::nullopt; };
		std::vector<ColumnInfo> cols;
		for (auto row = r.begin(); row != r.end(); ++row) {
			cols.push_back(ColumnFromSchema(
				row[0] ? row[0] : "", row[1] ? row[1] : "", row[2] ? row[2] : "", row[3] ? row[3] : "NO", opt(row[4]),
				opt(row[5]), opt(row[6]), opt(row[7]), opt(row[8]), opt(row[9]), row[10] ? row[10] : ""
			));
		}
		if (cols.empty()) {
			LogInfo("Change sets: table [{}] is not in the content database; it cannot be edited", name);
			continue;
		}
		auto k = db.QueryDatabase(
			fmt::format(
				"SELECT COLUMN_NAME FROM information_schema.KEY_COLUMN_USAGE WHERE TABLE_SCHEMA = DATABASE() AND "
				"TABLE_NAME = '{}' AND CONSTRAINT_NAME = 'PRIMARY' ORDER BY ORDINAL_POSITION",
				name
			),
			false
		);
		if (!k.Success()) {
			error = fmt::format("the primary key of {} could not be read: {}", name, k.ErrorMessage());
			return false;
		}
		std::vector<std::string> pk;
		for (auto row = k.begin(); row != k.end(); ++row) {
			pk.push_back(row[0] ? row[0] : "");
		}
		if (pk.empty()) {
			// No PRIMARY KEY (PEQ's items has only UNIQUE KEY `ID` (`id`)): a unique index whose columns are all NOT NULL
			// names one row just as well. The one with the fewest columns, then by name, so the choice is stable.
			auto u = db.QueryDatabase(
				fmt::format(
					"SELECT s.INDEX_NAME, s.COLUMN_NAME FROM information_schema.STATISTICS s JOIN (SELECT INDEX_NAME FROM "
					"information_schema.STATISTICS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = '{0}' AND NON_UNIQUE = 0 "
					"GROUP BY INDEX_NAME HAVING SUM(NULLABLE = 'YES') = 0 ORDER BY COUNT(*), INDEX_NAME LIMIT 1) i ON "
					"i.INDEX_NAME = s.INDEX_NAME WHERE s.TABLE_SCHEMA = DATABASE() AND s.TABLE_NAME = '{0}' ORDER BY "
					"s.SEQ_IN_INDEX",
					name
				),
				false
			);
			if (!u.Success()) {
				error = fmt::format("the unique keys of {} could not be read: {}", name, u.ErrorMessage());
				return false;
			}
			std::string index;
			for (auto row = u.begin(); row != u.end(); ++row) {
				index = row[0] ? row[0] : "";
				pk.push_back(row[1] ? row[1] : "");
			}
			if (!pk.empty()) {
				LogInfo("Change sets: table [{}] has no primary key; its unique key [{}] names its rows", name, index);
			}
		}
		std::string why;
		if (!InstallColumns(name, std::move(cols), pk, why)) {
			LogWarning("Change sets: {}", why);
		}
	}
	return true;
}

std::vector<std::string> CheckRow(const TableInfo& t, const RowValues& row)
{
	std::vector<std::string> out;
	if (!t.from_schema) {
		return out;
	}
	for (const auto& name : t.columns) {
		const auto* c  = t.Column(name);
		const auto  it = row.find(name);
		if (!c) {
			continue;
		}
		if (it == row.end()) {
			out.push_back(fmt::format("{}.{}: missing", t.name, name));
			continue;
		}
		const auto why = CheckValue(*c, it->second);
		if (!why.empty()) {
			out.push_back(fmt::format("{}.{}: {}", t.name, name, why));
		}
	}
	if (out.empty() && t.check_row) {
		std::vector<std::string> warnings;
		t.check_row(row, out, warnings);
	}
	return out;
}

bool FillRow(const TableInfo& t, const RowValues& given, const std::optional<RowValues>& current, bool insert, RowValues& out, std::string& error)
{
	out = given;
	for (const auto& name : t.columns) {
		if (out.count(name)) {
			continue;
		}
		if (!insert) {
			if (current && current->count(name)) {
				out[name] = current->at(name);
			}
			continue;
		}
		if (Has(t.key, name)) {
			continue; // RowFromRequest takes it from the key
		}
		const auto* c = t.Column(name);
		if (!c || !c->has_default) {
			error = fmt::format("{}.{} has no default: give a value", t.name, name);
			return false;
		}
		out[name] = c->default_value;
	}
	return true;
}

void NormalizeKey(const TableInfo& t, RowValues& key, const std::optional<RowValues>& current)
{
	if (t.document) {
		return;
	}
	for (const auto& k : t.key) {
		auto it = key.find(k);
		if (it == key.end() || !it->second) {
			continue;
		}
		if (current) {
			const auto c = current->find(k);
			if (c != current->end() && c->second) {
				it->second = c->second;
			}
			continue;
		}
		const auto* col = t.Column(k);
		if (!col) {
			continue;
		}
		const auto& d = col->data_type;
		if (d != "tinyint" && d != "smallint" && d != "mediumint" && d != "int" && d != "integer" && d != "bigint") {
			continue;
		}
		const std::string& v = *it->second;
		size_t             i = 0;
		bool               negative = false;
		if (i < v.size() && (v[i] == '+' || v[i] == '-')) {
			negative = v[i] == '-';
			++i;
		}
		if (i == v.size() || v.find_first_not_of("0123456789", i) != std::string::npos) {
			continue; // not an integer: CheckRow refuses it
		}
		while (i + 1 < v.size() && v[i] == '0') {
			++i;
		}
		std::string digits = v.substr(i);
		it->second         = (negative && digits != "0" ? "-" : "") + digits;
	}
}

} // namespace hs::content::changes
