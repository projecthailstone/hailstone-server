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

// hailstorm: the logs schema's grants (docs/server/hot-patch-ops.md 12.6, slice D5-9).
//
// The audit log is append-only by grants. MariaDB grants only add, so a schema-level grant on the logs schema would
// give UPDATE, DELETE, DROP and ALTER on hs_audit_log whatever its table grant says. The game user therefore holds,
// on the logs schema:
//   * CREATE on the schema (CREATE TABLE IF NOT EXISTS of the engine DDL registry, and migrations that add a logs
//     table; such a table is in kLogs, so it already has its grant below: MariaDB lets an administrator grant on a
//     table that does not exist yet);
//   * ALL PRIVILEGES on each other kLogs table (db_roles.cpp): stock code and upstream migrations ALTER, TRUNCATE and
//     purge them;
//   * only SELECT, and INSERT of every column but `id` (AUTO_INCREMENT), seal_seq and hash, on hs_audit_log: a row
//     inserted with its own seal would be a forged entry the chain accepts, or a seal_seq the sealer can never take;
// hs-control's sealer connects as its own user (hs_sealer) with SELECT on hs_audit_log and UPDATE of seal_seq and
// hash only (column privileges).
//
// The SQL is made here from kLogs, so a logs table added in code is granted by the next run of
// `world database:grants` (an administrator pipes its output into mariadb as root; utils/db/d5_9_grants.sh), and
// tests/db_grants_test.h checks that every kLogs table has its grant. `world database:grants --check` reads the
// connected user's own privileges (information_schema) and says what is missing or too wide.

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

class DBcore;

namespace hs::db::grants {

constexpr const char* kSealerUser  = "hs_sealer";
constexpr const char* kAuditTable  = "hs_audit_log";

// 'user'@'host', each part quoted for SQL (a quote or backslash in a name is escaped).
std::string Account(std::string_view user, std::string_view host);

// "user@host", "user" (host %), or "'user'@'host'" into its parts. False for an empty user or a malformed text.
bool ParseAccount(std::string_view text, std::string* user, std::string* host);

// The columns of hs_audit_log the game user may insert (common/hs_audit.cpp Write()): all but `id`, seal_seq and hash.
const std::vector<std::string>& AuditInsertColumns();

// Logs tables that later slices add to kLogs (step5-plan.md 1.6). They are granted before they exist (MariaDB lets an
// administrator grant ALL PRIVILEGES on a table that is not there yet), so the build that adds one works without
// running the grants again; world checks the grants at boot all the same (WorldBoot::CheckLogsGrants).
const std::vector<std::string>& ReservedLogsTables();

// The tables the game user gets every privilege on: kLogs but hs_audit_log, and ReservedLogsTables(), sorted.
std::vector<std::string> GameTables();

// The administrator's statements for the logs schema, in order, each ending in ';':
//   1. CREATE TABLE IF NOT EXISTS `schema`.`hs_audit_log` (the registry's statement, run as the administrator: the
//      privileged creation, so the game user never needs more than CREATE on the schema);
//   2. per game account: a schema-level CREATE first (so the REVOKE that follows always finds a grant and the text
//      can run again), REVOKE ALL PRIVILEGES on the schema, CREATE on the schema again; ALL PRIVILEGES on each table of
//      GameTables(); on hs_audit_log SELECT, then REVOKE ALL, then SELECT and INSERT of AuditInsertColumns() (a
//      wider table grant made by hand goes);
//   3. with a sealer account: SELECT on hs_audit_log first, REVOKE ALL on it, then SELECT and UPDATE (`seal_seq`,
//      `hash`). The sealer user itself is made by the caller (it has a password; utils/db/d5_9_grants.sh).
// Empty when `logs_schema` is empty: the audit log can only be protected in a schema of its own (a split server,
// docs/server/databases.md "Splitting a server").
std::vector<std::string> LogsGrantSql(
	std::string_view logs_schema, const std::vector<std::string>& game_accounts, std::string_view sealer_account
);

// One user's privileges as information_schema shows them, upper case ("SELECT", "ALL" is never shown: MariaDB lists
// each privilege), for the logs schema.
struct Privileges {
	std::set<std::string>                             global;  // USER_PRIVILEGES (USAGE left out)
	std::set<std::string>                             schema;  // SCHEMA_PRIVILEGES on the logs schema
	std::map<std::string, std::set<std::string>>      tables;  // TABLE_PRIVILEGES, by table (lower case)
	std::map<std::string, std::set<std::string>>      columns; // COLUMN_PRIVILEGES, "table.column" -> privileges
	std::set<std::string>                             existing; // tables that exist in the logs schema (lower case)
};

struct CheckResult {
	bool                     audit_protected = false; // nothing lets this user change or drop hs_audit_log rows
	std::vector<std::string> problems;                // one line each; empty is a pass
	std::vector<std::string> missing_tables;          // CheckGame: logs tables the game user cannot read or write
};

// The game user: audit protected (no INSERT reaching seal_seq or hash), SELECT and INSERT of AuditInsertColumns() on
// hs_audit_log, SELECT INSERT UPDATE DELETE on every other kLogs
// table, CREATE on the schema, and DML on every table that exists in the schema (a table made there that is not in
// kLogs would be unusable).
CheckResult CheckGame(const Privileges& p);

// The sealer: SELECT on hs_audit_log, UPDATE of seal_seq and hash, and nothing else that changes the table (no INSERT).
CheckResult CheckSealer(const Privileges& p);

// The sealer's credentials file (hailstorm.json control.sealer_credentials_file, default hs-control/sealer.json; made
// by utils/db/d5_9_grants.sh, mode 0600): {"user": "hs_sealer", "password": "..."}. The password is never logged.
struct SealerCredentials {
	std::string user;
	std::string password;
};
bool ParseSealerCredentials(const std::string& json_text, SealerCredentials* out, std::string* error);
// False with `error` empty when the file does not exist; with `error` set when it cannot be read or parsed.
bool LoadSealerCredentials(const std::string& path, SealerCredentials* out, std::string* error);

// Reads the connected user's own privileges for `logs_schema` (GRANTEE = CURRENT_USER()).
bool ReadPrivileges(DBcore& db, std::string_view logs_schema, Privileges* out, std::string* error);

} // namespace hs::db::grants
