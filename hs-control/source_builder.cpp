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

#include "hs-control/source_builder.h"
#include "hs-control/quests/git.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <thread>

#ifndef _WIN32
#include <spawn.h>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>
#endif

namespace hs::control {

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static bool IsLowerHex40(const std::string& s)
{
	if (s.size() != 40) return false;
	for (char c : s) {
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
			return false;
	}
	return true;
}

static bool IsValidBranchName(const std::string& branch)
{
	if (branch.empty() || branch.size() > 255 || branch == "@") return false;
	if (branch.front() == '/' || branch.back() == '/' || branch.back() == '.') return false;
	size_t comp_start = 0;
	for (size_t i = 0; i < branch.size(); ++i) {
		const unsigned char c = static_cast<unsigned char>(branch[i]);
		if (c < 0x20 || c == 0x7f || c == ' ' || c == '~' || c == '^' || c == ':' ||
			c == '?' || c == '*' || c == '[' || c == '\\') {
			return false;
		}
		if (i + 1 < branch.size()) {
			if (c == '.' && branch[i + 1] == '.') return false;
			if (c == '/' && branch[i + 1] == '/') return false;
			if (c == '@' && branch[i + 1] == '{') return false;
		}
		if (c == '/' || i + 1 == branch.size()) {
			const size_t comp_end = (c == '/') ? i : i + 1;
			const size_t comp_len = comp_end - comp_start;
			if (comp_len == 0 || branch[comp_start] == '.') return false;
			if (comp_len >= 5 && branch.compare(comp_end - 5, 5, ".lock") == 0) return false;
			comp_start = i + 1;
		}
	}
	return true;
}

bool ParseSourceBuildOptions(const nlohmann::json& body, SourceBuildOptions& out, std::string& error)
{
	error.clear();
	out = SourceBuildOptions{};
	if (!body.is_object()) {
		error = "source build request must be a JSON object";
		return false;
	}
	if (body.contains("jobs")) {
		const auto& value = body["jobs"];
		int64_t jobs = 0;
		if (value.is_number_unsigned()) {
			const uint64_t wide = value.get<uint64_t>();
			if (wide > static_cast<uint64_t>(kMaxSourceBuildJobs)) {
				error = "jobs must be an integer between 1 and 64";
				return false;
			}
			jobs = static_cast<int64_t>(wide);
		} else if (value.is_number_integer()) {
			jobs = value.get<int64_t>();
		} else {
			error = "jobs must be an integer between 1 and 64";
			return false;
		}
		if (jobs < kMinSourceBuildJobs || jobs > kMaxSourceBuildJobs) {
			error = "jobs must be an integer between 1 and 64";
			return false;
		}
		out.jobs = static_cast<int>(jobs);
	}
	if (body.contains("clean")) {
		if (!body["clean"].is_boolean()) {
			error = "clean must be true or false";
			return false;
		}
		out.clean = body["clean"].get<bool>();
	}
	return true;
}

static std::string ReleasesDir(const std::string& server_dir)
{
	return (std::filesystem::path(server_dir) / "releases").string();
}

static std::string BuildCacheDir(const std::string& server_dir)
{
	return (std::filesystem::path(server_dir) / "build-cache").string();
}

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

SourceBuilder::SourceBuilder(Jobs& jobs, const SourceBuilderConfig& config)
	: m_jobs(jobs)
	, m_config(config)
	, m_worker([this] { WorkerLoop(); })
{
}

SourceBuilder::~SourceBuilder()
{
	// Signal the worker to stop and cancel any running child.
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		m_stop_requested = true;
		m_cancel_requested = true;
	}
	m_cv.notify_all();
	m_worker.join();

	// If the worker exited while a job was still Queued (stop arrived before
	// the worker picked it up), finish that job as cancelled.
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		if (m_state == WorkerState::Queued && m_active_job_id != 0) {
			m_jobs.Finish(m_active_job_id, JobState::Error,
				nlohmann::json{{"error", "builder shutting down"}, {"cancelled", true}});
		}
	}
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

uint64_t SourceBuilder::Start(uint32_t owner_id, const std::string& owner_name,
	const std::string& expected_sha, std::string& error)
{
	return Start(owner_id, owner_name, expected_sha, SourceBuildOptions{}, error);
}

