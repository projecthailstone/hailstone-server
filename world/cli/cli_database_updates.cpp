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

#include "common/database/database_update.h"
#include "common/database/engine_ddl.h"
#include "common/database/migration_runner.h"
#include "common/hs_release.h"
#include "common/strings.h"
#include "world/worlddb.h"

#include <cstdlib>
#include <iostream>

// hailstorm (docs/server/hot-patch-ops.md 5.2, slice D5-3a):
//   world database:updates [--phase expand|data|contract|offline|all[,...]] [--data-warmup] [--skip-backup]
//   world database:updates --mark-stale <version>[,<version>...]
// Without --phase a stand-alone server runs every phase (as stock); a process started from a release refuses, so
// that a deploy always says which phase it runs. Exits 1 when an entry failed or an entry of an asked phase was
// refused (needs, after_release) and is still pending; 2 for bad arguments.
void WorldserverCLI::DatabaseUpdates(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Runs database updates manually (--phase expand|data|contract|offline|all, --data-warmup, "
	              "--mark-stale <versions>)";

	std::vector<std::string> options   = {
		"--skip-backup",
		"--phase",
		"--data-warmup",
		"--mark-stale",
	};

	if (cmd[{"-h", "--help"}]) {
		return;
	}

	DatabaseUpdate update;
	update.SetDatabase(&database)
		->SetSkipBackup(cmd[{"--skip-backup"}] )
		->SetContentDatabase(&content_db);

	if (const auto stale = cmd("--mark-stale").str(); !stale.empty()) {
		std::vector<int> versions;
		for (const auto& v : Strings::Split(stale, ',')) {
			if (!Strings::IsNumber(v)) {
				std::cerr << "--mark-stale wants custom versions separated by commas" << std::endl;
				std::exit(2);
			}
			versions.push_back(Strings::ToInt(v));
		}
		std::string error;
		if (!update.MarkStale(versions, &error)) {
			LogError("Marking stale: {}", error);
			std::exit(1);
		}
		LogInfo("Marked stale: custom [{}]", stale);
		return;
	}

	DatabaseUpdate::RunOptions o;
	o.cluster     = hs::release::ThisRelease().has_value();
	o.data_warmup = cmd[{"--data-warmup"}];
	if (const auto phases = cmd("--phase").str(); !phases.empty()) {
		std::string error;
		if (!hs::migrations::ParsePhaseList(phases, &o.phases, &error)) {
			std::cerr << error << std::endl;
			std::exit(2);
		}
	}
	else if (o.cluster) {
		LogError("This world runs from a release: name the phases to run (--phase expand, data, contract or offline)");
		std::exit(2);
	}
	if (!update.RunUpdates(o)) {
		std::exit(1);
	}
}

// hailstorm (docs/server/hot-patch-ops.md 5.4, slice D5-3b):
//   world database:engine-ddl [--create]
// Checks every statement of the engine DDL registry against the database (information_schema only, nothing runs) and
// prints one line each: name, target database, ok or what is missing. --create runs them instead (what
// `database:updates` does in the expand phase). Exits 1 when one is missing or failed.
void WorldserverCLI::DatabaseEngineDdl(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Checks (or with --create makes) the engine tables code relies on (hot-patch-ops.md 5.4)";

	std::vector<std::string> options = {"--create"};

	if (cmd[{"-h", "--help"}]) {
		return;
	}

	const auto mode = cmd[{"--create"}] ? hs::db::DdlMode::Create : hs::db::DdlMode::Check;
	bool       ok   = true;
	for (const auto& e : hs::db::EngineDdlList()) {
		DBcore&                db = e.target == hs::db::DdlTarget::Content ? static_cast<DBcore&>(content_db) : database;
		hs::db::DbSchemaReader reader(db);
		std::string            why;
		const bool             good = hs::db::EnsureDdlWith(
			mode, e.name, e.sql, reader,
			[](void* ctx, const std::string& sql, std::string* error) {
				auto r = static_cast<DBcore*>(ctx)->QueryDatabase(sql);
				if (!r.Success() && error) {
					*error = r.ErrorMessage();
				}
				return r.Success();
			},
			&db, &why
		);
		std::cout << e.name << "\t" << hs::db::DdlTargetName(e.target) << "\t" << (good ? "ok" : why) << std::endl;
		ok = ok && good;
	}
	std::cout << "engine-ddl " << hs::db::DdlModeName(mode) << ": " << hs::db::EngineDdlList().size() << " statements, "
	          << (ok ? "all ok" : "some missing or failed") << std::endl;
	if (!ok) {
		std::exit(1);
	}
}
