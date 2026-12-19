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
#include "common/hs_free_ids.h"

#include <algorithm>
#include <chrono>

namespace hs::zone_move {

std::map<uint16_t, uint32_t> CooldownAfterLoad(const std::vector<std::pair<uint16_t, uint32_t>> &recent,
                                               uint32_t cooldown_ms)
{
	std::map<uint16_t, uint32_t> out;
	for (const auto &r : recent) {
		if (r.first == 0 || r.second >= cooldown_ms) {
			continue;
		}
		const uint32_t left = cooldown_ms - r.second;
		auto it = out.find(r.first);
		if (it == out.end() || it->second < left) {
			out[r.first] = left;
		}
	}
	return out;
}

void FreeIdQueue::push(uint16_t id)
{
	m_queue.push(id);
	const uint64_t now = Now();
	m_recent.emplace_back(id, now);
	while (!m_recent.empty() &&
	       (m_recent.size() > kRecentMax || now - std::min(now, m_recent.front().second) > kRecentKeepMs)) {
		m_recent.pop_front();
	}
}

std::vector<uint16_t> FreeIdQueue::Ids() const
{
	std::vector<uint16_t> out;
	out.reserve(m_queue.size());
	std::queue<uint16_t> q = m_queue;
	while (!q.empty()) {
		out.push_back(q.front());
		q.pop();
	}
	return out;
}

void FreeIdQueue::Replace(const std::vector<uint16_t> &ids)
{
	std::queue<uint16_t> q;
	for (uint16_t id : ids) {
		q.push(id);
	}
	m_queue.swap(q);
}

void FreeIdQueue::ForgetSince(uint64_t since)
{
	m_recent.erase(std::remove_if(m_recent.begin(), m_recent.end(),
		[since](const std::pair<uint16_t, uint64_t> &r) { return r.second >= since; }), m_recent.end());
}

bool FreeIdQueue::Claim(uint16_t id)
{
	if (id == 0) {
		return false;
	}
	std::queue<uint16_t> q;
	bool                 found = false;
	while (!m_queue.empty()) {
		const uint16_t v = m_queue.front();
		m_queue.pop();
		if (v == id && !found) {
			found = true;
			continue;
		}
		q.push(v);
	}
	m_queue.swap(q);
	if (found) {
		m_until.erase(id);
	}
	return found;
}

uint16_t FreeIdQueue::Take()
{
	if (m_until.empty()) {
		if (m_queue.empty()) {
			return 0;
		}
		const uint16_t id = m_queue.front();
		m_queue.pop();
		return id;
	}
	return PickFreeId(m_queue, m_until, Now());
}

std::vector<std::pair<uint16_t, uint32_t>> FreeIdQueue::Recent(uint32_t max_age_ms) const
{
	std::vector<std::pair<uint16_t, uint32_t>> out;
	const uint64_t now = Now();
	for (const auto &[id, at] : m_recent) {
		const uint64_t age = now >= at ? now - at : 0;
		if (age < max_age_ms) {
			out.emplace_back(id, static_cast<uint32_t>(age));
		}
	}
	return out;
}

void FreeIdQueue::Cool(const std::map<uint16_t, uint32_t> &left)
{
	const uint64_t now = Now();
	for (const auto &[id, ms] : left) {
		uint64_t &u = m_until[id];
		u = std::max(u, now + ms);
	}
}

size_t FreeIdQueue::Cooling() const
{
	const uint64_t now = Now();
	return static_cast<size_t>(
		std::count_if(m_until.begin(), m_until.end(), [now](const auto &u) { return u.second > now; }));
}

uint64_t FreeIdQueue::Now() const
{
	if (m_clock) {
		return m_clock();
	}
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}

} // namespace hs::zone_move
