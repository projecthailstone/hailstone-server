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
#include "common/emu_constants.h"
#include "common/classes.h"
#include "common/eqemu_logsys.h"
#include "common/server_reload_types.h"
#include "common/races.h"
#include "common/spdat.h"

#include "fmt/format.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <tuple>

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

Reference Ref(std::string column, std::string table, std::string target = "id", bool zero_is_none = true,
	char list_separator = '\0')
{
	return Reference{std::move(column), std::move(table), std::move(target), zero_is_none, list_separator};
}

Reference CompositeRef(std::vector<std::string> columns, std::string table, std::vector<std::string> targets,
	bool zero_is_none = false)
{
	Reference r;
	r.table        = std::move(table);
	r.zero_is_none = zero_is_none;
	r.columns      = std::move(columns);
	r.targets      = std::move(targets);
	return r;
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

std::string ValueOf(const RowValues& row, const char* column)
{
	const auto it = row.find(column);
	return it != row.end() && it->second ? *it->second : std::string();
}

int64_t CheckedInteger(const RowValues& row, std::vector<std::string>& errors, const char* table,
	const char* key, int64_t low, int64_t high)
{
	const auto value = ValueOf(row, key);
	int64_t n = 0;
	const auto end = value.data() + value.size();
	const auto parsed = std::from_chars(value.data(), end, n);
	if (parsed.ec != std::errc{} || parsed.ptr != end || n < low || n > high) {
		errors.push_back(fmt::format("{}.{}: expected {} to {}", table, key, low, high));
		return 0;
	}
	return n;
}

void StringCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>& warnings)
{
	for (const auto* key : {"type", "id"}) {
		const auto number = CheckedInteger(row, errors, "db_str", key, 0, INT32_MAX);
		if (errors.empty() && ValueOf(row, key) != std::to_string(number))
			errors.emplace_back(fmt::format("db_str.{}: use canonical decimal digits", key));
	}
	const auto value = ValueOf(row, "value");
	if (value.size() > HAILSTONE_CONTENT_MAX_PAYLOAD || !Utf8Length(value) ||
	    value.find_first_not_of(" \t\n") == std::string::npos || value.find_first_of("^\r\0", 0, 3) != std::string::npos)
		errors.emplace_back(fmt::format("db_str.value: use nonblank UTF-8 up to {} bytes without caret, CR or NUL",
			HAILSTONE_CONTENT_MAX_PAYLOAD));
	if (value.find('\n') != std::string::npos)
		warnings.emplace_back("Line breaks work in the content feed. Legacy dbstr_us.txt import reads one line at a time.");
}

void SkillCapCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>&)
{
	const auto class_id = CheckedInteger(row, errors, "skill_caps", "class_id", 0, UINT8_MAX);
	const auto class_file = CheckedInteger(row, errors, "skill_caps", "class_", 0, UINT8_MAX);
	if (class_id != class_file) {
		errors.emplace_back("skill_caps.class_: must match class_id for SkillCaps.txt");
	}
	CheckedInteger(row, errors, "skill_caps", "cap", 0, UINT16_MAX);
}

// Client::ProcessEvolvingItem compares tokens with decimal IDs and reads
// the first token for kill counts. Empty values and leading zeroes cannot match.
bool EvolutionSubtypes(int64_t type, const std::string& text, std::set<uint32_t>& ids)
{
	if (text.empty() || text.size() > 200) return false;
	size_t start = 0;
	for (;;) {
		const auto end = text.find('.', start);
		const auto token = text.substr(start, end - start);
		const auto id = U64Of(token);
		if (!id || *id > UINT32_MAX || token != std::to_string(*id)) return false;
		if (type == 1) return end == std::string::npos && *id <= 3;
		if (type == 2) return end == std::string::npos && *id <= UINT8_MAX;
		if (type == 99) return end == std::string::npos; // inactive rows seeded by the content migration
		if ((type != 3 && type != 4) || !*id || *id > UINT16_MAX || !ids.insert(static_cast<uint32_t>(*id)).second)
			return false;
		if (type == 3 && std::string_view(GetRaceIDName(static_cast<uint16_t>(*id))) == "UNKNOWN RACE") return false;
		if (end == std::string::npos) return true;
		start = end + 1;
	}
}

void EvolutionCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>& warnings)
{
	const auto range = [&](const char* key, int64_t low, int64_t high) {
		return CheckedInteger(row, errors, "items_evolving_details", key, low, high);
	};
	range("id", 1, UINT32_MAX);
	range("item_evo_id", 1, UINT32_MAX);
	range("item_id", 1, UINT32_MAX);
	range("item_evolve_level", 1, INT8_MAX); // ItemInstance::GetEvolveLvl returns int8
	const auto amount = range("required_amount", 0, INT64_MAX);
	const auto type = range("type", 1, 99);
	std::set<uint32_t> ids;
	if (type > 4 && type != 99)
		errors.emplace_back("items_evolving_details.type: use 1–4 or inactive type 99");
	else if (!EvolutionSubtypes(type, ValueOf(row, "sub_type"), ids))
		errors.emplace_back("items_evolving_details.sub_type: expected XP mode 0–3, minimum level 0–255, or distinct dot-separated race or zone IDs");
	if (type == 99 || !amount)
		warnings.emplace_back("This stage does not advance through normal play.");
}

void AuraCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>& warnings)
{
	const auto range = [&](const char* key, int64_t low, int64_t high) {
		return CheckedInteger(row, errors, "auras", key, low, high);
	};
	const auto name = ValueOf(row, "name");
	if (name.size() > 63 || name.find('\0') != std::string::npos || name.find_first_not_of(" \t\r\n") == std::string::npos)
		errors.emplace_back("auras.name: enter nonblank text up to 63 bytes without NUL");
	range("type", 2, INT32_MAX);
	range("spell_id", 2, INT32_MAX);
	range("npc_type", 1, INT32_MAX);
	// GetAuraEntry squares distance and converts seconds to signed milliseconds.
	range("distance", 0, 46340);
	range("duration", 0, INT32_MAX / 1000);
	range("cast_time", -1, INT32_MAX / 1000);
	range("icon", -1, INT32_MAX);
	range("spawn_type", 0, 2);
	if (range("aura_type", 0, 6) == 6)
		warnings.emplace_back("auras.aura_type: scripted auras have no built-in effect handler");
	if (range("movement", 0, 2) == 2)
		warnings.emplace_back("auras.movement: pathing is not implemented");
}

void NpcSpellListCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>&)
{
	const auto id = CheckedInteger(row, errors, "npc_spells", "id", 1, INT32_MAX);
	const auto parent = CheckedInteger(row, errors, "npc_spells", "parent_list", 0, INT32_MAX);
	if (id && id == parent) errors.emplace_back("npc_spells.parent_list: a list cannot inherit itself");
}

void NpcSpellCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>& warnings)
{
	const auto range = [&](const char* key, int64_t low, int64_t high) {
		return CheckedInteger(row, errors, "npc_spells_entries", key, low, high);
	};
	range("id", 1, UINT32_MAX);
	range("npc_spells_id", 1, INT32_MAX);
	range("spellid", 2, INT32_MAX);
	// AICastSpell switches on one spell type, even though callers request a mask.
	const auto type = range("type", 1, SpellType_PreCombatBuffSong);
	if (type & (type - 1)) errors.emplace_back("npc_spells_entries.type: select a single spell type");
	const auto low = range("minlevel", 0, 255);
	const auto high = range("maxlevel", 0, 255);
	if (low > high) errors.emplace_back("npc_spells_entries.maxlevel: below minimum level");
	else if (!high) warnings.emplace_back("A maximum level of zero excludes all positive-level NPCs.");
	// Nullable fields default to zero in the zone repository before narrowing.
	const auto optional = [&](const char* key, int64_t min, int64_t max) {
		const auto it = row.find(key);
		return it != row.end() && it->second ? range(key, min, max) : 0;
	};
	optional("resist_adjust", INT16_MIN, INT16_MAX);
	const auto min_hp = optional("min_hp", 0, 100);
	const auto max_hp = optional("max_hp", 0, 100);
	if (max_hp && min_hp > max_hp) errors.emplace_back("npc_spells_entries.max_hp: below minimum HP");
}

void TaskCheckRow(const char* table, const RowValues& row, std::vector<std::string>& errors)
{
	const auto range = [&](const char* key, int64_t low, int64_t high) {
		const auto it = row.find(key);
		return it == row.end() || !it->second ? int64_t{0} : CheckedInteger(row, errors, table, key, low, high);
	};
	const std::string_view name = table;
	if (name == "tasksets") {
		range("id", 1, 999);
		range("taskid", 0, INT32_MAX); // zero means all enabled
		return;
	}
	if (name == "task_activities") {
		range("taskid", 1, INT32_MAX);
		range("activityid", 0, 19);
		range("req_activity_id", -1, 19);
		range("optional", 0, 1);
		range("step", 0, INT32_MAX);
		range("goalcount", 0, INT32_MAX);
		range("zone_version", -1, INT16_MAX);
		return;
	}
	range("id", 1, INT32_MAX);
	range("type", 0, 2);
	range("enabled", 0, 1);
	range("lock_activity_id", -1, 19);
	const auto low = range("min_level", 0, UINT8_MAX);
	const auto high = range("max_level", 0, UINT8_MAX);
	if (high && low > high) errors.emplace_back("tasks.max_level: below minimum");
	const auto minimum = range("min_players", 0, UINT8_MAX);
	const auto maximum = range("max_players", 0, UINT8_MAX);
	if (maximum && minimum > maximum) errors.emplace_back("tasks.max_players: below minimum");
	if (row.count("title") && ValueOf(row,"title").find_first_not_of(" \t\r\n") == std::string::npos)
		errors.emplace_back("tasks.title: enter a task title");
}

void FactionCheckRow(const char* table, const RowValues& row, std::vector<std::string>& errors)
{
	const auto range = [&](const char* key, int64_t low, int64_t high) {
		return CheckedInteger(row,errors,table,key,low,high);
	};
	const std::string_view name = table;
	if (name == "faction_list" || name == "npc_faction") {
		const bool player = name == "faction_list";
		// The zone indexes a dense array by the largest player faction ID,
		// and stores the UTF-8 faction name in a 50-byte C string.
		range("id",1,player ? INT16_MAX : INT32_MAX);
		const auto label = ValueOf(row,"name");
		if (label.size() > (player ? 49u : 64u) || label.find_first_not_of(" ") == std::string::npos ||
		    std::any_of(label.begin(),label.end(),[](unsigned char c) { return c < 32 || c == 127; }))
			errors.push_back(fmt::format("{}.name: enter a nonblank name up to {} bytes",table,player ? 49 : 64));
		if (player) range("base",INT16_MIN,INT16_MAX);
		else {
			range("primaryfaction",0,INT16_MAX);
			range("ignore_primary_assist",0,1);
		}
	} else if (name == "faction_base_data") {
		range("client_faction_id",1,INT16_MAX);
		const auto low = row.count("min") && row.at("min") ? range("min",INT16_MIN,INT16_MAX) : INT16_MIN;
		const auto high = row.count("max") && row.at("max") ? range("max",INT16_MIN,INT16_MAX) : INT16_MAX;
		for (const auto* key : {"unk_hero1","unk_hero2","unk_hero3"})
			if (row.count(key) && row.at(key)) range(key,INT16_MIN,INT16_MAX);
		if (low > high)
			errors.emplace_back("faction_base_data.max: below minimum");
	} else if (name == "faction_list_mod") {
		range("id",1,UINT32_MAX);
		range("faction_id",1,INT16_MAX);
		range("mod",INT16_MIN,INT16_MAX);
		// GetFactionData looks up exact lowercase keys like c1, r128 and d201.
		const auto key = ValueOf(row,"mod_name");
		uint32_t id = 0;
		const auto end = key.data()+key.size();
		if (key.size() < 2 || (key[0] != 'c' && key[0] != 'd' && key[0] != 'r') || key[1] == '0' ||
		    key.find_first_not_of("0123456789",1) != std::string::npos ||
		    std::from_chars(key.data()+1,end,id).ec != std::errc{} || id > (key[0]=='c' ? UINT8_MAX : UINT16_MAX))
			errors.emplace_back("faction_list_mod.mod_name: use c1–c255, r1–r65535 or d1–d65535");
	} else if (name == "npc_faction_entries") {
		range("npc_faction_id",1,INT32_MAX);
		range("faction_id",1,INT16_MAX);
		range("value",-INT32_MAX,INT32_MAX); // quest rewards may take the absolute value
		range("npc_value",INT8_MIN,INT8_MAX);
		range("temp",0,3);
	} else if (name == "faction_association") {
		range("id",1,INT16_MAX);
		for (int i = 1; i <= 10; ++i) {
			const auto key = "id_" + std::to_string(i);
			if (row.count(key) && row.at(key)) range(key.c_str(),0,INT16_MAX);
		}
	}
}

