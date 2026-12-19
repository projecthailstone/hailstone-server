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
#pragma once

// The content registry's validation (docs/server/content-registry.md section 6, slice R3b): the row classes, the
// item and spell rules, and retirements. Pure functions over what RunApply read in its snapshot (common/
// content_apply.cpp calls them); nothing here reads a database but ReadServerHashes, so the unit tests drive every
// rule.
//
// Items are domain 16 (`items`, hashed in SQL over kItemColumnKinds' columns), spell server data domain 17
// (`damageshieldtypes`), spells domain 2 (`spells_new`, fed; checked here on top of the feed's own checks).

#include "common/content_build.h"
#include "common/content_feed.h"
#include "common/item_data.h"
#include "common/repositories/items_repository.h"
#include "common/types.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace hs::content {

constexpr uint32 kMaxItemId          = 1048575; // RoF2 item links carry the id as five hex digits (common/say_link.cpp)
constexpr size_t kMaxReportedLines   = 20;      // problems and warnings a GM's answer lists; the rest are counted
constexpr int    kHighestSpellEffect = 526;     // SpellEffect::Duration_Endurance_Pct, the last SPA in common/spdat.h
constexpr int    kBlankSpellEffect   = 254;     // SpellEffect::Blank

// ---- Row classes (6.1) -----------------------------------------------------------------------------------------

enum class RowClass : uint8 {
	kAdded,     // no journal entry before, and the domain was journaled already: strict
	kChanged,   // a journal entry whose hash differs: strict
	kBaseline,  // the domain has no journal rows yet (or the set is new): legacy, failures are warnings
	kUnchanged, // the journal's hash: legacy, checked only by #content check all
};
const char* RowClassName(RowClass c);
constexpr bool Strict(RowClass c) { return c == RowClass::kAdded || c == RowClass::kChanged; }

// Whether the journal holds any row (live or tombstone) of the domain: its rows are judged against it.
bool DomainJournaled(const State& journal, uint8 domain);
// A live row's class in `next` against `journal` (journaled: DomainJournaled(journal, domain), and the set is not
// new). Deleted keys have no class: a delete of a journaled id is a retirement (6.5).
RowClass ClassOf(const State& journal, bool journaled, const RowKey& key, const Stored& next_row);

// ---- Findings --------------------------------------------------------------------------------------------------

// One failed rule. An error refuses the apply; a warning is reported and counted.
struct Finding {
	uint8       domain = 0;
	std::string key;
	std::string column; // empty when the rule is about the whole row
	std::string reason;
	bool        error  = false;
	std::string Text() const; // "item 1001 clickeffect: spell 99999 does not exist"
};
using Findings = std::vector<Finding>;

// A finding: an error when strict, a warning otherwise.
void Add(Findings& out, bool strict, uint8 domain, std::string key, std::string column, std::string reason);

// Up to `limit` lines joined by "; ", then "and N more (in world's log)".
std::string ReportText(const std::vector<std::string>& lines, size_t limit = kMaxReportedLines);

// ---- Item columns (5, 6.2) -------------------------------------------------------------------------------------

enum class ItemColumnType : uint8 { kNumber, kReal, kText };

// A getter and setter of one items column by name (common/content_item_columns.cpp, generated from the repository
// by utils/scripts/generators/item-column-accessors.py).
struct ItemColumnAccess {
	const char*    name; // the column, without backticks
	ItemColumnType type;
	std::string (*text)(const ItemsRepository::Items&);
	void (*set)(ItemsRepository::Items&, const std::string&);
	int64 (*number)(const ItemsRepository::Items&); // kNumber only
};
// Every column of ItemsRepository::Columns(), in its order.
const std::vector<ItemColumnAccess>& ItemColumnAccessors();
const ItemColumnAccess* FindItemColumn(std::string_view name);

// How BuildItem turns a column into its record field, and so how the column is checked.
enum class ColumnKind : uint8 {
	kExact,   // strict rows: inside the record field's own type range [min, max] (or -1 where minus_one), else refused;
	          // legacy rows: a warning only past the field's width (LegacyRange)
	kBool,    // any value; built as != 0
	kRule,    // an Items:Disable* rule (or variable) can override it; checked as its own kind (checked_as)
	kClamped, // strict rows: inside [min, max], else refused; legacy rows: a warning, then clamped as today
	kParsed,  // text: empty, or an integer in [min, max]
	kString,  // fits the field with its terminator (max bytes); Name not empty; legacy rows: cut as today
	kReal,    // a float: any value
};
const char* ColumnKindName(ColumnKind k);

struct ItemColumn {
	const char* name;
	ColumnKind  kind;
	ColumnKind  checked_as; // == kind unless kind is kRule
	int64       min;               // kExact, kParsed: the record field's type range; kClamped: the clamp
	int64       max;
	bool        minus_one = false; // kExact, kParsed: -1 is a documented "none" sentinel (skillmodtype, charmfileid, ...)
};
// The range a legacy row of a kExact column may hold without a warning: the field's width read signed or
// unsigned ([-128, 255] for a uint8 or an int8), so the same-width sign changes stock rows hold only warn when they
// would not survive.
std::pair<int64, int64> LegacyRange(const ItemColumn& c);
// One entry per column BuildItem reads (common/content_build.cpp): kItemColumnKinds of the design. Its names are
// kItemBuiltColumns, the columns an item's SQL hash covers: bookkeeping columns BuildItem ignores (updated, created,
// serialized, verified, source, the UNK and unknown columns) are left out, so touching them makes no version.
const std::vector<ItemColumn>& ItemColumnKinds();
std::vector<std::string> ItemBuiltColumns();

