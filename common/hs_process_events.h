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

// hs_process_events (docs/server/zone-hosts.md 6.4, hot-patch-ops.md 6.3; slice H5-6): one row per start and per
// exit of a process hs-node runs, written by hs-control from the node link's proc.started and proc.exit events. A
// logs table (step5-plan.md 1.6): kLogs in common/database/db_roles.cpp names it, so the migration and every statement
// on it go to the logs schema of a split server.
//
//   kind     start    hs-node started it (at its own start, or asked: proc.start, a restart by hand)
//            restart  hs-node started it again by its restart policy after an exit
//            exit     it ended cleanly: exit 0, a stop that was asked for, or fenced (75 world, 76 zone host:
//                     restarted, never counted; detail.reason "fenced")
//            crash    it ended abnormally: a signal nobody asked for, the hang watchdog, a non-zero exit status
//            give_up  the abnormal exit that tripped the crash-loop stop (node.crash_limit within node.crash_window_s,
//                     step5-plan.md 4.37: 3 in 300 s); hs-node does not restart it until started by hand
//   zone     for a zone host's exit: the zone its crash record (zone-hosts.md 4.7) or, after a SIGKILL, its tick page's
//            stuck slot names ("" when none)
//   detail   the event as hs-node sent it (JSON), without the port pool
//
// Pure (no DB here): the rows and the INSERT are built from the events, so the tests drive them.

#include "common/json/json.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace hs::process_events {

constexpr const char* kTable = "hs_process_events";

// The table (custom migration 34, phase expand). `signal` is a reserved word in MariaDB: always quoted.
extern const char* const kCreateSql;
// The migration's check: SHOW CREATE TABLE of the bare name (qualified to the logs schema on a split server, where
// SHOW TABLES LIKE would look in the player schema), condition "empty"
inline constexpr const char* kMigrationCheck = "SHOW CREATE TABLE `hs_process_events`";

namespace kind {
constexpr const char* kStart   = "start";
constexpr const char* kRestart = "restart";
constexpr const char* kExit    = "exit";
constexpr const char* kCrash   = "crash";
constexpr const char* kGiveUp  = "give_up";
} // namespace kind

struct Row {
	int64_t            at = 0;        // unix seconds (the event's "at"; 0: the DB's now)
	std::string        node;
	std::string        process;
	std::string        kind;
	int                pid = 0;
	std::optional<int> exit_code;     // an exit's status; none for a signal or a start
	int                signal = 0;    // the signal that ended it (0 none)
	std::string        zone;          // "qeynos2" or "qeynos2@5" for an instance; "" none
	std::string        detail;        // JSON
};

// A proc.exit event (hs-node/supervisor.cpp HandleExit's fields) as a row
Row FromExit(const nlohmann::json& exit);
// A proc.started event as a row
Row FromStarted(const nlohmann::json& started);
// The zone an exit names: its crash record's zone (and instance), else its tick page's stuck slot; "" when neither
std::string ZoneOf(const nlohmann::json& exit);

// INSERT INTO `hs_process_events` (...) VALUES (...) with each string passed through `escape` (DBcore::Escape)
std::string InsertSql(const Row& row, const std::function<std::string(const std::string&)>& escape);

} // namespace hs::process_events
