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

// Content history (docs/server/content-registry.md section 11, slice R6): every version writes, for each key it
// changed, the source row as the apply read it into hs_content_history; the first version written with history on
// writes every other journaled key too (the baseline). The row of key K at version V is the newest entry for K at or
// below V; none means the row did not exist; a delete entry means it was retired (or removed) at that version.
//
// From history: undo and rollback (the rows of every key changed after V written back, then a normal apply in the same
// transaction), the registry's records of a version whose tables were edited since (boot and adopt), the records of
// retired ids in a full build, and selective apply (keys left out keep the journal's version: their applied form comes
// from history). Retention (Content:HistoryDays) keeps the newest entry of each key at or before the cut.
//
// Row data is JSON: an object of the source row's columns (column name -> text, or null), or an array of them for a
// key with several rows (skill caps, zones, AA effects and prerequisites, the policy table). In the table it is
// MariaDB's COMPRESS() format (4-byte length, then zlib), so UNCOMPRESS(row_data) reads it in SQL. A value that is not
// UTF-8 is kept as {"hex": "..."}.
//
// Pure parts here (the unit tests drive them); the SQL is in common/content_apply.cpp's SqlApplyStore and in the
// table helpers below.

#include "common/content_feed.h"
#include "common/repositories/items_repository.h"
#include "common/types.h"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Database;

