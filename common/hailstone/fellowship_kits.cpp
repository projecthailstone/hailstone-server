#include "common/hailstone/fellowship_kits.h"

#include "common/content_feed.h"

#include "fmt/format.h"

#include <algorithm>

namespace hailstone::fellowship {

namespace {

bool HasLineEnd(std::string_view s)
{
	return s.find_first_of("\r\n") != std::string_view::npos;
}

// ASCII digits only, no sign, no leading '+', fits in uint32.
bool Unsigned(std::string_view s, uint32_t& out)
{
	if (s.empty() || s.size() > 10 || !std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) {
		return false;
	}
	uint64_t v = 0;
	for (char c : s) {
		v = v * 10 + static_cast<uint64_t>(c - '0');
	}
	if (v > UINT32_MAX) {
		return false;
	}
	out = static_cast<uint32_t>(v);
	return true;
}

bool Signed(std::string_view s, int32_t& out)
{
	const bool negative = !s.empty() && s.front() == '-';
	uint32_t   v        = 0;
	if (!Unsigned(negative ? s.substr(1) : s, v) || v > 2147483647u) {
		return false;
	}
	out = negative ? -static_cast<int32_t>(v) : static_cast<int32_t>(v);
	return true;
}

std::vector<std::string_view> Split(std::string_view s, char sep, size_t max_fields)
{
	std::vector<std::string_view> out;
	while (out.size() + 1 < max_fields) {
		const auto at = s.find(sep);
		if (at == std::string_view::npos) {
			break;
		}
		out.push_back(s.substr(0, at));
		s.remove_prefix(at + 1);
	}
	out.push_back(s);
	return out;
}

// SQL values of the seed's INSERT tuples: NULL, an integer, or a quoted string ('' and \' escapes).
struct Value {
	bool        null   = false;
	bool        quoted = false;
	std::string text;
};

class TupleReader {
public:
	explicit TupleReader(std::string_view s) : m_s(s) {}

	// Reads "(v, v, ...)" with optional white space; false at the end of the list (';' or the end of the text).
	bool Next(std::vector<Value>& values, std::string& error)
	{
		values.clear();
		Skip();
		if (m_at < m_s.size() && m_s[m_at] == ',') {
			++m_at;
			Skip();
		}
		if (m_at >= m_s.size() || m_s[m_at] != '(') {
			return false;
		}
		++m_at;
		for (;;) {
			Skip();
			Value v;
			if (!ReadValue(v, error)) {
				return false;
			}
			values.push_back(std::move(v));
			Skip();
			if (m_at >= m_s.size()) {
				error = "a tuple is not closed";
				return false;
			}
			if (m_s[m_at] == ',') {
				++m_at;
				continue;
			}
			if (m_s[m_at] == ')') {
				++m_at;
				return true;
			}
			error = fmt::format("unexpected '{}' in a tuple", m_s[m_at]);
			return false;
		}
	}

private:
	void Skip()
	{
		while (m_at < m_s.size() && (m_s[m_at] == ' ' || m_s[m_at] == '\t' || m_s[m_at] == '\r' || m_s[m_at] == '\n')) {
			++m_at;
		}
	}

	bool ReadValue(Value& v, std::string& error)
	{
		if (m_at < m_s.size() && m_s[m_at] == '\'') {
			v.quoted = true;
			for (++m_at; m_at < m_s.size(); ++m_at) {
				const char c = m_s[m_at];
				if (c == '\\' && m_at + 1 < m_s.size()) {
					v.text += m_s[++m_at];
				}
				else if (c == '\'' && m_at + 1 < m_s.size() && m_s[m_at + 1] == '\'') {
					v.text += '\'';
					++m_at;
				}
				else if (c == '\'') {
					++m_at;
					return true;
				}
				else {
					v.text += c;
				}
			}
			error = "a string is not closed";
			return false;
		}
		const auto start = m_at;
		while (m_at < m_s.size() && m_s[m_at] != ',' && m_s[m_at] != ')' && m_s[m_at] != ' ') {
			++m_at;
		}
		v.text = std::string(m_s.substr(start, m_at - start));
		if (v.text == "NULL") {
			v.null = true;
			v.text.clear();
		}
		else if (v.text.empty()) {
			error = "an empty value";
			return false;
		}
		return true;
	}

