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
#include "database_update.h"

#include "common/database.h"
#include "common/database/database_dump_service.h"
#include "common/database/database_update_manifest_bots.h"
#include "common/database/database_update_manifest_custom.h"
#include "common/database/database_update_manifest.h"
#include "common/database/engine_ddl.h"
#include "common/database/migration_runner.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/hs_build_id.h"
#include "common/hs_named_lock.h"
#include "common/hs_release.h"
#include "common/path_manager.h"
#include "common/http/httplib.h"
#include "common/rulesys.h"
#include "common/strings.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <ranges>


constexpr int BREAK_LENGTH = 70;

DatabaseVersion DatabaseUpdate::GetDatabaseVersions()
{
	auto results = m_database->QueryDatabase("SELECT `version`, `bots_version`, `custom_version` FROM `db_version` LIMIT 1");
	if (!results.Success() || !results.RowCount()) {
		LogError("Failed to read from [db_version] table!");
		return DatabaseVersion{};
	}

	auto r = results.begin();

	return DatabaseVersion{
		.server_database_version = Strings::ToInt(r[0]),
		.bots_database_version = Strings::ToInt(r[1]),
		.custom_database_version = Strings::ToInt(r[2]),
	};
}

DatabaseVersion DatabaseUpdate::GetBinaryDatabaseVersions()
{
	return DatabaseVersion{
		.server_database_version = CURRENT_BINARY_DATABASE_VERSION,
		.bots_database_version = (RuleB(Bots, Enabled) ? CURRENT_BINARY_BOTS_DATABASE_VERSION : 0),
		.custom_database_version = CUSTOM_BINARY_DATABASE_VERSION,
	};
}

// the amount of versions we look-back to ensure we have all migrations
// we may not want to force these, but just warn about the look-backs
constexpr int LOOK_BACK_AMOUNT = 10;

// this check will take action
// hailstorm (D5-3a): every phase, as stock; contract entries wait for their release when this process runs from one
void DatabaseUpdate::CheckDbUpdates()
{
	RunOptions o;
	o.cluster = hs::release::ThisRelease().has_value();
	RunUpdates(o);
}

namespace {

namespace mig = hs::migrations;

// The runner's database (hot-patch-ops.md 5.2): the entry's own check query, its SQL on the player or the content
// database, and its hs_migrations_applied row with the GTID position after it.
class DbStore : public mig::Store {
public:
	DbStore(DatabaseUpdate& update, Database* db, Database* content_db, std::function<void()> before_first)
		: m_update(update), m_db(db), m_content_db(content_db), m_before_first(std::move(before_first)) {}

	bool NeedsRun(const ManifestEntry& e) override
	{
		EQEmuLogSys::Instance()->DisableMySQLErrorLogs();
		std::string result = m_update.GetQueryResult(e);
		EQEmuLogSys::Instance()->EnableMySQLErrorLogs();
		return DatabaseUpdate::ShouldRunMigration(e, result);
	}

	bool Apply(const ManifestEntry& e, std::string* error) override
	{
		auto* db = e.content_schema_update ? m_content_db : m_db;
		if (mig::IsBatched(e)) {
			const auto* c    = EQEmuConfig::get();
			const int   rows = c ? c->DeployMigrationBatchRows : 5000;
			const auto  sql  = mig::BatchSql(e.sql, rows);
			const auto  res  = mig::RunBatches(
				[&](uint64_t* n, std::string* err) {
					auto r = db->QueryDatabase(sql);
					if (!r.Success()) {
						*err = fmt::format("(#{}) [{}]", r.ErrorNumber(), r.ErrorMessage());
						return false;
					}
					*n = r.RowsAffected();
					return true;
				},
				rows
			);
			if (!res.ok) {
				*error = res.error;
				return false;
			}
			const uint64_t total = res.rows;
			LogInfo(
				"[{}] [{}] {} rows matched, in [{}] batches of [{}]", e.version, e.description, total, res.passes, rows
			);
			return true;
		}
		auto r = db->QueryDatabaseMulti(e.sql);
		// ignore empty query result "errors", as UpdateManifest does
		if (r.ErrorNumber() != 1065 && !r.ErrorMessage().empty()) {
			*error = fmt::format("(#{}) [{}]", r.ErrorNumber(), r.ErrorMessage());
			return false;
		}
		return true;
	}

