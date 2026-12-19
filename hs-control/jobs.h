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

// hs-control's job records (docs/server/management.md "Endpoints", GET jobs/{id}; slice M5): a job is slow work
// started by a request (a quest test run) whose output and result are read back by its owner, or by an admin with
// audit.read. Kept in memory: a restart forgets them. Thread safe: the job's own thread appends, the event loop reads.
//
// Output is kept up to a limit (1 MiB); past it the rest is dropped and the job says so. Finished jobs are kept for
// an hour, and at most `keep` of them.

#include "common/json/json.hpp"

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace hs::control {

enum class JobState { Queued, Running, Passed, Failed, Error };
const char* JobStateName(JobState s); // "queued", "running", "passed", "failed", "error"
bool        JobFinished(JobState s);

// The longest prefix of s[0, n) that does not end inside a UTF-8 character: n, or n stepped back over the start of a
// character it would cut. Offsets in job output are bytes, and a piece cut through a character would turn both halves
// into U+FFFD when sent as JSON. Bytes that are not UTF-8 at all are left as they are.
size_t Utf8Cut(std::string_view s, size_t n);

struct JobView {
	uint64_t       id = 0;
	std::string    kind;
	uint32_t       owner_id = 0;
	std::string    owner_name;
	JobState       state = JobState::Queued;
	int64_t        created_at = 0, started_at = 0, finished_at = 0;
	std::string    output;    // from the asked-for offset
	size_t         next = 0;  // the offset to ask for next
	bool           truncated = false;
	nlohmann::json request;   // what was asked (shown back)
	nlohmann::json result;    // null until finished

	nlohmann::json Json() const;
};

class Jobs {
public:
	explicit Jobs(size_t output_limit = 1u << 20, size_t keep = 64, int64_t keep_seconds = 3600);

	uint64_t Create(std::string kind, uint32_t owner_id, std::string owner_name, nlohmann::json request);
	void     Start(uint64_t id);
	void     Append(uint64_t id, std::string_view text);
	void     Finish(uint64_t id, JobState state, nlohmann::json result);
	// Forgets a job that never started (its queue refused it).
	void     Drop(uint64_t id);

	// The job, with its output from byte `after` on. While it runs, a last character not yet whole (its writer split
	// it across two Appends) is held back: `next` stops before it.
	std::optional<JobView> Get(uint64_t id, size_t after = 0) const;

	// Who may read a job: its owner, or a caller with audit.read.
	static bool MayRead(const JobView& j, uint32_t caller_id, bool audit_read);

	// For tests: the clock (seconds).
	void SetClock(int64_t (*now)()) { m_now = now; }

private:
	struct Job {
		JobView view;
		std::string output; // everything kept, from offset 0
	};
	void Prune(); // with m_mutex held

	mutable std::mutex   m_mutex;
	std::map<uint64_t, Job> m_jobs;
	uint64_t             m_next = 1;
	size_t               m_output_limit;
	size_t               m_keep;
	int64_t              m_keep_seconds;
	int64_t              (*m_now)();
};

} // namespace hs::control
