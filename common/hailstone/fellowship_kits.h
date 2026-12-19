#pragma once

// Fellowship campsite kits and their categories as content (docs/server/hailstone-native.md section 5), pure so
// world's apply, the zone and the tests share one row format and one set of checks.
//
// Two tables in the content database, made and seeded by custom migration 14 (kSeedSql below):
//   hs_fellowship_kit_categories  fed domain 7: key "<id>", payload the label
//   hs_fellowship_kits            server-only domain 23: key "<kit_id>", payload
//                                 "category^spell^dbstr^material^enabled^sort^name" (material empty for NULL)
//
// The zone plays only rows world validated and journaled: MatchJournal compares the rows the zone read with the
// journal's hashes (hs_content_feed).

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace hs::content {
struct State;
}

namespace hailstone::fellowship {

// RoF2's Resources/campsitecategories.txt ids, kept (the owner's choice 7): the client asks with 1 << id.
constexpr uint8_t kCategoryGeneral  = 1;
constexpr uint8_t kCategoryIllusion = 6;
constexpr uint8_t kCategoryBuff     = 7;

constexpr uint8_t kMaxCategory = 31;   // the request mask is 32 bits
constexpr size_t  kMaxLabel    = 64;   // hs_fellowship_kit_categories.label
constexpr size_t  kMaxName     = 63;   // hs_fellowship_kits.name; the catalog's cstr
constexpr size_t  kMaxKits     = 1000; // what one catalog packet (0x074d) is meant to hold

struct Kit {
	uint32_t    kit_id           = 0; // the camp type the client sends back (the row's key)
	uint8_t     category         = 0;
	uint32_t    spell_id         = 0; // the campfire's buff; 0 none
	uint32_t    dbstr_id         = 0; // type-0 db_str description; 0 none
	bool        has_material     = false;
	uint32_t    material_item_id = 0; // when has_material; else the rule's item for a kit with a spell
	bool        enabled          = true; // false: not offered or buildable; existing camps keep their buff
	int32_t     sort             = 0;    // catalog order (SMALLINT)
	std::string name;

