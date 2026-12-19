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

#include "common/database.h"
#include "common/database/db_grants.h"
#include "common/database/db_roles.h"
#include "common/eqemu_config.h"
#include "common/path_manager.h"
#include "world/worlddb.h"

#include <iostream>

namespace {

namespace g = hs::db::grants;

std::vector<std::string> SplitList(const std::string& s)
{
	std::vector<std::string> out;
	std::string              cur;
	for (char c : s) {
		if (c == ',') {
			if (!cur.empty()) out.push_back(cur);
			cur.clear();
		}
		else {
			cur += c;
		}
	}
	if (!cur.empty()) out.push_back(cur);
	return out;
}

int Report(const char* who, const g::CheckResult& r)
{
	std::cout << who << ": audit log " << (r.audit_protected ? "append-only" : "NOT protected") << std::endl;
	for (const auto& p : r.problems) {
		std::cout << who << ": " << p << std::endl;
	}
	std::cout << who << ": " << (r.problems.empty() ? "ok" : "problems") << std::endl;
	return r.problems.empty() ? 0 : 1;
}

} // namespace

// world database:grants [--accounts user@host,...] [--sealer user@host | --no-sealer]
//   prints the administrator's SQL for the logs schema (hot-patch-ops.md 12.6, slice D5-9): the privileged creation
//   of hs_audit_log, per-table grants from db_roles.cpp's kLogs, SELECT and INSERT of the unsealed columns only on hs_audit_log, and the
//   sealer's column grant. Nothing runs: pipe it into mariadb as root (utils/db/d5_9_grants.sh does).
//   Default accounts: eqemu_config.json's database user (and the content database's user when it differs) at '%'.
// world database:grants --list-users
//   prints the configured game user names (database user, content database user when it differs), one a line, each
//   as "game-user NAME".
// world database:grants --check [--sealer-credentials FILE]
//   reads this connection's own privileges (information_schema) and says what is missing or too wide; with a
//   sealer credentials file it connects as the sealer and checks it too. Exits 1 on a problem.
void WorldserverCLI::DatabaseGrants(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Prints the logs schema's grants (audit log append-only), or --check checks them (hot-patch-ops.md 12.6)";

	std::vector<std::string> options = {"--accounts", "--sealer", "--no-sealer", "--check", "--sealer-credentials",
		"--list-users"};

	if (cmd[{"-h", "--help"}]) {
		return;
	}

	const auto         c      = EQEmuConfig::get();
	const std::string& schema = hs::db::Schema(hs::db::Role::Logs);
	if (schema.empty() || schema == c->DatabaseDB) {
		std::cerr << "database:grants: the logs tables are in the player schema; the audit log can only be made "
		             "append-only in a logs schema of its own (hailstorm.json database.logs_schema, then world "
		             "database:split; docs/server/databases.md)" << std::endl;
		std::exit(2);
	}

	// the configured game user names, one a line (utils/db/d5_9_grants.sh grants these accounts and leaves others alone)
	if (cmd[{"--list-users"}]) {
		std::cout << "game-user " << c->DatabaseUsername << std::endl;
		if (!c->ContentDbUsername.empty() && c->ContentDbUsername != c->DatabaseUsername) {
			std::cout << "game-user " << c->ContentDbUsername << std::endl;
		}
		std::exit(0);
	}

	if (cmd[{"--check"}]) {
		g::Privileges p;
		std::string   error;
		if (!g::ReadPrivileges(database, schema, &p, &error)) {
			std::cerr << "database:grants: cannot read the privileges: " << error << std::endl;
			std::exit(2);
		}
		int rc = Report(fmt::format("game user {}", c->DatabaseUsername).c_str(), g::CheckGame(p));

		std::string file = cmd("--sealer-credentials").str();
		if (!file.empty()) {
			g::SealerCredentials creds;
			if (!g::LoadSealerCredentials(file, &creds, &error)) {
				std::cerr << "database:grants: " << (error.empty() ? "[" + file + "] does not exist" : error) << std::endl;
				std::exit(2);
			}
			Database sealer;
			if (!sealer.Connect(c->DatabaseHost, creds.user, creds.password, schema, c->DatabasePort, "sealer-check")) {
				std::cerr << "database:grants: cannot connect as the sealer [" << creds.user << "]" << std::endl;
				std::exit(2);
			}
			g::Privileges sp;
			if (!g::ReadPrivileges(sealer, schema, &sp, &error)) {
				std::cerr << "database:grants: cannot read the sealer's privileges: " << error << std::endl;
				std::exit(2);
			}
			rc |= Report(fmt::format("sealer {}", creds.user).c_str(), g::CheckSealer(sp));
		}
		std::exit(rc);
	}

	std::vector<std::string> accounts;
	auto add_account = [&](const std::string& text) {
		std::string user, host;
		if (!g::ParseAccount(text, &user, &host)) {
			std::cerr << "database:grants: [" << text << "] is not an account (user@host)" << std::endl;
			std::exit(2);
		}
		const auto a = g::Account(user, host);
		if (std::find(accounts.begin(), accounts.end(), a) == accounts.end()) {
			accounts.push_back(a);
		}
	};
	if (const std::string list = cmd("--accounts").str(); !list.empty()) {
		for (const auto& a : SplitList(list)) {
			add_account(a);
		}
	}
	else {
		add_account(c->DatabaseUsername + "@%");
		if (!c->ContentDbUsername.empty()) {
			add_account(c->ContentDbUsername + "@%");
		}
	}
	std::string sealer;
	if (!cmd[{"--no-sealer"}]) {
		std::string user = g::kSealerUser, host = "%";
		if (const std::string s = cmd("--sealer").str(); !s.empty() && !g::ParseAccount(s, &user, &host)) {
			std::cerr << "database:grants: [" << s << "] is not an account (user@host)" << std::endl;
			std::exit(2);
		}
		sealer = g::Account(user, host);
	}

	std::cout << "-- world database:grants (hot-patch-ops.md 12.6): run as a database administrator" << std::endl;
	for (const auto& line : g::LogsGrantSql(schema, accounts, sealer)) {
		std::cout << line << std::endl;
	}
}
