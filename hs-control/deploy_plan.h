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

// The deploy plan (docs/server/hot-patch-ops.md 4.7 and 7.2 phase 1, slice D5-6a): the compatibility table between
// the running release R and the target T, the canary, the host pairs and their order, and an estimate. Pure: it reads
// both release.json files and a picture of the cluster (Live) that hs-control gathers from the node links, world and
// the database (hs-control/deploys.h), so the unit tests (tests/deploy_plan_test.h) drive every row.
//
// The rows, in 4.7's order, each "pass" or what happens otherwise:
//   release             T is not R, and not a dev release unless deploy.allow_dev                       refused
//   servertalk          T.min_peer <= R.servertalk and R.min_peer <= T.servertalk                        refused
//   zone_state_forward  every section R writes, T reads R's write major (a droppable one T lacks is dropped) refused
//   zone_state_back     every non-droppable section T writes, R reads that major; droppable ones reset   one_way
//   client_minimum      T.min_client <= R.min_client                                                    refused
//   client_caps         every cap bit a live session holds is in T.caps                       refused | drop_caps
//   content_layout      the content build hashes (and segment formats) are equal                         held
//   db                  T's upstream/bots entries past the DB are expand; T's custom entries not applied are not
//                       offline; every custom entry up to T.custom_required_expand is applied or one of T's expand
//                       entries                                                                       refused
//   ports               every machine with R hosts has a free block; a T host never gets more than max_zones
//                                                                                          refused | sequenced
//   zones               every zone runs in a zone host (others move cold only, 7.7)                 refused | cold
//   canary              the named canary zone is on an R host                                            refused
//   control             T.control_api and T.node_protocol are the running hs-control's and supervisors'
//                                                                                                 control_first
// A row whose input is missing (world not connected, the database not read) is "unknown" and stops a start.

#include "common/database/migration_runner.h"
#include "common/json/json.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace hs::control::deploy {

using json = nlohmann::json;

// hailstorm.json's "deploy" block (hot-patch-ops.md 13.6) as far as the plan uses it, and zone_host.defaults.max_zones
// (zone-hosts.md 5, step5-plan.md 1.8). A key of the wrong type or out of range is reported and its default kept.
struct Settings {
	bool allow_dev        = false;
	int  canary_minutes   = 10;
	int  parallel_pairs   = 1;
	int  parallel_moves   = 2;
	bool keep_r_hosts     = false;
	int  rollback_minutes = 30;
	int  max_zones        = 20;

	json Json() const;
};
Settings ParseSettings(const json& hailstorm_json, std::vector<std::string>* problems);

// What POST deploys asks for (13.4): the flags of 7.1, and the canary zone ("short_name" or "short_name:instance";
// empty: the quietest zone).
struct Options {
	bool        zones_only = false;
	bool        one_way    = false;
	bool        cold_ok    = false;
	bool        drop_caps  = false;
	std::string canary;
	// D5-6b: take the publish hold even when the content layouts are equal (a test of the hold, or an operator who
	// wants no publish during this deploy); the canary's minutes instead of deploy.canary_minutes (-1: the setting);
	// S5-17's move mode for the canary ("shadow" or "bytes")
	bool        hold_publishes = false;
	int         canary_minutes = -1;
	std::string mode           = "shadow";

	json Json() const;
};

struct Zone {
	std::string short_name;
	uint32_t    zone_id  = 0;
	uint32_t    instance = 0;
	int         players  = 0;
	int         port     = 0;
	bool        booting  = false;

	std::string Key() const; // "short_name" or "short_name:instance"
	json        Json() const;
};

// A zone host: a supervised process (hs-node's table) and the zones world says run on it.
struct Host {
	std::string       name;
	std::string       node;
	std::string       machine;
	std::string       release; // its release folder name; "" for a binary not run from a release
	std::vector<Zone> zones;
};

// A machine's port pool (the node's hello): blocks free now (the spare included) and kept spare.
struct Machine {
	std::string name;
	int         free_blocks   = 0;
	int         spare_blocks  = 0;
	int         node_protocol = 0;
};

