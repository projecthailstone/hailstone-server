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

// `hs-node leader-check world` (docs/server/world-ha.md 11.1, slice W5-10): keepalived's track_script. It exits 0
// only when a world of this machine holds the leader lock: its hs_holders row has role 1 and a heartbeat under
// max_age_ms (3 s) old by the DB clock, and, where /proc can see it, its process still runs with the row's start time.
// Every other answer is non-zero, so keepalived moves the floating IP to the machine whose world leads.
//
//   hs-node leader-check world [--holder ID]... [--machine NAME] [--max-age-ms N] [--proc auto|on|off]
//                              [--server DIR] [--db HOST[:PORT]] [--quiet]
//
// "This machine's worlds" are the world rows whose `machine` is NAME (default: this host's name, which is what world
// writes: gethostname()), or, with --holder, the rows named (and on NAME too when --machine is given as well).
// --proc auto checks /proc only for rows whose machine is this host's name (the check runs in the world's container);
// on checks it for every local row (a check that sees world's processes under another host name); off never (the
// keepalived container of compose-keepalived.yml, which does not share the control container's pid namespace).
// The player DB comes from eqemu_config.json in --server DIR (default: the current folder); --db overrides its host
// and port (a keepalived container on the host network cannot resolve the compose network's names). The connection
// has 1 s connect, read and write timeouts and no retry, so one check never outlasts keepalived's 1 s interval by much.
// One line goes to stdout (the answer); passwords are never printed.

#include "common/hs_world_leader.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace hs::node::leader_check {

// Exit codes (step5-plan.md 1.10). keepalived only tells 0 from the rest; the others are for the runbook.
inline constexpr int kLeader       = 0; // a local world leads, with a fresh heartbeat and a live process
inline constexpr int kNotLeader    = 1; // local world rows exist, none with role 1 (standbys, or demoted rows)
inline constexpr int kUsage        = 2; // bad arguments
inline constexpr int kStale        = 3; // a local row says leader, but its heartbeat is too old or its process gone
inline constexpr int kNoLocalWorld = 4; // no world row for this machine (or for the holders named)
inline constexpr int kCannotCheck  = 5; // no eqemu_config.json, the DB unreachable, the query failed

enum class ProcMode { Auto, On, Off };

struct Options {
	std::vector<std::string> holders;          // --holder, each a valid holder id
	std::string              machine;          // --machine; empty: this host's name (filled in by Run)
	bool                     machine_given = false;
	uint32_t                 max_age_ms    = 3000;
	ProcMode                 proc          = ProcMode::Auto;
	std::string              server_dir;       // --server; empty: the current folder
	std::string              db_host;          // --db; empty: eqemu_config.json's
	uint16_t                 db_port       = 0;
	bool                     quiet         = false;
};

// `args` are the words after "leader-check" (the first must be "world"). False with `error` on a bad argument.
bool ParseArgs(const std::vector<std::string>& args, Options& out, std::string& error);

// The query: every world row, with its heartbeat age in ms by the DB clock.
std::string WorldRowsSql();

struct Answer {
	int         code = kNoLocalWorld;
	std::string line; // one line for stdout and keepalived's log
	std::string holder_id; // the row the answer is about (the leader for kLeader), empty when none
};

// The decision, without SQL or /proc of its own. `rows` are the world rows (role and age_ms filled in);
// `options.machine` must be resolved; `own_machine` is this host's name (for --proc auto).
Answer Decide(const std::vector<hs::world_leader::HolderRow>& rows, const Options& options,
	const std::string& own_machine, hs::world_leader::Processes& procs);

// The whole command: parse, read eqemu_config.json, connect, query, decide, print. Returns the exit code.
int Run(const std::vector<std::string>& args);

} // namespace hs::node::leader_check
