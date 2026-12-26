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

// Change sets (docs/server/management.md, "Change sets", slice M4b): a named list of row changes, drafted,
// validated, reviewed and published in one transaction by hs-control.
//
// Here: the pure parts the unit tests drive (tests/content_changes_test.h) and the SQL that only reads or writes
// one row from a descriptor:
//   - canonical rows and their hash (text-protocol values, hashed columns in name order, SHA-256);
//   - the table descriptors (quest_scripts, slice M6's content tables with their columns from information_schema,
//     and document descriptors; common/content_tables.cpp), the column checks, partial rows, references;
//   - the conflict rule (base_hash), the write order (parents first for inserts, children first for deletes);
//   - SQL built only from a descriptor's column names, values escaped;
//   - the review rule (owner's answer, step4-plan.md section 5): content developers submit, admins and owners
//     approve or reject and publish; they publish their own change sets directly;
//   - merging pending change sets' effects into as few content.published requests as fit.
// The publish itself (lock, checks, transaction, RunApply kind publish, audit) is hs-control's
// (hs-control/changesets.cpp).

#include "common/hs_control_protocol.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

class DBcore;

namespace hs::content::changes {

namespace protocol = hs::control::protocol;

// ---- Canonical rows ----

// A row as the text protocol gives it: column -> text, nullopt for SQL NULL.
using RowValues = std::map<std::string, std::optional<std::string>>;

// The JSON text of a string with the audit log's escapes: \" \\ and \u00XX below 0x20; other bytes as they are (exact
// for text that is not UTF-8).
void AppendJsonString(std::string& out, std::string_view s);

// {"col":"value",...} over the columns of `row` not in `skip`, in name order (std::map order is byte order); NULL
// is null.
std::string CanonicalJson(const RowValues& row, const std::set<std::string>& skip = {});
// SHA-256 of the canonical JSON: 32 raw bytes.
std::string CanonicalHash(std::string_view canonical);
std::string HexOf(std::string_view bytes);                        // lower case
std::optional<std::string> UnhexOf(std::string_view hex);         // nullopt when not hex of even length

// The canonical JSON back into values (the stored base_row and new_row). False when it is not an object of strings
// and nulls.
bool ParseCanonical(std::string_view canonical, RowValues& out);

// ---- Table descriptors ----

// How a published row goes live (management.md "Table descriptors", the "Live in step 4" column).
enum class Live {
	Scripts,     // quest_scripts: the quests reload
	Feed,        // a journaled content domain (fed or server-only): the journal and world's adopt carry it
	NpcTypes,    // the NPC type ids in `id_column` are invalidated: new spawns load the new row
	NpcTint,     // npc_types_tint: the NPC types naming the tint (npc_types.armortint_id) are invalidated
	SpawnGroups, // the spawn group ids in `id_column` are re-read: the next respawn uses them
	Spawn2,      // spawn points: a repop of their zones when the publish asks for it, else the zone's next boot
	Reload,      // a content reload type (`reload_type`, a ServerReload::Type) in every zone
	ZoneBoot,    // loaded once when a zone thread starts
	OnDemand,    // queried from the content database on use, no reload
	Document,    // a document descriptor: its own domain handler journals it (quest-data.md Q9: hs_quest)
};
const char* LiveName(Live l); // "scripts", "feed", "npc_types", "npc_tint", "spawn_groups", "spawn2", "reload", "zone_boot", "on_demand", "document"

// A column (or composite column tuple) that names a row of another table: after a publish that row must exist
// (management.md "Validation before the registry"), and a deleted row must not be left named.
struct Reference {
	std::string              column;              // in this table (single-column reference)
	std::string              table;               // the table referred to
	std::string              target;              // its column (single-column reference)
	bool                     zero_is_none   = true; // 0 names nothing (NULL and empty always name nothing)
	char                     list_separator = '\0'; // nonzero: the column contains separator-delimited target IDs
	std::vector<std::string> columns;             // composite reference: columns in this table
	std::vector<std::string> targets;             // composite reference: matching columns in `table`