uint64_t SourceBuilder::Start(uint32_t owner_id, const std::string& owner_name,
	const std::string& expected_sha, const SourceBuildOptions& options, std::string& error)
{
	if (!IsLowerHex40(expected_sha)) {
		error = "expected commit SHA must be 40 lowercase hex characters";
		return 0;
	}
	if (options.jobs && (*options.jobs < kMinSourceBuildJobs || *options.jobs > kMaxSourceBuildJobs)) {
		error = "jobs must be an integer between 1 and 64";
		return 0;
	}

	std::lock_guard<std::mutex> lk(m_mutex);
	if (m_stop_requested) {
		error = "builder is shutting down";
		return 0;
	}
	if (m_state != WorkerState::Idle) {
		error = "builder is busy with another job";
		return 0;
	}

	nlohmann::json request{{"sha", expected_sha}};
	if (options.jobs) request["jobs"] = *options.jobs;
	if (options.clean) request["clean"] = true;
	uint64_t id = m_jobs.Create("source_build", owner_id, owner_name, std::move(request));

	m_state = WorkerState::Queued;
	m_active_job_id = id;
	m_active_owner_id = owner_id;
	m_active_expected_sha = expected_sha;
	m_active_options = options;
	m_cancel_requested = false;

	m_cv.notify_one();
	return id;
}

bool SourceBuilder::Cancel(uint64_t job_id, uint32_t owner_id)
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (m_state == WorkerState::Idle) return false;
	if (m_active_job_id != job_id) return false;
	if (m_active_owner_id != owner_id) return false;
	m_cancel_requested = true;
	m_cv.notify_all();
	return true;
}

uint64_t SourceBuilder::Active() const
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (m_state == WorkerState::Idle) return 0;
	return m_active_job_id;
}

SourceBranchStatus SourceBuilder::Branches()
{
	SourceBranchStatus result;
	std::string source_dir;
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		result.configured = !m_config.source_dir.empty();
		if (m_stop_requested || m_state != WorkerState::Idle) {
			result.busy = true;
			return result;
		}
		if (!result.configured) return result;
		source_dir = m_config.source_dir;
		m_state = WorkerState::Inspecting;
	}
	auto reset = [this](void*) {
		std::lock_guard<std::mutex> lk(m_mutex);
		if (m_state == WorkerState::Inspecting) {
			m_state = WorkerState::Idle;
			m_cv.notify_all();
		}
	};
	std::unique_ptr<void, decltype(reset)> state_guard(reinterpret_cast<void*>(1), reset);
	try {
		const auto tree = quests::git::Repo(source_dir).WorkingTree();
		if (tree.available) {
			auto refs = quests::git::Run(source_dir,
				{"for-each-ref", "--format=%(refname:strip=2)", "refs/heads/"}, 5000, 1u << 20);
			if (refs.ok()) {
				result.available = true;
				result.dirty = tree.dirty;
				result.detached = tree.detached;
				result.branch = tree.branch;
				std::istringstream lines(refs.out);
				for (std::string branch; std::getline(lines, branch);) {
					if (!branch.empty()) result.branches.push_back(std::move(branch));
				}
			}
		}
	} catch (...) {
		return result;
	}
	return result;
}