	bool Record(const ManifestEntry& e, MigrationPhase phase, std::string* error) override
	{
		EQEmuLogSys::Instance()->DisableMySQLErrorLogs();
		auto g = m_db->QueryDatabase("SELECT @@GLOBAL.gtid_current_pos");
		EQEmuLogSys::Instance()->EnableMySQLErrorLogs();
		std::string gtid;
		if (g.Success() && g.RowCount() > 0 && g.begin()[0]) {
			gtid = g.begin()[0];
		}
		auto r = m_db->QueryDatabase(fmt::format(
			"INSERT INTO `hs_migrations_applied` (`set`, `version`, `phase`, `state`, `applied_at`, `release`, "
			"`gtid_after`) VALUES ('custom', {}, '{}', 'applied', NOW(), '{}', '{}') ON DUPLICATE KEY UPDATE "
			"`phase` = VALUES(`phase`), `state` = 'applied', `applied_at` = NOW(), `release` = VALUES(`release`), "
			"`gtid_after` = VALUES(`gtid_after`)",
			e.version, mig::PhaseName(phase), Strings::Escape(hs::BuildId()), Strings::Escape(gtid)
		));
		if (!r.Success()) {
			*error = r.ErrorMessage();
			return false;
		}
		return true;
	}

	void BeforeFirstApply() override
	{
		if (m_before_first) {
			m_before_first();
		}
	}

private:
	DatabaseUpdate&       m_update;
	Database*             m_db;
	Database*             m_content_db;
	std::function<void()> m_before_first;
};

// GET_LOCK(kRunnerLock) on the runner's connection for one pass (or one --mark-stale). A reconnect mid-pass drops
// it unseen; a pass is short next to that, and the entries' own checks still stand behind it.
class RunnerLock {
	static constexpr int kRunnerLockStepSeconds = 5; // one GET_LOCK wait: under every connection's read timeout

public:
	explicit RunnerLock(Database* db) : m_db(db) {}
	RunnerLock(const RunnerLock&)            = delete;
	RunnerLock& operator=(const RunnerLock&) = delete;
	~RunnerLock()
	{
		if (m_held) {
			m_db->QueryDatabase(fmt::format("SELECT RELEASE_LOCK('{}')", mig::kRunnerLock));
		}
	}

	bool Take()
	{
		if (Get(0) == hs::db::LockResult::Taken) {
			return true;
		}
		LogInfo(
			"Another migration runner holds [{}]: waiting up to [{}] s for it to finish", mig::kRunnerLock,
			mig::kRunnerLockWaitSeconds
		);
		// Short GET_LOCK waits, again and again: a connection with a read timeout (the main connection's 10 s since
		// W5-1b, which `world database:updates` uses) would drop one long wait as a lost connection.
		auto r = hs::db::LockResult::HeldElsewhere;
		for (int waited = 0; waited < mig::kRunnerLockWaitSeconds; waited += kRunnerLockStepSeconds) {
			r = Get(std::min(kRunnerLockStepSeconds, mig::kRunnerLockWaitSeconds - waited));
			if (r != hs::db::LockResult::HeldElsewhere) { // 0: the wait ran out
				break;
			}
		}
		if (r != hs::db::LockResult::Taken) {
			LogError(
				"Cannot take the migration lock [{}] ({}): no migration runs", mig::kRunnerLock, hs::db::LockResultName(r)
			);
			return false;
		}
		return true;
	}

private:
	hs::db::LockResult Get(int wait_seconds)
	{
		auto r = m_db->QueryDatabase(fmt::format("SELECT GET_LOCK('{}', {})", mig::kRunnerLock, wait_seconds));
		const char* value = r.Success() && r.RowCount() > 0 ? r.begin()[0] : nullptr;
		const auto  res   = hs::db::InterpretGetLock(value);
		m_held            = res == hs::db::LockResult::Taken;
		return res;
	}

	Database* m_db;
	bool      m_held = false;
};

} // namespace