	bool IsComposite() const { return !columns.empty() || !targets.empty(); }
};

// One column as information_schema describes it.
struct ColumnInfo {
	std::string                name;
	std::string                data_type;   // lower case: "int", "varchar", "float", "enum", ...
	std::string                column_type; // "int(11) unsigned", "enum('a','b')"
	bool                       nullable    = false;
	bool                       is_unsigned = false;
	bool                       utf8        = false; // a utf8 character set: VARCHAR(n) counts characters
	std::optional<uint64_t>    max_length;          // CHARACTER_MAXIMUM_LENGTH (characters)
	std::optional<uint64_t>    octet_length;        // CHARACTER_OCTET_LENGTH (bytes)
	uint32_t                   precision = 0;       // DECIMAL(p, s)
	uint32_t                   scale     = 0;
	bool                       has_default = false; // a literal default (or DEFAULT NULL) an insert may take
	std::optional<std::string> default_value;       // the literal; nullopt with has_default: NULL
	bool                       generated      = false; // VIRTUAL or STORED generated
	bool                       on_update      = false; // ON UPDATE CURRENT_TIMESTAMP
	bool                       auto_increment = false;
	std::vector<std::string>   values;                 // ENUM and SET members

	// Whether a change set may write it: not generated, not maintained by ON UPDATE, a type CheckValue knows.
	bool Writable() const;
	bool Binary() const; // blob, binary, varbinary: read with LENGTH() so the bytes are exact
};
// From the information_schema.COLUMNS text of one column: DATA_TYPE, COLUMN_TYPE, IS_NULLABLE, CHARACTER_SET_NAME,
// CHARACTER_MAXIMUM_LENGTH, CHARACTER_OCTET_LENGTH, NUMERIC_PRECISION, NUMERIC_SCALE, COLUMN_DEFAULT (MariaDB 10.2.7
// and later: NULL is the text NULL, strings are quoted, expressions are not literals), EXTRA.
ColumnInfo ColumnFromSchema(
	const std::string& name, const std::string& data_type, const std::string& column_type, const std::string& is_nullable,
	const std::optional<std::string>& charset, const std::optional<std::string>& max_length,
	const std::optional<std::string>& octet_length, const std::optional<std::string>& precision,
	const std::optional<std::string>& scale, const std::optional<std::string>& column_default, const std::string& extra
);
// Whether `v` fits the column: "" when it does, else why ("is above 65535", "is not one of 'a', 'b'"). The value is
// the text a write sends: integer range by the SQL type, DECIMAL digits, FLOAT/DOUBLE parse, VARCHAR/CHAR length
// (characters for utf8, else bytes), TEXT/BLOB bytes, NOT NULL, ENUM/SET members, date and time shapes.
std::string CheckValue(const ColumnInfo& c, const std::optional<std::string>& v);

// The hooks of a document descriptor (management.md "Document descriptors"): a row is one canonical document (the
// change set row's base_row and new_row hold it as it is, and its hash is SHA-256 of it), read and written by code
// that knows which tables hold it. Every hook runs on the publish's connection, inside its transaction.
struct DocumentHooks {
	// The row's canonical document; nullopt when it does not exist. False with `error` on a read error.
	std::function<bool(DBcore&, const RowValues& key, bool for_update, std::optional<std::string>& doc, std::string& error)> read;
	// A request's document in its canonical form; false with `error` when it is not a valid one.
	std::function<bool(const RowValues& key, const std::string& given, std::string& canonical, std::string& error)> canonical;
	// Writes the document (an insert when `insert`) / removes it.
	std::function<bool(DBcore&, const RowValues& key, const std::string& doc, bool insert, std::string& error)> write;
	std::function<bool(DBcore&, const RowValues& key, std::string& error)> remove;
};
constexpr const char* kDocumentColumn = "document"; // a document row in requests and answers: {"document": "..."}

struct TableInfo {
	std::string              name;
	std::string              section;           // "npcs", "spells", "items", "aas", "loot", "merchants", "factions", "tasks", "spawns", "fellowship", "quests"
	std::vector<std::string> key;               // key columns, in key order (from_schema: the primary key)
	std::vector<std::string> columns;           // hashed and written columns (key columns included), name order
	std::set<std::string>    server_maintained; // columns the server rewrites; never hashed nor taken from a request
	int                      order   = 0;       // parents lower: inserts in ascending order, deletes descending
	bool                     scripts = false;   // quest_scripts: Lua and header checks; quests.edit to draft or publish
	std::vector<std::string> binary;            // columns read with LENGTH() so their bytes are exact (blobs)
	std::set<std::string>    nullable;          // columns that may hold NULL; a request's null for any other is refused

