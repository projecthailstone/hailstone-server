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

#include "hs-control/jobs.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/types.h>
#endif

namespace hs::control {

struct SourceBuilderConfig {
	std::string source_dir;
	std::string server_dir;
	std::string release_script_for_tests; // absolute path override for testing
};

// Parallelism/clean options for one source build. jobs absent keeps the previous behaviour exactly
// (BUILD_JOBS=2); present it must be within 1..64. clean asks hs-release not to reuse
// the compiler (ccache) or this manifest's vcpkg cache; it never deletes an existing release.
inline constexpr int kMinSourceBuildJobs = 1;
inline constexpr int kMaxSourceBuildJobs = 64;
inline constexpr int kDefaultSourceBuildJobs = 2;

struct SourceBuildOptions {
	std::optional<int> jobs;
	bool clean = false;
	int EffectiveJobs() const { return jobs.value_or(kDefaultSourceBuildJobs); }
};

// Parse the optional "jobs"/"clean" fields of a POST source/build body. Absent fields keep the defaults
// above; any other type, or a jobs value outside 1..64, fails with error set (the route replies 400).
bool ParseSourceBuildOptions(const nlohmann::json& body, SourceBuildOptions& out, std::string& error);

struct SourceBranchStatus {
	bool configured = false;
	bool available = false;
	bool dirty = false;
	bool detached = false;
	bool busy = false;
	std::string branch;
	std::vector<std::string> branches;
};

class SourceBuilder {
public:
	SourceBuilder(Jobs& jobs, const SourceBuilderConfig& config);
	~SourceBuilder();

	// Non-copyable, non-movable.
	SourceBuilder(const SourceBuilder&) = delete;
	SourceBuilder& operator=(const SourceBuilder&) = delete;

	// Start a build of expected_sha (40 lowercase hex). Resolves HEAD in the
	// worker thread and fails the job if HEAD differs.
	// Returns the job id on success, or 0 if expected_sha is invalid, the
	// builder is shutting down, or already busy.
	uint64_t Start(uint32_t owner_id, const std::string& owner_name,
		const std::string& expected_sha, std::string& error);
	uint64_t Start(uint32_t owner_id, const std::string& owner_name,
		const std::string& expected_sha, const SourceBuildOptions& options, std::string& error);

	// Cancel a running or queued job.  Returns true if the cancel request was
	// accepted (the job existed and belonged to this owner).
	bool Cancel(uint64_t job_id, uint32_t owner_id);

	// The id of the currently active (running or queued) job, or 0.
	uint64_t Active() const;

	// List already-present local branches without fetching. Selection refuses dirty checkouts, in-progress git
	// operations, unreferenced detached commits and active source builds; it never resets, deletes, fetches or
	// overwrites ignored files.
	SourceBranchStatus Branches();
	bool SelectBranch(const std::string& branch, std::string& error,
		std::string* previous_branch = nullptr, bool* failed = nullptr);

private:
	enum class WorkerState { Idle, Queued, Running, Inspecting, Switching };

	void WorkerLoop();
	bool ExecuteBuild(uint64_t job_id, const std::string& expected_sha, const SourceBuildOptions& options);
	void CancelActiveChild();

	Jobs& m_jobs;
	SourceBuilderConfig m_config;

	mutable std::mutex m_mutex;
	std::condition_variable m_cv;

	WorkerState m_state = WorkerState::Idle;
	uint64_t m_active_job_id = 0;
	uint32_t m_active_owner_id = 0;
	std::string m_active_expected_sha;
	SourceBuildOptions m_active_options;

	bool m_stop_requested = false;
	bool m_cancel_requested = false;

	// Child process tracking (POSIX only).
#ifndef _WIN32
	pid_t m_child_pid = -1;
	int m_child_pgid = -1;
#endif

	std::thread m_worker;
};

} // namespace hs::control