bool SourceBuilder::SelectBranch(const std::string& branch, std::string& error,
	std::string* previous_branch, bool* failed)
{
	error.clear();
	if (previous_branch) previous_branch->clear();
	if (failed) *failed = false;
	std::string source_dir;
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		if (m_stop_requested || m_state != WorkerState::Idle) {
			if (failed) *failed = m_stop_requested;
			error = "a source build is active";
			return false;
		}
		if (m_config.source_dir.empty()) {
			error = "no source checkout is configured";
			return false;
		}
		source_dir = m_config.source_dir;
		m_state = WorkerState::Switching;
	}
	auto finish = [this]() {
		std::lock_guard<std::mutex> lk(m_mutex);
		if (m_state == WorkerState::Switching) {
			m_state = WorkerState::Idle;
			m_cv.notify_all();
		}
	};
	auto refuse = [&error, &finish](std::string message) {
		finish();
		error = std::move(message);
		return false;
	};
	auto fail = [&error, &finish, failed](std::string message) {
		finish();
		if (failed) *failed = true;
		error = std::move(message);
		return false;
	};
	try {
		if (!IsValidBranchName(branch)) {
			return refuse("the branch name is invalid");
		}

		const auto tree = quests::git::Repo(source_dir).WorkingTree();
		if (!tree.available) {
			return fail("the source checkout is unavailable");
		}
		if (previous_branch) {
			*previous_branch = tree.detached ? ("detached@" + tree.sha) : tree.branch;
		}

		static constexpr std::array<const char*, 7> kInProgressGitPaths = {
			"MERGE_HEAD",
			"rebase-merge",
			"rebase-apply",
			"CHERRY_PICK_HEAD",
			"REVERT_HEAD",
			"BISECT_LOG",
			"BISECT_START",
		};
		std::vector<std::string> git_path_args{"rev-parse"};
		for (const char* name : kInProgressGitPaths) {
			git_path_args.emplace_back("--git-path");
			git_path_args.emplace_back(name);
		}
		const auto git_paths = quests::git::Run(source_dir, git_path_args, 5000, 16384);
		if (!git_paths.ok()) {
			return fail("the source checkout git state could not be inspected");
		}
		std::istringstream path_lines(git_paths.out);
		size_t path_count = 0;
		for (std::string line; std::getline(path_lines, line);) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (line.empty()) {
				return fail("the source checkout git state could not be inspected");
			}
			++path_count;
			std::filesystem::path p(line);
			if (p.is_relative()) p = std::filesystem::path(source_dir) / p;
			std::error_code ec;
			const auto st = std::filesystem::symlink_status(p, ec);
			if (ec && ec != std::errc::no_such_file_or_directory) {
				return fail("the source checkout git state could not be inspected");
			}
			if (!ec && st.type() != std::filesystem::file_type::not_found) {
				return refuse("a git operation is in progress in the source checkout");
			}
		}
		if (path_count != kInProgressGitPaths.size()) {
			return fail("the source checkout git state could not be inspected");
		}

		if (tree.dirty) {
			return refuse("the source checkout has uncommitted changes");
		}
		if (tree.detached) {
			const auto containing = quests::git::Run(source_dir,
				{"for-each-ref", "--contains", "HEAD", "--format=%(refname:strip=2)", "refs/heads/"}, 5000, 1u << 20);
			if (!containing.ok()) {
				return fail("detached HEAD reachability could not be checked");
			}
			if (containing.out.find_first_not_of(" \t\r\n") == std::string::npos) {
				return refuse("detached HEAD is at a commit not contained by any local branch");
			}
		}

		auto refs = quests::git::Run(source_dir,
			{"for-each-ref", "--format=%(refname:strip=2)", "refs/heads/"}, 5000, 1u << 20);
		if (!refs.ok()) {
			return fail("local branches could not be read");
		}
		bool found = false;
		std::istringstream lines(refs.out);
		for (std::string candidate; std::getline(lines, candidate);) {
			if (candidate == branch) { found = true; break; }
		}
		if (!found) {
			return refuse("the requested local branch does not exist");
		}
		if (!tree.detached && tree.branch == branch) {
			return refuse("the requested branch is already selected");
		}

		const auto switched = quests::git::Run(source_dir,
			{"switch", "--no-guess", "--no-overwrite-ignore", "--", branch}, 15000, 1u << 20);
		if (!switched.ok()) {
			return refuse("git refused the branch switch; no force or reset was attempted");
		}
		const auto after = quests::git::Repo(source_dir).WorkingTree();
		if (!after.available || after.detached || after.dirty || after.branch != branch) {
			return fail("the source checkout did not reach the requested clean branch");
		}
		finish();
		return true;
	} catch (...) {
		return fail("branch selection failed; inspect the source checkout before retrying");
	}
}

// ---------------------------------------------------------------------------
// Worker loop
// ---------------------------------------------------------------------------

void SourceBuilder::WorkerLoop()
{
	for (;;) {
		uint64_t job_id = 0;
		std::string expected_sha;
		SourceBuildOptions options;

		{
			std::unique_lock<std::mutex> lk(m_mutex);
			m_cv.wait(lk, [this] {
				return m_state == WorkerState::Queued ||
				       (m_stop_requested && m_state == WorkerState::Idle);
			});

			if (m_stop_requested && m_state == WorkerState::Idle) {
				break;
			}

			if (m_state != WorkerState::Queued) {
				continue;
			}

			// Transition to Running.
			m_state = WorkerState::Running;
			job_id = m_active_job_id;
			expected_sha = m_active_expected_sha;
			options = m_active_options;
			// Do NOT reset m_cancel_requested here — a cancel that arrived
			// while the job was still Queued must be honoured.
		}

		m_jobs.Start(job_id);
		m_jobs.Append(job_id, "checking clean source and starting unsigned build\n");

		bool cancelled = false;
		try {
			cancelled = ExecuteBuild(job_id, expected_sha, options);
		} catch (...) {
			// Safety net: ensure no child outlives us.
#ifndef _WIN32
			CancelActiveChild();
#endif
			m_jobs.Finish(job_id, JobState::Error,
				nlohmann::json{{"error", "unexpected exception during build"}});
			std::lock_guard<std::mutex> lk(m_mutex);
			m_state = WorkerState::Idle;
			m_active_job_id = 0;
			m_active_owner_id = 0;
			m_active_expected_sha.clear();
			m_active_options = SourceBuildOptions{};
			continue;
		}

		if (cancelled) {
			m_jobs.Finish(job_id, JobState::Error,
				nlohmann::json{{"error", "build cancelled"}, {"cancelled", true}});
		}

		// Clear active state on every terminal path.
		{
			std::lock_guard<std::mutex> lk(m_mutex);
			m_state = WorkerState::Idle;
			m_active_job_id = 0;
			m_active_owner_id = 0;
			m_active_expected_sha.clear();
			m_active_options = SourceBuildOptions{};
			m_cancel_requested = false;
		}
	}
}

