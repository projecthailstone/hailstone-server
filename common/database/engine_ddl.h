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

// hailstorm: DDL run by code (docs/server/hot-patch-ops.md 5.4, slice D5-3b).
//
// Step 4 let code make its own "engine tables" when missing. In a hot patch the first process of the new release to
// boot would then change the schema outside the expand phase, possibly while the old release runs. So:
//
//   * every such statement is in one registry (EngineDdlList, engine_ddl.cpp), each with a stable name, and the code
//     runs it through EnsureDdl. utils/scripts/engine_ddl_lint.py fails on DDL anywhere else in common/, zone/, world/,
//     hs-control/ (outside the migration manifests and a short list of offline tools) and on a registry name missing
//     from utils/scripts/engine_ddl_allow.txt, and runs every registry statement through the migration linter's expand
//     rules. New schema changes are custom migrations (phase expand), never new registry entries;
//   * the process-wide mode decides what EnsureDdl does: Create runs the statement (a stand-alone server, today's
//     behaviour); Check only reads information_schema and fails, naming what is missing, when the table, a column or
//     an index the statement makes is not there. hailstorm.json database.migrate_at_boot false (the cluster layout)
//     sets Check in every process (EQEmuConfig);
//   * world database:updates with the expand phase runs every registry statement in Create mode
//     (DatabaseUpdate::RunUpdates), so the release's engine tables exist before any process of it starts. World runs
//     the zone's and hs-control's statements too: the registry is in common for that reason.

#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

class DBcore;

namespace hs::db {

enum class DdlMode : uint8_t { Create, Check };
void        SetDdlMode(DdlMode mode);
DdlMode     GetDdlMode();
const char* DdlModeName(DdlMode mode);
// The mode database.migrate_at_boot gives: true (or unset, which follows server.auto_database_updates) Create.
DdlMode DdlModeFor(bool migrate_at_boot);

// Which connection a statement runs on: the player database (`database`; runtime and logs tables reach their own
// schema through hs::db::QualifyTables) or the content database (`content_db`).
enum class DdlTarget : uint8_t { Player, Content };
const char* DdlTargetName(DdlTarget target);

// What an ALTER entry must also do when it adds a given column to a table that has rows: in create mode, when
// `column` is missing just before the statement runs (the table exists), `sql` runs right after it. quest_scripts'
// data_name NULLs every handlers so the next load scans each script again (script_store.cpp, IsStale): a column
// added NULL cannot tell "not scanned" from "no quest.data call" by itself. It lives with the statement so world
// database:updates --phase expand, which adds the column in a cluster, does it too.
struct DdlFollowUp {
	std::string column; // lower case; empty: none
	std::string sql;
};

struct EngineDdl {
	std::string name; // the table for a CREATE TABLE; table.what for an ALTER
	DdlTarget   target = DdlTarget::Player;
	std::string sql;  // one statement
	DdlFollowUp follow_up;
};
// In the order they must run (an ALTER after its CREATE, a foreign key's table before it).
const std::vector<EngineDdl>& EngineDdlList();
const EngineDdl*              FindEngineDdl(std::string_view name);
// The statement of a registry entry; empty for an unknown name.
const std::string& EngineDdlSql(std::string_view name);

// What a statement makes, read from its text: CREATE TABLE [IF NOT EXISTS] t (columns, keys) and
// ALTER TABLE t ADD [COLUMN] [IF NOT EXISTS] c ..., ADD KEY|INDEX [IF NOT EXISTS] k (...). Names are lower case.
struct DdlShape {
	std::string              table;
	bool                     create = false;
	std::vector<std::string> columns;
	std::vector<std::string> indexes; // only those an ALTER adds: CREATE TABLE IF NOT EXISTS never changes keys
};
bool ParseDdl(std::string_view sql, DdlShape* out, std::string* error);

// What the database holds for a table (lower-case names).
struct TableState {
	bool                  exists = false;
	std::set<std::string> columns;
	std::set<std::string> indexes;
};
// "table t", "column t.c", "index t.k": what `shape` makes that `state` lacks.
std::vector<std::string> MissingFor(const DdlShape& shape, const TableState& state);

class SchemaReader {
public:
	virtual ~SchemaReader() = default;
	virtual bool Read(const std::string& table, TableState* out, std::string* error) = 0;
};
// information_schema on `db`, in the table's own schema (hs::db::Schema of its role, else the connection's DATABASE()).
class DbSchemaReader : public SchemaReader {
public:
	explicit DbSchemaReader(DBcore& db) : m_db(db) {}
	bool Read(const std::string& table, TableState* out, std::string* error) override;

private:
	DBcore& m_db;
};

// True for MariaDB's "command denied to user" and "Access denied for user" errors (1142, 1143, 1044).
bool IsPrivilegeDenied(std::string_view error);

// The rule, without a database: in Create mode `run` runs the statement (and `follow_up` after it when its column
// was missing: `reader` is asked first, only then); in Check mode `reader` says what is there and nothing runs.
// A statement the user may not run (IsPrivilegeDenied; hs_audit_log for the game user once D5-9's grants are in place,
// hot-patch-ops.md 12.6) is checked instead, as in Check mode: what it makes must already be there.
// False, with the reason (the missing names in Check mode), when the statement failed or something is missing.
using DdlRunner = bool (*)(void* ctx, const std::string& sql, std::string* error);
bool EnsureDdlWith(DdlMode mode, std::string_view name, const std::string& statement, SchemaReader& reader,
	DdlRunner run, void* ctx, std::string* error, const DdlFollowUp& follow_up = {});

// The helper every engine statement goes through, in the process's mode (only the registry calls it:
// engine_ddl_lint.py's ensure-ddl rule; code calls EnsureEngineDdl). Logs an error naming the statement and what
// is missing; a Check that passed is not repeated in this process.
bool EnsureDdl(DBcore& db, std::string_view name, const std::string& statement, std::string* error = nullptr);
// EnsureDdl of a registry entry by name.
bool EnsureEngineDdl(DBcore& db, std::string_view name, std::string* error = nullptr);
// Every registry entry in `mode` (Create: world database:updates' expand phase). One line per failure in `problems`.
bool RunEngineDdl(DBcore& player, DBcore& content, DdlMode mode, std::vector<std::string>* problems);

} // namespace hs::db
