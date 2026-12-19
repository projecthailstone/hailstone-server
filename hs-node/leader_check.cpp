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
#include "hs-node/leader_check.h"

#include "common/database.h"
#include "common/dbcore.h"
#include "common/eqemu_config.h"

#include "fmt/format.h"
#include "fmt/ranges.h"

#include <algorithm>
#include <cstdio>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <filesystem>

#include <uv.h>

namespace hs::node::leader_check {

using hs::world_leader::HolderProcess;
using hs::world_leader::HolderRow;

namespace {

bool ParseUint(const std::string& s, uint64_t max, uint64_t& out)
{
	if (s.empty() || s.size() > 10 || !std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) {
		return false;
	}
	out = std::strtoull(s.c_str(), nullptr, 10);
	return out <= max;
}

// A machine name goes into no SQL (the rows are filtered here), but it must look like what gethostname() gives.
bool ValidMachine(const std::string& m)
{
	return !m.empty() && m.size() <= 64 && std::all_of(m.begin(), m.end(), [](char c) {
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
		       c == '.';
	});
}

std::string OwnMachine()
{
	char buf[256] = {};
	size_t size = sizeof(buf);
	if (uv_os_gethostname(buf, &size) == 0 && buf[0]) {
		std::string m = buf;
		return m.size() > 64 ? m.substr(0, 64) : m; // world cuts it the same way (world/world_leader.cpp)
	}
	return "host";
}

const char* RoleName(int role)
{
	switch (role) {
		case hs::world_leader::kRoleLeader:  return "leader";
		case hs::world_leader::kRoleStandby: return "standby";
		case hs::world_leader::kRoleNone:    return "none";
		default:                             return "unknown";
	}
}

} // namespace

bool ParseArgs(const std::vector<std::string>& args, Options& out, std::string& error)
{
	out = Options{};
	if (args.empty() || args[0] != "world") {
		error = "the first argument must be \"world\" (the only kind leader-check knows)";
		return false;
	}
	for (size_t i = 1; i < args.size(); ++i) {
		const auto& a        = args[i];
		auto        value    = [&](std::string& v) {
			if (i + 1 >= args.size()) {
				error = a + " needs a value";
				return false;
			}
			v = args[++i];
			return true;
		};
		std::string v;
		if (a == "--quiet") {
			out.quiet = true;
		}
		else if (a == "--holder") {
			if (!value(v)) {
				return false;
			}
			if (!hs::world_leader::ValidHolderId(v)) {
				error = fmt::format("--holder [{}] is not a holder id (1-64 letters, digits, '_', '-', '.')", v);
				return false;
			}
			out.holders.push_back(v);
		}
		else if (a == "--machine") {
			if (!value(v)) {
				return false;
			}
			if (!ValidMachine(v)) {
				error = fmt::format("--machine [{}] is not a host name (1-64 letters, digits, '-', '_', '.')", v);
				return false;
			}
			out.machine       = v;
			out.machine_given = true;
		}
		else if (a == "--max-age-ms") {
			uint64_t n = 0;
			if (!value(v)) {
				return false;
			}
			if (!ParseUint(v, 60000, n) || n < 100) {
				error = "--max-age-ms must be 100-60000";
				return false;
			}
			out.max_age_ms = static_cast<uint32_t>(n);
		}
		else if (a == "--proc") {
			if (!value(v)) {
				return false;
			}
			if (v == "auto") {
				out.proc = ProcMode::Auto;
			}
			else if (v == "on") {
				out.proc = ProcMode::On;
			}
			else if (v == "off") {
				out.proc = ProcMode::Off;
			}
			else {
				error = "--proc must be auto, on or off";
				return false;
			}
		}
		else if (a == "--server") {
			if (!value(v)) {
				return false;
			}
			if (v.empty()) {
				error = "--server needs a folder";
				return false;
			}
			out.server_dir = v;
		}
		else if (a == "--db") {
			if (!value(v)) {
				return false;
			}
			std::string host = v;
			const auto  colon = v.rfind(':');
			if (colon != std::string::npos && v.find(':') == colon) { // one colon: HOST:PORT (no IPv6 literals)
				uint64_t port = 0;
				if (!ParseUint(v.substr(colon + 1), 65535, port) || port == 0) {
					error = "--db wants HOST or HOST:PORT with a port 1-65535";
					return false;
				}
				out.db_port = static_cast<uint16_t>(port);
				host        = v.substr(0, colon);
			}
			if (!ValidMachine(host)) {
				error = "--db wants HOST or HOST:PORT (a host name or IPv4 address)";
				return false;
			}
			out.db_host = host;
		}
		else {
			error = fmt::format("unknown argument [{}]", a);
			return false;
		}
	}
	return true;
}

std::string WorldRowsSql()
{
	return fmt::format(
		"SELECT holder_id, role, machine, pid, proc_start, TIMESTAMPDIFF(MICROSECOND, heartbeat_at, NOW(3)) DIV 1000 "
		"FROM hs_holders WHERE kind = {} ORDER BY holder_id",
		hs::world_leader::kKindWorld);
}

Answer Decide(const std::vector<HolderRow>& rows, const Options& options, const std::string& own_machine,
	hs::world_leader::Processes& procs)
{
	const bool by_holder  = !options.holders.empty();
	const bool by_machine = !by_holder || options.machine_given;

	std::vector<const HolderRow*> local;
	for (const auto& r : rows) {
		if (by_holder && std::find(options.holders.begin(), options.holders.end(), r.holder_id) == options.holders.end()) {
			continue;
		}
		if (by_machine && r.machine != options.machine) {
			continue;
		}
		local.push_back(&r);
	}

	const std::string where = by_holder
		? fmt::format("holder {}", fmt::join(options.holders, ","))
		: fmt::format("machine {}", options.machine);

	Answer stale;
	stale.code = -1;
	for (const auto* r : local) {
		if (r->role != hs::world_leader::kRoleLeader) {
			continue;
		}
		const int64_t age = std::max<int64_t>(r->age_ms, 0);
		if (age >= options.max_age_ms) {
			if (stale.code < 0) {
				stale = {kStale, fmt::format("stale: {} has role leader but its heartbeat is {} ms old (limit {} ms)",
					r->holder_id, age, options.max_age_ms), r->holder_id};
			}
			continue;
		}
		const bool probe = options.proc == ProcMode::On ||
		                   (options.proc == ProcMode::Auto && r->machine == own_machine);
		if (probe) {
			// ProbeHolderProcess compares the row's machine with the one given: here /proc is taken to be the row's
			const auto p = hs::world_leader::ProbeHolderProcess(*r, r->machine, procs);
			if (p == HolderProcess::Gone) {
				if (stale.code < 0) {
					stale = {kStale, fmt::format("stale: {} has role leader and a {} ms old heartbeat, but its process "
						"(pid {}) is gone", r->holder_id, age, r->pid), r->holder_id};
				}
				continue;
			}
		}
		return {kLeader, fmt::format("leader: {} on {} (pid {}, heartbeat {} ms ago)", r->holder_id, r->machine,
			r->pid, age), r->holder_id};
	}
	if (stale.code >= 0) {
		return stale;
	}
	if (!local.empty()) {
		std::vector<std::string> parts;
		for (const auto* r : local) {
			parts.push_back(fmt::format("{} {}", r->holder_id, RoleName(r->role)));
		}
		return {kNotLeader, fmt::format("not leader: {} ({})", where, fmt::join(parts, ", ")), ""};
	}
	return {kNoLocalWorld, fmt::format("no world row for {} ({} world rows in all)", where, rows.size()), ""};
}

int Run(const std::vector<std::string>& args)
{
	Options     options;
	std::string error;
	if (!ParseArgs(args, options, error)) {
		std::fprintf(stderr,
			"hs-node leader-check: %s\n"
			"usage: hs-node leader-check world [--holder ID]... [--machine NAME] [--max-age-ms N] [--proc auto|on|off]\n"
			"                                  [--server DIR] [--db HOST[:PORT]] [--quiet]\n",
			error.c_str());
		return kUsage;
	}
	const std::string own = OwnMachine();
	if (!options.machine_given) {
		options.machine = own;
	}
	auto say = [&](int code, const std::string& line) {
		if (!options.quiet) {
			std::printf("%s\n", line.c_str());
			std::fflush(stdout);
		}
		return code;
	};

	namespace fs = std::filesystem;
	std::error_code ec;
	const fs::path  dir = options.server_dir.empty() ? fs::current_path(ec) : fs::path(options.server_dir);
	if (!fs::exists(dir / "eqemu_config.json", ec)) {
		return say(kCannotCheck, fmt::format("cannot check: no {}", (dir / "eqemu_config.json").string()));
	}
	if (!EQEmuConfig::LoadConfig(dir.string())) {
		return say(kCannotCheck, fmt::format("cannot check: {} does not parse", (dir / "eqemu_config.json").string()));
	}
	const auto* c    = EQEmuConfig::get();
	const auto  host = options.db_host.empty() ? c->DatabaseHost : options.db_host;
	const auto  port = options.db_port ? options.db_port : c->DatabasePort;

	DBcoreOptions db_options;
	db_options.connect_timeout_s = 1;
	db_options.read_timeout_s    = 1;
	db_options.write_timeout_s   = 1;
	db_options.retry_once        = false;
	Database db;
	db.SetOptions(db_options);
	if (!db.Connect(host, c->DatabaseUsername, c->DatabasePassword, c->DatabaseDB, port, "leader-check")) {
		return say(kCannotCheck, fmt::format("cannot check: no connection to the player DB at {}:{}", host, port));
	}
	auto result = db.QueryDatabase(WorldRowsSql(), false);
	if (!result.Success()) {
		return say(kCannotCheck, fmt::format("cannot check: the hs_holders query failed ({})", result.ErrorMessage()));
	}
	std::vector<HolderRow> rows;
	for (auto row : result) {
		HolderRow h;
		h.holder_id  = row[0] ? row[0] : "";
		h.role       = row[1] ? std::atoi(row[1]) : hs::world_leader::kRoleNone;
		h.machine    = row[2] ? row[2] : "";
		h.pid        = row[3] ? static_cast<uint32_t>(std::strtoul(row[3], nullptr, 10)) : 0;
		h.proc_start = row[4] ? std::strtoull(row[4], nullptr, 10) : 0;
		// a NULL age (heartbeat_at NULL cannot happen: NOT NULL) reads as very old
		h.age_ms     = row[5] ? std::strtoll(row[5], nullptr, 10) : INT64_MAX;
		rows.push_back(std::move(h));
	}
	hs::world_leader::RealProcesses procs;
	const auto answer = Decide(rows, options, own, procs);
	return say(answer.code, answer.line);
}

} // namespace hs::node::leader_check
