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

#include "common/database.h"

#include <cstdint>
#include <string_view>
#include <vector>

// hailstorm (docs/server/hot-patch-ops.md 5.1-5.2, slice D5-3a): when a migration may run. Unset counts as Offline
// for the upstream (9xxx) and bots tracks (owner answer 4.36: offline unless reviewed and marked expand); a custom
// entry must name its phase (tests/database_update_test.h checks every one, and the runner refuses one without).
enum class MigrationPhase : uint8_t {
	Unset = 0,
	Expand,   // CREATE TABLE, ADD COLUMN at the end, ADD INDEX, seed rows: before any process of the new release starts
	Data,     // idempotent backfills: warm-up while both builds run, applied at the deploy's commit
	Contract, // DROP, RENAME, narrowing: a later release, once no running or rollback build reads what it removes
	Offline,  // needs every process stopped: maintenance window only, a hot patch carrying one is refused
};

struct ManifestEntry {
	int         version{};     // database version of the migration
	std::string description{}; // description of the migration ex: "add_new_table" or "add_index_to_table"
	std::string check{};       // query that checks against the condition
	std::string condition{};   // condition or "match_type" - Possible values [contains|match|missing|empty|not_empty]
	std::string match{};       // match field that is not always used, but works in conjunction with "condition" values [missing|match|contains]
	std::string sql{};         // the SQL DDL that gets ran when the condition is true
	bool        content_schema_update{}; // if true, this migration is a content schema update and should be ran against the content database
	bool        force_interactive; // if true, this migration will always be run interactively
	// hailstorm (D5-3a): the phase, and for contract entries the release (a commit sha, 7-40 hex) after which nothing
	// reads what the entry removes. `needs`: earlier custom versions that must be applied first.
	MigrationPhase   phase{MigrationPhase::Unset};
	std::string      after_release{};
	std::vector<int> needs{};
};

struct DatabaseVersion {
	int server_database_version;
	int bots_database_version;
	int custom_database_version;
};

namespace hs::migrations {
struct Applied;
}

class DatabaseUpdate {
public:
	// hailstorm (D5-3a): what one runner pass runs. phases: a bit per MigrationPhase (hs::migrations::Bit);
	// cluster: this process runs from a release (/server/releases/<sha>), so contract entries wait for their
	// after_release and no full dump is taken (the deploy keeps the GTID marks instead).
	struct RunOptions {
		uint8_t phases      = 0xff;
		bool    cluster     = false;
		bool    data_warmup = false; // run data entries without marking them applied (hot-patch-ops.md 5.1 rule 2)
	};
	// Runs the pending entries of the asked phases on every track. False when an entry failed, or an entry of an
	// asked phase was refused (needs, after_release, no phase) and so is still pending.
	bool RunUpdates(const RunOptions& options);
	// The boot check every server process makes (world, zone, UCS, hs-control): the upstream and bots versions are
	// at least the binary's, and every custom expand entry up to CUSTOM_REQUIRED_EXPAND is applied. Data and contract
	// entries never block boot. `missing` gets one line per missing piece.
	bool BootCheck(std::vector<std::string>* missing);
	// BootCheck on `db`, logged: true when the process must stop (it logs every missing entry). `process` names it.
	static bool RefuseWhenBehind(Database& db, std::string_view process);
	// Marks applied data entries stale (a rollback before commit, hot-patch-ops.md 5.1 rule 4). Refuses non-data.
	bool MarkStale(const std::vector<int>& versions, std::string* error);
	// The applied set as the DB holds it: hs_migrations_applied's custom rows (when the table exists) over
	// db_version.custom_version. table_exists may be null.
	bool LoadApplied(hs::migrations::Applied* applied, bool* table_exists);
	// Makes hs_migrations_applied when missing and records every custom entry at or below
	// db_version.custom_version that has no row (the set as the integer said it).
	bool EnsureAppliedTable();
	static const std::vector<ManifestEntry>& ServerEntries();
	static const std::vector<ManifestEntry>& BotsEntries();

	DatabaseVersion GetDatabaseVersions();
	DatabaseVersion GetBinaryDatabaseVersions();
	void CheckDbUpdates();
	std::string GetQueryResult(const ManifestEntry& e);
	static bool ShouldRunMigration(const ManifestEntry& e, std::string& query_result);
	int UpdateManifest(std::vector<ManifestEntry>& entries, int version_low, int version_high);
	// hailstorm: the first version in (version_low, version_high] that has no entry, or 0 when none is missing. The
	// custom track stops below such a gap: stamping past it would skip that migration forever once it is merged.
	static int FirstMissingVersion(const std::vector<ManifestEntry>& entries, int version_low, int version_high);
	// hailstorm: the custom (Hailstorm) migrations this binary carries, for release.json (common/hs_release.h).
	static const std::vector<ManifestEntry>& CustomEntries();

	DatabaseUpdate *SetDatabase(Database *db);
	DatabaseUpdate *SetContentDatabase(Database *db);
	DatabaseUpdate *SetSkipBackup(bool skip);
	bool HasPendingUpdates();

	static DatabaseUpdate* Instance()
	{
		static DatabaseUpdate instance;
		return &instance;
	}

private:
	bool m_skip_backup = false;
	bool m_backup_done = false;
	bool m_failed      = false; // an upstream or bots entry failed in this run
	bool m_no_backup   = false; // cluster mode: no full dump (hot-patch-ops.md 5.2, last paragraph)
	void BackupOnce();
	bool RunCustom(const RunOptions& options);
	Database *m_database         = nullptr;
	Database *m_content_database = nullptr;
	static bool CheckVersionsUpToDate(DatabaseVersion v, DatabaseVersion b);
	void InjectBotsVersionColumn();
	void InjectCustomVersionColumn();
};
