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

// The quests git export and history (docs/server/management.md "Git export and history", slice M4c).
//
// After each publish that changed scripts, hs-control writes quest_scripts (and the quest data drafts) into the
// quests folder (ScriptStore::Export) and commits it. git runs through posix_spawn with an argument list (never a
// shell), with the inherited GIT_* variables dropped, no hooks, no signing and no terminal prompt.
//
//   - Author: the change set's creator, `<name> <admin-<id>@hs-control>`; committer "Hailstone Server
//     <hailstone-server@localhost>". Message: `change set #42: <title>`, a blank line, `Content version 118`, and who
//     published (and approved) it.
//   - One export at a time: a mutex here, and across processes (hs-control and `hs-control quests:git-init`, world's
//     `quests:export --commit`) the MariaDB lock `hs_quests_git` (kGitLock).
//   - A failed export or commit leaves the change set's git_commit NULL; the next export (the next publish holding
//     scripts, or hs-control's start) exports everything again and commits every change set still waiting, naming
//     them all in the message.
//   - Changes made outside hs-control's publishes (a `quests:import`, an edit of the table by hand, quest data drafts)
//     are committed first, as "import" by the server; then the paths the waiting change sets changed
//     (hs_change_set_rows) are committed under the change sets. The waiting sets, their paths and the table are read
//     in one snapshot, so a publish that commits meanwhile is in neither or in both.
//   - hs-control only commits into a repository it made (`hs-control quests:git-init`) or was told to adopt
//     (`quests:git-init --adopt`): both set `hailstorm.quests = true` in the repository's own config (kAdoptKey).
//     Any other repository in the quests folder is read (history) but never written.
//   - The quests folder and the content export (content-registry.md R8, hailstorm.json content.export_dir) are two
//     repositories, side by side: neither may be inside the other (LayoutProblem). hs-control refuses to export
//     into a layout that breaks this (the export would delete the content files).

#include "common/database/script_store.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

class Database;

namespace hs::control::quests::git {

// The MariaDB lock every committer to the quests repository takes around its export and commit.
inline constexpr const char* kGitLock = "hs_quests_git";

// The repository config key (`git config --local`) that marks a repository hs-control commits into.
inline constexpr const char* kAdoptKey = "hailstorm.quests";

inline constexpr const char* kCommitterName  = "Hailstone Server";
inline constexpr const char* kCommitterEmail = "hailstone-server@localhost";

// ---- Running git ----

struct RunResult {
	int         exit = -1;    // the exit status; -1 when it did not run or was killed
	std::string out;
	std::string err;
	bool        timed_out = false;
	std::string spawn_error; // set when git could not be started
	bool        truncated = false; // more than the output limit: the rest was dropped (and exit is -1)

	bool ok() const { return exit == 0 && spawn_error.empty() && !timed_out && !truncated; }
	// One line for a log or an error answer.
	std::string What() const;
};

struct WorkingTreeStatus {
	bool        available = false;
	bool        detached = false;
	bool        dirty = false;
	std::string branch;
	std::string sha;
};

// Runs `git -C <dir> <args...>` with no shell, stdin /dev/null, at most `timeout_ms` and `max_output` bytes of
// stdout. Thread safe.
RunResult Run(const std::string& dir, const std::vector<std::string>& args, int timeout_ms = 60000,
	size_t max_output = 16u << 20);

// ---- Pure parts (unit tested) ----

// One change set an export commits.
struct SetRef {
	uint64_t    id = 0;
	std::string title;
	uint32_t    version = 0;      // content version its publish made
	std::string created_by;       // the author
	uint32_t    created_by_id = 0;
	std::string published_by;
	std::string reviewed_by;      // the approver, when it was reviewed
};

struct CommitInfo {
	std::string message;
	std::string author; // "Name <email>"
};

// "Name <admin-<id>@hs-control>"; a name is kept to printable characters other than <, > and newlines (git refuses
// them), and an empty one becomes "admin-<id>".
std::string Author(const std::string& name, uint32_t id);
// The commit for change sets waiting to be committed, oldest first: the subject names the newest, the body each
// content version and who published it, and the earlier ones (published before, not committed until now). No sets:
// an "import" commit (scripts changed outside hs-control's publishes), by the server.
CommitInfo CommitFor(const std::vector<SetRef>& sets);
// quests:git-init's first commit of a new repository, and its commit when it adopts one (`--adopt`); both by the
// server, naming how many change sets published before it they hold.
CommitInfo InitialCommit(size_t sets);
CommitInfo AdoptCommit(size_t sets);

// The SQL an export runs (kept here so the unit test reads them): the waiting change sets, the quest_scripts paths
// they changed, and git_commit on them.
std::string WaitingSetsQuery();
std::string SetPathsQuery(const std::vector<uint64_t>& ids);
std::string RecordQuery(const std::vector<uint64_t>& ids, const std::string& sha);
// The path of a quest_scripts hs_change_set_rows.row_key (`{"path":"..."}`); nullopt when it is not one ValidPath
// takes.
std::optional<std::string> PathOfRowKey(const std::string& row_key);

// A history entry: `git log --format=%H%x00%an%x00%aI%x00%s`, one per line.
struct LogEntry {
	std::string sha;
	std::string author;
	std::string date;   // ISO 8601, as git gives it
	std::string subject;
	uint64_t    changeset = 0; // from a subject "change set #N: ..."; 0 for others
};
std::vector<std::string> LogFormatArgs();
std::vector<LogEntry>    ParseLog(const std::string& out);

// A commit id as the API takes it: 4 to 40 hex digits.
bool ValidSha(const std::string& sha);
// A script path git may be asked about: ScriptStore::SafeKey and not an option.
bool ValidPath(const std::string& path);

// The repository layout rule (R8): "" when the quests folder and the content export folder are apart, else why not
// (one is the other, or inside it). Paths are compared after normalising; an empty content folder is no conflict.
std::string LayoutProblem(const std::string& quests_dir, const std::string& content_dir);
// hailstorm.json content.export_dir's default: "content" beside the quests folder.
std::string DefaultContentDir(const std::string& quests_dir);

// ---- The repository ----

struct CommitResult {
	bool        ok      = false;
	bool        nothing = false; // the folder matched the last commit: `sha` is HEAD
	std::string sha;
	std::string error;
};

// How an export commits.
enum class ExportMode {
	Normal,  // into an adopted repository: an "import" commit of what changed outside publishes, then the change sets'
	Initial, // quests:git-init in a folder that is no repository: `git init`, the marker, one commit (even empty)
	Adopt,   // quests:git-init --adopt in an existing repository: the marker, one commit of what differs
};

struct ExportCommits {
	bool         ok = false;
	std::string  error;
	std::string  import_sha; // Normal: the "import" commit made before the change sets' one; "" when none
	CommitResult sets;       // the change sets' commit (Initial, Adopt: the only one); nothing: `sha` is HEAD
};

struct History {
	bool                  repository = false;
	std::string           reason;  // why there is no history (not a repository, git failed)
	std::vector<LogEntry> entries;
};

struct Version {
	bool                       found = false; // the commit exists
	std::string                error;
	LogEntry                   entry;
	std::optional<std::string> body; // the file at that commit; nullopt when the commit deleted it (or never had it)
	std::string                diff; // what that commit changed in the file
};

class Repo {
public:
	explicit Repo(std::string dir, std::string disabled_reason = "");

