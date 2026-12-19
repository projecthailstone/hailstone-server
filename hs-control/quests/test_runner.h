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

// Quest tests from hs-control (docs/server/management.md "Test runner", slice M5).
//
// POST quests/tests reads, on a worker, the scripts to test: the change set's script rows (a draft's unpublished
// code) and, for the asked-for paths it does not hold, the published body from quest_scripts. The job then runs on
// the runner's own thread (one job at a time, a short queue), never on the workers publishes use:
//
//   1. an overlay: a copy of the quests folder (the git export, with the recorded cases in .tests/) in
//      hs-control/tmp/test-<job>, without .git; files are reflinked where the file system can (btrfs, xfs) and
//      copied where not. The scripts read in step 0 are written over it as new files (a draft's deleted script is
//      removed).
//   2. `qtest.py check OVERLAY <scripts with recorded cases> --json`, then `qtest.py smoke OVERLAY <every tested
//      script> --json`: posix_spawn with an argument list (no shell), its own process group (killed as a group at the
//      time limit, 120 s for both runs together), stdout and stderr streamed to the job's output.
//   3. the "QTEST-RESULT {...}" lines qtest.py prints with --json are parsed into one result per script
//      (ParseOutput, Summarize); the overlay is deleted.
//
// The release ships quest_runner_lua in bin/ and qtest.py, runner.lua, mock_state.json, constants.lua and lua/
// (the zone's hs_perl.lua and hs_quest_data.lua) in tools/quest-runner/ (utils/quests/runner/CMakeLists.txt).

#include "hs-control/jobs.h"

#include "common/content_changes.h"
#include "common/json/json.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace hs::control::quests::tests {

using json = nlohmann::json;

inline constexpr const char* kResultPrefix = "QTEST-RESULT ";
inline constexpr size_t      kMaxPaths     = 200; // scripts one request may name
inline constexpr size_t      kMaxQueued    = 4;   // jobs waiting behind the running one

struct Settings {
	std::string python = "python3";
	std::string runner_dir;  // qtest.py and its files
	std::string lua_host;    // quest_runner_lua (QUEST_RUNNER_LUA)
	std::string quests_dir;  // the quests folder the overlay copies
	std::string tmp_dir;     // where overlays are made (hs-control/tmp)
	int         timeout_seconds = 120;
};

// What a job tests, read on a worker.
struct Input {
	uint64_t                                          job = 0;
	std::optional<uint64_t>                           changeset;
	std::vector<std::string>                          paths;     // asked for (may be empty with a change set)
	std::map<std::string, std::optional<std::string>> draft;     // the change set's scripts; nullopt: deleted
	std::map<std::string, std::string>                published; // asked-for paths the draft does not hold
	std::map<std::string, std::optional<std::string>> data;      // the change set's quest data (slice M9); nullopt: deleted
};

// ---- Pure parts (unit tested) ----

// A path a test may name: git::ValidPath (ScriptStore::SafeKey, not an option) and a .lua script.
bool TestablePath(const std::string& path);

// The recorded cases' file of a script, relative to the quests folder: .tests/<script without .lua>.json (qtest.py
// test_path).
std::string RecordedPath(const std::string& script);

// A refusal of a test request (status 0: none), for PrepareTest (hs-control/changesets.cpp).
struct Refusal {
	int         status = 0;
	std::string code;
	std::string message;
	bool        ok() const { return status == 0; }
};

// The scripts of a change set's rows (`rows`, change set `changeset`): path -> body, nullopt for a deleted one.
// 403 when the set holds any script row (a delete too) and the caller lacks quests.edit: testing them runs
// unpublished code as hs-control's user (management.md, Roles; owner answer 34). 422 for a script row with no body.
Refusal DraftScripts(const std::vector<hs::content::changes::RowChange>& rows, uint64_t changeset, bool quests_edit,
	std::map<std::string, std::optional<std::string>>& draft);

// The quest data drafts of a change set's rows (hs_quest document rows, slice M9): quest name -> its document,
// nullopt for a deleted one. RunJob writes each over the overlay as quest_data/<name>.json (removed when deleted),
// where qtest.py reads the data of the scripts that call quest.data("<name>"). A row's new_row is the canonical
// document itself, as PutRow stores a document row. A row whose key is not a quest name is left out. Running data needs no quests.edit: it runs no Lua of its own.
void DraftData(const std::vector<hs::content::changes::RowChange>& rows,
	std::map<std::string, std::optional<std::string>>& data);

// Reads a published script: false on a read error; `body` nullopt when the script is not stored.
using ReadScript = std::function<bool(const std::string& path, std::optional<std::string>& body)>;
// The published body of every asked-for path the draft does not hold: 404 for one not stored, 500 on a read error.
Refusal PublishedScripts(const std::vector<std::string>& paths, const std::map<std::string, std::optional<std::string>>& draft,
	std::optional<uint64_t> changeset, const ReadScript& read, std::map<std::string, std::string>& published);