void LootCheckRow(const char* table, const RowValues& row, std::vector<std::string>& errors,
                  std::vector<std::string>& warnings)
{
	const auto range = [&](const char* key, int64_t low, int64_t high, int64_t fallback = 0) {
		const auto it = row.find(key);
		return it == row.end() || !it->second ? fallback : CheckedInteger(row,errors,table,key,low,high);
	};
	const auto chance = [&](const char* key, double max) {
		if (!row.count(key) || !row.at(key)) return;
		const auto& text = *row.at(key);
		double value = 0;
		const auto end = text.data() + text.size();
		const auto parsed = std::from_chars(text.data(),end,value);
		if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(value) || value < 0 || value > max)
			errors.push_back(fmt::format("{}.{}: expected a number from 0 to {}",table,key,max));
	};
	const std::string_view name = table;
	if (name == "loottable" || name == "lootdrop") {
		CheckedInteger(row,errors,table,"id",1,UINT32_MAX);
		if (name == "loottable") {
			const auto low = range("mincash",0,UINT32_MAX);
			const auto high = range("maxcash",0,UINT32_MAX);
			const auto avg = range("avgcoin",0,UINT32_MAX);
			if (low > high) warnings.emplace_back("The zone will swap the minimum and maximum cash.");
			if (avg && (avg < std::min(low,high) || avg > std::max(low,high)))
				warnings.emplace_back("The zone ignores an average outside the cash range.");
		}
	} else {
		CheckedInteger(row,errors,table,"lootdrop_id",1,UINT32_MAX);
		range("multiplier",0,UINT8_MAX);
		if (name == "loottable_entries") {
			CheckedInteger(row,errors,table,"loottable_id",1,UINT32_MAX);
			chance("probability",100);
			const auto limit = range("droplimit",0,UINT8_MAX);
			const auto minimum = range("mindrop",0,UINT8_MAX);
			if (limit < minimum) warnings.emplace_back("The zone raises the drop limit to the minimum.");
			return;
		}
		CheckedInteger(row,errors,table,"item_id",1,INT32_MAX);
		// NPC::AddLootDrop passes charges to SharedDatabase::CreateItem as int16.
		range("item_charges",0,INT16_MAX);
		range("equip_item",0,1);
		// Item chances can be weights greater than 100. LootChance also
		// converts them to signed hundredths before the formula runs.
		chance("chance",9e16);
		chance("disabled_chance",100);
		for (const auto& [min,max] : {std::pair{"npc_min_level","npc_max_level"},
		                             std::pair{"trivial_min_level","trivial_max_level"}}) {
			const auto low = range(min,0,UINT16_MAX), high = range(max,0,UINT16_MAX);
			if (high && low > high) errors.push_back(fmt::format("{}.{}: below minimum level",table,max));
		}
	}
	const auto low = range("min_expansion",-1,INT8_MAX,-1), high = range("max_expansion",-1,INT8_MAX,-1);
	if (high != -1 && low > high) errors.push_back(fmt::format("{}.max_expansion: below minimum expansion",table));
}

bool GlobalLootFilter(const std::string& text, uint64_t maximum, bool race)
{
	if (text.empty()) return true;
	std::set<uint64_t> ids;
	size_t start = 0;
	for (;;) {
		const auto end = text.find('|', start);
		const auto token = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
		const auto id = U64Of(token);
		if (!id || *id > maximum || token != std::to_string(*id) || !ids.insert(*id).second) return false;
		if (race) {
			const auto* name = GetRaceIDName(static_cast<uint16_t>(*id));
			if (std::string_view(name) == "UNK" || std::string_view(name) == "UNKNOWN RACE") return false;
		}
		if (end == std::string::npos) return true;
		start = end + 1;
	}
}

void GlobalLootCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>&)
{
	const auto range = [&](const char* key, int64_t low, int64_t high) {
		return CheckedInteger(row, errors, "global_loot", key, low, high);
	};
	const auto optional = [&](const char* key, int64_t low, int64_t high) {
		const auto it = row.find(key);
		return it == row.end() || !it->second ? int64_t{0} : range(key, low, high);
	};
	range("id", 1, INT32_MAX);
	range("loottable_id", 1, INT32_MAX);
	range("enabled", 0, 1);
	optional("rare", 0, 1);
	optional("raid", 0, 1);
	optional("hot_zone", 0, 1);
	const auto min_level = optional("min_level", 0, UINT8_MAX);
	const auto max_level = optional("max_level", 0, UINT8_MAX);
	if (min_level && max_level && min_level > max_level)
		errors.emplace_back("global_loot.max_level: below minimum level");
	for (const auto& [key, maximum, is_race] : {
		std::tuple<const char*, uint64_t, bool>{"race", UINT16_MAX, true},
		{"class", UINT8_MAX, false}, {"bodytype", UINT8_MAX, false}, {"zone", INT32_MAX, false},
	}) {
		const auto it = row.find(key);
		if (it != row.end() && it->second && !GlobalLootFilter(*it->second, maximum, is_race))
			errors.push_back(fmt::format("global_loot.{}: use distinct canonical decimal IDs separated by |", key));
	}
}

bool StartingItemFilter(const std::string& text, uint64_t maximum, bool race, bool player_class)
{
	if (text.empty()) return true;
	std::set<uint64_t> ids;
	size_t start = 0;
	for (;;) {
		const auto end = text.find('|', start);
		const auto token = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
		const auto id = U64Of(token);
		if (!id || *id > maximum || token != std::to_string(*id) || !ids.insert(*id).second) return false;
		if (*id == 0 && (start != 0 || end != std::string::npos)) return false;
		if (race && *id) {
			const auto* name = GetRaceIDName(static_cast<uint16_t>(*id));
			if (std::string_view(name) == "UNK" || std::string_view(name) == "UNKNOWN RACE") return false;
		}
		if (player_class && *id && (*id > Class::Berserker || std::string_view(GetClassIDName(static_cast<uint8_t>(*id))) == "Unknown"))
			return false;
		if (end == std::string::npos) return true;
		start = end + 1;
	}
}

void StartingItemsCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>&)
{
	const auto range = [&](const char* key, int64_t low, int64_t high) {
		return CheckedInteger(row, errors, "starting_items", key, low, high);
	};
	range("id", 1, UINT32_MAX);
	range("item_id", 1, UINT32_MAX);
	range("item_charges", 0, UINT8_MAX);
	for (const auto* key : {"augment_one", "augment_two", "augment_three", "augment_four", "augment_five", "augment_six"})
		if (row.count(key)) range(key, 0, UINT32_MAX);
	for (const auto& [key, maximum, race, player_class] : {
		std::tuple<const char*, uint64_t, bool, bool>{"class_list", Class::Berserker, false, true},
		{"race_list", UINT16_MAX, true, false}, {"deity_list", UINT16_MAX, false, false}, {"zone_id_list", UINT16_MAX, false, false},
	}) {
		const auto it = row.find(key);
		if (it != row.end() && it->second && !StartingItemFilter(*it->second, maximum, race, player_class))
			errors.push_back(fmt::format("starting_items.{}: use distinct canonical decimal IDs separated by |; 0 must be alone", key));
	}
	const auto min_expansion = range("min_expansion", -1, INT8_MAX);
	const auto max_expansion = range("max_expansion", -1, INT8_MAX);
	if (max_expansion != -1 && min_expansion > max_expansion)
		errors.emplace_back("starting_items.max_expansion: below minimum expansion");
}

void MerchantCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>& warnings)
{
	const auto range = [&](const char* key, int64_t low, int64_t high) {
		return CheckedInteger(row, errors, "merchantlist", key, low, high);
	};
	range("merchantid", 1, INT32_MAX);
	// SendItemPacket uses slot - 1. MerchantList stores level_required as int8.
	range("slot", 1, EQ::invtype::MERCHANT_SIZE);
	range("item", 1, INT32_MAX);
	const auto optional = [&](const char* key, int64_t low, int64_t high, int64_t fallback) {
		const auto it = row.find(key);
		return it == row.end() || !it->second ? fallback : range(key, low, high);
	};
	optional("faction_required", INT16_MIN, INT16_MAX, -100);
	optional("level_required", 0, INT8_MAX, 0);
	const auto min_status = optional("min_status", 0, UINT8_MAX, 0);
	const auto max_status = optional("max_status", 0, UINT8_MAX, 255);
	if (max_status < min_status) errors.emplace_back("merchantlist.max_status: below minimum status");
	optional("alt_currency_cost", 0, UINT16_MAX, 0);
	if (!optional("classes_required", INT32_MIN, INT32_MAX, 65535))
		warnings.emplace_back("A zero class mask excludes all classes.");
	if (!optional("probability", 0, 100, 100))
		warnings.emplace_back("A zero probability prevents this item from appearing.");
	optional("bucket_comparison", ComparisonType::Equal, ComparisonType::NotBetween, 0);
	if (ValueOf(row,"bucket_name").empty() != ValueOf(row,"bucket_value").empty())
		errors.emplace_back("merchantlist: set both bucket name and value or leave both empty");
	const auto low = optional("min_expansion", -1, INT8_MAX, -1);
	const auto high = optional("max_expansion", -1, INT8_MAX, -1);
	if (high != -1 && low > high) errors.emplace_back("merchantlist.max_expansion: below minimum expansion");
}

void SpawnEntryCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>& warnings)
{
	// GetNPCType rolls on the sum of eligible weights. Existing weights can exceed 100.
	const auto weight = CheckedInteger(row, errors, "spawnentry", "chance", 0, INT16_MAX);
	if (!weight) warnings.emplace_back("A spawn entry with zero weight cannot be selected.");
	if (row.count("condition_value_filter"))
		CheckedInteger(row, errors, "spawnentry", "condition_value_filter", 0, UINT16_MAX);
	if (row.count("min_time") && row.count("max_time")) {
		const auto start = CheckedInteger(row, errors, "spawnentry", "min_time", 0, 24);
		const auto end = CheckedInteger(row, errors, "spawnentry", "max_time", 0, 24);
		if ((!start) != (!end))
			errors.emplace_back("spawnentry: set both hours to 1–24 or both to zero to disable the time restriction");
	}
}

void ZoneCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>&)
{
	const auto number = [&](const char* key, int64_t low, int64_t high) {
		return row.count(key) && row.at(key) ? CheckedInteger(row, errors, "zone", key, low, high) : int64_t{-1};
	};
	number("zoneidnumber", 1, INT32_MAX);
	number("version", 0, UINT8_MAX);
	const auto low  = number("min_level", 0, UINT8_MAX);
	const auto high = number("max_level", 0, UINT8_MAX);
	if (low >= 0 && high >= 0 && low > high) {
		errors.emplace_back("zone.max_level: below minimum level");
	}
	const auto name = ValueOf(row, "short_name");
	if (name.empty() || name.size() > 32 || name.find_first_not_of(
		"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos) {
		errors.emplace_back("zone.short_name: use 1 to 32 letters, digits or underscores");
	}
}

void GridCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>&)
{
	// NPC::AssignWaypoints ignores grid_id == 0 and uses negative grid IDs for quest pauses.
	CheckedInteger(row, errors, "grid", "id", 1, INT32_MAX);
	CheckedInteger(row, errors, "grid", "zoneid", 1, INT32_MAX);
	// zone/common.h: GridCircular (0) through GridRandomPath (9); SetWaypointPause handles pause types 0..2.
	if (row.count("type")) {
		CheckedInteger(row, errors, "grid", "type", 0, 9);
	}
	if (row.count("type2")) {
		CheckedInteger(row, errors, "grid", "type2", 0, 2);
	}
}

void GridEntryCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>&)
{
	CheckedInteger(row, errors, "grid_entries", "zoneid", 1, INT32_MAX);
	CheckedInteger(row, errors, "grid_entries", "gridid", 1, INT32_MAX);
	CheckedInteger(row, errors, "grid_entries", "number", 0, INT32_MAX);
	// NPC::SetWaypointPause multiplies pause seconds by 1000 into signed milliseconds; -1 excludes random selection.
	if (row.count("pause")) {
		CheckedInteger(row, errors, "grid_entries", "pause", -1, INT32_MAX / 1000);
	}
	if (row.count("centerpoint")) {
		CheckedInteger(row, errors, "grid_entries", "centerpoint", 0, 1);
	}
	if (const auto it = row.find("heading"); it != row.end() && it->second) {
		const auto& text = *it->second;
		char*       end  = nullptr;
		const double heading = text.empty() || std::isspace(static_cast<unsigned char>(text[0]))
			? std::nan("")
			: std::strtod(text.c_str(), &end);
		if (!end || *end != '\0' || !std::isfinite(heading) || heading < -1.0 || heading > 512.0) {
			errors.emplace_back("grid_entries.heading: expected a number from -1 to 512");
		}
	}
}

void BotSpellCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>&)
{
	const auto range = [&](const char* key, int64_t low, int64_t high) {
		return CheckedInteger(row, errors, "bot_spells_entries", key, low, high);
	};
	range("id", 1, UINT32_MAX);
	range("npc_spells_id", 1, INT32_MAX); // custom parent lists can be outside the class range
	range("spell_id", 2, INT32_MAX);
	const auto type = range("type", 0, BotSpellTypes::DISCIPLINE_END);
	// The depart and discipline commands also consume entries outside IsValidBotSpellType.
	if ((type > BotSpellTypes::END && type < BotSpellTypes::Teleport) ||
	    (type > BotSpellTypes::COMMANDED_END && type < BotSpellTypes::DISCIPLINE_START)) {
		errors.emplace_back("bot_spells_entries.type: unsupported bot spell type");
	}
	const auto min_level = range("minlevel", 0, 255);
	const auto max_level = range("maxlevel", 0, 255);
	if (min_level > max_level) errors.emplace_back("bot_spells_entries.maxlevel: below minimum level");
	const auto min_hp = range("min_hp", 0, 100);
	const auto max_hp = range("max_hp", 0, 100);
	if (max_hp && min_hp > max_hp) errors.emplace_back("bot_spells_entries.max_hp: below minimum HP");
	range("resist_adjust", INT16_MIN, INT16_MAX); // narrowed in DBbotspells_entries_Struct
	range("bucket_comparison", 0, 9);
	if (ValueOf(row, "bucket_name").empty() != ValueOf(row, "bucket_value").empty()) {
		errors.emplace_back("bot_spells_entries.bucket_name: provide both bucket name and value or neither");
	}
}

void RecipeCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>&)
{
	const auto id = U64Of(ValueOf(row, "id"));
	if (!id || !*id || *id > INT32_MAX) errors.emplace_back("tradeskill_recipe.id: expected a positive 32-bit ID");
	if (ValueOf(row, "name").find_first_not_of(" \t\r\n") == std::string::npos) {
		errors.emplace_back("tradeskill_recipe.name: enter a recipe name");
	}
	// The combine code indexes skill arrays. Only the recipe skills offered
	// by the editor are valid here. Preserve legacy learning flags 5 and 6.
	if (row.count("tradeskill")) {
		switch (U64Of(ValueOf(row, "tradeskill")).value_or(0)) {
		case 55: case 56: case 57: case 58: case 59: case 60: case 61:
		case 63: case 64: case 65: case 68: case 69: case 75: break;
		default: errors.emplace_back("tradeskill_recipe.tradeskill: choose a tradeskill");
		}
	}
	if (row.count("must_learn")) {
		const auto flags = U64Of(ValueOf(row, "must_learn")).value_or(64);
		if (flags > 63 || (flags & 15) > 6 || (flags & 15) == 3 || (flags & 15) == 4)
			errors.emplace_back("tradeskill_recipe.must_learn: unsupported learning flags");
	}
	for (const char* key : {"enabled", "quest", "nofail", "replace_container"}) {
		if (row.count(key) && U64Of(ValueOf(row, key)).value_or(2) > 1) {
			errors.push_back(fmt::format("tradeskill_recipe.{}: expected 0 or 1", key));
		}
	}
}

void RecipeEntryCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>&)
{
	const auto number = [&](const char* key, uint64_t min, uint64_t max) {
		const auto value = U64Of(ValueOf(row, key));
		if (!value || *value < min || *value > max) {
			errors.push_back(fmt::format("tradeskill_recipe_entries.{}: expected {} to {}", key, min, max));
			return uint64_t{0};
		}
		return *value;
	};
	number("id", 1, INT32_MAX);
	number("recipe_id", 1, INT32_MAX);
	const auto container = number("iscontainer", 0, 1);
	// World containers use an unsigned byte type, including zero.
	number("item_id", container ? 0 : 1, INT32_MAX);
	const auto counts = number("componentcount", 0, 10) + number("successcount", 0, 127) +
		number("failcount", 0, 127) + number("salvagecount", 0, 127);
	if (container && counts) errors.emplace_back("tradeskill_recipe_entries.iscontainer: put components and results on separate rows");
	if (!container && !counts) errors.emplace_back("tradeskill_recipe_entries.componentcount: enter a quantity or select a container");
}

void EmoteCheckRow(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>&)
{
	auto range = [&](const char* column, uint64_t low, uint64_t high) {
		const auto value = U64Of(ValueOf(row, column));
		if (!value || *value < low || *value > high) {
			errors.push_back(fmt::format("npc_emotes.{}: expected {} to {}", column, low, high));
		}
	};
	// The repository reads a signed row ID and an unsigned group ID. Group zero disables emotes.
	range("id", 1, INT32_MAX);
	range("emoteid", 1, UINT32_MAX);
	range("event_", 0, 8); // EQ::constants::EmoteEventTypes
	range("type", 0, 3);   // EQ::constants::EmoteTypes
	const auto text = ValueOf(row, "text");
	// Zone::LoadNPCEmotes copies into NPC_Emote_Struct::text[515], including the terminator.
	if (text.size() > 514 || text.find('\0') != std::string::npos || text.find_first_not_of(" \t\r\n\v\f") == std::string::npos) {
		errors.emplace_back("npc_emotes.text: enter nonblank text up to 514 bytes without NUL");
	}
}