bool DatabaseUpdate::RunUpdates(const RunOptions& options)
{
	RunnerLock lock(m_database);
	if (!lock.Take()) {
		return false;
	}
	m_no_backup = options.cluster;
	m_failed    = false;
	InjectCustomVersionColumn();
	InjectBotsVersionColumn();
	if (!EnsureAppliedTable()) {
		LogError("Cannot make or fill [hs_migrations_applied]: no migration runs");
		return false;
	}
	auto v = GetDatabaseVersions();
	auto b = GetBinaryDatabaseVersions();
	CheckVersionsUpToDate(v, b);
	LogInfo(
		"Migration phases [{}]{}{}", mig::PhaseListName(options.phases), options.cluster ? " (release layout)" : "",
		options.data_warmup ? ", data entries as a warm-up only" : ""
	);

	// upstream (and below, bots): one integer, entries in order; an entry of a phase not asked for stops the track
	auto linear = [&](mig::Track track, std::vector<ManifestEntry>& entries, int db_v, int bin_v, const char* column) {
		int high = bin_v;
		if (const int blocked = mig::FirstBlockedVersion(track, entries, db_v, bin_v, options.phases)) {
			const auto it = std::ranges::find(entries, blocked, &ManifestEntry::version);
			LogWarning(
				"{} migration [{}] [{}] is [{}], not in the phases run [{}]: the {} track stops at [{}]. Run "
				"[world database:updates --phase offline] in a maintenance window",
				mig::TrackName(track), blocked, it != entries.end() ? it->description : std::string(),
				it != entries.end() ? mig::PhaseName(mig::EffectivePhase(track, *it)) : "?",
				mig::PhaseListName(options.phases), mig::TrackName(track), blocked - 1
			);
			high = blocked - 1;
		}
		const int now = UpdateManifest(entries, db_v, high);
		if (now > db_v) {
			LogInfo("Updates ran successfully, setting database version to [{}] from [{}]", now, db_v);
			m_database->QueryDatabase(fmt::format("UPDATE `db_version` SET `{}` = {}", column, now));
		}
	};

	linear(mig::Track::Server, manifest_entries, v.server_database_version, b.server_database_version, "version");
	const bool custom_ok = RunCustom(options);
	if (b.bots_database_version > 0) {
		linear(mig::Track::Bots, bot_manifest_entries, v.bots_database_version, b.bots_database_version, "bots_version");
	}
	// hot-patch-ops.md 5.4 (slice D5-3b): the expand phase also makes this build's engine tables (the registry in
	// common/database/engine_ddl.cpp, zone's and hs-control's included), so they exist before any process of the
	// release starts, whatever mode those processes run EnsureDdl in
	bool engine_ok = true;
	if (options.phases & mig::Bit(MigrationPhase::Expand)) {
		std::vector<std::string> problems;
		engine_ok = hs::db::RunEngineDdl(
			*m_database, m_content_database ? *m_content_database : *m_database, hs::db::DdlMode::Create, &problems
		);
		for (const auto& p : problems) {
			LogError("Engine table {}", p);
		}
		if (engine_ok) {
			LogInfo("Engine tables: [{}] statements ran (expand)", hs::db::EngineDdlList().size());
		}
	}
	return custom_ok && !m_failed && engine_ok;
}

bool DatabaseUpdate::RunCustom(const RunOptions& options)
{
	mig::Applied applied;
	if (!LoadApplied(&applied, nullptr)) {
		LogError("Cannot read [hs_migrations_applied]: no custom migration runs");
		return false;
	}
	const int before = applied.high_water;
	// hailstorm: a version this binary has no entry for (a slice that raised CUSTOM_BINARY_DATABASE_VERSION built
	// without the slice that owns the version below it). The applied set lets the entries above it run; the integer
	// stays below the gap until the missing entry is merged and applied.
	if (const int gap = FirstMissingVersion(manifest_entries_custom, before, CUSTOM_BINARY_DATABASE_VERSION)) {
		LogError(
			"Custom migration [{}] is missing from this build (binary custom version [{}]): db_version.custom_version "
			"stays below it. Build with every custom migration merged.", gap, CUSTOM_BINARY_DATABASE_VERSION
		);
	}

	mig::RunOptions ro;
	ro.phases      = options.phases;
	ro.data_warmup = options.data_warmup;
	ro.binary_high = CUSTOM_BINARY_DATABASE_VERSION;
	ro.release     = mig::LoadReleaseState(PathManager::Instance()->GetServerPath(), options.cluster);

	DbStore store(*this, m_database, m_content_database, [this] {
		BackupOnce();
		LogInfo("Running custom database migrations. Please wait...");
	});
	const auto report = mig::RunCustom(manifest_entries_custom, applied, ro, store);
	for (const auto& step : report.steps) {
		const auto line = fmt::format(
			"[{}] [{}] ({}) [{}]{}{}", step.version, step.description, mig::PhaseName(step.phase),
			mig::OutcomeName(step.outcome), step.detail.empty() ? "" : ": ", step.detail
		);
		switch (step.outcome) {
			case mig::Outcome::Failed: LogError("Custom migration {}", line); break;
			case mig::Outcome::Refused: LogWarning("Custom migration {}", line); break;
			default: LogInfo("Custom migration {}", line); break;
		}
	}

	const int high = mig::ContiguousHigh(manifest_entries_custom, applied);
	if (high > before) {
		LogInfo("Setting custom database version to [{}] from [{}]", high, before);
		m_database->QueryDatabase(fmt::format("UPDATE `db_version` SET `custom_version` = {}", high));
	}
	if (report.failed) {
		LogError("Fatal | Custom database migration failed: later entries were not run");
	}
	return report.Ok();
}

