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
#include "world/world_server_cli.h"

#include "common/hailstone/client_policy_store.h"
#include "common/hs_audit.h"
#include "world/worlddb.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

// world policy:import / policy:export (docs/server/hailstone-native.md section 1 "Editing", slice N8a): the
// Hailstone client policy between a hailstone.cfg and the content database's hs_client_policy.

namespace {

std::string Who()
{
	const char* user = std::getenv("USER");
	return fmt::format("policy:import ({})", user && *user ? user : "cli");
}

// The FILE argument and whether `flag` is set. The CLI parses with PREFER_PARAM_FOR_UNREG_OPTION, so "--flag FILE"
// reads as the flag with FILE for its value: both orders work. argh takes a bare "-" for an option, never a
// positional argument, so with allow_dash a "-" anywhere in argv is FILE "-" (the standard output).
std::string FileAndFlag(int argc, char** argv, argh::parser& cmd, const char* flag, bool& set, bool allow_dash)
{
	auto file = cmd(2).str();
	set       = cmd[{flag}];
	if (const auto v = cmd(flag).str(); !v.empty()) {
		set = true;
		if (file.empty()) {
			file = v;
		}
	}
	if (file.empty() && allow_dash) {
		for (int i = 2; i < argc; ++i) {
			if (std::string(argv[i]) == "-") {
				file = "-";
				break;
			}
		}
	}
	return file;
}

} // namespace

// policy:import FILE.cfg [--check]: makes hs_client_policy hold what a hailstone.cfg holds, in one transaction under
// the publish lock, and audits it. Does not apply: #content apply sends it to clients. --check only judges the file.
void WorldserverCLI::PolicyImport(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Loads a hailstone.cfg into hs_client_policy (then #content apply); --check only judges it";

	if (cmd[{"-h", "--help"}]) {
		return;
	}

	bool       check = false;
	const auto file  = FileAndFlag(argc, argv, cmd, "--check", check, false);
	if (file.empty()) {
		LogError("Usage: world policy:import FILE.cfg [--check]");
		std::exit(2);
	}
	std::ifstream in(file, std::ios::binary);
	if (!in) {
		LogError("[{}] could not be read", file);
		std::exit(1);
	}
	std::ostringstream text;
	text << in.rdbuf();

	std::vector<hs::policy::Entry> entries;
	std::string                    error;
	if (!hs::policy::ParseCfg(text.str(), entries, error)) {
		LogError("[{}] is not a hailstone.cfg: {}", file, error);
		std::exit(1);
	}
	hs::policy::Report report;
	const bool         valid = hs::policy::Validate(entries, report);
	for (const auto& w : report.warnings) {
		LogWarning("{}", w);
	}
	for (const auto& e : report.errors) {
		LogError("{}", e);
	}
	if (!valid) {
		LogError("[{}] refused: {} errors, nothing written", file, report.errors.size());
		std::exit(1);
	}
	if (check) {
		LogInfo("[{}] is a valid policy: {} keys, {} warnings", file, entries.size(), report.warnings.size());
		return;
	}

	// its audit row goes to hs_audit_log in the import's transaction (management.md "The audit log"); the table is
	// made first, outside it (CREATE TABLE would commit the transaction)
	if (std::string why; !hs::audit::EnsureTable(content_db, &why)) {
		LogError("The audit log [{}] could not be made, nothing written: {}", hs::audit::kTable, why);
		std::exit(1);
	}
	hs::policy::ImportResult result;
	if (!hs::policy::Import(content_db, entries, Who(), file, result, error)) {
		LogError("Import of [{}] failed: {}", file, error);
		std::exit(1);
	}
	LogInfo(
		"Imported [{}] into hs_client_policy, [{}] added, [{}] changed, [{}] removed, [{}] unchanged",
		file, result.added, result.changed, result.removed, result.same
	);
	LogInfo("Players get it after #content apply");
}

// policy:export FILE.cfg [--client]: writes hs_client_policy as a hailstone.cfg: every key, or with --client the form
// clients get (without the server's keys), which is what client_files/hailstone.cfg should hold for clients without
// the fed policy. FILE "-" is the standard output.
void WorldserverCLI::PolicyExport(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Writes hs_client_policy as a hailstone.cfg (--client: the client form, without server keys)";

	if (cmd[{"-h", "--help"}]) {
		return;
	}

	bool       client = false;
	const auto file   = FileAndFlag(argc, argv, cmd, "--client", client, true);
	if (file.empty()) {
		LogError("Usage: world policy:export FILE.cfg [--client]");
		std::exit(2);
	}

	std::vector<hs::policy::Entry> entries;
	std::string                    error;
	bool                           missing = false;
	if (!hs::policy::ReadTable(content_db, entries, error, &missing)) {
		LogError("{}", error);
		std::exit(1);
	}
	if (missing) {
		LogError("hs_client_policy is missing: start world once so custom migration 15 creates it");
		std::exit(1);
	}
	// with FILE "-" the standard output is the policy: the warnings go to the standard error
	const bool to_stdout = file == "-";
	auto       warn      = [to_stdout](const std::string& s) {
		if (to_stdout) {
			std::cerr << s << std::endl;
		}
		else {
			LogWarning("{}", s);
		}
	};
	hs::policy::Report report;
	if (!hs::policy::Validate(entries, report)) {
		for (const auto& e : report.errors) {
			warn(e);
		}
		warn("hs_client_policy holds errors (#content apply refuses it): exported as it is");
	}

	const auto body   = client ? hs::policy::RenderForClient(entries) : hs::policy::RenderAll(entries);
	if (to_stdout) {
		std::cout << body;
		std::cout.flush();
		return;
	}

	// written beside the file, then moved over it: a reader never sees half a policy
	const auto tmp = file + ".tmp";
	{
		std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
		out << body;
		out.close();
		if (!out) {
			LogError("[{}] could not be written", tmp);
			std::exit(1);
		}
	}
	std::error_code ec;
	std::filesystem::rename(tmp, file, ec);
	if (ec) {
		std::filesystem::remove(tmp, ec);
		LogError("[{}] could not be replaced: {}", file, ec.message());
		std::exit(1);
	}
	LogInfo("Exported hs_client_policy to [{}] ({} keys{})", file, entries.size(), client ? ", client form" : "");
}
