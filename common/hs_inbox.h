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

// A bounded multi-producer inbox (docs/server/zone-hosts.md 4.4, slice H5-4a).
//
// A zone thread's command inbox (the host posts, the zone thread drains at its tick boundary) and the host's own
// inbox (each zone thread posts its reports, the host thread waits on it) have this shape. Any thread may Post; one
// thread consumes, with Drain (what is there now, in posting order, without blocking: the tick boundary) or WaitPop
// (blocking, with a timeout: the host thread). A full inbox refuses a post ("busy"), unless it is forced: a report the
// host must never lose (a zone thread started, failed to boot or ended) is forced, a command is not. A closed inbox
// refuses every post, forced or not (the thread that drained it has ended).
//
// The wake hook runs after each accepted post, under the inbox's lock, so a consumer that clears it (SetWake({}))
// before it closes what the hook touches (a uv_async_t) is never woken through a closed handle.

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <utility>
#include <vector>

namespace hs {

template <typename T>
class Inbox {
public:
	explicit Inbox(size_t capacity) : m_capacity(capacity) {}
	Inbox(const Inbox &)            = delete;
	Inbox &operator=(const Inbox &) = delete;

	// Queues item behind every earlier post. False, and nothing queued, when the inbox is closed, or full and not forced.
	bool Post(T item, bool force = false)
	{
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_closed || (!force && m_items.size() >= m_capacity)) {
				++m_refused;
				return false;
			}
			m_items.push_back(std::move(item));
			++m_posted;
			if (m_wake) {
				m_wake();
			}
		}
		m_ready.notify_one();
		return true;
	}

	// Takes the items queued now (not the ones posted while fn runs: they wait for the next drain) and hands each to
	// fn, oldest first, outside the lock, so fn may post again (to this inbox or another). The number taken.
	size_t Drain(const std::function<void(T &)> &fn)
	{
		std::deque<T> taken;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_items.empty()) {
				return 0;
			}
			taken.swap(m_items);
		}
		for (auto &item : taken) {
			fn(item);
		}
		return taken.size();
	}

	// Waits up to timeout for an item and takes the oldest. False when none came.
	bool WaitPop(T &out, std::chrono::milliseconds timeout)
	{
		std::unique_lock<std::mutex> lock(m_mutex);
		if (!m_ready.wait_for(lock, timeout, [this] { return !m_items.empty(); })) {
			return false;
		}
		out = std::move(m_items.front());
		m_items.pop_front();
		return true;
	}

	// Refuses every later post, and returns what was still queued (for the caller to answer: "not run")
	std::vector<T> Close()
	{
		std::vector<T> left;
		std::lock_guard<std::mutex> lock(m_mutex);
		m_closed = true;
		m_wake   = {};
		for (auto &item : m_items) {
			left.push_back(std::move(item));
		}
		m_items.clear();
		return left;
	}

	// Called after each accepted post, under the lock (keep it short: uv_async_send). Empty: none.
	void SetWake(std::function<void()> wake)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_wake = std::move(wake);
	}

	size_t Capacity() const { return m_capacity; }
	size_t Size() const
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_items.size();
	}
	bool Closed() const
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_closed;
	}
	uint64_t Posted() const
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_posted;
	}
	uint64_t Refused() const
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_refused;
	}

private:
	const size_t            m_capacity;
	mutable std::mutex      m_mutex;
	std::condition_variable m_ready;
	std::deque<T>           m_items;
	std::function<void()>   m_wake;
	bool                    m_closed  = false;
	uint64_t                m_posted  = 0;
	uint64_t                m_refused = 0;
};

} // namespace hs