	const std::string& Dir() const { return m_dir; }
	// Exports are refused (history still works) when the layout rule fails.
	const std::string& Disabled() const { return m_disabled; }

	bool IsRepository() const;
	// The repository is hs-control's to commit into: its own config has kAdoptKey = true.
	bool Adopted() const;

	// `git init` (branch main) when the folder is not a repository yet; true when it is one afterwards. It does not
	// adopt it (CommitExport with Initial does).
	bool Init(std::string& error);

	// Writes `folder` (WriteFolder) and commits it as `mode` says. Normal needs an adopted repository and commits
	// twice when it must: first everything except `set_paths` as `import_info`, then `set_paths` as `sets_info`.
	// Initial and Adopt set the marker and commit everything as `sets_info`.
	ExportCommits CommitExport(const hs::quests::ScriptStore::Folder& folder, const std::set<std::string>& set_paths,
		const CommitInfo& import_info, const CommitInfo& sets_info, ExportMode mode);

	// Writes `folder` (ScriptStore::WriteFolder: what differs, stale files deleted, .git left alone) and commits
	// everything with `info`, in any repository of the folder's own (no adoption check: CommitExport is the export's). Nothing to commit gives nothing = true and HEAD (or "" in an empty repository).
	CommitResult CommitFolder(const hs::quests::ScriptStore::Folder& folder, const CommitInfo& info);

	History HistoryOf(const std::string& path, uint32_t limit) const;
	Version At(const std::string& sha, const std::string& path) const;

	std::string Head() const;
	// Read-only identity and dirtiness for source-build status. No paths or porcelain output are returned.
	WorkingTreeStatus WorkingTree() const;

private:
	CommitResult CommitLocked(const CommitInfo& info, bool allow_empty);
	CommitResult CommitStaged(const CommitInfo& info, bool allow_empty);
	bool         InitLocked(std::string& error);
	bool         AdoptedLocked() const;

	std::string        m_dir;
	std::string        m_disabled;
	mutable std::mutex m_mutex; // one export or commit at a time in this process
};

// ---- With the content database (hs-control's workers, quests:git-init) ----

// Change sets published with scripts whose export has not been committed (git_commit NULL), oldest first.
bool WaitingSets(Database& db, std::vector<SetRef>& out, std::string& error);

struct ExportOutcome {
	bool                  ok = false;
	bool                  skipped = false; // not a repository hs-control commits into: nothing read or written
	std::string           sha;       // the change sets' commit (or HEAD when nothing changed)
	std::string           import_sha; // an "import" commit made before it
	bool                  committed = false;
	std::vector<uint64_t> sets;      // the change sets it recorded git_commit on
	std::string           message;   // a line for the log
};

// What an export reads, in one snapshot of the content database.
struct Snapshot {
	std::vector<SetRef>             sets;      // waiting, oldest first
	std::set<std::string>           set_paths; // the quest_scripts paths they changed
	hs::quests::ScriptStore::Folder folder;    // quest_scripts and the quest data drafts
};
struct ExportSource {
	std::function<bool(Snapshot& out, std::string& error)>                                         read;
	std::function<bool(const std::vector<uint64_t>& ids, const std::string& sha, std::string& error)> record;
};
// The export without the database (unit tested): read, commit (CommitExport), and git_commit recorded on the waiting
// sets when there is a commit id.
ExportOutcome ExportWith(Repo& repo, const ExportSource& source, ExportMode mode);
// Under kGitLock (30 s): ExportWith on the content database (ScriptStore::ReadTable with WaitingSets and the sets'
// paths in its snapshot; RecordQuery).
ExportOutcome ExportWaiting(Database& db, Repo& repo, ExportMode mode = ExportMode::Normal);

} // namespace hs::control::quests::git