// ---- The client policy's rows (slice M6b) ----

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
	auto emotes = Reloads("npc_emotes", "npcs", "text", {"text", "emoteid", "id"}, 10, ServerReload::NPCEmotes);
	emotes.check_row = &EmoteCheckRow;
	t.push_back(std::move(emotes));
	auto lists = Reloads("npc_spells", "npcs", "name", {"name", "id"}, 15, ServerReload::NPCSpells, {Ref("parent_list", "npc_spells")});
	lists.check_row = &NpcSpellListCheckRow;
	t.push_back(std::move(lists));
	auto entries = Reloads("npc_spells_entries", "npcs", "", {"npc_spells_id", "spellid"}, 20, ServerReload::NPCSpells, {
		Ref("npc_spells_id", "npc_spells", "id", false), Ref("spellid", "spells_new", "id", false),
	});
	entries.check_row = &NpcSpellCheckRow;
	t.push_back(std::move(entries));

	auto bot_spells = Reloads("bot_spells_entries", "bots", "spell_id", {"id", "npc_spells_id", "spell_id"},
		20, ServerReload::NPCSpells, {
			Ref("npc_spells_id", "npc_spells", "id", false), Ref("spell_id", "spells_new", "id", false),
		});
	bot_spells.check_row = &BotSpellCheckRow;
	t.push_back(std::move(bot_spells));

	// The feed and history use type:id even on the default id,type primary key.
	auto strings = Content("db_str", "strings", "value", {"id", "value"}, 5, Live::Feed);
	strings.journal_domain = kDomainStrings;
	strings.journal_key = {"type", "id"};
	strings.check_row = &StringCheckRow;
	t.push_back(std::move(strings));

	// Spells, items: journaled (the feed, the registry's segments built by world's adopt)
	auto spells           = Content("spells_new", "spells", "name", {"name", "id"}, 10, Live::Feed);
	spells.journal_domain = kDomainSpells;
	t.push_back(std::move(spells));
	// Base data already has a client content-feed domain and a history key of level:class.
	auto base_data = Content("base_data", "characters", "", {"level", "class"}, 5, Live::Feed);
	base_data.journal_domain = kDomainBaseData;
	base_data.journal_key = {"level", "class"};
	t.push_back(std::move(base_data));
	// One journal entry carries every level for a class and skill. The physical table key remains its row id.
	auto skill_caps = Content("skill_caps", "skills", "", {"class_id", "skill_id", "level"}, 20, Live::Feed);
	skill_caps.journal_domain = kDomainSkillCaps;
	skill_caps.journal_key = {"class_id", "skill_id"};
	skill_caps.journal_grouped = true;
	skill_caps.check_row = &SkillCapCheckRow;
	t.push_back(std::move(skill_caps));
	// Server-only domain 17: world builds damage-shield types with the registry and never transfers them to clients.
	auto damage_shields = Content("damageshieldtypes", "spells", "type", {"spellid"}, 20, Live::Feed, {
		Ref("spellid", "spells_new", "id", false),
	});
	damage_shields.journal_domain = kDomainSpellServer;
	damage_shields.journal_key = {"spellid"};
	t.push_back(std::move(damage_shields));
	// Horse::GetHorseType caches each spell's horse type in a zone-thread map with no invalidation path.
	auto horses = Content("horses", "spells", "filename", {"filename", "id"}, 30, Live::ZoneBoot);
	horses.editable = false;
	horses.read_only_why = "Zone threads cache horse types by spell filename; restart the affected zone to apply table changes.";
	t.push_back(std::move(horses));
	// These rows determine new-character spawn and bind positions; inspect them until coordinate/floor validation exists.
	auto start_zones = Content("start_zones", "characters", "player_choice",
		{"player_choice", "player_class", "player_deity", "player_race"}, 30, Live::OnDemand, {
			Ref("zone_id", "zone", "zoneidnumber", false), Ref("bind_id", "zone", "zoneidnumber"),
		});
	start_zones.editable = false;
	start_zones.read_only_why = "Starting locations need zone-floor and character-combination validation before editing.";
	t.push_back(std::move(start_zones));
	// SharedDatabase::SetStartingItems queries this table when creating a character. Zone IDs are a pipe-delimited
	// filter, so the change-set reference checker must validate each token and protect zone deletions.
	auto starting_items = Content("starting_items", "characters", "item_id", {"id", "item_id", "class_list", "race_list"},
		20, Live::OnDemand, {Ref("item_id", "items", "id", false)});
	for (const auto* column : {"augment_one", "augment_two", "augment_three", "augment_four", "augment_five", "augment_six"})
		starting_items.refs.push_back(Ref(column, "items"));
	starting_items.refs.push_back(Ref("zone_id_list", "zone", "zoneidnumber", true, '|'));
	starting_items.check_row = &StartingItemsCheckRow;
	t.push_back(std::move(starting_items));
	auto items            = Content("items", "items", "Name", {"Name", "id"}, 10, Live::Feed);
	items.journal_domain  = kDomainItems;
	for (int i = 1; i <= 4; ++i) items.refs.push_back(Ref("factionmod" + std::to_string(i),"faction_list"));
	t.push_back(std::move(items));
	// ZoneThreadMain builds a thread-local cache keyed by item ID. No live reload exists.
	auto evolution = Content("items_evolving_details", "items", "item_id", {"id", "item_evo_id", "item_id"},
		20, Live::ZoneBoot, {Ref("item_id", "items", "id", false)});
	evolution.check_row = &EvolutionCheckRow;
	t.push_back(std::move(evolution));
	// Blocked spells are cached per zone when that zone boots.
	t.push_back(Content("blocked_spells", "spells", "message", {"spellid", "zoneid", "id"}, 30, Live::ZoneBoot, {
		Ref("spellid", "spells_new"), Ref("zoneid", "zone", "zoneidnumber", false),
	}));
	// Books are looked up from the content database when a client requests one.
	t.push_back(Content("books", "items", "name", {"name", "id"}, 30, Live::OnDemand));
	// Fishing and forage entries are queried when a player performs those actions; zoneid 0 is global.
	auto fishing = Content("fishing", "gathering", "id", {"id", "zoneid", "Itemid"}, 40, Live::OnDemand, {
		Ref("zoneid", "zone", "zoneidnumber"), Ref("Itemid", "items", "id", false), Ref("npc_id", "npc_types"),
	});
	t.push_back(std::move(fishing));
	auto forage = Content("forage", "gathering", "id", {"id", "zoneid", "Itemid"}, 40, Live::OnDemand, {
		Ref("zoneid", "zone", "zoneidnumber"), Ref("Itemid", "items", "id", false),
	});
	t.push_back(std::move(forage));

	// ZoneDatabase::GetAuraEntry reads the definition on each new cast.
	auto aura = Content("auras", "auras", "name", {"type", "name", "npc_type", "spell_id"}, 40, Live::OnDemand, {
		Ref("type", "spells_new", "id", false), Ref("spell_id", "spells_new", "id", false),
		Ref("npc_type", "npc_types", "id", false),
	});
	aura.check_row = &AuraCheckRow;
	t.push_back(std::move(aura));

	auto recipe = Content("tradeskill_recipe", "tradeskills", "name", {"name", "id", "tradeskill"}, 20, Live::OnDemand,
		{Ref("learned_by_item_id", "items")});
	recipe.check_row = &RecipeCheckRow;
	t.push_back(std::move(recipe));
	// Container IDs can name a world object type. Check non-container items after all draft writes.
	auto entry_row = Content("tradeskill_recipe_entries", "tradeskills", "item_id", {"recipe_id", "item_id", "id"},
		30, Live::OnDemand, {Ref("recipe_id", "tradeskill_recipe", "id", false)});
	entry_row.check_row = &RecipeEntryCheckRow;
	t.push_back(std::move(entry_row));

	auto currency = Reloads("alternate_currency", "currencies", "item_id", {"id", "item_id"}, 20,
		ServerReload::AlternateCurrencies, {Ref("item_id", "items", "id", false)});
	currency.editable = false;
	currency.read_only_why = "Currency IDs are tied to player balances. Definitions are available for inspection only.";
	t.push_back(std::move(currency));

	// Publication runs the zone's achievement loader over the whole graph (hs-control/changesets.cpp
	// CheckAchievementChanges). Changing a definition's version can reset progress (reset_on_version_change).
	t.push_back(Reloads("achievement_categories", "achievements", "name", {"id", "name", "parent_id"},
		10, ServerReload::Achievements, {Ref("parent_id", "achievement_categories")}));
	t.push_back(Reloads("achievements", "achievements", "name", {"id", "name", "description"},
		10, ServerReload::Achievements));
	t.push_back(Reloads("achievement_category_associations", "achievements", "display_text",
		{"category_id", "achievement_id", "display_text"}, 20, ServerReload::Achievements, {
			Ref("category_id", "achievement_categories", "id", false), Ref("achievement_id", "achievements", "id", false),
		}));
	t.push_back(Reloads("achievement_associations", "achievements", "", {"component_id"},
		10, ServerReload::Achievements));
	t.push_back(Reloads("achievement_components", "achievements", "name", {"achievement_id", "component_id", "name"},
		20, ServerReload::Achievements, {Ref("achievement_id", "achievements", "id", false)}));
	t.push_back(Reloads("achievement_criteria", "achievements", "", {"id", "achievement_id", "component_id", "target_id"},
		30, ServerReload::Achievements, {Ref("achievement_id", "achievements", "id", false)}));
	t.push_back(Reloads("achievement_cast_requirements", "achievements", "", {"restriction_id", "achievement_id"},
		20, ServerReload::Achievements, {Ref("achievement_id", "achievements", "id", false)}));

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
	auto loot_tables = Reloads("loottable", "loot", "name", {"name", "id"}, 10, ServerReload::Loot);
	loot_tables.check_row = [](const auto& r, auto& e, auto& w) { LootCheckRow("loottable",r,e,w); };
	t.push_back(std::move(loot_tables));
	auto drops = Reloads("lootdrop", "loot", "name", {"name", "id"}, 10, ServerReload::Loot);
	drops.check_row = [](const auto& r, auto& e, auto& w) { LootCheckRow("lootdrop",r,e,w); };
	t.push_back(std::move(drops));
	auto links = Reloads("loottable_entries", "loot", "", {"loottable_id", "lootdrop_id"}, 20, ServerReload::Loot, {
		Ref("loottable_id", "loottable", "id", false), Ref("lootdrop_id", "lootdrop", "id", false),
	});
	links.check_row = [](const auto& r, auto& e, auto& w) { LootCheckRow("loottable_entries",r,e,w); };
	t.push_back(std::move(links));
	auto drop_items = Reloads("lootdrop_entries", "loot", "", {"lootdrop_id", "item_id"}, 20, ServerReload::Loot, {
		Ref("lootdrop_id", "lootdrop", "id", false), Ref("item_id", "items", "id", false),
	});
	drop_items.check_row = [](const auto& r, auto& e, auto& w) { LootCheckRow("lootdrop_entries",r,e,w); };
	t.push_back(std::move(drop_items));
	// Global loot is snapshotted by each zone at boot; the descriptor warns editors to restart zones.
	auto global_loot = Content("global_loot", "loot", "description", {"description", "id"}, 30, Live::ZoneBoot, {
		Ref("loottable_id", "loottable", "id", false),
	});
	global_loot.check_row = &GlobalLootCheckRow;
	t.push_back(std::move(global_loot));

	// Merchants
	auto merchants = Reloads("merchantlist", "merchants", "", {"merchantid", "item"}, 20, ServerReload::Merchants, {
		Ref("item", "items", "id", false),
	});
	merchants.check_row = &MerchantCheckRow;
	t.push_back(std::move(merchants));

	// Factions
	auto player_factions = Reloads("faction_list", "factions", "name", {"name", "id"}, 10, ServerReload::Factions);
	player_factions.check_row = [](const auto& r, auto& e, auto&) { FactionCheckRow("faction_list",r,e); };
	t.push_back(std::move(player_factions));
	auto bounds = Reloads("faction_base_data", "factions", "", {"client_faction_id"}, 20, ServerReload::Factions, {
		Ref("client_faction_id", "faction_list", "id", false),
	});
	bounds.check_row = [](const auto& r, auto& e, auto&) { FactionCheckRow("faction_base_data",r,e); };
	t.push_back(std::move(bounds));
	auto mods = Reloads("faction_list_mod", "factions", "mod_name", {"mod_name", "faction_id"}, 20, ServerReload::Factions, {
		Ref("faction_id", "faction_list", "id", false),
	});
	mods.check_row = [](const auto& r, auto& e, auto&) { FactionCheckRow("faction_list_mod",r,e); };
	t.push_back(std::move(mods));
	auto npc_factions = Reloads("npc_faction", "factions", "name", {"name", "id"}, 15, ServerReload::Factions, {
		Ref("primaryfaction", "faction_list"),
	});
	npc_factions.check_row = [](const auto& r, auto& e, auto&) { FactionCheckRow("npc_faction",r,e); };
	t.push_back(std::move(npc_factions));
	auto standings = Reloads("npc_faction_entries", "factions", "", {"npc_faction_id", "faction_id"}, 20, ServerReload::Factions, {
		Ref("npc_faction_id", "npc_faction", "id", false), Ref("faction_id", "faction_list", "id", false),
	});
	standings.check_row = [](const auto& r, auto& e, auto&) { FactionCheckRow("npc_faction_entries",r,e); };
	t.push_back(std::move(standings));
	auto associations = Reloads("faction_association", "factions", "", {"id"}, 20, ServerReload::Factions, {
		Ref("id", "faction_list", "id", false)
	});
	for (int i = 1; i <= 10; ++i) associations.refs.push_back(Ref("id_" + std::to_string(i),"faction_list"));
	associations.check_row = [](const auto& r, auto& e, auto&) { FactionCheckRow("faction_association",r,e); };
	t.push_back(std::move(associations));

	// Task sets also permit taskid zero as the all-enabled marker.
	auto tasks = Reloads("tasks", "tasks", "title", {"title", "id"}, 10, ServerReload::Tasks);
	tasks.check_row = [](const auto& r, auto& e, auto&) { TaskCheckRow("tasks",r,e); };
	t.push_back(std::move(tasks));
	auto activities = Reloads("task_activities", "tasks", "", {"taskid"}, 20, ServerReload::Tasks,
	                         {Ref("taskid", "tasks", "id", false)});
	activities.check_row = [](const auto& r, auto& e, auto&) { TaskCheckRow("task_activities",r,e); };
	t.push_back(std::move(activities));
	auto sets = Reloads("tasksets", "tasks", "", {"id", "taskid"}, 20, ServerReload::Tasks, {Ref("taskid", "tasks")});
	sets.check_row = [](const auto& r, auto& e, auto&) { TaskCheckRow("tasksets",r,e); };
	t.push_back(std::move(sets));

	// Spawns: groups re-read (next respawn); spawn points at a repop of their zone, or the zone's next boot
	auto group      = Content("spawngroup", "spawns", "name", {"name", "id"}, 10, Live::SpawnGroups);
	group.id_column = "id";
	t.push_back(std::move(group));
	auto entry      = Content("spawnentry", "spawns", "", {"spawngroupID", "npcID"}, 40, Live::SpawnGroups, {
		Ref("spawngroupID", "spawngroup", "id", false), Ref("npcID", "npc_types", "id", false),
	});
	entry.id_column = "spawngroupID";
	entry.check_row = &SpawnEntryCheckRow;
	t.push_back(std::move(entry));
	// Zones cache grids and their waypoint entries during startup.
	auto grid = Content("grid", "spawns", "id", {"id", "zoneid"}, 20, Live::ZoneBoot, {
		Ref("zoneid", "zone", "zoneidnumber", false),
	});
	grid.check_row = &GridCheckRow;
	t.push_back(std::move(grid));
	auto grid_entries = Content("grid_entries", "spawns", "number", {"zoneid", "gridid", "number"}, 30,
		Live::ZoneBoot, {
			Ref("zoneid", "zone", "zoneidnumber", false),
			CompositeRef({"zoneid", "gridid"}, "grid", {"zoneid", "id"}, false),
		});
	grid_entries.check_row = &GridEntryCheckRow;
	t.push_back(std::move(grid_entries));
	// Zone construction reads its graveyard row once for the lifetime of the zone.
	auto graveyard = Content("graveyard", "zones", "id", {"id", "zone_id"}, 10, Live::ZoneBoot, {
		Ref("zone_id", "zone", "zoneidnumber", false),
	});
	t.push_back(std::move(graveyard));
	// Display the published rows behind the map. Movement and destination
	// changes need geometry and version checks before they can be published.
	auto location = [&](TableInfo table) {
		table.editable = false;
		table.read_only_why = "Zone geometry and destination checks are required before editing.";
		table.zone_column = "zone";
		t.push_back(std::move(table));
	};
	// A zone thread reads the zone list when it starts, so an edit applies at the zone's next boot. The live
	// ZoneData reload is not used: it replaces the header a running zone's quests and GMs have changed.
	auto zones = Content("zone", "zones", "long_name", {"short_name", "long_name", "zoneidnumber"}, 10,
		Live::ZoneBoot, {Ref("graveyard_id", "graveyard", "id")});
	zones.zone_column = "short_name";
	zones.check_row   = &ZoneCheckRow;
	t.push_back(std::move(zones));
	location(Reloads("doors", "zones", "name", {"zone", "name", "id", "doorid"}, 20, ServerReload::Doors));
	location(Reloads("traps", "zones", "effect", {"zone", "id", "effect"}, 20, ServerReload::Traps));
	location(Reloads("zone_points", "zones", "target_zone_id", {"zone", "id", "number", "target_zone_id"}, 20, ServerReload::ZonePoints));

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
	case Live::ZoneBoot: return "zone_boot";
	case Live::OnDemand: return "on_demand";
	case Live::Document: return "document";
	}
	return "feed";
}

