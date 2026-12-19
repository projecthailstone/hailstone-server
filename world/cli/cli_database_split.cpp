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

#include "common/database/db_roles.h"
#include "common/eqemu_config.h"
#include "world/worlddb.h"

namespace {

bool TableIn(const std::string& schema, const std::string& table)
{
	auto r = database.QueryDatabase(fmt::format(
		"SELECT 1 FROM information_schema.tables WHERE table_schema = '{}' AND table_name = '{}'",
		Strings::Escape(schema), Strings::Escape(table)));
	return r.Success() && r.RowCount() > 0;
}

} // namespace

// database:split [--undo]: moves the runtime and logs tables (common/database/db_roles.h) into the schemas
// hailstorm.json names (database.runtime_schema, logs_schema), or back into the player schema with --undo.
void WorldserverCLI::DatabaseSplit(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Moves the runtime and logs tables into their own schemas (--undo moves them back)";

	if (cmd[{"-h", "--help"}]) {
		return;
	}

	const auto c          = EQEmuConfig::get();
	const std::string& db = c->DatabaseDB;
	const bool undo       = cmd[{"--undo"}];
	if (!hs::db::Split()) {
		LogInfo("Set database.runtime_schema and/or logs_schema in hailstorm.json first (for example "
		        "\"{}_runtime\" and \"{}_logs\"); docs/server/databases.md", db, db);
		return;
	}

	int moved = 0, failed = 0;
	for (const auto role : {hs::db::Role::Runtime, hs::db::Role::Logs}) {
		const std::string& schema = hs::db::Schema(role);
		if (schema.empty() || schema == db) continue;
		if (!undo) {
			auto r = database.QueryDatabase(fmt::format(
				"CREATE DATABASE IF NOT EXISTS `{}` DEFAULT CHARACTER SET utf8mb4", schema));
			if (!r.Success()) {
				LogError("Could not create schema [{}]: {}", schema, r.ErrorMessage());
				LogError("A database administrator can run: CREATE DATABASE `{}`; GRANT ALL PRIVILEGES ON `{}`.* "
				         "TO '{}'@'%';", schema, schema, c->DatabaseUsername);
				++failed;
				continue;
			}
		}
		const std::string& from = undo ? schema : db;
		const std::string& to   = undo ? db : schema;
		for (const auto& t : hs::db::RoleTables(role)) {
			if (!TableIn(from, t)) {
				if (TableIn(to, t)) {
					LogInfo("[{}] [{}] already in [{}]", hs::db::RoleName(role), t, to);
				} else {
					LogInfo("[{}] [{}] does not exist, skipped", hs::db::RoleName(role), t);
				}
				continue;
			}
			if (TableIn(to, t)) {
				// a new build's zones create their tables where they now belong, empty, before the split runs:
				// an empty copy at the destination gives way to the table with the data
				auto rows = database.QueryDatabase(fmt::format("SELECT 1 FROM `{}`.`{}` LIMIT 1", to, t));
				if (!rows.Success() || rows.RowCount() > 0) {
					LogError("[{}] is in both [{}] and [{}], with rows in each: left as it is, resolve by hand", t, from, to);
					++failed;
					continue;
				}
				auto drop = database.QueryDatabase(fmt::format("DROP TABLE `{}`.`{}`", to, t));
				if (!drop.Success()) {
					LogError("Could not drop the empty [{}].[{}]: {}", to, t, drop.ErrorMessage());
					++failed;
					continue;
				}
				LogInfo("Dropped the empty [{}] in [{}] to move the one in [{}]", t, to, from);
			}
			auto r = database.QueryDatabase(fmt::format("RENAME TABLE `{}`.`{}` TO `{}`.`{}`", from, t, to, t));
			if (r.Success()) {
				LogInfo("[{}] moved [{}] from [{}] to [{}]", hs::db::RoleName(role), t, from, to);
				++moved;
			} else {
				LogError("Could not move [{}]: {}", t, r.ErrorMessage());
				++failed;
			}
		}
	}
	LogInfo("{} table(s) moved, {} problem(s)", moved, failed);
	if (undo && failed == 0) {
		LogInfo("Now clear runtime_schema and logs_schema in eqemu_config.json, then restart");
		// hot-patch-ops.md 12.6 (slice D5-9): the sealer's grants were on the logs schema only; hs-control ignores the
		// file on an unsplit server, but it is no longer of use
		LogInfo("hs-control's sealer credentials (control.sealer_credentials_file, default hs-control/sealer.json) are "
		        "of no use on an unsplit server: remove the file");
	}
}