	// slice M6
	std::string              label;             // the column shown as the row's name ("" none)
	std::vector<std::string> search;            // columns `q` matches: text ones with LIKE, number ones with =
	std::vector<Reference>   refs;
	Live                     live        = Live::Feed;
	int                      reload_type = 0;   // Live::Reload
	std::string              id_column;         // Live::NpcTypes, Live::SpawnGroups
	std::string              zone_column;       // the zone short name column (spawn2): repop zones, the zone filter
	uint8_t                  journal_domain = 0; // Live::Feed: the content journal's domain of its rows (0 none);
	                                             // its journal key is the journal_key columns' values joined by ':'
	std::vector<std::string> journal_key;       // the columns of the journal key (empty: `key`). aa_rank_effects and
	                                             // aa_rank_prereqs: rank_id (one journal row holds all of a rank's rows)
	// The journal keys a row moves, when they are not journal_domain and journal_key (hs_client_policy: the client
	// form, domain 6 key "1", and for a server key the server form, domain 24 key "1"). Null: the default.
	void (*journal_keys)(const RowValues& key, std::set<std::pair<uint8_t, std::string>>& out) = nullptr;
	// One journal row holds several table rows (aa_rank_effects, aa_rank_prereqs, hs_client_policy): a change set
	// row claims its journal key only when that key's source matched the journal before the publish's writes;
	// otherwise the key carries an edit made outside change sets and counts as a direct edit (slice M6b).
	bool                     journal_grouped = false;
	std::set<std::string>    maintained;        // declared server-maintained columns (InstallColumns keeps them out)
	std::string              updated_by_column; // the publish writes "hs-control:<admin>" here (hs_client_policy)
	// More checks of a whole row, beyond its columns (hs_client_policy: the policy's value checks): errors refuse a
	// put and a publish, warnings are answered. Null: none.
	void (*check_row)(const RowValues& row, std::vector<std::string>& errors, std::vector<std::string>& warnings) = nullptr;
	bool                     editable    = true; // false: read-only in step 4 (why in read_only_why)
	std::string              read_only_why;
	bool                     from_schema = false; // columns from information_schema (LoadColumns)
	bool                     loaded      = false; // its columns are known (from_schema: the table exists)
	std::vector<ColumnInfo>  info;              // every column of the table, name order (from_schema)
	std::shared_ptr<const DocumentHooks> document; // a document descriptor (Live::Document)

