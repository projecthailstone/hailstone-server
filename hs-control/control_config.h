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

// hs-control's settings: the "control" block of hailstorm.json (docs/server/management.md, "Configuration").
//
//   { "control": { "listen": "127.0.0.1", "port": 3010, "allow_non_loopback_listen": false,
//                  "web_root": "hs-control/web", "secret_key_file": "hs-control/secret.key", "quests_git": "",
//                  "session_idle_minutes": 30, "session_max_hours": 12, "workers": 4,
//                  "world_address": "", "world_port": 0, "debug_hold_delivery": false,
//                  "source_dir": "", // optional source-build checkout; empty disables source status
//                  "quest_runner": "", "python": "python3", "test_timeout_seconds": 120,
//                  "host_port": 3011, "host_listen": "127.0.0.1",
//                  "sealer_credentials_file": "hs-control/sealer.json" } }
//
// quests_git (slice M4c): the quests git repository hs-control exports to and commits after each publish holding
// scripts; empty is the configured quests folder (the one `quests:export` writes).
//
// world_address and world_port (slice M3) override where the world link connects; empty and 0 take world's
// address and port from eqemu_config.json (world.address, else 127.0.0.1; world.tcp.port).
//
// quest_runner, python and test_timeout_seconds (slice M5): the test runner's folder (qtest.py, runner.lua, ...);
// empty is tools/quest-runner beside hs-control's bin/ folder (<bin>/../tools/quest-runner), where the build and an
// install put it, with quest_runner_lua in bin/. `python` is the interpreter run (a name looked up on PATH, or a
// path); a test job is stopped after test_timeout_seconds.
//
// host_port and host_listen (slice D5-4a, hot-patch-ops.md 6.3, step5-plan.md 1.9): hs-control's servertalk listener
// for hs-node's node link (identity HsNode) and, from H5-6, the zone hosts' (identity ZoneHost). 0 turns it off. The
// address follows the listen rule (loopback, or one specific address with allow_non_loopback_listen); it is never
// published outside the control network.
//
// sealer_credentials_file (slice D5-9, hot-patch-ops.md 12.6): the audit sealer's own database user
// ({"user": "hs_sealer", "password": "..."}, common/database/db_grants.h). When the file exists the sealer connects
// with it (to the logs schema); when it does not, the sealer uses the game user, which works only until the logs
// grants make hs_audit_log append-only for the game user.
//
// Parsing is pure (a JSON text in, a config and its problems out) so the unit tests can drive it.

#include <string>
#include <set>
#include <vector>

namespace hs::control {

struct ControlConfig {
	std::string listen                    = "127.0.0.1";
	int         port                      = 3010;
	bool        allow_non_loopback_listen = false;
	std::string web_root                  = "hs-control/web"; // relative paths are under the server folder
	std::string secret_key_file           = "hs-control/secret.key";
	std::string quests_git;                                   // empty: the configured quests folder
	// Not in the control block: hailstorm.json content.export_dir (content-registry.md R8, world's content export).
	// Empty: "content" beside the quests folder. The two must be separate repositories (slice M4c checks it).
	std::string content_export_dir;
	int         session_idle_minutes      = 30;
	int         session_max_hours         = 12;
	int         workers                   = 4;
	std::string world_address;                                // empty: eqemu_config.json's
	int         world_port                = 0;                // 0: eqemu_config.json's
	// A test setting (slice M4b, the live test delivery.sh): published change sets are not sent to world and stay
	// live_state pending until hs-control runs without it. Warned about at start.
	bool        debug_hold_delivery       = false;
	std::string quest_source_helper;  // trusted absolute script path from config
	std::string source_dir;           // optional checkout used for read-only source-build status
	std::string quest_runner;                                 // empty: <bin>/../tools/quest-runner
	std::string python                    = "python3";
	int         test_timeout_seconds      = 120;
	int         host_port                 = 3011;             // 0: no listener
	std::string host_listen               = "127.0.0.1";
	std::set<std::string> live_position_hosts; // exact authenticated ZoneHost names; empty denies live-position access
	std::string sealer_credentials_file   = "hs-control/sealer.json"; // relative: under the server folder
	std::string crash_alert_destination_file; // absolute path in a private directory; empty disables dashboard management
};

struct ConfigProblems {
	std::vector<std::string> errors;   // hs-control refuses to start
	std::vector<std::string> warnings; // logged
};

// Reads the "control" block of a hailstorm.json text into `out` (defaults where a key is absent). An empty text, or
// a file without a "control" block, gives the defaults. Wrong types and out-of-range values are errors; unknown keys
// are warnings.
void ParseControlConfig(const std::string& hailstorm_json, ControlConfig& out, ConfigProblems& problems);

// Reads <dir>/hailstorm.json (a missing file gives the defaults).
void LoadControlConfig(const std::string& dir, ControlConfig& out, ConfigProblems& problems);

// The listen rule: a loopback address (127.0.0.0/8 or ::1) always; with `allow_non_loopback` any one specific
// address, never 0.0.0.0, ::, a name, or a list. Returns "" when allowed, otherwise why not.
std::string CheckListenAddress(const std::string& address, bool allow_non_loopback);

bool IsIpv6Literal(const std::string& address);

// A relative path is taken under `base` (the server folder).
std::string ResolveUnder(const std::string& base, const std::string& path);

} // namespace hs::control