	bool operator==(const Kit&) const = default;
};

// Domain 23's payload. Decode fills everything but kit_id (the key: ParseKitKey). False with a reason for a
// payload that is not seven fields of the right form.
std::string Encode(const Kit& kit);
bool        Decode(std::string_view payload, Kit& kit, std::string& error);
bool        ParseKitKey(std::string_view key, uint32_t& kit_id);

// One kit's own checks: kit id at least 1, category 1 to 31, name 1 to 63 bytes with no '^', NUL or line end.
bool ValidateKit(const Kit& kit, std::string& error);
// Every kit's own checks, ids unique, each category one of `categories`, at most kMaxKits.
bool ValidateKits(const std::vector<Kit>& kits, const std::set<uint8_t>& categories, std::string& error);
// A domain-7 row: key a category id 1 to 31, label 1 to 64 bytes with no NUL or line end.
bool ValidateCategory(std::string_view key, std::string_view label, uint8_t& id, std::string& error);

// Catalog order: by sort, then kit id.
void SortKits(std::vector<Kit>& kits);
// The kits the catalog offers for a request's category mask: enabled kits whose bit 1 << category is set; a mask
// of 0 or of every bit is every category. In the list's order.
std::vector<const Kit*> InCategories(const std::vector<Kit>& kits, uint32_t mask);
// Any kit with this id, enabled or not (existing camps still resolve a disabled kit).
const Kit* FindKit(const std::vector<Kit>& kits, uint32_t kit_id);
// The item a camp of this kit uses up: material_item_id when set (0 free), else rule_item for a kit with a spell.
uint32_t RequiredItem(const Kit& kit, uint32_t rule_item);

// The apply's checks on the planned state (hs::content::State after Plan), one error per bad row, "kit category
// <key>: ..." or "kit <key>: ...". Domain 7: ValidateCategory on every live row. Domain 23: the key a kit id, the
// payload decodes, ValidateKit, the category a live domain-7 row, a non-zero spell a live domain-2 row, a non-zero
// description a live domain-1 row "0:<id>", at most kMaxKits live rows.
void ValidateCategoryDomain(const hs::content::State& next, std::vector<std::string>& errors);
void ValidateKitDomain(const hs::content::State& next, std::vector<std::string>& errors);
// The live domain-23 rows of a state, decoded (rows that do not decode are left out), in catalog order.
std::vector<Kit> KitsOf(const hs::content::State& state);

// Migration 14's SQL: both tables and the seed (54 kits: 1 general, 34 illusion, 19 buff; RoF2's categories 1/6/7).
extern const char* const kSeedSql;

// The seed rows in an SQL text such as kSeedSql: the tuples of its INSERTs into hs_fellowship_kit_categories
// (id, label) and hs_fellowship_kits (kit_id, category_id, spell_id, dbstr_id, name, material_item_id, enabled,
// sort), in that column order. False with a reason when a tuple cannot be read.
bool ParseSeed(std::string_view sql, std::vector<Kit>& kits, std::map<uint8_t, std::string>& categories, std::string& error);
// kSeedSql parsed once, in catalog order: what a zone plays when the journal holds no kit rows at all (world never
// applied them).
const std::vector<Kit>& SeedKits();

// One journal row of one domain (hs_content_feed).
struct JournalRow {
	uint32_t version = 0;
	uint64_t hash    = 0;
	bool     deleted = false;
};
using Journal = std::map<std::string, JournalRow>; // by key

struct JournalMatch {
	std::vector<std::string> taken;      // table rows whose payload hash is the journal's
	std::vector<std::string> mismatched; // table rows edited since (or newer than told), and journaled rows gone
	bool                     Clean() const { return mismatched.empty(); }
};
// Compares a domain's rows as the zone read them (key -> payload) with the journal. A row is taken when the
// journal holds it live with the payload's FNV-1a hash (hs::content::Hash) at a version no later than told_version
// (0: any). Every live journal row the table lacks is a mismatch too.
JournalMatch MatchJournal(const std::map<std::string, std::string>& table, const Journal& journal, uint32_t told_version);

// How a zone reads its kits (ResolveZoneKits).
enum class ZoneLoadMode {
	Boot,       // zone start, no list yet: a failed or empty journal plays the seed, a mismatched row is left out
	BootRetry,  // the list is still a boot list (seed or partial): like Boot, but a failed read keeps the list
	AfterApply, // the list was clean once: all or nothing, any mismatch or failure keeps the list
};
enum class ZoneLoadOutcome {
	Loaded,  // every row matched the journal: the list is clean
	Partial, // the matching rows only (Boot, BootRetry): retry at the next version
	Seed,    // the seed (Boot: no journal; BootRetry: still no kit rows journaled): retry at the next version
	Kept,    // nothing taken; the zone keeps the list it has: retry at the next version
};

// What the zone read: the journal's domains 23 and 7 and hs_fellowship_kits (key -> Encode payload).
struct ZoneLoadInput {
	bool                               journal_read = true; // false: journal_error says why
	std::string                        journal_error;
	Journal                            kits;
	Journal                            categories;
	bool                               table_read = true; // false: table_error says why
	std::string                        table_error;
	std::map<std::string, std::string> table;
	uint32_t                           told_version = 0; // the version world told the zone (0: any)
	ZoneLoadMode                       mode         = ZoneLoadMode::Boot;
};
struct ZoneLoadResult {
	ZoneLoadOutcome outcome = ZoneLoadOutcome::Kept;
	std::vector<Kit> kits;    // in catalog order, unless Kept
	std::string      message; // for the log
	bool             Took() const { return outcome != ZoneLoadOutcome::Kept; }
	bool             Clean() const { return outcome == ZoneLoadOutcome::Loaded; }
};
// The zone's kits from what it read: only table rows MatchJournal takes, checked with ValidateKits against the
// journal's live domain-7 rows. Journal with no kit rows at all (never applied): the seed in Boot and BootRetry; a
// journal of tombstones only is applied content (an empty list). Anything but Loaded leaves the zone's list in
// need of a retry at its next version notice.
ZoneLoadResult ResolveZoneKits(const ZoneLoadInput& in);

} // namespace hailstone::fellowship