struct Plan {
	std::vector<std::string> check;   // scripts with recorded cases
	std::vector<std::string> smoke;   // every tested script
	std::vector<std::string> skipped; // named but not tested (not a .lua script, or deleted by the draft), with why
};
// The tested scripts are the asked-for paths, or, with none asked for, every .lua script the draft writes.
Plan PlanRun(const Input& in, const std::function<bool(const std::string&)>& has_recorded);

// The argument list of one qtest.py run.
std::vector<std::string> QtestArgs(const Settings& s, const std::string& mode, const std::string& root,
	const std::vector<std::string>& scripts);

// What one run of qtest.py printed.
struct RunOutcome {
	std::string              mode;    // check or smoke
	std::vector<std::string> scripts; // what it was asked to run
	std::string              output;  // everything it printed (stdout and stderr)
	int                      exit = -1;
	bool                     timed_out = false; // stopped at the time limit, or cancelled (then `cancelled` too)
	bool                     cancelled = false; // stopped because hs-control is stopping
	std::string              spawn_error;
	bool                     ran = true; // false: not started (an earlier run used the time up, or cancelled)
};

struct Parsed {
	std::vector<json> results;      // the QTEST-RESULT objects, in order
	std::string       runner_error; // a Python traceback, or a result line that is not JSON
};
Parsed ParseOutput(const std::string& output);

// One result per tested script:
//   {script, ok, recorded, cases, passed, failed_count, failed: [{case, expected, got}], smoke_cases, error_count,
//    errors: [{case, error}], problem}
// and {passed, timed_out, cancelled, runner_error, scripts, skipped, totals: {scripts, passed, failed}}.
// A run that was not started because the time ran out (or hs-control stopped) counts as timed out (cancelled).
// A script fails on a failed recorded case, a Lua error in its smoke cases, or a problem: its recorded cases could
// not be read, or a run that should have reported it did not (the time limit, or the runner failed).
json Summarize(const Plan& plan, const std::vector<RunOutcome>& runs, int timeout_seconds);

// Lines for people, from a summary (the end of the job's output, and hsctl).
std::string SummaryText(const json& summary);

// ---- The overlay ----

// Copies the folder `from` into `to` (made; must not exist yet), without .git; reflinks where it can.
bool MakeOverlay(const std::string& from, const std::string& to, std::string& error);
// Writes `rel` under `root` as a new file (an existing one is removed first), making its folders; nullopt removes it.
bool PutFile(const std::string& root, const std::string& rel, const std::optional<std::string>& body, std::string& error);
// Removes a folder and everything in it (an overlay); errors are ignored.
void RemoveTree(const std::string& dir);

// ---- Running ----

using OutputFn = std::function<void(std::string_view)>;

// Runs qtest.py once. Output lines go to `out` as they come, except the QTEST-RESULT lines (kept in the outcome).
// `cancel` set (hs-control stopping) ends it as the time limit does.
RunOutcome RunQtest(const Settings& s, const std::string& mode, const std::string& root,
	const std::vector<std::string>& scripts, std::chrono::steady_clock::time_point deadline, const OutputFn& out,
	const std::atomic<bool>* cancel = nullptr);

// The whole job: overlay, the runs, the summary; the overlay removed. Returns the summary; `state` passed or failed,
// or error when nothing could run (no runner, no overlay).
json RunJob(const Settings& s, const Input& in, const OutputFn& out, JobState& state,
	const std::atomic<bool>* cancel = nullptr);

// One thread running jobs in order, at most kMaxQueued waiting.
class Runner {
public:
	Runner(Settings settings, Jobs& jobs);
	~Runner();

	Runner(const Runner&)            = delete;
	Runner& operator=(const Runner&) = delete;

	const Settings& Config() const { return m_settings; }

	// Holds a place in the queue (false when it is full or the runner is stopping): POST quests/tests reserves before
	// it writes the audit row, so a refused (429) request leaves none. Submit(in, true) uses the place, Release gives
	// it back.
	bool Reserve();
	void Release();
	// False when the queue is full (or, with a reserved place, when the runner is stopping).
	bool Submit(Input in, bool reserved = false);
	// What is missing for a run ("" when the runner's files are there).
	std::string Missing() const;

private:
	void Main();

	Settings                m_settings;
	Jobs&                   m_jobs;
	std::mutex              m_mutex;
	std::condition_variable m_cv;
	std::deque<Input>       m_queue;
	size_t                  m_reserved = 0;
	bool                    m_stop     = false;
	std::atomic<bool>       m_cancel{false};
	std::thread             m_thread;
};

} // namespace hs::control::quests::tests
