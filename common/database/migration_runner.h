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

// hailstorm: the migration runner's rules without a database (docs/server/hot-patch-ops.md 5.2, slice D5-3a).
// DatabaseUpdate (database_update.cpp) is the DB side: it loads the applied set, gives Run a Store that runs SQL,
// and logs. tests/database_update_test.h drives these with a store in memory.
//
// The custom track is a set: an entry is applied or not, whatever the entries around it are, so a pending contract
// entry never blocks a later expand entry. The upstream and bots tracks stay one integer each (db_version): their
// entries run in order, and each counts as offline unless it is reviewed and marked expand (owner answer 4.36).

#include "common/database/database_update.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hs::migrations {

enum class Track : uint8_t { Server, Bots, Custom };

const char*                   TrackName(Track t);       // "server", "bots", "custom": hs_migrations_applied.set
const char*                   PhaseName(MigrationPhase p); // "expand", "data", "contract", "offline"; "unset"
std::optional<MigrationPhase> ParsePhase(std::string_view name);

using PhaseSet = uint8_t;
constexpr PhaseSet Bit(MigrationPhase p) { return static_cast<PhaseSet>(1u << static_cast<unsigned>(p)); }
constexpr PhaseSet kAllPhases = Bit(MigrationPhase::Expand) | Bit(MigrationPhase::Data) |
                                Bit(MigrationPhase::Contract) | Bit(MigrationPhase::Offline);
// "expand", "expand,data", "all". False (with the reason) for an unknown or empty name.
bool ParsePhaseList(std::string_view text, PhaseSet* out, std::string* error);
std::string PhaseListName(PhaseSet phases);

// The phase an entry runs in: its own, or offline for an upstream or bots entry that names none. A custom entry
// without one stays Unset (refused by the runner, required by the boot check).
MigrationPhase EffectivePhase(Track track, const ManifestEntry& e);

// The custom track's applied set. A row wins; a version with no row counts as applied when it is at or below
// high_water (db_version.custom_version, which older builds stamped and this runner keeps up).
struct AppliedRow {
	MigrationPhase phase = MigrationPhase::Unset;
	bool           stale = false; // a data entry whose rollback undid "applied" (hot-patch-ops.md 5.1 rule 4)
};
struct Applied {
	std::map<int, AppliedRow> rows;
	int                       high_water = 0;

	bool Has(int version) const;
};

// db_version.custom_version after a run: the highest version v such that every custom version 1..v is in `entries`
// and applied, never below applied.high_water (older builds read the integer; lowering it would refuse them).
int ContiguousHigh(const std::vector<ManifestEntry>& entries, const Applied& applied);

// The releases a contract entry is checked against (hot-patch-ops.md 5.2): the committed release and the rollback
// release; both must be after_release or later (either may be the older: after a rollback deploy, current is the
// older one). at_or_after answers "is `release` the release `after` or a later one" (nullopt: cannot tell); without it
// only the same commit counts. hs-control's deploy engine (D5-6c) gives one that knows the release history, and
// checks that no process of an older release runs before it asks for the contract phase.
struct ReleaseState {
	bool        cluster = false; // false: a stand-alone server, one build at a time, so every contract entry may run
	std::string committed;       // sha of /server/current, "" when there is none
	std::string rollback;        // sha of /server/state/previous-release, "" when there is none
	std::function<std::optional<bool>(std::string_view release, std::string_view after)> at_or_after;
};
// The two shas name the same commit: equal, or one a prefix of the other, at least 7 hex digits.
bool SameRelease(std::string_view a, std::string_view b);
// Empty when the contract entry may run; otherwise why not.
std::string ContractRefusal(const ManifestEntry& e, const ReleaseState& state);
// The release state of a server folder: <root>/current (a link to releases/<name> or a folder holding release.json)
// and <root>/state/previous-release (a link, or a file naming the release on its first line).
ReleaseState LoadReleaseState(const std::filesystem::path& root, bool cluster);

// What the runner needs from the database.
class Store {
public:
	virtual ~Store() = default;
	// The entry's check query says it still has to run (DatabaseUpdate::ShouldRunMigration).
	virtual bool NeedsRun(const ManifestEntry& e) = 0;
	// Runs the entry's SQL. False with the reason.
	virtual bool Apply(const ManifestEntry& e, std::string* error) = 0;
	// Writes the entry's hs_migrations_applied row (state applied).
	virtual bool Record(const ManifestEntry& e, MigrationPhase phase, std::string* error) = 0;
	// Called once, before the first entry's SQL runs (the stand-alone server's full dump).
	virtual void BeforeFirstApply() {}
};