bool DatabaseUpdate::EnsureAppliedTable()
{
	auto r = m_database->QueryDatabase(mig::AppliedTableSql());
	if (!r.Success()) {
		LogError("Cannot make [hs_migrations_applied]: {}", r.ErrorMessage());
		return false;
	}
	// what db_version said is applied gets a row, once (the set as the integer described it)
	const auto        v = GetDatabaseVersions();
	std::vector<std::string> values;
	for (const auto& e : manifest_entries_custom) {
		if (e.version <= v.custom_database_version) {
			values.push_back(fmt::format(
				"('custom', {}, '{}', 'applied', NOW(), 'db_version', '')", e.version,
				mig::PhaseName(mig::EffectivePhase(mig::Track::Custom, e))
			));
		}
	}
	if (!values.empty()) {
		auto ins = m_database->QueryDatabase(fmt::format(
			"INSERT IGNORE INTO `hs_migrations_applied` (`set`, `version`, `phase`, `state`, `applied_at`, `release`, "
			"`gtid_after`) VALUES {}", Strings::Join(values, ", ")
		));
		if (!ins.Success()) {
			LogError("Cannot record the applied custom migrations: {}", ins.ErrorMessage());
			return false;
		}
		if (ins.RowsAffected() > 0) {
			LogInfo("[hs_migrations_applied]: recorded [{}] custom migrations db_version had as applied", ins.RowsAffected());
		}
	}
	return true;
}

bool DatabaseUpdate::LoadApplied(hs::migrations::Applied* applied, bool* table_exists)
{
	*applied            = {};
	applied->high_water = GetDatabaseVersions().custom_database_version;
	const bool exists   = m_database->DoesTableExist(std::string(mig::kAppliedTable));
	if (table_exists) {
		*table_exists = exists;
	}
	if (!exists) {
		return true; // nothing made it yet: db_version's integer is the whole set
	}
	auto r = m_database->QueryDatabase(
		"SELECT `version`, `phase`, `state` FROM `hs_migrations_applied` WHERE `set` = 'custom'"
	);
	if (!r.Success()) {
		return false;
	}
	for (auto row : r) {
		applied->rows[Strings::ToInt(row[0])] = mig::AppliedRow{
			mig::ParsePhase(row[1] ? row[1] : "").value_or(MigrationPhase::Unset),
			row[2] && std::string_view(row[2]) == "stale",
		};
	}
	return true;
}

bool DatabaseUpdate::BootCheck(std::vector<std::string>* missing)
{
	missing->clear();
	mig::Applied applied;
	if (!LoadApplied(&applied, nullptr)) {
		missing->push_back("cannot read [hs_migrations_applied]");
		return false;
	}
	const auto v = GetDatabaseVersions();
	const auto b = GetBinaryDatabaseVersions();
	*missing     = mig::CheckBoot(
		manifest_entries_custom, applied,
		mig::BootInputs{
			.db_server     = v.server_database_version,
			.db_bots       = v.bots_database_version,
			.binary_server = b.server_database_version,
			.binary_bots   = b.bots_database_version,
			.required      = CUSTOM_REQUIRED_EXPAND,
		}
	);
	return missing->empty();
}

