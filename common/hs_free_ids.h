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

// The entity ids a zone frees and the cooldown a load gives the ones freed moments before its snapshot
// (docs/server/zone-state.md 12; slices S5-2 and S5-17). No zone code: tests/zone_move_test.h.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <queue>
#include <utility>
#include <vector>

namespace hs::zone_move {

// ---------------------------------------------------------------------------------------------------------------------
// zone-state.md 12: the recently freed entity ids and their age, and the cooldown a load gives them.

// The ids to keep from new entities after a load: those freed less than cooldown_ms before the snapshot, each with the
// milliseconds still to wait (cooldown - age). Ids freed earlier are free at once.
std::map<uint16_t, uint32_t> CooldownAfterLoad(const std::vector<std::pair<uint16_t, uint32_t>> &recent,
                                               uint32_t cooldown_ms);
// The next id from the free queue skipping ids still cooling (`until`: id -> the time it may be handed out, on the
// caller's clock; ids past it are erased from `until`). A cooling id goes to the back of the queue. When every id in
// the queue is cooling, the front one is handed out anyway (0 never: an empty queue gives 0).
template <typename Queue>
uint16_t PickFreeId(Queue &queue, std::map<uint16_t, uint64_t> &until, uint64_t now_ms)
{
	if (queue.empty()) {
		return 0;
	}
	const size_t n = queue.size();
	for (size_t i = 0; i < n; ++i) {
		const uint16_t id = queue.front();
		queue.pop();
		auto it = until.find(id);
		if (it == until.end()) {
			return id;
		}
		if (it->second <= now_ms) {
			until.erase(it);
			return id;
		}
		queue.push(id); // still cooling: behind the others
	}
	const uint16_t id = queue.front(); // every id cools: the oldest one anyway
	queue.pop();
	until.erase(id);
	return id;
}

// The entity list's free-id queue (zone/entity.h EntityList::free_ids) with the time each id was freed (S5-17): the
// ids freed within the last minute are kept with that time (at most kRecentMax), so a state can carry them with their
// age (section 3 ids.recent_freed), and a load can keep them from new entities for the rest of their cooldown.
// The queue's own calls are those of the std::queue it replaced.
class FreeIdQueue {
public:
	static constexpr size_t   kRecentMax    = 4096;
	static constexpr uint64_t kRecentKeepMs = 60000;
	using Clock = uint64_t (*)();

	bool     empty() const { return m_queue.empty(); }
	size_t   size() const { return m_queue.size(); }
	uint16_t front() const { return m_queue.front(); }
	void     pop() { m_queue.pop(); }
	// An id freed now (an entity went): at the back, and remembered with the time
	void push(uint16_t id);
	// An id put in the queue that nobody held (the list's first fill): not a freed id
	void PushFresh(uint16_t id) { m_queue.push(id); }
	// The ids in queue order (a snapshot)
	std::vector<uint16_t> Ids() const;
	// A load's queue (zone_state.cpp): the remembered freed ids stay
	void Replace(const std::vector<uint16_t> &ids);
	// The ids freed at or after `since` (a load's own: entities it removed and made again) are no frees of the game:
	// forgotten from the remembered list (they stay in the queue)
	void ForgetSince(uint64_t since);
	// The next id for a new entity: one not cooling (PickFreeId), 0 when the queue is empty
	uint16_t Take();
	// This id for a new entity, cooling or not (C5-5: a seamless move's placeholder keeps the player's old id, which the
	// move's state cools on the target exactly so nobody else takes it): out of the queue and off the cooling list.
	// False when the id is not in the queue (held by another entity, or never freed here).
	bool Claim(uint16_t id);
	// The ids freed within max_age_ms, with their age (ms), oldest first
	std::vector<std::pair<uint16_t, uint32_t>> Recent(uint32_t max_age_ms) const;
	// A load: these ids (id -> ms left) are not handed out before their time
	void Cool(const std::map<uint16_t, uint32_t> &left);
	size_t Cooling() const;
	void   SetClock(Clock clock) { m_clock = clock; }
	uint64_t Now() const;

private:
	std::queue<uint16_t>                       m_queue;
	std::deque<std::pair<uint16_t, uint64_t>>  m_recent; // (id, freed at), oldest first
	std::map<uint16_t, uint64_t>               m_until;  // cooling ids: the time each may be handed out
	Clock                                      m_clock = nullptr;
};

} // namespace hs::zone_move