enum class Outcome : uint8_t {
	Applied,        // ran and recorded
	AlreadyApplied, // its check says it is done: recorded without running
	Warmed,         // a data entry's warm-up pass: ran, not recorded
	SkippedPhase,   // pending, its phase was not asked for
	Refused,        // pending, of an asked phase, but may not run yet (needs, after_release, no phase)
	Failed,         // its SQL or its record failed: the run stopped here
};
const char* OutcomeName(Outcome o);

struct Step {
	int            version = 0;
	std::string    description;
	MigrationPhase phase = MigrationPhase::Unset;
	Outcome        outcome = Outcome::SkippedPhase;
	std::string    detail;
};

struct RunOptions {
	PhaseSet     phases = kAllPhases;
	bool         data_warmup = false;
	int          binary_high = 0; // CUSTOM_BINARY_DATABASE_VERSION: entries above it are not this build's
	ReleaseState release;
};

struct Report {
	std::vector<Step> steps;
	bool              failed = false;

	int  Count(Outcome o) const;
	bool Ok() const { return !failed && Count(Outcome::Refused) == 0; }
};

// One pass over the custom track: every pending entry (not applied, or stale) in version order. `applied` is
// updated with what was recorded, so an entry's `needs` may name one applied earlier in the same pass.
Report RunCustom(const std::vector<ManifestEntry>& entries, Applied& applied, const RunOptions& options, Store& store);

// Upstream and bots: the first version in (low, high] whose phase is not in `phases` (the track stops below it),
// or 0 when every one may run.
int FirstBlockedVersion(Track track, const std::vector<ManifestEntry>& entries, int low, int high, PhaseSet phases);

// The custom expand entries a binary needs: the highest expand entry at or below `required` (CUSTOM_REQUIRED_EXPAND),
// 0 when there is none. release.json's db.custom_required_expand.
int RequiredExpandVersion(const std::vector<ManifestEntry>& entries, int required);

struct BootInputs {
	int db_server     = 0;
	int db_bots       = 0;
	int binary_server = 0;
	int binary_bots   = 0; // 0: bots are off, their track is not checked
	int required      = 0; // CUSTOM_REQUIRED_EXPAND
};
// The boot check (hot-patch-ops.md 5.2): empty when the process may start, else one line per missing piece.
std::vector<std::string> CheckBoot(const std::vector<ManifestEntry>& custom, const Applied& applied, const BootInputs& in);

// A data entry's SQL may hold {batch_rows}: the runner puts deploy.migration_batch_rows in its place and runs the
// statement again until it matches no row (hot-patch-ops.md 5.1, batches of at most that many rows each). Server
// connections use CLIENT_FOUND_ROWS, so a pass counts the rows it matched, not the rows it changed: the statement's
// WHERE must exclude rows it already converted, or it never ends. RunBatches stops such an entry, as failed, after
// MaxBatchPasses(batch_rows) passes (kMaxBatchedRows rows in all).
constexpr std::string_view kBatchToken = "{batch_rows}";
constexpr uint64_t         kMaxBatchedRows = 50'000'000;
bool        IsBatched(const ManifestEntry& e);
std::string BatchSql(const std::string& sql, int batch_rows);
int         MaxBatchPasses(int batch_rows);
struct BatchResult {
	bool        ok     = false;
	uint64_t    rows   = 0; // matched, over every pass
	int         passes = 0;
	std::string error;
};
// `pass` runs the statement once: false with the reason when it failed, else the rows it matched.
BatchResult RunBatches(const std::function<bool(uint64_t* rows, std::string* error)>& pass, int batch_rows);

// The lock every runner pass and --mark-stale holds (GET_LOCK on the runner's connection): two worlds booting
// together, or a world and `world database:updates`, never run the same entry at once. A second runner waits up to
// kRunnerLockWaitSeconds, then reads the applied set afresh.
constexpr const char* kRunnerLock            = "hs_migrations";
constexpr int         kRunnerLockWaitSeconds = 600;

// hs_migrations_applied (player DB; made by the runner itself, step5-plan.md 1.6).
constexpr std::string_view kAppliedTable = "hs_migrations_applied";
const std::string&         AppliedTableSql();

// The lint every manifest must pass (also run by tests/database_update_test.h on the real manifests): a custom entry
// has a phase; a contract entry names after_release (7-40 lower-case hex) and only contract entries do; `needs`
// names lower versions that exist; versions are unique. One line per problem.
std::vector<std::string> LintEntries(Track track, const std::vector<ManifestEntry>& entries);

} // namespace hs::migrations