bool DatabaseUpdate::RefuseWhenBehind(Database& db, std::string_view process)
{
	DatabaseUpdate update;
	update.SetDatabase(&db)->SetContentDatabase(&db);
	std::vector<std::string> missing;
	if (update.BootCheck(&missing)) {
		LogInfo(
			"Database check: up to date for this build (custom expand entries through [{}])",
			mig::RequiredExpandVersion(manifest_entries_custom, CUSTOM_REQUIRED_EXPAND)
		);
		return false;
	}
	LogError("Database is behind this build: [{}] will not start", process);
	for (const auto& m : missing) {
		LogError("Database is behind: {}", m);
	}
	LogError(
		"Run [world database:updates --phase expand] (or start world with hailstorm.json "
		"database.migrate_at_boot true) and start [{}] again", process
	);
	return true;
}

bool DatabaseUpdate::MarkStale(const std::vector<int>& versions, std::string* error)
{
	std::vector<std::string> list;
	for (int v : versions) {
		const auto it = std::ranges::find(manifest_entries_custom, v, &ManifestEntry::version);
		if (it == manifest_entries_custom.end() || mig::EffectivePhase(mig::Track::Custom, *it) != MigrationPhase::Data) {
			*error = fmt::format("custom migration [{}] is not a data entry of this build: only data entries go stale", v);
			return false;
		}
		list.push_back(std::to_string(v));
	}
	if (list.empty()) {
		return true;
	}
	RunnerLock lock(m_database);
	if (!lock.Take()) {
		*error = fmt::format("cannot take the migration lock [{}]", mig::kRunnerLock);
		return false;
	}
	if (!EnsureAppliedTable()) {
		*error = "cannot make [hs_migrations_applied]";
		return false;
	}
	auto r = m_database->QueryDatabase(fmt::format(
		"UPDATE `hs_migrations_applied` SET `state` = 'stale' WHERE `set` = 'custom' AND `version` IN ({})",
		Strings::Join(list, ", ")
	));
	if (!r.Success()) {
		*error = r.ErrorMessage();
		return false;
	}
	return true;
}

const std::vector<ManifestEntry>& DatabaseUpdate::ServerEntries()
{
	return manifest_entries;
}

const std::vector<ManifestEntry>& DatabaseUpdate::BotsEntries()
{
	return bot_manifest_entries;
}

void DatabaseUpdate::BackupOnce()
{
	if (m_backup_done) {
		return;
	}
	m_backup_done = true;
	if (m_skip_backup) {
		LogInfo("Skipping database backup");
		return;
	}
	if (m_no_backup) {
		// hot-patch-ops.md 5.2: in the release layout the last nightly dump and the binary log cover a migration,
		// with the GTID marks the deploy records
		LogInfo("Release layout: no full dump before migrating (the deploy records the GTID position)");
		return;
	}
	LogInfo("Automatically backing up database before applying updates");
	LogInfo("{}", Strings::Repeat("-", BREAK_LENGTH));
	auto s = DatabaseDumpService();
	s.SetDumpAllTables(true);
	s.SetDumpWithCompression(true);
	s.DatabaseDump();
	LogInfo("{}", Strings::Repeat("-", BREAK_LENGTH));
}

std::string DatabaseUpdate::GetQueryResult(const ManifestEntry& e)
{
	auto results = (e.content_schema_update ? m_content_database : m_database)->QueryDatabase(e.check);

	std::vector<std::string> result_lines = {};

	for (auto row = results.begin(); row != results.end(); ++row) {
		std::vector<std::string> cols;

		int field_count = results.ColumnCount();
		cols.reserve(field_count);
		for (int i = 0; i < field_count; ++i) {
			if (row[i] != nullptr) {
				cols.emplace_back(row[i]);
			}
		}

		result_lines.emplace_back(Strings::Join(cols, " "));
	}

	return Strings::Join(result_lines, "\n");
}

bool DatabaseUpdate::ShouldRunMigration(const ManifestEntry& e, std::string& query_result)
{
	std::string r = Strings::Trim(query_result);
	if (e.condition == "contains") {
		return Strings::Contains(r, e.match);
	}
	else if (e.condition == "match") {
		return r == e.match;
	}
	else if (e.condition == "missing") {
		return !Strings::Contains(r, e.match);
	}
	else if (e.condition == "empty") {
		return r.empty();
	}
	else if (e.condition == "not_empty") {
		return !r.empty();
	}

	return false;
}

