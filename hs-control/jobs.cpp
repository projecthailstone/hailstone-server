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
#include "hs-control/jobs.h"

#include <algorithm>
#include <ctime>
#include <vector>

namespace hs::control {

namespace {

int64_t WallClock()
{
	return static_cast<int64_t>(std::time(nullptr));
}

nlohmann::json TimeOrNull(int64_t t)
{
	return t ? nlohmann::json(t) : nlohmann::json(nullptr);
}

} // namespace

const char* JobStateName(JobState s)
{
	switch (s) {
		case JobState::Queued: return "queued";
		case JobState::Running: return "running";
		case JobState::Passed: return "passed";
		case JobState::Failed: return "failed";
		case JobState::Error: return "error";
	}
	return "error";
}

bool JobFinished(JobState s)
{
	return s == JobState::Passed || s == JobState::Failed || s == JobState::Error;
}

size_t Utf8Cut(std::string_view s, size_t n)
{
	n = std::min(n, s.size());
	// step back over up to 3 continuation bytes (10xxxxxx) to the byte that starts the last character
	size_t i     = n;
	size_t conts = 0;
	while (i > 0 && conts < 3 && (static_cast<unsigned char>(s[i - 1]) & 0xC0) == 0x80) {
		--i;
		++conts;
	}
	if (i == 0) {
		return n; // only continuation bytes: not UTF-8, left alone
	}
	const auto lead = static_cast<unsigned char>(s[i - 1]);
	size_t     len  = 0;
	if ((lead & 0xE0) == 0xC0) {
		len = 2;
	}
	else if ((lead & 0xF0) == 0xE0) {
		len = 3;
	}
	else if ((lead & 0xF8) == 0xF0) {
		len = 4;
	}
	if (len == 0) {
		return n; // ASCII, or not a lead byte (then not UTF-8 and left alone)
	}
	// the character starting at i-1 has conts+1 of its len bytes before n: whole, or cut
	return conts + 1 < len ? i - 1 : n;
}

nlohmann::json JobView::Json() const
{
	return nlohmann::json{
		{"id", id},
		{"kind", kind},
		{"owner", owner_name},
		{"owner_id", owner_id},
		{"state", JobStateName(state)},
		{"finished", JobFinished(state)},
		{"created_at", TimeOrNull(created_at)},
		{"started_at", TimeOrNull(started_at)},
		{"finished_at", TimeOrNull(finished_at)},
		{"output", output},
		{"next", next},
		{"truncated", truncated},
		{"request", request},
		{"result", result},
	};
}

Jobs::Jobs(size_t output_limit, size_t keep, int64_t keep_seconds)
	: m_output_limit(output_limit), m_keep(keep), m_keep_seconds(keep_seconds), m_now(&WallClock)
{
}

uint64_t Jobs::Create(std::string kind, uint32_t owner_id, std::string owner_name, nlohmann::json request)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	Prune();
	const auto id = m_next++;
	Job        j;
	j.view.id         = id;
	j.view.kind       = std::move(kind);
	j.view.owner_id   = owner_id;
	j.view.owner_name = std::move(owner_name);
	j.view.created_at = m_now();
	j.view.request    = std::move(request);
	j.view.result     = nullptr;
	m_jobs.emplace(id, std::move(j));
	return id;
}

void Jobs::Start(uint64_t id)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	auto it = m_jobs.find(id);
	if (it != m_jobs.end() && it->second.view.state == JobState::Queued) {
		it->second.view.state      = JobState::Running;
		it->second.view.started_at = m_now();
	}
}

void Jobs::Append(uint64_t id, std::string_view text)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	auto it = m_jobs.find(id);
	if (it == m_jobs.end() || JobFinished(it->second.view.state)) {
		return;
	}
	auto& j = it->second;
	if (j.view.truncated) {
		return;
	}
	if (j.output.size() + text.size() > m_output_limit) {
		// the kept part ends on a whole character
		j.output.append(text.substr(0, Utf8Cut(text, m_output_limit - j.output.size())));
		j.view.truncated = true;
		return;
	}
	j.output.append(text);
}

void Jobs::Finish(uint64_t id, JobState state, nlohmann::json result)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	auto it = m_jobs.find(id);
	if (it == m_jobs.end() || JobFinished(it->second.view.state)) {
		return;
	}
	auto& v       = it->second.view;
	v.state       = JobFinished(state) ? state : JobState::Error;
	v.finished_at = m_now();
	if (!v.started_at) {
		v.started_at = v.finished_at;
	}
	v.result = std::move(result);
}

void Jobs::Drop(uint64_t id)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_jobs.erase(id);
}

std::optional<JobView> Jobs::Get(uint64_t id, size_t after) const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	auto it = m_jobs.find(id);
	if (it == m_jobs.end()) {
		return std::nullopt;
	}
	JobView v = it->second.view;
	const auto& out = it->second.output;
	// a running job's last character may be only partly written yet (finished or truncated output is final)
	const size_t end = JobFinished(v.state) || v.truncated ? out.size() : Utf8Cut(out, out.size());
	v.output = after < end ? out.substr(after, end - after) : std::string();
	v.next   = end;
	return v;
}

bool Jobs::MayRead(const JobView& j, uint32_t caller_id, bool audit_read)
{
	return audit_read || (caller_id != 0 && j.owner_id == caller_id);
}

void Jobs::Prune()
{
	const auto now = m_now();
	std::vector<uint64_t> finished;
	for (auto it = m_jobs.begin(); it != m_jobs.end();) {
		const auto& v = it->second.view;
		if (JobFinished(v.state) && now - v.finished_at > m_keep_seconds) {
			it = m_jobs.erase(it);
			continue;
		}
		if (JobFinished(v.state)) {
			finished.push_back(it->first); // ids ascend: oldest first
		}
		++it;
	}
	// keep the newest m_keep finished jobs (the one about to be made counts as room)
	if (finished.size() >= m_keep) {
		const auto drop = finished.size() - m_keep + 1;
		for (size_t i = 0; i < drop && i < finished.size(); ++i) {
			m_jobs.erase(finished[i]);
		}
	}
}

} // namespace hs::control
