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

// The deploy engine's inputs and records (docs/server/hot-patch-ops.md 7.2 and 13.3, slice D5-6a):
//
// - the release folders under <server>/releases and their release.json, the committed release (<server>/current)
//   and the rollback one (<server>/state/previous-release);
// - the cluster picture the plan reads (deploy_plan.h's Live) from GET processes' node tables and world's zone list;
// - the tables hs_releases, hs_deploys and hs_deploy_steps (custom migration 20).
//
// D5-6a records plans and dry runs (state "planned", never active); D5-6b and D5-6c add the running phases on the same
// tables.

#include "hs-control/deploy_plan.h"

#include "common/json/json.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

class Database;

namespace hs::control::deploy {

// --- Release folders ---

// The release folder names under `releases_dir` (IsReleaseName), sorted.
std::vector<std::string> ReleaseNames(const std::filesystem::path& releases_dir);
// releases/<name>/release.json, checked (hs::release::CheckManifest), with "release" set to the folder name.
std::optional<json> ReadManifest(const std::filesystem::path& releases_dir, const std::string& name, std::string& error);
// The folder name a link or a file names: <server>/current (a link to releases/<name>, or a folder with release.json)
// and <server>/state/previous-release (a link, or a file whose first line names it). "" when there is none.
std::string SwitchRelease(const std::filesystem::path& root, const std::string& from, const std::string& to);
std::string CommittedRelease(const std::filesystem::path& server_dir);
std::string RollbackRelease(const std::filesystem::path& server_dir);

// A release's row for GET releases: {release, sha, build_id, dev, built_at, state, nodes[], local}.
json ReleaseSummary(const json& manifest, const std::string& state, const std::vector<std::string>& nodes, bool local);

// --- The cluster picture ---

// From GET processes' JSON (NodeLinks::Json) and world's zone list (WorldLink::State::zones): every connected node is
// a "machine" (its own port pool: a T host starts on the supervisor of the R host it replaces); every process of kind
// "zonehost" is a host, with the zones whose port is in its block; every other booted zone is loose (7.7). Zones
// still booting count as the host's; zone servers that hold no zone are left out.
void AddCluster(Live& live, const json& processes, const json& world_zones);

// The release folders that run now: every node process's release (zone hosts, world, ...) and `committed`. For the
// caps intersection world offers (release.caps).
std::vector<std::string> RunningReleases(const json& processes, const std::string& committed);

// --- Records (player DB) ---

// The database's migration state for the plan's db row: db_version and the custom applied set. False when it could
// not be read.
bool ReadDbState(Database& db, Live& live, std::string& error);

// hs_releases: the row for `name` made or its manifest refreshed (added_at kept), and its state.
bool SaveRelease(Database& db, const std::string& name, const json& manifest, const std::string& state, std::string& error);
// verified_at = NOW(3) when ok, and verify_detail.
bool MarkVerified(Database& db, const std::string& name, bool ok, const json& detail, std::string& error);
// hs_releases rows: {release: {added_at, verified_at, verify_detail, state}}.
json ReleaseRows(Database& db);

struct StepRecord {
	std::string phase;
	std::string target;
	std::string state; // running, done, failed, skipped
	int64_t     started_ms = 0;
	int64_t     ended_ms   = 0;
	json        detail     = json::object();
};

struct DeployRecord {
	std::string from, to;
	std::string state;      // "planned" for a dry run
	bool        dry_run = false;
	json        options = json::object();
	std::string started_by;
	std::string source;
	int64_t     started_ms = 0;
	int64_t     ended_ms   = 0;
	std::vector<StepRecord> steps;
};
// One deploy row and its steps (seq from 1), written in one transaction. Never active: a dry run is finished when it
// is written. The new id, or 0 with `error`.
uint64_t SaveDeploy(Database& db, const DeployRecord& record, std::string& error);

// --- Running deploys (slice D5-6b) ---

// A started deploy: its row (state running, active 1) and its first steps (plan, stage), in one transaction. A plan
// step's detail "run" gets the new id. 0 with `error`; `busy` when another deploy is active (the unique key).
uint64_t StartDeploy(Database& db, const DeployRecord& record, std::string& error, bool& busy);
// One step's row, written or updated by (deploy_id, seq).
bool SaveStep(Database& db, uint64_t id, int seq, const StepRecord& step, std::string& error);
// The row's state, active (true: 1, false: NULL), ended_ms (when given) and the expand GTIDs (when given):
// {state, active, ended_ms?, gtid_before_expand?, gtid_after_expand?}.
bool UpdateDeploy(Database& db, uint64_t id, const json& row, std::string& error);
// GetDeploy of the active deploy (dry runs are never active); null when there is none.
json ActiveDeploy(Database& db, std::string& error);
// @@GLOBAL.gtid_current_pos, "" without a binary log or on an error.
std::string GtidNow(Database& db);

// GET deploys: the newest `limit` rows, without steps.
json ListDeploys(Database& db, int limit, std::string& error);
// GET deploys/{id}: the row and its steps (detail parsed); null when there is none.
json GetDeploy(Database& db, uint64_t id, std::string& error);

} // namespace hs::control::deploy
