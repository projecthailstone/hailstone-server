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

#include "common/database/script_store.h"
#include "common/path_manager.h"
#include "world/worlddb.h"

#include <cstdlib>
#include <filesystem>

namespace {

std::string Folder(argh::parser& cmd)
{
	auto dir = cmd(2).str();
	if (dir.empty()) {
		auto paths = PathManager::Instance()->GetQuestPaths();
		dir = paths.empty() ? std::string("quests") : paths.front();
	}
	return dir;
}

std::string ShellQuote(const std::string& s)
{
	std::string out = "'";
	for (char c : s) {
		out += (c == '\'') ? std::string("'\\''") : std::string(1, c);
	}
	return out + "'";
}

} // namespace

// quests:import [folder] [--expect=folder]: makes the content database's quest_scripts and quest data drafts
// (quest_data/) match a quests folder (the quests git repository by default), in one transaction, with
// quest_data.import audit rows. With --expect only when the database still holds the expected folder.
// docs/server/quests.md
void WorldserverCLI::QuestsImport(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Loads a quests folder (default: the configured quests folder) into the content database";

	if (cmd[{"-h", "--help"}]) {
		return;
	}

	const auto dir = Folder(cmd);
	hs::quests::ScriptStore::ImportOptions options;
	const char* user = std::getenv("USER");
	options.who      = std::string("quests:import (") + (user && *user ? user : "cli") + ")";
	// --expect=FOLDER: import only if the database still holds that folder (checked under the publish lock, in the
	// import's transaction; quest-data.md 11.7)
	hs::quests::ScriptStore::Folder expect;
	std::string error;
	if (const auto expect_dir = cmd("--expect").str(); !expect_dir.empty()) {
		if (!hs::quests::ScriptStore::ReadFolder(expect_dir, expect, error)) {
			LogError("The expected folder [{}] could not be read: {}", expect_dir, error);
			std::exit(1);
		}
		options.expect = &expect;
	}
	hs::quests::ScriptStore::Report report;
	if (!hs::quests::ScriptStore::Import(content_db, dir, report, error, options)) {
		LogError("Import from [{}] failed: {}", dir, error);
		std::exit(1);
	}
	LogInfo(
		"Imported [{}] into quest_scripts, [{}] added, [{}] changed, [{}] removed, [{}] unchanged",
		dir, report.added, report.changed, report.removed, report.same
	);
	LogInfo(
		"Quest data drafts (quest_data/), [{}] added, [{}] changed, [{}] removed, [{}] unchanged",
		report.data_added, report.data_changed, report.data_removed, report.data_same
	);
	LogInfo("Running zones pick script changes up on #reloadquests; quest data drafts go live when published");
}

// quests:export [folder] [--commit] [--message=text]: writes quest_scripts into a folder, removing files the
// database does not have; --commit commits the result when the folder is a git repository.
void WorldserverCLI::QuestsExport(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Writes the content database's quest scripts into a folder (--commit commits them to git)";

	if (cmd[{"-h", "--help"}]) {
		return;
	}

	const auto dir = Folder(cmd);
	// hs-control exports to and commits in the same folder after its publishes (docs/server/management.md "Git
	// export and history"): both take this lock around the export and the commit
	auto lock = content_db.QueryDatabase(std::string("SELECT GET_LOCK('hs_quests_git', 30)"), false);
	if (!lock.Success() || lock.RowCount() != 1 || !lock.begin()[0] || std::string(lock.begin()[0]) != "1") {
		LogError("Another export of the quests folder is running (lock hs_quests_git): try again");
		std::exit(1);
	}
	struct Release {
		~Release() { content_db.QueryDatabase(std::string("SELECT RELEASE_LOCK('hs_quests_git')"), false); }
	} release;
	hs::quests::ScriptStore::Report report;
	std::string error;
	if (!hs::quests::ScriptStore::Export(content_db, dir, report, error)) {
		LogError("Export to [{}] failed: {}", dir, error);
		std::exit(1);
	}
	LogInfo(
		"Exported quest_scripts to [{}], [{}] added, [{}] changed, [{}] removed, [{}] unchanged",
		dir, report.added, report.changed, report.removed, report.same
	);
	LogInfo(
		"Quest data drafts to [{}/quest_data], [{}] added, [{}] changed, [{}] removed, [{}] unchanged",
		dir, report.data_added, report.data_changed, report.data_removed, report.data_same
	);

	if (!cmd[{"--commit"}]) {
		return;
	}
	std::error_code ec;
	if (!std::filesystem::exists(std::filesystem::path{dir} / ".git", ec)) {
		LogError("[{}] is not a git repository: nothing committed", dir);
		std::exit(1);
	}
	auto message = cmd("--message").str();
	if (message.empty()) {
		message = "Export quest scripts from the content database";
	}
	const auto q = ShellQuote(dir);
	// a server often has no git identity of its own: commit as the server then, keeping one that is set
	const bool has_identity = std::system(fmt::format("git -C {} config user.email >/dev/null 2>&1", q).c_str()) == 0;
	const std::string identity = has_identity ? "" : "-c user.name='Hailstone Server' -c user.email=hailstone-server@localhost ";
	const auto rc = std::system(fmt::format(
		"git -C {0} add -A && (git -C {0} diff --cached --quiet || git -C {0} {2}commit -q -m {1})",
		q, ShellQuote(message), identity
	).c_str());
	if (rc != 0) {
		LogError("git commit in [{}] failed", dir);
		std::exit(1);
	}
	LogInfo("Committed in [{}]", dir);
}