// check if we are running in a terminal
bool is_atty()
{
#ifdef _WINDOWS
	return ::_isatty(_fileno(stdin));
#else
	return isatty(fileno(stdin));
#endif
}

std::string DisplayPrompt(const std::string& prompt)
{
	std::string input;
	if (is_atty()) {
		LogInfo("{} (Timeout 60s)", prompt);

		// user input
		bool gave_input = false;
		time_t start_time = time(nullptr);
		time_t wait_time_seconds = 60;

		// spawn a concurrent thread that waits for input from std::cin
		std::thread t1(
			[&]() {
				std::cin >> input;
				gave_input = true;
			}
		);
		t1.detach();

		// check the inputReceived flag once every 50ms for 10 seconds
		while (time(nullptr) < start_time + wait_time_seconds && !gave_input) {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
	}

	return Strings::Trim(input);
}

const std::vector<ManifestEntry>& DatabaseUpdate::CustomEntries()
{
	return manifest_entries_custom;
}

int DatabaseUpdate::FirstMissingVersion(const std::vector<ManifestEntry>& entries, int version_low, int version_high)
{
	for (int v = version_low + 1; v <= version_high; ++v) {
		if (std::ranges::none_of(entries, [v](const ManifestEntry& e) { return e.version == v; })) {
			return v;
		}
	}
	return 0;
}

// return last successful version updated
int DatabaseUpdate::UpdateManifest(
	std::vector<ManifestEntry>& entries,
	int version_low,
	int version_high
)
{
	int latest_version = version_low;
	// hailstorm: only migrate upward. A database ahead of the binary has nothing to run here, and must not trigger
	// a full backup on every boot.
	if (version_low < version_high) {
		// assume at this point that we have a migration to do because there is a version number difference. If a
		// migration for a specific manifest entry does not happen because of a missing test, then log it and
		// continue (the assumption here is that the user has manually fixed the database at this point). If a force
		// interactive flag is set, then stop for each query. Fail the migration if the user says no or it times out
		// because it means the database isn't going to have a correct state to continue. Start with backing up the
		// database as per user options.

		BackupOnce(); // hailstorm: one dump per run, not one per track

		LogInfo("Running database migrations. Please wait...");
		LogInfo("{}", Strings::Repeat("-", BREAK_LENGTH));

		auto filtered_entries = entries | std::views::filter(
			[version_low, version_high](const ManifestEntry& entry)
			{ return entry.version > version_low && entry.version <= version_high; });

		std::vector<ManifestEntry> sorted_entries{filtered_entries.begin(), filtered_entries.end()};
		std::ranges::sort(sorted_entries, {}, &ManifestEntry::version);

		for (const auto& entry : sorted_entries) {
			// this is the test to run this individual migration. If the test fails, then it is safe to assume
			// that this migration has already happened manually or otherwise and it's safe to skip
			// suppress error messages here, it's all tested in the following function
			EQEmuLogSys::Instance()->DisableMySQLErrorLogs();
			std::string result = GetQueryResult(entry);
			EQEmuLogSys::Instance()->EnableMySQLErrorLogs();

			if (ShouldRunMigration(entry, result)) {
				if (entry.force_interactive && !std::getenv("FORCE_INTERACTIVE")) {
					LogInfo("{}", Strings::Repeat("-", BREAK_LENGTH));
					LogInfo("This migration requires user input. Running interactively");
					LogInfo("This is usually due to a major change that could cause data loss");
					LogInfo("Your server is automatically backed up before these updates are applied");
					LogInfo("but you should also make sure you take a backup prior to running this update");
					LogInfo("{}", Strings::Repeat("-", BREAK_LENGTH));

					// prompt for user skip
					if (DisplayPrompt("Would you like to run this update? [y/n]") != "y") {
						LogInfo("Exiting due to user input");
						m_failed = true;
						return latest_version;
					}
				}

				auto r = (entry.content_schema_update ? m_content_database : m_database)->QueryDatabaseMulti(entry.sql);

				// ignore empty query result "errors"
				if (r.ErrorNumber() != 1065 && !r.ErrorMessage().empty()) {
					LogError("(#{}) [{}]", r.ErrorNumber(), r.ErrorMessage());
					LogInfo("Required database update failed.");

					// if terminal attached then prompt for skip
					if (DisplayPrompt("Would you like to skip this update? [y/n]") == "y") {
						LogInfo("Skipping update [{}] [{}]", entry.version, entry.description);
					} else {
						LogError("Fatal | Database migration [{}] failed to run", entry.description);
						LogError("Fatal | Shutting down");
						m_failed = true;
						return latest_version;
					}

					LogInfo("[{}] [{}] [error]", entry.version, entry.description);
				} else {
					LogInfo("[{}] [{}] [ok]", entry.version, entry.description);
				}

				latest_version = entry.version;
			}
			else {
				// hailstorm: the check says this entry is already applied. Count it, as the comment above intends;
				// otherwise a database whose last entries were applied by hand never reaches the binary's version,
				// and zone refuses to boot on HasPendingUpdates().
				LogInfo("[{}] [{}] [already applied]", entry.version, entry.description);
				latest_version = entry.version;
			}
		}

		LogInfo("{}", Strings::Repeat("-", BREAK_LENGTH));
	}

	return latest_version;
}

DatabaseUpdate *DatabaseUpdate::SetDatabase(Database *db)
{
	m_database = db;

	return this;
}

DatabaseUpdate *DatabaseUpdate::SetContentDatabase(Database *db)
{
	m_content_database = db;

	return this;
}

DatabaseUpdate *DatabaseUpdate::SetSkipBackup(bool skip)
{
	m_skip_backup = skip;

	return this;
}

bool DatabaseUpdate::CheckVersionsUpToDate(DatabaseVersion v, DatabaseVersion b)
{
	LogInfo("{}", Strings::Repeat("-", BREAK_LENGTH));

	LogInfo(
		"{:>8} | database [{}] binary [{}] {}",
		"Server",
		v.server_database_version,
		b.server_database_version,
		(v.server_database_version == b.server_database_version) ? "up to date" : "checking updates"
	);

	if (RuleB(Bots, Enabled) && b.bots_database_version > 0) {
		LogInfo(
			"{:>8} | database [{}] binary [{}] {}",
			"Bots",
			v.bots_database_version,
			b.bots_database_version,
			(v.bots_database_version == b.bots_database_version) ? "up to date" : "checking updates"
		);
	}

	if (b.custom_database_version > 0) {
		LogInfo(
			"{:>8} | database [{}] binary [{}] {}",
			"Custom",
			v.custom_database_version,
			b.custom_database_version,
			(v.custom_database_version == b.custom_database_version) ? "up to date" : "checking updates"
		);
	}


	LogInfo("{}", Strings::Repeat("-", BREAK_LENGTH));

	// server database version is required
	bool server_up_to_date = v.server_database_version >= b.server_database_version;
	// bots database version is optional, if not enabled then it is always up-to-date
	bool bots_up_to_date   = RuleB(Bots, Enabled) ? v.bots_database_version >= b.bots_database_version : true;

	// custom database version is optional, if not enabled then it is always up-to-date
	bool custom_up_to_date = v.custom_database_version >= b.custom_database_version;

	return server_up_to_date && bots_up_to_date && custom_up_to_date;
}

// checks to see if there are pending updates
// used by zone to prevent launch or boot loop until updates are applied
// hailstorm (D5-3a): the boot check: data and contract entries never count as pending here
bool DatabaseUpdate::HasPendingUpdates()
{
	std::vector<std::string> missing;
	return !BootCheck(&missing);
}

void DatabaseUpdate::InjectBotsVersionColumn()
{
	auto r = m_database->QueryDatabase("show columns from db_version where Field like '%bots_version%'");
	if (r.RowCount() == 0) {
		m_database->QueryDatabase("ALTER TABLE db_version ADD bots_version int(11) DEFAULT '0' AFTER version");
	}
}

void DatabaseUpdate::InjectCustomVersionColumn()
{
	auto results = m_database->QueryDatabase("SHOW COLUMNS FROM `db_version` LIKE 'custom_version'");
	if (!results.Success() || results.RowCount() == 0) {
		LogInfo("Adding custom_version column to db_version table");
		m_database->QueryDatabase("ALTER TABLE `db_version` ADD COLUMN `custom_version` INT(11) UNSIGNED NOT NULL DEFAULT 0");
	}
}