	std::string_view m_s;
	size_t           m_at = 0;
};

// The tuples after "INSERT IGNORE INTO `table` (...) VALUES" (or INSERT INTO), or none when there is no such
// statement.
bool InsertTuples(std::string_view sql, std::string_view table, std::vector<std::vector<Value>>& out, std::string& error)
{
	const auto name = fmt::format("INTO `{}`", table);
	auto       at   = sql.find(name);
	if (at == std::string_view::npos) {
		return true;
	}
	at = sql.find("VALUES", at);
	if (at == std::string_view::npos) {
		error = fmt::format("the INSERT into {} has no VALUES", table);
		return false;
	}
	TupleReader        reader(sql.substr(at + 6));
	std::vector<Value> values;
	while (reader.Next(values, error)) {
		out.push_back(values);
	}
	return error.empty();
}

} // namespace

std::string Encode(const Kit& kit)
{
	return fmt::format(
		"{}^{}^{}^{}^{}^{}^{}",
		kit.category,
		kit.spell_id,
		kit.dbstr_id,
		kit.has_material ? std::to_string(kit.material_item_id) : std::string(),
		kit.enabled ? 1 : 0,
		kit.sort,
		kit.name
	);
}

bool Decode(std::string_view payload, Kit& kit, std::string& error)
{
	const auto f = Split(payload, '^', 7);
	if (f.size() != 7) {
		error = fmt::format("{} fields, not 7", f.size());
		return false;
	}
	Kit      out;
	uint32_t category = 0;
	if (!Unsigned(f[0], category) || category > 255) {
		error = "the category is not a number from 0 to 255";
		return false;
	}
	out.category = static_cast<uint8_t>(category);
	if (!Unsigned(f[1], out.spell_id)) {
		error = "the spell is not a number";
		return false;
	}
	if (!Unsigned(f[2], out.dbstr_id)) {
		error = "the description is not a number";
		return false;
	}
	out.has_material = !f[3].empty();
	if (out.has_material && !Unsigned(f[3], out.material_item_id)) {
		error = "the material is not a number";
		return false;
	}
	if (f[4] != "0" && f[4] != "1") {
		error = "enabled is not 0 or 1";
		return false;
	}
	out.enabled = f[4] == "1";
	if (!Signed(f[5], out.sort) || out.sort < -32768 || out.sort > 32767) {
		error = "the sort is not a number from -32768 to 32767";
		return false;
	}
	out.name   = std::string(f[6]);
	out.kit_id = kit.kit_id;
	kit        = std::move(out);
	return true;
}

bool ParseKitKey(std::string_view key, uint32_t& kit_id)
{
	return Unsigned(key, kit_id) && (key.size() == 1 || key.front() != '0');
}

bool ValidateKit(const Kit& kit, std::string& error)
{
	if (kit.kit_id < 1) {
		error = fmt::format("kit {}: the kit id must be at least 1", kit.kit_id);
		return false;
	}
	if (kit.category < 1 || kit.category > kMaxCategory) {
		error = fmt::format("kit {}: the category must be 1 to {}", kit.kit_id, kMaxCategory);
		return false;
	}
	if (kit.name.empty() || kit.name.size() > kMaxName) {
		error = fmt::format("kit {}: the name must have 1 to {} bytes", kit.kit_id, kMaxName);
		return false;
	}
	if (kit.name.find_first_of(std::string_view("^\r\n\0", 4)) != std::string::npos) {
		error = fmt::format("kit {}: the name holds '^', a NUL or a line end", kit.kit_id);
		return false;
	}
	if (kit.sort < -32768 || kit.sort > 32767) {
		error = fmt::format("kit {}: the sort must be -32768 to 32767", kit.kit_id);
		return false;
	}
	return true;
}

bool ValidateKits(const std::vector<Kit>& kits, const std::set<uint8_t>& categories, std::string& error)
{
	if (kits.size() > kMaxKits) {
		error = fmt::format("{} kits, more than {}", kits.size(), kMaxKits);
		return false;
	}
	std::set<uint32_t> ids;
	for (const auto& kit : kits) {
		if (!ValidateKit(kit, error)) {
			return false;
		}
		if (!ids.insert(kit.kit_id).second) {
			error = fmt::format("kit {} is there twice", kit.kit_id);
			return false;
		}
		if (!categories.count(kit.category)) {
			error = fmt::format("kit {}: category {} is not a kit category", kit.kit_id, kit.category);
			return false;
		}
	}
	return true;
}

bool ValidateCategory(std::string_view key, std::string_view label, uint8_t& id, std::string& error)
{
	uint32_t v = 0;
	if (!ParseKitKey(key, v) || v < 1 || v > kMaxCategory) {
		error = fmt::format("kit category '{}': the id must be 1 to {}", key, kMaxCategory);
		return false;
	}
	if (label.empty() || label.size() > kMaxLabel) {
		error = fmt::format("kit category {}: the label must have 1 to {} bytes", v, kMaxLabel);
		return false;
	}
	if (label.find_first_of(std::string_view("\r\n\0", 3)) != std::string_view::npos) {
		error = fmt::format("kit category {}: the label holds a NUL or a line end", v);
		return false;
	}
	id = static_cast<uint8_t>(v);
	return true;
}

void SortKits(std::vector<Kit>& kits)
{
	std::stable_sort(kits.begin(), kits.end(), [](const Kit& a, const Kit& b) {
		return a.sort != b.sort ? a.sort < b.sort : a.kit_id < b.kit_id;
	});
}

std::vector<const Kit*> InCategories(const std::vector<Kit>& kits, uint32_t mask)
{
	const bool              all = mask == 0 || mask == 0xFFFFFFFFu;
	std::vector<const Kit*> out;
	for (const auto& kit : kits) {
		if (!kit.enabled) {
			continue;
		}
		if (!all && (kit.category > kMaxCategory || !(mask & (1u << kit.category)))) {
			continue;
		}
		out.push_back(&kit);
	}
	return out;
}

const Kit* FindKit(const std::vector<Kit>& kits, uint32_t kit_id)
{
	for (const auto& kit : kits) {
		if (kit.kit_id == kit_id) {
			return &kit;
		}
	}
	return nullptr;
}

uint32_t RequiredItem(const Kit& kit, uint32_t rule_item)
{
	if (kit.has_material) {
		return kit.material_item_id;
	}
	return kit.spell_id ? rule_item : 0;
}

bool ParseSeed(std::string_view sql, std::vector<Kit>& kits, std::map<uint8_t, std::string>& categories, std::string& error)
{
	std::vector<std::vector<Value>> cats;
	std::vector<std::vector<Value>> rows;
	if (!InsertTuples(sql, "hs_fellowship_kit_categories", cats, error) ||
		!InsertTuples(sql, "hs_fellowship_kits", rows, error)) {
		return false;
	}

	std::map<uint8_t, std::string> cat_out;
	for (const auto& t : cats) {
		uint8_t id = 0;
		if (t.size() != 2 || t[0].quoted || !t[1].quoted || !ValidateCategory(t[0].text, t[1].text, id, error)) {
			if (error.empty()) {
				error = "a category tuple is not (id, 'label')";
			}
			return false;
		}
		cat_out[id] = t[1].text;
	}

	std::vector<Kit> kit_out;
	for (const auto& t : rows) {
		Kit        k;
		const auto number = [&](const Value& v, uint32_t& out) { return !v.null && !v.quoted && Unsigned(v.text, out); };
		uint32_t   category = 0;
		uint32_t   enabled  = 0;
		if (t.size() != 8 || !number(t[0], k.kit_id) || !number(t[1], category) || category > 255 ||
			!number(t[2], k.spell_id) || !number(t[3], k.dbstr_id) || !t[4].quoted ||
			!(t[5].null || number(t[5], k.material_item_id)) || !number(t[6], enabled) || enabled > 1 ||
			t[7].null || t[7].quoted || !Signed(t[7].text, k.sort)) {
			error = fmt::format("kit tuple {} is not (kit_id, category_id, spell_id, dbstr_id, 'name', material, enabled, sort)", kit_out.size() + 1);
			return false;
		}
		k.category     = static_cast<uint8_t>(category);
		k.name         = t[4].text;
		k.has_material = !t[5].null;
		k.enabled      = enabled == 1;
		kit_out.push_back(std::move(k));
	}

	kits       = std::move(kit_out);
	categories = std::move(cat_out);
	return true;
}

const std::vector<Kit>& SeedKits()
{
	static const std::vector<Kit> seed = [] {
		std::vector<Kit>               kits;
		std::map<uint8_t, std::string> categories;
		std::string                    error;
		if (!ParseSeed(kSeedSql, kits, categories, error)) {
			kits.clear(); // cannot happen: the unit tests parse the same text
		}
		SortKits(kits);
		return kits;
	}();
	return seed;
}

void ValidateCategoryDomain(const hs::content::State& next, std::vector<std::string>& errors)
{
	for (const auto& [key, row] : next.rows) {
		if (key.first != hs::content::kDomainKitCategories || row.deleted) {
			continue;
		}
		uint8_t     id = 0;
		std::string error;
		if (!ValidateCategory(key.second, row.payload, id, error)) {
			errors.push_back(std::move(error));
		}
	}
}

void ValidateKitDomain(const hs::content::State& next, std::vector<std::string>& errors)
{
	namespace c = hs::content;
	const auto live = [&](uint8_t domain, const std::string& key) {
		const auto it = next.rows.find({domain, key});
		return it != next.rows.end() && !it->second.deleted;
	};

	size_t count = 0;
	for (const auto& [key, row] : next.rows) {
		if (key.first != c::kDomainKits || row.deleted) {
			continue;
		}
		++count;
		Kit         kit;
		std::string error;
		if (!ParseKitKey(key.second, kit.kit_id)) {
			errors.push_back(fmt::format("kit {}: the key is not a kit id", key.second));
			continue;
		}
		if (!Decode(row.payload, kit, error)) {
			errors.push_back(fmt::format("kit {}: {}", key.second, error));
			continue;
		}
		if (!ValidateKit(kit, error)) {
			errors.push_back(std::move(error));
			continue;
		}
		if (!live(c::kDomainKitCategories, std::to_string(kit.category))) {
			errors.push_back(fmt::format("kit {}: category {} is not a kit category", kit.kit_id, kit.category));
		}
		if (kit.spell_id && !live(c::kDomainSpells, std::to_string(kit.spell_id))) {
			errors.push_back(fmt::format("kit {}: spell {} is not in spells_new", kit.kit_id, kit.spell_id));
		}
		if (kit.dbstr_id && !live(c::kDomainStrings, fmt::format("0:{}", kit.dbstr_id))) {
			errors.push_back(fmt::format("kit {}: description {} is not a type-0 db_str row", kit.kit_id, kit.dbstr_id));
		}
	}
	if (count > kMaxKits) {
		errors.push_back(fmt::format("{} kits, more than {}", count, kMaxKits));
	}
}

std::vector<Kit> KitsOf(const hs::content::State& state)
{
	std::vector<Kit> kits;
	for (const auto& [key, row] : state.rows) {
		if (key.first != hs::content::kDomainKits || row.deleted) {
			continue;
		}
		Kit         kit;
		std::string error;
		if (ParseKitKey(key.second, kit.kit_id) && Decode(row.payload, kit, error)) {
			kits.push_back(std::move(kit));
		}
	}
	SortKits(kits);
	return kits;
}

JournalMatch MatchJournal(const std::map<std::string, std::string>& table, const Journal& journal, uint32_t told_version)
{
	JournalMatch out;
	for (const auto& [key, payload] : table) {
		const auto it = journal.find(key);
		if (it != journal.end() && !it->second.deleted && it->second.hash == hs::content::Hash(payload) &&
			(told_version == 0 || it->second.version <= told_version)) {
			out.taken.push_back(key);
		}
		else {
			out.mismatched.push_back(key);
		}
	}
	for (const auto& [key, row] : journal) {
		if (!row.deleted && !table.count(key)) {
			out.mismatched.push_back(key);
		}
	}
	return out;
}

namespace {

std::string FirstKeys(const std::vector<std::string>& keys)
{
	const size_t n   = std::min<size_t>(keys.size(), 10);
	std::string  out;
	for (size_t i = 0; i < n; ++i) {
		out += (i ? ", " : "") + keys[i];
	}
	return out + (keys.size() > n ? ", ..." : "");
}

} // namespace

ZoneLoadResult ResolveZoneKits(const ZoneLoadInput& in)
{
	ZoneLoadResult result;

	const auto keep = [&](const std::string& why) {
		result.outcome = ZoneLoadOutcome::Kept;
		result.kits.clear();
		result.message = fmt::format("kept the current kits: {}", why);
		return result;
	};
	const auto seed = [&](const std::string& why) {
		result.outcome = ZoneLoadOutcome::Seed;
		result.kits    = SeedKits();
		result.message = fmt::format("playing the {} seed kits: {}", result.kits.size(), why);
		return result;
	};
	const bool boot = in.mode == ZoneLoadMode::Boot;
	const bool partial_ok = in.mode != ZoneLoadMode::AfterApply;

	if (!in.journal_read) {
		return boot ? seed(in.journal_error) : keep(in.journal_error);
	}
	if (in.kits.empty()) {
		return partial_ok ? seed("the journal holds no kits (never applied)")
		                  : keep("the journal holds no kits (never applied)");
	}
	if (!in.table_read) {
		return boot ? seed(in.table_error) : keep(in.table_error);
	}

	const auto match = MatchJournal(in.table, in.kits, in.told_version);
	if (!match.Clean() && !partial_ok) {
		return keep(fmt::format(
			"{} kit rows differ from the applied version ({}); the next #content apply brings them",
			match.mismatched.size(),
			FirstKeys(match.mismatched)
		));
	}

	std::set<uint8_t> categories;
	for (const auto& [key, row] : in.categories) {
		uint32_t id = 0;
		if (!row.deleted && ParseKitKey(key, id) && id >= 1 && id <= kMaxCategory) {
			categories.insert(static_cast<uint8_t>(id));
		}
	}

	std::vector<Kit> out;
	std::string      error;
	for (const auto& key : match.taken) {
		Kit kit;
		if (!ParseKitKey(key, kit.kit_id) || !Decode(in.table.at(key), kit, error)) {
			const auto why = fmt::format("kit {} does not decode: {}", key, error);
			return boot ? seed(why) : keep(why);
		}
		out.push_back(std::move(kit));
	}
	if (!ValidateKits(out, categories, error)) {
		return boot ? seed(error) : keep(error);
	}
	SortKits(out);

	result.kits = std::move(out);
	if (match.Clean()) {
		result.outcome = ZoneLoadOutcome::Loaded;
		result.message = fmt::format("loaded {} kits", result.kits.size());
	}
	else {
		result.outcome = ZoneLoadOutcome::Partial;
		result.message = fmt::format(
			"loaded {} kits; {} rows that differ from the applied version are left out until they match ({})",
			result.kits.size(),
			match.mismatched.size(),
			FirstKeys(match.mismatched)
		);
	}
	return result;
}

// Migration 14 (common/database/database_update_manifest_custom.h) runs this text.
const char* const kSeedSql = R"(
CREATE TABLE IF NOT EXISTS `hs_fellowship_kit_categories` (
  `id` tinyint unsigned NOT NULL COMMENT '1 to 31: the request mask bit; the list is shown by id',
  `label` varchar(64) NOT NULL,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=latin1;

INSERT IGNORE INTO `hs_fellowship_kit_categories` (`id`, `label`) VALUES
(1,'Type: General'),
(6,'Type: Illusions'),
(7,'Type: Buffs');

CREATE TABLE IF NOT EXISTS `hs_fellowship_kits` (
  `kit_id` int unsigned NOT NULL COMMENT 'the camp type the client sends back',
  `category_id` tinyint unsigned NOT NULL,
  `spell_id` int unsigned NOT NULL DEFAULT 0 COMMENT 'the campfire buff; 0 none',
  `dbstr_id` int unsigned NOT NULL DEFAULT 0 COMMENT 'type-0 db_str description; 0 none',
  `name` varchar(64) NOT NULL,
  `material_item_id` int unsigned NULL DEFAULT NULL COMMENT 'NULL: Fellowship:CampsiteMaterialItemID for a kit with a spell; 0 free',
  `enabled` tinyint(1) NOT NULL DEFAULT 1 COMMENT '0: not offered or buildable; existing camps keep working',
  `sort` smallint NOT NULL DEFAULT 0 COMMENT 'catalog order (server side only)',
  PRIMARY KEY (`kit_id`)
) ENGINE=InnoDB DEFAULT CHARSET=latin1;

INSERT IGNORE INTO `hs_fellowship_kits`
  (`kit_id`, `category_id`, `spell_id`, `dbstr_id`, `name`, `material_item_id`, `enabled`, `sort`) VALUES
(1,1,0,41678,'Fellowship of Honor',NULL,1,10),
(7370,7,7370,42297,'Empowered Fellowship: Bertoxxulous',NULL,1,20),
(7613,7,7613,42313,'Empowered Fellowship: Celerity',NULL,1,30),
(7354,7,7354,42265,'Empowered Fellowship: Cleave',NULL,1,40),
(7368,7,7368,42289,'Empowered Fellowship: Druzzil',NULL,1,50),
(7367,7,7367,42293,'Empowered Fellowship: E''ci',NULL,1,60),
(7357,7,7357,42271,'Empowered Fellowship: Evasion',NULL,1,70),
(7616,7,7616,41676,'Empowered Fellowship: Faerune',NULL,1,80),
(7366,7,7366,42291,'Empowered Fellowship: Fennin',NULL,1,90),
(7355,7,7355,42267,'Empowered Fellowship: Ferocity',NULL,1,100),
(7371,7,7371,42299,'Empowered Fellowship: Mistmoore',NULL,1,110),
(7358,7,7358,42273,'Empowered Fellowship: Prevention',NULL,1,120),
(7369,7,7369,42295,'Empowered Fellowship: Saryrn',NULL,1,130),
(7356,7,7356,42269,'Empowered Fellowship: Sharpshooting',NULL,1,140),
(7364,7,7364,42285,'Empowered Fellowship: the Avian',NULL,1,150),
(7359,7,7359,42275,'Empowered Fellowship: the Beast',NULL,1,160),
(7617,7,7617,41677,'Empowered Fellowship: the Dead Man',NULL,1,170),
(7362,7,7362,42281,'Empowered Fellowship: the Feline',NULL,1,180),
(7361,7,7361,42279,'Empowered Fellowship: the Simian',NULL,1,190),
(7360,7,7360,42277,'Empowered Fellowship: the Ursine',NULL,1,200),
(7389,6,7389,41569,'Empowered Fellowship: the Aery Elemental',NULL,1,210),
(7391,6,7391,41571,'Empowered Fellowship: the Aqueous Elemental',NULL,1,220),
(7372,6,7372,41552,'Empowered Fellowship: the Barbarian',NULL,1,230),
(7373,6,7373,41553,'Empowered Fellowship: the Dark Elf',NULL,1,240),
(7387,6,7387,41567,'Empowered Fellowship: the Drakkin',NULL,1,250),
(7399,6,7399,41579,'Empowered Fellowship: the Drybone Skeleton',NULL,1,260),
(7374,6,7374,41554,'Empowered Fellowship: the Dwarf',NULL,1,270),
(7388,6,7388,41568,'Empowered Fellowship: the Earthen Elemental',NULL,1,280),
(7375,6,7375,41555,'Empowered Fellowship: the Erudite',NULL,1,290),
(7394,6,7394,41574,'Empowered Fellowship: the Evil Eye',NULL,1,300),
(7605,6,7605,41584,'Empowered Fellowship: the Fairy',NULL,1,310),
(7390,6,7390,41570,'Empowered Fellowship: the Fiery Elemental',NULL,1,320),
(7396,6,7396,41576,'Empowered Fellowship: the Froglok',NULL,1,330),
(7601,6,7601,41580,'Empowered Fellowship: the Frostbone Skeleton',NULL,1,340),
(7376,6,7376,41556,'Empowered Fellowship: the Gnome',NULL,1,350),
(7603,6,7603,41582,'Empowered Fellowship: the Goblin',NULL,1,360),
(7386,6,7386,41566,'Empowered Fellowship: the Guktan',NULL,1,370),
(7377,6,7377,41557,'Empowered Fellowship: the Half Elf',NULL,1,380),
(7378,6,7378,41558,'Empowered Fellowship: the Halfling',NULL,1,390),
(7379,6,7379,41559,'Empowered Fellowship: the High Elf',NULL,1,400),
(7380,6,7380,41560,'Empowered Fellowship: the Human',NULL,1,410),
(7381,6,7381,41561,'Empowered Fellowship: the Iksar',NULL,1,420),
(7395,6,7395,41575,'Empowered Fellowship: the Imp',NULL,1,430),
(7382,6,7382,41562,'Empowered Fellowship: the Ogre',NULL,1,440),
(7602,6,7602,41581,'Empowered Fellowship: the Orc',NULL,1,450),
(7606,6,7606,41585,'Empowered Fellowship: the Scaled Wolf',NULL,1,460),
(7397,6,7397,41577,'Empowered Fellowship: the Scarecrow',NULL,1,470),
(7398,6,7398,41578,'Empowered Fellowship: the Skeleton',NULL,1,480),
(7392,6,7392,41572,'Empowered Fellowship: the Spirit Wolf',NULL,1,490),
(7604,6,7604,41583,'Empowered Fellowship: the Sporali',NULL,1,500),
(7383,6,7383,41563,'Empowered Fellowship: the Troll',NULL,1,510),
(7384,6,7384,41564,'Empowered Fellowship: the Vah Shir',NULL,1,520),
(7393,6,7393,41573,'Empowered Fellowship: the Werewolf',NULL,1,530),
(7385,6,7385,41565,'Empowered Fellowship: the Wood Elf',NULL,1,540);
)";

} // namespace hailstone::fellowship