namespace hs::content {

constexpr uint8  kHistoryUpsert = 1;
constexpr uint8  kHistoryDelete = 2;
constexpr size_t kHistoryBatch  = 500;  // keys per read or insert
constexpr size_t kKeyHistoryShown = 20; // versions #content history lists

// Domains whose rows are hashed (no payload; content-registry.md 5.2): items, spell server data, AAs, quest data.
constexpr bool HashedDomain(uint8 domain) { return domain >= kDomainItems && domain <= kDomainQuests; }

struct HistoryEntry {
	uint8       domain   = 0;
	std::string key;
	uint32      version  = 0;
	uint8       op       = kHistoryUpsert;
	bool        has_data = false;
	std::string data;     // JSON (uncompressed here)
	RowKey Key() const { return {domain, key}; }
};

// ---- row data ----

// MariaDB COMPRESS() format: little-endian 32-bit length, then the zlib stream; empty for an empty text.
std::string PackHistory(std::string_view json);
bool        UnpackHistory(std::string_view blob, std::string& json, std::string& error);

// Hex text of bytes (for X'...' literals and HEX() reads), and back.
std::string HistoryHex(std::string_view bytes);
bool        HistoryUnhex(std::string_view hex, std::string& bytes);

using HistoryValue = std::optional<std::string>;                    // null: SQL NULL
using HistoryRow   = std::vector<std::pair<std::string, HistoryValue>>; // columns in table order
std::string HistoryJson(const std::vector<HistoryRow>& rows, bool multi);
bool        ParseHistoryJson(std::string_view json, std::vector<HistoryRow>& rows, std::string& error);
// The value of a column ("`class`" and "class" are the same column); null when the row lacks it.
const HistoryValue* FindHistoryValue(const HistoryRow& row, std::string_view column);

// ---- the tables of the built-in domains (1-5, 16-21), and the generic SQL for any keyed table ----

struct HistoryTable {
	uint8                    domain = 0;
	std::string              table;
	std::vector<std::string> keys;   // key columns, in the row key's order (joined by ':')
	std::string              filter; // an extra condition on every read and delete ("" none)
	std::string              order;  // the order of a multi-row key's rows
	bool                     multi  = false;
	// A table only some of whose columns are content (zone: the feed carries short_name, long_name and expansion;
	// the zone server reads the rest from the table, unjournaled): a restore writes back only these columns of the
	// rows that are still there (matched by row_id), inserts the rows that are gone, and deletes the rows history
	// does not have. Empty: every column (DELETE, then INSERT).
	std::string              row_id;
	std::vector<std::string> fed;
};
const HistoryTable* FindHistoryTable(uint8 domain);

// The WHERE text matching these keys (and the filter); false when a key does not have the table's parts.
bool HistoryKeysWhere(
	const HistoryTable& t, const std::vector<std::string>& keys,
	const std::function<std::string(const std::string&)>& escape, std::string& where, std::string& error);
// The statements that put one key back as `json` holds it: DELETE of the key's rows, then an INSERT of each row.
// json null: the DELETE only (the key did not exist). A table with fed columns (t.fed) takes `current`, the row_id of
// each row the key has now: an UPDATE of the fed columns of each row still there, an INSERT of each one that is gone,
// a DELETE of each one history does not have.
bool HistoryRestoreSql(
	const HistoryTable& t, const std::string& key, const std::string* json,
	const std::function<std::string(const std::string&)>& escape, std::vector<std::string>& out, std::string& error,
	const std::vector<std::string>* current = nullptr);

// SQL on a connection: the rows of these keys as history keeps them (key -> JSON; a key with no row is left out). With
// hash_expr, also that SQL expression per key (a single-row table: the journal's SQL hash).
struct SourceRow {
	std::string           data;
	std::optional<uint64> hash; // the SQL hash, when asked for
};
bool ReadHistoryRows(
	Database& db, const HistoryTable& t, const std::vector<std::string>& keys, std::map<std::string, SourceRow>& out,
	std::string& error, const std::string& hash_expr = "");
bool RestoreHistoryRow(Database& db, const HistoryTable& t, const std::string& key, const std::string* json, std::string& error);

// A whole query's rows as one history JSON array (a domain whose one key is a whole table: the client policy), and
// that array written back into a table after `DELETE FROM table [WHERE where]`.
bool ReadQueryJson(Database& db, const std::string& sql, std::string& json, std::string& error);
bool WriteTableJson(
	Database& db, const std::string& table, const std::string& where, const std::string* json, std::string& error);

// ---- what a row was ----

// The payload an apply plans with for a history row: domains 1-5 rebuilt as Feed::ReadSource builds them; hashed
// domains (16-22) none; other domains through their DomainHandler's payload hook (none: a hashed row of Hash(json)).
// hashed is set for rows that carry no payload.
bool HistoryPayload(uint8 domain, const std::string& json, std::string& payload, bool& hashed, std::string& error);
// The journal's hash of a history row whose domain hashes in C++ (payload domains, and handler domains without a
// payload hook: Hash(json)). False for domains hashed in SQL (16-21): their hash comes with the row (SourceRow).
bool HistoryHash(uint8 domain, const std::string& json, uint64& hash, std::string& error);
bool HistoryItem(const std::string& json, ItemsRepository::Items& out, std::string& error);
bool HistoryShield(const std::string& json, uint8& type, std::string& error);

// ---- reading history ----

// Of the entries of one key, the newest at or below `version` (live_only: the newest upsert at or below it).
std::optional<HistoryEntry> NewestAtOrBelow(const std::vector<HistoryEntry>& entries, uint32 version, bool live_only);

// ---- undo and rollback ----

// The keys of the journal whose version is above `target` (live rows and tombstones): what a rollback writes back.
std::vector<RowKey> KeysChangedAfter(const State& journal, uint32 target);
// The keys whose source differs from the journal (new, changed, or gone), resend marks aside: unapplied edits.
std::vector<RowKey> UnappliedKeys(const State& journal, const Rows& source);

struct RestoreStep {
	RowKey      key;
	bool        has_data = false; // false: the key did not exist at the target version (or was retired then)
	std::string data;
	uint32      from     = 0;     // the history entry's version (0: none)
};
struct RollbackPlan {
	uint32                   target = 0;
	std::vector<RestoreStep> steps;
};
// The writes that put the content back as it was at `target`: one step per key changed after it, with the history
// entry `at` holds for it (the newest at or below target; absent: none). Refused, with why: nothing applied, a target
// that is not an older version, a target older than the history floor (history_from; 0: no history), and a key of a
// domain without a way back (restorable false).
bool PlanRollback(
	const State& journal, uint32 target, uint32 floor, const std::map<RowKey, HistoryEntry>& at,
	const std::function<bool(uint8)>& restorable, RollbackPlan& plan, std::string& error);

// ---- retention ----

struct HistoryMark {
	RowKey key;
	uint32 version = 0;
	uint8  op      = kHistoryUpsert;
};
// The version history must still rebuild after `days` days: the newest version applied before now - days (versions:
// version and applied_at, seconds). 0: none that old, or days 0 (keep everything).
uint32 RetentionCut(const std::vector<std::pair<uint32, int64>>& versions, int64 now, uint32 days);
// The entries to delete for a cut: of each key's entries at or below the cut, all but the newest, and when that newest
// is a delete, all but it and the newest upsert before it (a retired id keeps the record it was retired with).
std::vector<HistoryMark> RetentionDeletes(const std::vector<HistoryMark>& marks, uint32 cut);

// ---- selective apply (content-registry.md 4, owner's answer 16) ----

struct Selection {
	std::map<uint8, std::set<std::string>> keys;
	std::set<uint8>                        whole; // <domain>:*
	bool        Empty() const { return keys.empty() && whole.empty(); }
	bool        Has(const RowKey& key) const;
	std::string Text() const; // "16:1001,1002 2:*"
	size_t      Count() const;
};
// "16:1001,1002 2:44994 note words": selections until the first word that is not <domain>:<keys>; the rest is the
// note. A domain is its number or its name (DomainName, spaces as underscores). False, with why, for no selection, an
// unknown domain or an empty key.
bool ParseSelection(std::string_view text, Selection& out, std::string& note, std::string& error);
// The wire form in ServerHailstoneContentApply_Struct.only: Text(), and back.
bool ParseSelectionText(std::string_view text, Selection& out, std::string& error);

// The rows a selective apply plans with: every selected source row; for every live journal key not selected, the
// source row when it still has the journal's hash, else the key goes to `held` (its applied form must come from
// history). Unselected new rows and unselected tombstones are left out: Plan keeps the journal's entry for them.
void SelectSource(const State& journal, const Rows& source, const Selection& only, Rows& out, std::vector<RowKey>& held);

// ---- #content history ----

struct KeyHistoryLine {
	uint32      version    = 0;
	uint8       op         = kHistoryUpsert;
	bool        known      = false; // the version has an hs_content_versions row
	std::string applied_by;
	std::string applied_at;
	uint8       kind       = 0;
	uint32      rollback_to = 0;
	std::string note;
};
std::string KeyHistoryText(uint8 domain, const std::string& key, const std::vector<KeyHistoryLine>& lines, uint32 floor);
// A domain named by number or name ("16", "items").
bool ParseDomain(std::string_view text, uint8& domain);

} // namespace hs::content