	const ColumnInfo* Column(std::string_view name) const;
	bool              IsDocument() const { return document != nullptr; }
};

// Every table a change set may hold: quest_scripts and the content tables (slice M6), then the document
// descriptors registered at start. The content tables' columns are known once LoadColumns ran (hs-control's start,
// before any worker); until then (and for a table the database lacks) they are not `loaded`.
std::vector<const TableInfo*> Tables();
const TableInfo*              FindTable(std::string_view name);
// Adds a descriptor (a document descriptor: quest-data.md Q9's hs_quest). At start, before any worker. False when
// the name is taken, or a document descriptor lacks a hook.
bool RegisterTable(TableInfo t, std::string& error);
// The columns of one from_schema table (what LoadColumns does with information_schema; the tests call it): every
// column's info; written and hashed are the Writable ones, the rest server-maintained; the key is `primary_key`.
// False (the table left not loaded) when the table has no primary key or a key column is not writable.
bool InstallColumns(std::string_view table, std::vector<ColumnInfo> columns, const std::vector<std::string>& primary_key, std::string& error);
// Every from_schema table's columns from the connection's database. A table it lacks stays not loaded (logged); a
// query error fails.
bool LoadColumns(DBcore& db, std::string& error);

// The problems of a whole row against its columns ("npc_types.level: 300 is above 255"), then, when they fit, the
// descriptor's check_row errors; none for a document or a table whose columns are not from information_schema.
std::vector<std::string> CheckRow(const TableInfo& t, const RowValues& row);
// A partial row made whole: an update takes the columns `given` leaves out from `current` (the row now), an insert
// from the columns' defaults. False with `error` when an insert leaves out a column that has no literal default.
// Server-maintained or unknown names are left for RowFromRequest to refuse.
bool FillRow(const TableInfo& t, const RowValues& given, const std::optional<RowValues>& current, bool insert, RowValues& out, std::string& error);
// One key, one text: a change set row's key as the row stores it, so two puts naming the same row ("03" and "3", or
// case variants under a case-insensitive collation) are one change set row. With `current` (the row as read through
// the key) its key columns' values; otherwise an integer key column's value in plain decimal ("+03" -> "3"; text
// that is not an integer is left for CheckRow to refuse). A document's key is left as it is.
void NormalizeKey(const TableInfo& t, RowValues& key, const std::optional<RowValues>& current);

// The canonical key ({"path":"qeynos2/Guard_Bob.lua"}) from a key object; false with `error` when a key column is
// missing, extra or not text.
bool KeyValues(const TableInfo& t, const RowValues& given, RowValues& key, std::string& error);
std::string KeyJson(const RowValues& key);
// A row from a request: every column a descriptor column, not server-maintained; key columns present and equal to
// `key`; columns left out are refused (a whole row is written); null only for a nullable column. False with `error`
// otherwise.
bool RowFromRequest(const TableInfo& t, const RowValues& key, const RowValues& given, RowValues& row, std::string& error);

// ---- SQL from descriptors ----

using Escape = std::function<std::string(const std::string&)>;

// SELECT of the descriptor's hashed columns (binary ones as `c`, LENGTH(`c`)) for one key; FOR UPDATE when asked.
std::string SelectSql(const TableInfo& t, const RowValues& key, const Escape& esc, bool for_update);
// The row from a SelectSql result row, its fields in SelectSql's order (a binary column's LENGTH() text before its
// bytes). Pure: the SQL reader passes what it read.
RowValues RowFromSelect(const TableInfo& t, const std::vector<const char*>& fields);
// INSERT of a whole row plus `extra` server-maintained columns (names checked against the descriptor's
// server_maintained list; values already SQL: a quoted literal, NULL, a number). Empty when a column is unknown.
std::string InsertSql(const TableInfo& t, const RowValues& row, const std::map<std::string, std::string>& extra, const Escape& esc);
std::string UpdateSql(const TableInfo& t, const RowValues& key, const RowValues& row, const std::map<std::string, std::string>& extra, const Escape& esc);
std::string DeleteSql(const TableInfo& t, const RowValues& key, const Escape& esc);

// Reads one row through the text protocol (SelectSql); nullopt when absent. `ok` false on a query error.
std::optional<RowValues> ReadRow(DBcore& db, const TableInfo& t, const RowValues& key, bool for_update, bool& ok);

// The row as it is now, its canonical form and hash; all nullopt when it does not exist. A document comes from its
// read hook (row: {"document": the document}); a table row from ReadRow, canonical over the hashed columns.
struct Current {
	std::optional<RowValues>   row;
	std::optional<std::string> canonical;
	std::optional<std::string> hash;
};
// `ok` false on a read error, with `error`.
Current ReadCurrent(DBcore& db, const TableInfo& t, const RowValues& key, bool for_update, bool& ok, std::string& error);

// ---- Row changes, conflicts, order ----

enum class Op { Insert, Update, Delete };
const char*       OpName(Op op);
std::optional<Op> ParseOp(std::string_view name);

struct RowChange {
	std::string                table;
	std::string                key;       // canonical key JSON
	Op                         op = Op::Update;
	std::optional<std::string> base_hash; // 32 raw bytes; none for an insert
	std::optional<std::string> base_row;  // canonical JSON of the row when drafted
	std::optional<std::string> new_row;   // canonical JSON; none for a delete
	int                        seq = 0;
};

enum class Conflict { None, Changed, Exists, Gone };
const char* ConflictText(Conflict c); // "", "changed since it was drafted", "already exists", "no longer exists"

// The rule at publish: an insert's key must not exist; an update or delete needs the row, and its canonical hash now
// (`current_hash`, nullopt when absent) must equal base_hash.
Conflict CheckBase(const RowChange& c, const std::optional<std::string>& current_hash);

// The base a put records on a change set row (slices M6 and M8). A row the change set already updates or deletes
// keeps the base it was drafted on, so a change of the stored row since then is still a conflict at publish. With
// `rebase` (the GUI's "take theirs, reapply mine") the put names the row's current base_hash and the draft moves onto
// it: for a drafted update or delete, and for a drafted insert whose key now exists put as an update (the insert
// becomes an update of that row in one put), and only with a base_hash (the put checks it equals the row now).
struct BaseChoice {
	bool        keep_drafted = false; // the drafted row's base_hash and base_row stay
	std::string error;                // the rebase is refused (400)
};
BaseChoice ChooseBase(std::optional<Op> drafted, Op op, bool base_given, bool rebase);

// The row a partial put fills the columns it leaves out from: the change set's draft of the row, else the row now.
// A rebase always fills from the row now: its base is the row now, and the draft's other columns still hold the old
// base's values (filling from them would silently put back what the other side changed).
std::optional<RowValues> PartialFillFrom(const std::optional<RowValues>& drafted, const std::optional<RowValues>& now, bool rebase);

// Whether two loads of a change set's rows are the same (table, key, op, base, new row, seq): a publish compares the
// rows it checked with the rows under its lock.
bool SameRows(const std::vector<RowChange>& a, const std::vector<RowChange>& b);

// The row that puts back what a published row did: an insert becomes a delete, a delete an insert, an update an
// update; its base (hash and row) is the published row's new row, its new row the published row's base row.
RowChange RevertOf(const RowChange& published);

// Writes one row change on `db`: a document through its write or remove hook; a table row with InsertSql,
// UpdateSql or DeleteSql (`extra`: server-maintained columns, as there). False with `error`.
bool WriteChange(DBcore& db, const TableInfo& t, const RowChange& c, const std::map<std::string, std::string>& extra, std::string& error);

// ---- References ----

// One reference to check after a publish's writes (inside its transaction, so rows the same change set adds or
// removes count). Not an orphan: a row of `table` whose `column` is `value` (or composite `columns` match `values`)
// must exist. An orphan: no row of `table` may still match (`from_*` name the deleted row).
struct RefCheck {
	std::string              table, column, value;
	std::vector<std::string> columns, values;       // composite check: target columns and values (empty for single-column)
	std::string              from_table, from_column, from_key;
	std::vector<std::string> from_columns;          // composite check: referring columns (or deleted row's target columns)
	bool                     orphan         = false;
	bool                     unchanged      = false; // the referring value was in the row before this change: a missing target warns
	bool                     partial        = false; // composite reference had only part of its key populated
	char                     list_separator = '\0';