// SELECT id, <hash> FROM items: the hash of kItemBuiltColumns as 64 bits of an MD5 (content-registry.md 5).
std::string ItemHashSql();
// The same for damageshieldtypes (domain 17, keyed by spellid).
std::string DamageShieldHashSql();
// The hash expressions alone, for a query of whole rows (content history, slice R6).
std::string ItemHashExpr();
std::string DamageShieldHashExpr();
// A hash column's value ("CONV(LEFT(MD5(...),16),16,10)" as text) to the hash.
uint64 SqlHash(const char* value);

// ---- What the next state holds ---------------------------------------------------------------------------------

struct NextIds {
	std::unordered_set<uint32> spells; // live spells (domain 2 rows that are not tombstones)
	std::unordered_set<uint32> items;  // live items
	bool                       items_known = false; // false: no item ids were read, the item rule is not checked
};

// Hashed rows of domains 16 and 17 as a state (a check's baseline, or what a check read).
std::shared_ptr<const State> ServerBaseline(const Rows& rows);

// Spell ids of the live spells in a state.
std::unordered_set<uint32> LiveSpellIds(const State& next);

// ---- Items (6.2) -----------------------------------------------------------------------------------------------

struct ItemCheckContext {
	const ItemBuildRules& rules;
	const NextIds&        next;
	// The record the server serves now for an id (false: none). The container rule compares against it.
	std::function<bool(uint32 id, EQ::ItemData& out)> served;
};

// The column checks of one row: the id, then each column against its kind.
void CheckItemColumns(const ItemsRepository::Items& row, bool strict, Findings& out);
// The client's limits on a built record (RoF2::ItemWireLimits).
void CheckItemWire(const EQ::ItemData& record, uint32 id, bool strict, Findings& out);
// Builds the row (as LoadItems always did) and runs every rule of 6.2 at the strictness of its class. The container
// rule applies to changed rows only. True when no error was added.
bool CheckItem(const ItemsRepository::Items& row, RowClass cls, const ItemCheckContext& ctx, Findings& out);

// ---- Spells (6.3) ----------------------------------------------------------------------------------------------

// Which value of an effect slot holds a spell id.
enum class EffectSlot : uint8 { kBase, kLimit, kMax };
struct SpellIdEffect {
	int        effect;   // SpellEffect::*
	EffectSlot slot;
	bool       absolute; // LimitSpell: negative excludes the spell
};
// kSpellIdEffects of the design, from the spdat.h comments. Also used for AA rank effects (domain 20).
const std::vector<SpellIdEffect>& SpellIdEffects();
// The spell id an effect slot names, or 0 when the effect holds none there. base, limit and max are the slot's values.
int64 EffectSpellId(int effect, int64 base, int64 limit, int64 max);

// The spells_new columns the rules read, as field numbers of a feed spell payload.
struct SpellFields {
	int effectid[12];
	int base[12];
	int limit[12];
	int max[12];
	int components[4];
	int noexpend[4];
	int recourse;
};
const SpellFields& SpellFieldIndex();

// The rules of 6.3 on one fed spell payload ('^' between fields): effects known, reagents live items, RecourseLink
// and the spell ids inside effect values live spells. True when no error was added.
bool CheckSpell(uint32 id, std::string_view payload, RowClass cls, const NextIds& next, Findings& out);
// Items and spells one spell payload names (reagents; RecourseLink and kSpellIdEffects slots), for retirements.
void SpellReferences(std::string_view payload, std::vector<uint32>* items, std::vector<uint32>* spells);

// A damageshieldtypes row (domain 17): its spell is live in the next state.
bool CheckDamageShield(uint32 spell_id, RowClass cls, const NextIds& next, Findings& out);

// ---- Retirements (6.5) -----------------------------------------------------------------------------------------

// A content row that names an item or a spell.
struct Reference {
	uint8       domain = 0; // kDomainItems or kDomainSpells: what it names
	uint32      id     = 0;
	std::string table;      // "lootdrop_entries", "spells_new (spell 2050 RecourseLink)", ...
};

// The tables named in 6.5, as the SQL store reads them (one query per table, WHERE <column> IN (ids)). A list
// column holds ids separated by '|'; a JSON column holds them at a path.
struct ReferenceSource {
	uint8       domain;  // what the column names
	const char* table;
	const char* column;  // a column, or an SQL expression over the row
	bool        list;    // '|'-separated ids (task_activities, tasks)
	bool        json;    // a JSON document of numbers (quest data arguments)
};
const std::vector<ReferenceSource>& ReferenceSources();
// The query the SQL store runs for one source: a plain column with "WHERE <column> IN (<in_list>)", a list or JSON
// column whole (its ids are split in C++). utils/content_registry/check/references.sql holds each with in_list "0"
// (ReferenceSqlTest keeps it in step), so the live test runs every one against the real schema.
std::string ReferenceSql(const ReferenceSource& src, const std::string& in_list);
// The AA rank effects whose effect holds a spell id (kSpellIdEffects): effect_id, base1, base2.
std::string AaRankEffectsSql();
// The ids of a '|'-separated list ("1001|1002") or a JSON value ("[1001, 1002]", "1001").
std::vector<uint32> ListIds(std::string_view text);

// Each deleted id still named by a reference is refused, with the table; any other delete of a journaled id is a
// retirement. Returns how many were refused.
size_t CheckRetirements(uint8 domain, const std::vector<uint32>& deleted, const std::vector<Reference>& refs, Findings& out);

} // namespace hs::content