RefResult CheckEvolutionChains(DBcore& db, const std::vector<RowChange>& rows)
{
	std::set<uint32_t> chains;
	for (const auto& change : rows) {
		const bool item = change.table == "items";
		if (!item && change.table != "items_evolving_details") continue;
		RowValues before, after;
		if ((change.base_row && !ParseCanonical(*change.base_row, before)) ||
		    (change.new_row && !ParseCanonical(*change.new_row, after)))
			return {false, {"Could not read the evolution selection."}, {}};
		if (item && before["evoid"] == after["evoid"] && before["evoitem"] == after["evoitem"] &&
		    before["evolvinglevel"] == after["evolvinglevel"] && before["evomax"] == after["evomax"]) continue;
		for (const auto* row : {&before, &after}) {
			const auto id = U64Of(ValueOf(*row, item ? "evoid" : "item_evo_id")).value_or(0);
			if (id && id <= UINT32_MAX) chains.insert(static_cast<uint32_t>(id));
			else if (row == &after && item && U64Of(ValueOf(after, "evoitem")).value_or(0))
				return {true, {"An evolving item needs a positive evoid."}, {}};
		}
	}
	if (chains.empty()) return {};
	const auto list = [](const std::set<uint32_t>& values) {
		std::string out;
		for (auto id : values) out += (out.empty() ? "" : ",") + std::to_string(id);
		return out;
	};
	const auto ids = list(chains);
	// Include stages outside the selected chains which reference the same
	// items. The zone cache only keeps one definition per item ID.
	auto stages = db.QueryDatabase(fmt::format(
		"SELECT d.item_evo_id,d.item_evolve_level,d.item_id,d.type,d.sub_type,i.evoid,i.evolvinglevel,i.evomax,i.evoitem "
		"FROM items_evolving_details d LEFT JOIN items i ON i.id=d.item_id "
		"WHERE d.item_evo_id IN ({0}) OR i.evoid IN ({0}) ORDER BY d.item_evo_id,d.item_evolve_level", ids), false);
	if (!stages.Success()) return {false, {"Could not read evolution stages and items."}, {}};

	std::set<uint32_t> zones;
	std::set<uint32_t> items;
	std::map<uint32_t, uint32_t> levels, maximum;
	for (auto r = stages.begin(); r != stages.end(); ++r) {
		const auto number = [&](int i) { return r[i] ? std::strtoull(r[i], nullptr, 10) : 0ULL; };
		const auto chain = number(0), level = number(1), item = number(2);
		if (!chain || chain > UINT32_MAX || !item || item > UINT32_MAX || !level || level > INT8_MAX ||
		    number(5) != chain || number(6) != level || number(7) < level || number(7) > INT8_MAX || number(8) != 1)
			return {true, {fmt::format("Item {} must have evoitem=1, evoid={}, evolvinglevel={} and matching evomax.", item, chain, level)}, {}};
		if (!items.insert(item).second)
			return {true, {fmt::format("Item {} has multiple evolution stages.", item)}, {}};
		if (++levels[chain] != level)
			return {true, {fmt::format("Evolution chain {} needs unique consecutive levels starting at 1.", chain)}, {}};
		if (maximum.emplace(chain, number(7)).first->second != number(7))
			return {true, {fmt::format("Evolution chain {} has inconsistent evomax values.", chain)}, {}};
		if (number(3) == 4) {
			std::set<uint32_t> stage_zones;
			if (!EvolutionSubtypes(4, r[4] ? r[4] : "", stage_zones))
				return {true, {fmt::format("Item {} has invalid zone IDs.", item)}, {}};
			zones.insert(stage_zones.begin(), stage_zones.end());
		}
	}
	for (const auto& [chain, count] : levels) {
		if (count != maximum.at(chain))
			return {true, {fmt::format("Evolution chain {} needs {} stages to match evomax.", chain, maximum.at(chain))}, {}};
	}
	auto missing = db.QueryDatabase(fmt::format(
		"SELECT i.id FROM items i LEFT JOIN items_evolving_details d ON d.item_id=i.id "
		"WHERE i.evoid IN ({}) AND i.evoitem<>0 AND d.id IS NULL LIMIT 1", ids), false);
	if (!missing.Success()) return {false, {"Could not verify evolving item links."}, {}};
	if (missing.RowCount())
		return {true, {fmt::format("Evolving item {} needs an evolution stage.", missing.begin()[0])}, {}};
	if (!zones.empty()) {
		auto found = db.QueryDatabase(fmt::format("SELECT zoneidnumber FROM zone WHERE zoneidnumber IN ({})", list(zones)), false);
		if (!found.Success()) return {false, {"Could not verify evolution zones."}, {}};
		for (auto r = found.begin(); r != found.end(); ++r) zones.erase(std::strtoul(r[0], nullptr, 10));
		if (!zones.empty()) return {true, {fmt::format("Evolution zone {} does not exist.", *zones.begin())}, {}};
	}
	return {true, {}, {"Evolution stages take effect when each zone thread next starts."}};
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
		if (c.is_unsigned && neg && !zero) {
			return fmt::format("{} is below 0", s);
		}
		// A 20-digit string can exceed UINT64_MAX. Preserve the column-specific error on overflow.
		const uint64_t max = UINT64_MAX >> (64 - bits + (c.is_unsigned ? 0 : 1));
		const uint64_t limit = max + (neg && !c.is_unsigned ? 1 : 0);
		uint64_t n = 0;
		const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), n);
		if (parsed.ec != std::errc{} || n > limit) {
			return neg ? fmt::format("{} is below -{}", s, limit) : fmt::format("{} is above {}", s, limit);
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
	if (t->name == "db_str" && (primary_key.size() != 2 || !Has(primary_key, "id") ||
	    !Has(primary_key, "type") || !Has(t->columns, "value"))) {
		error = "db_str must have a value column and a composite id/type key";
		return false;
	}
	if (t->name == "grid" && (primary_key.size() != 2 || !Has(primary_key, "zoneid") || !Has(primary_key, "id"))) {
		error = "grid must have a composite (zoneid, id) primary key";
		return false;
	}
	if (t->name == "grid_entries" &&
	    (primary_key.size() != 3 || !Has(primary_key, "zoneid") || !Has(primary_key, "gridid") || !Has(primary_key, "number"))) {
		error = "grid_entries must have a composite (zoneid, gridid, number) primary key";
		return false;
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
	t->refs.erase(std::remove_if(t->refs.begin(), t->refs.end(), [&](const Reference& r) {
		if (!r.IsComposite()) {
			return !Has(t->columns, r.column);
		}
		if (r.columns.empty() || r.columns.size() != r.targets.size() || r.list_separator) {
			return true;
		}
		for (size_t i = 0; i < r.columns.size(); ++i) {
			if (!Has(t->columns, r.columns[i]) || r.targets[i].empty()) {
				return true;
			}
		}
		return false;
	}), t->refs.end());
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
