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

// Outside input held while a zone is frozen (docs/server/zone-hosts.md 4.3, zone-state.md 7.3; slice H5-4b).
//
// World messages run on arrival today (WorldServer::HandleMessage). While the zone is paused or held, the entry point
// asks ShouldHold first and, when it says so, keeps the message here instead. After a resume the zone loop's phase 5
// hands them back to the handler, oldest first (Replay). Once anything is held, later arrivals are held behind it even
// if the zone already runs again, so the order of arrival is the order of handling. A held zone never replays: a move
// takes them with Take (S5-17 forwards them to the new owner) or the zone ends and they go with it.
//
// The queue is bounded (a freeze may last: a hold until its Stop or Abort, a pause whose owner cannot be read): beyond
// max_items or max_bytes an input is refused (Push false, counted in Dropped) and the caller logs it.
//
// One thread only (the zone thread: the entry points and the loop are both on its event loop).

#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>

namespace hs::zone_thread {

// the world messages a frozen zone keeps (WorldServer)
inline constexpr size_t kMaxPausedWorldMessages = 8192;
inline constexpr size_t kMaxPausedWorldBytes    = 32u * 1024u * 1024u;

template <typename T>
class PausedQueue {
public:
	explicit PausedQueue(size_t max_items = SIZE_MAX, size_t max_bytes = SIZE_MAX)
		: m_max_items(max_items), m_max_bytes(max_bytes) {}

	// true: keep the input (Push) instead of handling it now
	bool ShouldHold(bool frozen) const { return !m_replaying && (frozen || !m_items.empty()); }

	// false: the queue is full (by count or bytes) and the input is dropped
	bool Push(T item, size_t bytes = 0)
	{
		if (m_items.size() >= m_max_items || bytes > m_max_bytes - m_bytes) {
			++m_dropped;
			return false;
		}
		m_items.push_back(std::move(item));
		m_sizes.push_back(bytes);
		m_bytes += bytes;
		return true;
	}

	// Hands every held input to fn, oldest first, while the zone is not frozen (frozen() is asked before each: an input
	// that pauses the zone again stops the replay, and the rest wait for the next resume). The number handed back.
	template <typename Fn, typename FrozenFn>
	size_t Replay(Fn &&fn, FrozenFn &&frozen)
	{
		size_t n = 0;
		m_replaying = true;
		while (!m_items.empty() && !frozen()) {
			T item = std::move(m_items.front());
			m_items.pop_front();
			m_bytes -= m_sizes.front();
			m_sizes.pop_front();
			fn(item);
			++n;
		}
		m_replaying = false;
		m_replayed += n;
		return n;
	}

	// everything held, in order, taken away (a move forwards it; the queue is empty after)
	std::deque<T> Take()
	{
		std::deque<T> out;
		out.swap(m_items);
		m_sizes.clear();
		m_bytes = 0;
		return out;
	}

	size_t Size() const { return m_items.size(); }
	size_t Bytes() const { return m_bytes; }
	bool   Empty() const { return m_items.empty(); }
	size_t Replayed() const { return m_replayed; }
	size_t Dropped() const { return m_dropped; }

private:
	std::deque<T>      m_items;
	std::deque<size_t> m_sizes;
	size_t             m_max_items;
	size_t             m_max_bytes;
	size_t             m_bytes     = 0;
	bool               m_replaying = false;
	size_t             m_replayed  = 0;
	size_t             m_dropped   = 0;
};

} // namespace hs::zone_thread