// ---------------------------------------------------------------------------
// Build execution (POSIX)
// ---------------------------------------------------------------------------

#ifndef _WIN32

void SourceBuilder::CancelActiveChild()
{
	pid_t child_pid;
	int child_pgid;
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		if (m_child_pid <= 0) return;
		child_pid = m_child_pid;
		child_pgid = m_child_pgid;
	}

	::kill(-child_pgid, SIGTERM);

	int status = 0;
	bool child_reaped = false;
	auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
	while (std::chrono::steady_clock::now() < deadline) {
		if (!child_reaped) {
			pid_t r = ::waitpid(child_pid, &status, WNOHANG);
			if (r == child_pid || (r < 0 && errno == ECHILD)) child_reaped = true;
			else if (r < 0 && errno != EINTR) break;
		}
		if (child_reaped && ::kill(-child_pgid, 0) != 0 && errno == ESRCH) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}

	// Escalate against any remaining child or descendant in the process group.
	if (::kill(-child_pgid, 0) == 0) ::kill(-child_pgid, SIGKILL);
	if (!child_reaped) while (::waitpid(child_pid, &status, 0) < 0 && errno == EINTR) {}
	std::lock_guard<std::mutex> lk(m_mutex);
	m_child_pid = -1;
	m_child_pgid = -1;
}