// The cluster as hs-control sees it when it plans.
struct Live {
	std::vector<Host>    hosts;
	std::vector<Zone>    loose;    // zone servers that no supervised host holds (today's zone processes)
	std::vector<Machine> machines; // every machine with a connected supervisor

	bool               caps_known = false; // world answered caps.held
	std::map<int, int> caps_held;          // bit -> live sessions holding it
	int                sessions   = 0;
	int                caps_unknown = 0;   // live sessions whose caps world does not know (rebuilt after a restart)

	bool                     db_known     = false;
	int                      db_server    = 0; // db_version.version
	int                      db_bots      = 0; // db_version.bots_version
	bool                     bots_enabled = false;
	hs::migrations::Applied  applied;          // the custom track's applied set
	std::map<int, std::string> custom_phases;  // version -> phase of the custom entries hs-control's own build knows
	                                           // (the db row's fallback for versions T's and R's release.json don't list)

	int control_api   = 0; // the running hs-control's (hs::release::kControlApi)
	int node_protocol = 0; // and its node protocol
};

enum class Result { Pass, Refused, OneWay, Held, Sequenced, Cold, DropCaps, ControlFirst, Unknown };
const char* ResultName(Result r); // "pass", "refused", "one_way", "held", "sequenced", "cold", "drop_caps", "control_first", "unknown"

struct Row {
	std::string check;
	Result      result = Result::Pass;
	std::string detail;
	json        data = json::object();
};

// One T host taking the zones of one R host (7.2 phase 7): `part` of `parts` when the R host holds more than
// max_zones zones. Pairs with the same machine and step run at the same time; steps run in order.
struct Pair {
	int               order = 0;
	int               step  = 0;
	std::string       machine;
	std::string       r_host;
	std::string       t_host;
	int               part  = 1;
	int               parts = 1;
	bool              canary = false; // the canary's host: its pair goes first
	std::vector<Zone> zones;          // quietest first (the canary first in its pair)
};

struct Plan {
	std::string from, to; // release folder names
	std::vector<Row> rows;
	std::string      verdict = "ok"; // "ok", "one_way" (needs one_way), "refused"
	std::vector<std::string> refusals;

	bool     one_way        = false;
	bool     publishes_held = false; // the segments phase runs and publishes wait (4.5)
	bool     control_first  = false; // hs-control moves to T in phase 4 (7.3)
	uint32_t caps_intersection = 0;  // R.caps & T.caps: world's offer during the patch (4.1 rule 3)
	std::vector<std::string> sections_reset; // droppable sections reset on a move back (4.4)

	std::optional<Zone> canary;
	std::string         canary_host;
	std::vector<Pair>   pairs;
	std::vector<Zone>   cold; // zones outside zone hosts, moved cold (7.7) with cold_ok
	json                migrations = json::object(); // {expand, data, contract, offline, upstream}
	json                estimate   = json::object();
	Options             options;

	bool Startable() const; // ok, or one_way with --one-way
	json Json() const;
	const Row* Find(const std::string& check) const;
};

// `r` and `t` are the two release.json files, each with "release" set to its folder name by the caller (a dev
// release's folder is not its sha; without "release" the sha names it). Hosts name their release by folder name.
Plan MakePlan(const json& r, const json& t, const Live& live, const Options& options, const Settings& settings);

// hailstone.caps of a release.json (0 when missing), and the bits every one of `manifests` has: what world may offer
// while they all run (4.1 rule 3).
uint32_t CapsOf(const json& manifest);
uint32_t CapsIntersection(const std::vector<json>& manifests);

// The release folder `prefix` names among `names`: the exact name, else the only name starting with it (7 or more
// lower-case hex digits). nullopt with `error` when none or several match.
std::optional<std::string> ResolveRelease(const std::vector<std::string>& names, const std::string& prefix, std::string& error);

// The T host's name for an R host (a process name, at most 64 of [a-z0-9_.-]): "<r_host>-<t7>[-<part>]".
std::string THostName(const std::string& r_host, const std::string& t_release, int part, int parts);

} // namespace hs::control::deploy
