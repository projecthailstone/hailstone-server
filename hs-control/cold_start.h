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

// POST cluster/cold-start (cluster.manage; docs/server/world-ha.md 4.1, step5-plan.md 1.10, slice W5-4b): the plan
// from hs-node's process tables. The request itself is a row (hs_counters 'cold_start', common/hs_world_warm.h) that
// the next world leader takes at boot, so the cold start holds whichever world leads next and however it is started.
//
// With "restart" (the default) and nodes that run world: every running zone process stops first (kind "zonehost",
// or a binary named zone), then world restarts, then the zone processes start again. Without nodes (a stand-alone
// server, world under another supervisor) only the request is written: the next world start is cold.
//
// World restarts only once every zone process is known to be stopped: a node that is not connected (or not
// compatible) and may run zones refuses the cold start before anything is written, and a zone stop that fails
// aborts it (the request is withdrawn and the zones that stopped are started again). "force": true skips both
// checks.

#include "common/json/json.hpp"

#include <string>
#include <vector>

namespace hs::control::cold_start {

struct Target {
	std::string node;
	std::string name;
	bool operator==(const Target& o) const { return node == o.node && name == o.name; }
};

struct Plan {
	std::vector<Target> zones;  // running zone processes: stopped first, started again last
	std::vector<Target> worlds; // world entries (any state): restarted
	// nodes that are not connected or not compatible and whose last known processes include a zone process (or that
	// never reported any): their zones cannot be stopped, so a cold start would clear while they hold players
	std::vector<std::string> unreachable;
};

// A process of hs-node's table (GET processes' "processes" items).
bool IsZone(const nlohmann::json& proc);
bool IsWorld(const nlohmann::json& proc);

// From NodeLinks::Json(): the connected nodes' processes.
Plan PlanFrom(const nlohmann::json& nodes);

// The request body: {"yes": true} (required: a cold start clears groups, raids, bazaar listings and merchant stock),
// "restart" (bool, default true), "force" (bool, default false: go on with unreachable nodes or failed zone stops).
// False with `error` otherwise.
bool ParseRequest(const nlohmann::json& body, bool& restart, bool& force, std::string& error);

} // namespace hs::control::cold_start