	bool IsComposite() const { return !columns.empty() || !from_columns.empty(); }
};
// The references the inserted and updated rows name (values that name nothing skipped).
std::vector<RefCheck> ReferencesOf(const std::vector<RowChange>& rows);
// The rows that must not be left naming a deleted row: every descriptor's reference to the deleted row's table.
std::vector<RefCheck> OrphansOf(const std::vector<RowChange>& rows);
// Counts the rows of `table` whose `column` is `value` (at most a few; nullopt on a read error).
using CountRows = std::function<std::optional<uint64_t>(
	const std::string& table, const std::string& column, const std::string& value, char list_separator)>;
// Counts the rows of `table` matching every (column, value) pair (at most a few; nullopt on a read error).
using CountCompositeRows = std::function<std::optional<uint64_t>(
	const std::string& table, const std::vector<std::string>& columns, const std::vector<std::string>& values)>;
struct RefResult {
	bool                     ok = true; // false: a count failed (`errors` says which)
	std::vector<std::string> errors;
	std::vector<std::string> warnings;
};
// Every ReferencesOf and OrphansOf check: a missing target is an error (a warning when the value was already
// there), a partial composite key or a row left naming a deleted one an error.
RefResult CheckReferences(const std::vector<RowChange>& rows, const CountRows& count,
	const CountCompositeRows& count_composite);
RefResult CheckReferences(const std::vector<RowChange>& rows, const CountRows& count);
// After all draft writes, verify both ends of an evolution stage move and changes to item evolution fields.
RefResult CheckEvolutionChains(DBcore& db, const std::vector<RowChange>& rows);
// After all draft writes, refuse deleting a grid still used by spawn2.pathgrid in the same zone.
RefResult CheckGridSpawns(DBcore& db, const std::vector<RowChange>& rows);
// After all draft writes: a zone row keeps its number, name and version; versions are unique and need version 0;
// version 0, and a version with spawn points, cannot be deleted.
RefResult CheckZoneRows(DBcore& db, const std::vector<RowChange>& rows);
// SQL predicate for a reference value, including a delimited list column or composite column tuple.
std::string ReferencePredicateSql(const std::string& column, const std::string& value, const Escape& esc,
	char list_separator = '\0');
std::string ReferencePredicateSql(const std::vector<std::string>& columns, const std::vector<std::string>& values,
	const Escape& esc);
// SELECT COUNT(*) over at most 1000 matching rows, for CountRows / CountCompositeRows.
std::string CountSql(const std::string& table, const std::string& column, const std::string& value, const Escape& esc,
	char list_separator = '\0');
std::string CountSql(const std::string& table, const std::vector<std::string>& columns,
	const std::vector<std::string>& values, const Escape& esc);
// SELECT COUNT(*) over at most 1000 spawn2 rows in zone `zoneid` that use `pathgrid = grid_id`.
std::string GridSpawnCountSql(const std::string& zoneid, const std::string& grid_id, const Escape& esc);

// The order rows are written in: every delete first, children before parents (descending table order), then
// inserts and updates, parents first (ascending); by key within a table. Tables not in the descriptors sort last.
std::vector<const RowChange*> WriteOrder(const std::vector<RowChange>& rows);

// ---- States and the review rule ----

enum class State { Draft, Submitted, Approved, Rejected, Published, Abandoned, Failed };
const char*          StateName(State s); // as hs_change_sets.state stores it
std::optional<State> ParseState(std::string_view name);

enum class Action { Edit, Submit, Approve, Reject, Publish, Abandon, Revert };
const char* ActionName(Action a);

// What a caller may do (hs-control's permissions, without depending on them).
struct Who {
	uint32_t id          = 0;
	bool     edit        = false; // changes.edit
	bool     submit      = false; // changes.submit
	bool     publish     = false; // changes.publish: their own change sets go live directly
	bool     approve     = false; // changes.approve
	bool     quests_edit = false; // quests.edit: owner-level trust while zone Lua has no sandbox
};

struct SetInfo {
	State    state      = State::Draft;
	uint32_t created_by = 0;
	bool     scripts    = false; // holds quest_scripts rows
};

struct Decision {
	bool        allowed = false;
	int         status  = 0;     // HTTP status when refused (403, 409)
	std::string code;            // "forbidden", "conflict"
	std::string message;
	State       next   = State::Draft; // the state after the action (Publish: Published, or Submitted on review)
	bool        review = false;        // Publish by a caller without changes.publish: submitted instead
};

// The review rule (step4-plan.md section 5, answer 33; management.md "Roles"):
//   Edit     changes.edit (+quests.edit for scripts); the author or an approver; draft, failed or rejected (an edit
//            returns a failed or rejected change set to draft); a submitted or approved one is frozen.
//   Submit   changes.submit; the author; draft, failed or rejected -> submitted.
//   Approve  changes.approve (+quests.edit for scripts); not the author; submitted -> approved.
//   Reject   changes.approve; not the author; submitted or approved -> rejected.
//   Publish  approved: changes.approve (+quests.edit for scripts). Draft, failed or rejected: the author with
//            changes.publish publishes directly; the author with only changes.submit submits it (review). Anyone
//            else: 403. Submitted: 409 until approved.
//   Abandon  changes.edit; the author or an approver; anything not published or abandoned.
//   Revert   changes.edit (+quests.edit for scripts); published only; the revert is a new draft (reviewed as any).
Decision Decide(Action a, const SetInfo& set, const Who& who);

// ---- Effects and merged delivery ----

// What a change set must reload (hs_change_sets.effects): the content.published fields, without the version (the
// publish's) and the change set id, from each row's descriptor (Live): quest_scripts set `quests`; NPC types and
// spawn groups their ids; reload tables their reload type; spawn2 rows, with a repop, their zones (before and after);
// journaled tables nothing (the adopt carries them).
struct EffectOptions {
	bool                     reset_quest_timers = false;
	bool                     repop              = false;
	std::set<uint32_t>       more_npc_types;  // resolved by the publish: NPC types naming a changed tint
	std::vector<std::string> more_zones;      // resolved by the publish (repop only): zones whose spawn points use a changed spawn group
};
protocol::Published EffectsOf(const std::vector<RowChange>& rows, const EffectOptions& o);
protocol::Published EffectsOf(const std::vector<RowChange>& rows, bool reset_quest_timers);
// What the publish resolves for EffectsOf: the changed tints' ids, the changed spawn groups' ids, the zones of the
// changed spawn points (before and after, distinct, in row order).
// Validate both sides when moving an entry between recipes.
std::set<uint32_t> RecipeIdsOf(const std::vector<RowChange>& rows);
std::string RecipeProblem(bool enabled, bool quest, uint64_t containers, uint64_t components, uint64_t products);

std::set<uint32_t>       TintIdsOf(const std::vector<RowChange>& rows);
std::set<uint32_t>       SpawnGroupIdsOf(const std::vector<RowChange>& rows);
std::vector<std::string> SpawnZonesOf(const std::vector<RowChange>& rows);

struct Pending {
	uint64_t            id      = 0;
	uint32_t            version = 0;
	protocol::Published effects;
};
// Pending change sets (live_state pending) merged into as few content.published requests as fit
// (protocol::MergePublished; one that does not fit starts the next request), each naming its change sets and the
// highest version among them. In id order.
std::vector<protocol::Published> MergePending(const std::vector<Pending>& pending);

// ---- Direct edits ----

// One journaled row a publish carried that no change set row named (an edit of a fed table outside change sets).
struct DirectEdit {
	uint8_t     domain = 0;
	std::string key;
	uint64_t    hash    = 0;     // the row's journal hash at the new version
	bool        deleted = false;
};
// SHA-256 (hex) over the direct edits, sorted by domain and key: what an approval saw (hs_change_sets
// approved_direct_edits). The publish of an approved change set is refused when the direct edits it would carry
// hash differently (an approver approves the edits outside change sets that ride with it, owner's answer 33).
std::string DirectEditsHash(std::vector<DirectEdit> edits);
// The journal keys (domain, key text) of a change set's rows of journaled tables (TableInfo::journal_domain,
// journal_key, journal_keys): the rows of a publish's journal that are its own, not direct edits.
std::set<std::pair<uint8_t, std::string>> JournalKeysOf(const std::vector<RowChange>& rows);
// The same, only the keys of journal_grouped tables (those the publish checks against the journal before writing).
std::set<std::pair<uint8_t, std::string>> GroupedJournalKeysOf(const std::vector<RowChange>& rows);
// Whether a source hash matches a journal row: both absent (or the journal's a tombstone), or equal hashes.
bool SourceMatchesJournal(const std::optional<uint64_t>& source, bool journal_present, bool journal_deleted, uint64_t journal_hash);
// A publish's own journal keys and the grouped ones it gives up (slice M6b): every JournalKeysOf key, less each
// GroupedJournalKeysOf key whose source did not match the journal before the writes (check sets matches; returning
// false is a read failure, which SplitOwnKeys returns at once). The given-up keys go live as direct edits.
struct OwnKeys {
	std::set<std::pair<uint8_t, std::string>>    own;
	std::vector<std::pair<uint8_t, std::string>> direct_grouped; // in key order
};
bool SplitOwnKeys(const std::vector<RowChange>& rows,
	const std::function<bool(const std::pair<uint8_t, std::string>& key, bool& matches)>& check, OwnKeys& out);
// The keys a publish's journal changed that are not its own: its direct edits, in the given order.
std::vector<std::pair<uint8_t, std::string>> DirectKeysOf(const std::vector<std::pair<uint8_t, std::string>>& journaled,
	const std::set<std::pair<uint8_t, std::string>>& own);

// ---- Tables ----

// hs_change_sets and hs_change_set_rows (content DB), made when missing (engine tables, step4-plan.md).
bool EnsureTables(DBcore& db, std::string& error);

} // namespace hs::content::changes
