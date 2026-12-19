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

#include "common/content_export.h"
#include "common/content_registry.h"
#include "common/content_git.h"
#include "common/eqemu_config.h"
#include "common/hs_audit.h"
#include "common/path_manager.h"
#include "world/worlddb.h"

#include <cstdlib>
#include <filesystem>

// world content:export / content:import (docs/server/content-registry.md section 12, slice R8): the journaled
// content tables to and from a folder of one file per key, its own git repository.

namespace {

std::string QuestsDir()
{
	const auto paths = PathManager::Instance()->GetQuestPaths();
	return paths.empty() ? std::string("quests") : paths.front();
}

std::string DefaultDir()
{
	return hs::content::ExportDirOf(EQEmuConfig::get()->ContentExportDir, QuestsDir());
}

std::string Who(const char* what)
{
	const char* user = std::getenv("USER");
	return fmt::format("{} ({})", what, user && *user ? user : "cli");
}

void LogCounts(const std::map<std::string, hs::content::ExportCounts>& tables)
{
	for (const auto& [table, c] : tables) {
		if (c.Moved() == 0) {
			continue;
		}
		LogInfo(
			"  [{}] [{}] added, [{}] changed, [{}] removed, [{}] unchanged", table, c.added, c.changed, c.removed, c.same
		);
	}
}

} // namespace

// content:export [folder] [--commit] [--message=text]: every journaled content table into the folder (default:
// hailstorm.json content.export_dir, or "content" beside the quests folder), one consistent snapshot; files of keys
// the tables no longer hold are removed. --commit commits the result when the folder is a git repository.
void WorldserverCLI::ContentExport(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Writes the journaled content tables into a folder, one file per key (--commit commits them to git)";

	if (cmd[{"-h", "--help"}]) {
		return;
	}

	// "--commit FOLDER" reads as the flag with FOLDER for its value (PREFER_PARAM_FOR_UNREG_OPTION): both orders work
	auto       dir    = cmd(2).str();
	bool       commit = cmd[{"--commit"}];
	if (const auto v = cmd("--commit").str(); !v.empty()) {
		commit = true;
		if (dir.empty()) {
			dir = v;
		}
	}
	if (dir.empty()) {
		dir = DefaultDir();
	}
	if (hs::content::InQuestsRepository(dir, QuestsDir())) {
		LogError("[{}] is in the quests repository: the content export must be a git repository of its own", dir);
		std::exit(1);
	}

	hs::content::SqlContentTables tables(content_db);
	hs::content::ExportReport     report;
	std::string                   error;
	if (!hs::content::RunExport(tables, dir, report, error)) {
		LogError("Export to [{}] failed: {}", dir, error);
		std::exit(1);
	}
	const auto total = report.Total();
	LogInfo(
		"Exported content version [{}] of set [{}] to [{}], [{}] added, [{}] changed, [{}] removed, [{}] unchanged",
		report.version, hs::content::Hex16(report.set_id), dir, total.added, total.changed, total.removed, total.same
	);
	LogCounts(report.tables);
	for (const auto& t : report.missing) {
		LogInfo("  [{}] is not in this database: not exported", t);
	}
	LogInfo(
		"The files hold the tables as they are, unapplied edits too (CONTENT_VERSION says so); the export after the "
		"next apply rewrites every key from history"
	);

	if (!commit) {
		return;
	}
	std::error_code ec;
	if (!std::filesystem::exists(std::filesystem::path{dir} / ".git", ec)) {
		LogError("[{}] is not a git repository: nothing committed", dir);
		std::exit(1);
	}
	auto message = cmd("--message").str();
	if (message.empty()) {
		message = fmt::format("content v{}: content:export", report.version);
	}
	hs::content::GitCommitResult git;
	if (!hs::content::GitCommit(dir, message + "\n", git, error)) {
		LogError("git commit in [{}] failed: {}", dir, error);
		std::exit(1);
	}
	if (git.nothing) {
		LogInfo("Nothing to commit in [{}]", dir);
	}
	else {
		LogInfo("Committed in [{}]", dir);
	}
}

// content:import [folder] [path ...]: makes the content tables hold what the folder holds, in one transaction under
// the publish lock, with a content.import audit row. With paths (files or folders, relative to the folder) only
// their keys are touched; a named file that is gone removes its key. Nothing is applied: #content apply validates
// and applies. Any unreadable or malformed file changes nothing.
void WorldserverCLI::ContentImport(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Loads a content export folder (or some of its files) into the content tables; then #content apply";

	if (cmd[{"-h", "--help"}]) {
		return;
	}

	const auto&              pos = cmd.pos_args();
	std::string              dir = pos.size() > 2 ? pos[2] : DefaultDir();
	std::vector<std::string> paths;
	for (size_t i = 3; i < pos.size(); ++i) {
		paths.push_back(pos[i]);
	}

	// the audit row goes to hs_audit_log in the import's transaction; the table is made first, outside it (CREATE
	// TABLE would commit the transaction)
	if (std::string why; !hs::audit::EnsureTable(content_db, &why)) {
		LogError("The audit log [{}] could not be made, nothing written: {}", hs::audit::kTable, why);
		std::exit(1);
	}

	hs::content::SqlContentTables tables(content_db);
	hs::content::ImportReport     report;
	std::string                   error;
	if (!hs::content::RunImport(tables, dir, paths, Who("content:import"), report, error)) {
		LogError("Import from [{}] failed, nothing written: {}", dir, error);
		std::exit(1);
	}
	const auto total = report.Total();
	LogInfo(
		"Imported [{}] ([{}] files{}), [{}] added, [{}] changed, [{}] removed, [{}] unchanged",
		dir, report.files, paths.empty() ? std::string() : fmt::format(", {} paths", paths.size()),
		total.added, total.changed, total.removed, total.same
	);
	LogCounts(report.tables);
	for (const auto& t : report.absent) {
		LogInfo("  [{}] has no folder in [{}]: left as it is", t, dir);
	}
	if (total.Moved()) {
		LogInfo("Run #content apply (or world's console: content apply) to validate and apply it");
	}
	else {
		LogInfo("The tables already held the folder: nothing to apply");
	}
}