bool SourceBuilder::ExecuteBuild(uint64_t job_id, const std::string& expected_sha,
	const SourceBuildOptions& options)
{
	namespace fs = std::filesystem;
	auto cancellation_requested = [this]() {
		std::lock_guard<std::mutex> lk(m_mutex);
		return m_cancel_requested || m_stop_requested;
	};
	if (cancellation_requested()) {
		return true;
	}

	// --- Pre-flight: working tree check and resolve HEAD ---
	auto wt = quests::git::Repo(m_config.source_dir).WorkingTree();
	if (!wt.available) {
		m_jobs.Finish(job_id, JobState::Error,
			nlohmann::json{{"error", "working tree not available"}});
		return false;
	}
	if (wt.dirty) {
		m_jobs.Finish(job_id, JobState::Error,
			nlohmann::json{{"error", "working tree is dirty"}});
		return false;
	}
	if (!IsLowerHex40(wt.sha)) {
		m_jobs.Finish(job_id, JobState::Error,
			nlohmann::json{{"error", "HEAD SHA is not a valid 40-char lowercase hex"}});
		return false;
	}
	if (!IsLowerHex40(expected_sha) || wt.sha != expected_sha) {
		m_jobs.Finish(job_id, JobState::Error,
			nlohmann::json{{"error", "HEAD does not match the requested commit"}});
		return false;
	}

	const std::string sha = wt.sha;

	// --- Check output paths ---
	fs::path release_path = fs::path(ReleasesDir(m_config.server_dir)) / sha;
	fs::path partial_path = fs::path(ReleasesDir(m_config.server_dir)) / (sha + ".partial");

	if (fs::exists(release_path)) {
		m_jobs.Finish(job_id, JobState::Error,
			nlohmann::json{{"error", "release already exists"}});
		return false;
	}
	if (fs::exists(partial_path)) {
		m_jobs.Finish(job_id, JobState::Error,
			nlohmann::json{{"error", "partial release directory already exists"}});
		return false;
	}

	// --- Recheck working tree immediately before spawn ---
	wt = quests::git::Repo(m_config.source_dir).WorkingTree();
	if (!wt.available || wt.dirty || !IsLowerHex40(wt.sha) || wt.sha != sha) {
		m_jobs.Finish(job_id, JobState::Error,
			nlohmann::json{{"error", "working tree changed before build"}});
		return false;
	}
	if (cancellation_requested()) {
		return true;
	}

	// --- Determine script path ---
	std::string script_path;
	if (!m_config.release_script_for_tests.empty()) {
		script_path = m_config.release_script_for_tests;
	} else {
		script_path = (fs::path(m_config.source_dir) / "utils" / "release" / "hs-release").string();
	}

	// --- Build environment (owned strings keep c_str() pointers alive) ---
	// jobs/clean reach the script only as the validated BUILD_JOBS integer and the fixed clean flags/env
	// below: nothing caller-supplied is interpolated, and no shell is involved (posix_spawn argv/envp).
	std::string env_hs_src = "HS_SRC=" + m_config.source_dir;
	std::string env_hs_server = "HS_SERVER=" + m_config.server_dir;
	std::string env_hs_releases = "HS_RELEASES=" + ReleasesDir(m_config.server_dir);
	std::string env_hs_build_cache = "HS_BUILD_CACHE=" + BuildCacheDir(m_config.server_dir);
	const std::string jobs_string = std::to_string(options.EffectiveJobs());
	std::string env_build_jobs = "BUILD_JOBS=" + jobs_string;
	std::string env_clean_cache = "HS_RELEASE_CLEAN_CACHE=1";
	std::string env_ccache_disable = "CCACHE_DISABLE=1";

	std::vector<char*> env_strings{
		const_cast<char*>("PATH=/usr/local/bin:/usr/bin:/bin"),
		const_cast<char*>("LANG=C.UTF-8"),
		const_cast<char*>("HOME=/tmp"),
		const_cast<char*>("GIT_CONFIG_NOSYSTEM=1"),
		const_cast<char*>("GIT_CONFIG_GLOBAL=/dev/null"),
		const_cast<char*>("GIT_TERMINAL_PROMPT=0"),
		const_cast<char*>(env_hs_src.c_str()),
		const_cast<char*>(env_hs_server.c_str()),
		const_cast<char*>(env_hs_releases.c_str()),
		const_cast<char*>(env_hs_build_cache.c_str()),
		const_cast<char*>(env_build_jobs.c_str()),
	};
	if (options.clean) {
		env_strings.push_back(const_cast<char*>(env_clean_cache.c_str()));
		env_strings.push_back(const_cast<char*>(env_ccache_disable.c_str()));
	}
	env_strings.push_back(nullptr);
	char** envp = env_strings.data();

	// --- Build argv: the commit, then --clean-cache when asked. The job count goes by BUILD_JOBS only, which an
	// older checkout's hs-release also reads; --clean-cache is an argument so that such a script refuses it
	// instead of building from caches it was asked not to use.
	std::vector<char*> argv_storage{
		const_cast<char*>(script_path.c_str()),
		const_cast<char*>(sha.c_str()),
	};
	if (options.clean) argv_storage.push_back(const_cast<char*>("--clean-cache"));
	argv_storage.push_back(nullptr);
	char** argv = argv_storage.data();

	// --- File actions: redirect stdout/stderr to /dev/null, new process group ---
	posix_spawn_file_actions_t file_actions;
	int fa_rc = posix_spawn_file_actions_init(&file_actions);
	if (fa_rc != 0) {
		m_jobs.Finish(job_id, JobState::Error,
			nlohmann::json{{"error", "failed to initialize spawn file actions"}});
		return false;
	}

	fa_rc = posix_spawn_file_actions_addopen(&file_actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
	if (fa_rc == 0) fa_rc = posix_spawn_file_actions_addopen(&file_actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
	if (fa_rc == 0) fa_rc = posix_spawn_file_actions_adddup2(&file_actions, STDOUT_FILENO, STDERR_FILENO);
	if (fa_rc != 0) {
		posix_spawn_file_actions_destroy(&file_actions);
		m_jobs.Finish(job_id, JobState::Error, nlohmann::json{{"error", "failed to configure build streams"}});
		return false;
	}

	// Create new process group via posix_spawnattr.
	posix_spawnattr_t spawn_attr;
	int attr_rc = posix_spawnattr_init(&spawn_attr);
	if (attr_rc != 0) {
		posix_spawn_file_actions_destroy(&file_actions);
		m_jobs.Finish(job_id, JobState::Error,
			nlohmann::json{{"error", "failed to initialize spawn attributes"}});
		return false;
	}

	short flags = POSIX_SPAWN_SETPGROUP;
	attr_rc = posix_spawnattr_setflags(&spawn_attr, flags);
	if (attr_rc == 0) attr_rc = posix_spawnattr_setpgroup(&spawn_attr, 0); // child becomes group leader
	if (attr_rc != 0) {
		posix_spawnattr_destroy(&spawn_attr);
		posix_spawn_file_actions_destroy(&file_actions);
		m_jobs.Finish(job_id, JobState::Error,
			nlohmann::json{{"error", "failed to configure child process group"}});
		return false;
	}

	// --- Spawn ---
	pid_t pid = 0;
	int spawn_rc = posix_spawn(&pid, script_path.c_str(), &file_actions, &spawn_attr, argv, envp);

	posix_spawn_file_actions_destroy(&file_actions);
	posix_spawnattr_destroy(&spawn_attr);

	if (spawn_rc != 0) {
		m_jobs.Finish(job_id, JobState::Error,
			nlohmann::json{{"error", "failed to spawn release script"}});
		return false;
	}

	// Store child info for cancellation.
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		m_child_pid = pid;
		m_child_pgid = pid; // group leader, so pgid == pid
	}

	// --- Poll waitpid, checking for cancellation ---
	int status = 0;
	bool cancelled = false;

	for (;;) {
		// Check for cancellation request.
		{
			std::lock_guard<std::mutex> lk(m_mutex);
			if (m_cancel_requested) {
				cancelled = true;
				break;
			}
		}

		pid_t r = ::waitpid(pid, &status, WNOHANG);
		if (r == pid) {
			break; // Child exited.
		}
		if (r < 0) {
			if (errno == EINTR) continue;
			CancelActiveChild();
			m_jobs.Finish(job_id, JobState::Error, nlohmann::json{{"error", "waitpid failed"}});
			return false;
		}

		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}

	if (cancelled) {
		CancelActiveChild();
		return true; // Signal that this was a cancellation.
	}

	// Child exited normally — clear tracking.
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		m_child_pid = -1;
		m_child_pgid = -1;
	}

	// --- Evaluate result ---
	if (WIFSIGNALED(status)) {
		m_jobs.Finish(job_id, JobState::Failed,
			nlohmann::json{{"error", "release script was killed by signal"}});
		return false;
	}

	int exit_code = WEXITSTATUS(status);

	if (exit_code == 0) {
		m_jobs.Finish(job_id, JobState::Error,
			nlohmann::json{{"error", "unexpected signed release result; signing is not allowed"}});
		return false;
	}

	if (exit_code == 3) {
		// Complete unsigned release at server_dir/releases/<sha>.partial.
		fs::path partial_json_path = partial_path / "release.json";

		if (!fs::exists(partial_json_path)) {
			m_jobs.Finish(job_id, JobState::Failed,
				nlohmann::json{{"error", "release.json not found in partial release"}});
			return false;
		}

		try {
			std::error_code ec;
			const auto size = fs::file_size(partial_json_path, ec);
			if (ec || size == 0 || size > (4u << 20)) throw std::runtime_error("invalid release.json size");
			std::ifstream input(partial_json_path);
			if (!input) throw std::runtime_error("cannot open release.json");
			auto j = nlohmann::json::parse(input);
			if (!j.contains("sha") || !j["sha"].is_string() || j["sha"].get<std::string>() != sha) {
				m_jobs.Finish(job_id, JobState::Failed,
					nlohmann::json{{"error", "release.json SHA does not match HEAD"}});
				return false;
			}
		} catch (const std::exception&) {
			m_jobs.Finish(job_id, JobState::Failed,
				nlohmann::json{{"error", "release.json could not be verified"}});
			return false;
		}

		m_jobs.Finish(job_id, JobState::Passed, nlohmann::json{{"sha", sha}, {"awaiting_signing", true}});
		return false;
	}

	m_jobs.Finish(job_id, JobState::Failed,
		nlohmann::json{{"error", "release script failed with exit code " + std::to_string(exit_code)}});
	return false;
}

#else // _WIN32

bool SourceBuilder::ExecuteBuild(uint64_t job_id, const std::string&, const SourceBuildOptions&)
{
	m_jobs.Finish(job_id, JobState::Error,
		nlohmann::json{{"error", "source builder is not supported on this platform"}});
	return false;
}

#endif // _WIN32

} // namespace hs::control
