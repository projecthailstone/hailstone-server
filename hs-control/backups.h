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

// The backup records hs-control reads and the requests it makes (docs/server/hot-patch-ops.md 12.3.1 and 13.3,
// slice D5-10). The backup container (utils/backup/) does the work and writes hs_backup_runs (custom migration 27):
// one row per binary log stream (its heartbeat in updated_at, its position in detail), dump, LAN copy (scheduled ones
// coalesced to a row an hour) and restore test (slice D5-11, utils/backup/restore_test.sh: weekly, or requested). hs-control only reads them and, for POST backups/run,
// inserts a "requested" row that the container claims within REQUEST_POLL_S (15 s).

#include "common/json/json.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

class Database;

namespace hs::control::backups {

using json = nlohmann::json;

// The kinds POST backups/run takes: "dump", "archive" (a LAN copy now) and "restore_test" (slice D5-11).
bool RunnableKind(const std::string& kind);
// Where a requested restore test restores from (POST backups/run's `from`): "disk" (the default) or "lan".
bool RestoreSource(const std::string& from);
// Every kind a row can have (GET backups?kind=): stream, dump, archive, restore_test.
bool KnownKind(const std::string& kind);

struct Run {
	uint64_t            id = 0;
	std::string         kind;
	std::string         state; // requested, running, done
	std::string         requested_by;
	int64_t             requested_at = 0; // unix seconds; 0 is NULL
	int64_t             started_at   = 0;
	int64_t             ended_at     = 0;
	int64_t             updated_at   = 0;
	std::optional<bool> ok;     // nullopt until done
	json                detail; // parsed; null when absent or not JSON
};

json RunJson(const Run& run);

// When GET backups' summary raises an alert (the Database page and, with D5-7, the Dashboard).
struct Thresholds {
	int64_t dump_max_age_s     = 26 * 3600; // the nightly dump plus two hours
	int64_t archive_max_age_s  = 15 * 60;   // three missed five-minute copies
	int64_t stream_heartbeat_s = 180;       // three missed heartbeats (STREAM_STATUS_S 60)
	int64_t stream_lag_bytes   = 64ll << 20;
	int64_t request_wait_s     = 120;       // a request nobody claimed: the container is not running
	int64_t gap_window_s       = 7 * 86400; // a stream gap stays an alert this long
	int64_t restore_max_age_s  = 8 * 86400; // the weekly restore test plus a day (hot-patch-ops.md 12.5 step 4)
};

// The summary from the rows SummaryRows reads: {stream, last_dump, last_good_dump, last_archive, last_good_archive,
// last_restore_test, last_good_restore_test, pending[], alerts[{code, severity, message}]}. stream is {state: running|stale|down|never, run, file, lag_bytes,
// heartbeat_age_s}. `now` in unix seconds.
json Summary(const std::vector<Run>& rows, int64_t now, const Thresholds& t = {});

// --- The database (on a worker) ---

// The rows Summary needs: the newest row of each kind, the newest good one of each kind, every row not done, and the
// stream gaps of the last gap_window_s. False with `error` when the table cannot be read (migration 27 not applied).
bool SummaryRows(Database& db, std::vector<Run>& rows, std::string& error, const Thresholds& t = {});

// GET backups' list: newest first, `kind` empty for all, ids below `before_id` when it is not 0.
bool ListRuns(Database& db, const std::string& kind, int limit, uint64_t before_id, std::vector<Run>& rows, std::string& error);

enum class RequestResult { Ok, Busy, Error };
// POST backups/run: a requested row of `kind` by `who` (detail: {source, request_id}, and `from` for a restore test). Busy when one of that kind is
// already requested or running (its id in `existing`).
RequestResult Request(Database& db, const std::string& kind, const std::string& who, const json& detail, uint64_t& id,
                      uint64_t& existing, std::string& error);

} // namespace hs::control::backups
