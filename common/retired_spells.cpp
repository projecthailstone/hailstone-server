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
#include "common/retired_spells.h"

#include <cstring>

#include <algorithm>
#include <set>
#include <utility>

namespace hs::content {

RetiredSpells& RetiredSpells::Zone()
{
	// one per zone thread: a zone host's zones swap their registries on their own threads (H5-5b's TSan run)
	thread_local RetiredSpells table;
	return table;
}

uint32 RetiredSpells::CurrentSince(int32 spell_id) const
{
	uint32     since = m_all_since;
	const auto it    = m_changed_at.find(spell_id);
	if (it != m_changed_at.end()) {
		since = std::max(since, it->second);
	}
	return since;
}

const SPDat_Spell_Struct* RetiredSpells::Find(int32 spell_id, uint32 spell_version) const
{
	if (spell_version == 0 || m_records.empty()) {
		return nullptr;
	}
	const auto it = m_records.find(spell_id);
	if (it == m_records.end()) {
		return nullptr;
	}
	for (const auto& r : it->second) {
		if (r.since <= spell_version && spell_version < r.stopped) {
			return r.rec.get();
		}
	}
	return nullptr;
}

size_t RetiredSpells::Swap(
	const std::unordered_set<uint32>& changed, bool all, const Outgoing& outgoing, const EachBuff& each_buff)
{
	const uint32 leaving = m_generation;
	const uint32 next    = m_generation + 1;

	std::unordered_set<int32> keep;
	each_buff([&](int32 spell_id, uint32& spell_version) {
		if (spell_id <= 0) {
			return;
		}
		if (spell_version == 0) {
			spell_version = leaving;
		}
		if (!all && !changed.count(static_cast<uint32>(spell_id))) {
			return;
		}
		// reading the current record now (no kept record covers it), and it was current when the buff was pinned
		if (!Find(spell_id, spell_version) && spell_version >= CurrentSince(spell_id)) {
			keep.insert(spell_id);
		}
	});

	for (const int32 id : keep) {
		Record r;
		r.spell_id = id;
		r.since    = CurrentSince(id);
		r.stopped  = next;
		r.rec      = std::make_unique<SPDat_Spell_Struct>(outgoing(id));
		m_records[id].push_back(std::move(r));
	}

	if (all) {
		m_all_since = next;
		m_changed_at.clear();
	}
	else {
		for (const uint32 id : changed) {
			m_changed_at[static_cast<int32>(id)] = next;
		}
	}
	m_generation = next;
	return keep.size();
}

size_t RetiredSpells::Sweep(const EachBuff& each_buff)
{
	if (m_records.empty()) {
		return 0;
	}
	std::set<std::pair<int32, uint32>> used; // (spell id, stopped)
	each_buff([&](int32 spell_id, uint32& spell_version) {
		const auto it = m_records.find(spell_id);
		if (spell_version == 0 || it == m_records.end()) {
			return;
		}
		for (const auto& r : it->second) {
			if (r.since <= spell_version && spell_version < r.stopped) {
				used.emplace(spell_id, r.stopped);
				break;
			}
		}
	});

	size_t dropped = 0;
	for (auto it = m_records.begin(); it != m_records.end();) {
		auto& v = it->second;
		const auto end = std::remove_if(v.begin(), v.end(), [&](const Record& r) {
			return !used.count({r.spell_id, r.stopped});
		});
		dropped += static_cast<size_t>(std::distance(end, v.end()));
		v.erase(end, v.end());
		it = v.empty() ? m_records.erase(it) : std::next(it);
	}
	return dropped;
}

uint32 RetiredSpells::Adopt(int32 spell_id, const SPDat_Spell_Struct& rec)
{
	auto& v = m_records[spell_id];
	for (const auto& r : v) {
		if (r.since < r.stopped && std::memcmp(r.rec.get(), &rec, sizeof(SPDat_Spell_Struct)) == 0) {
			return r.since;
		}
	}
	// A generation no buff holds: pins happen only to a generation being left by a swap, and this one is left here,
	// with nothing pinned to it but the buffs the caller loads. The current record's start is not moved (CurrentSince).
	Record r;
	r.spell_id = spell_id;
	r.since    = m_generation;
	r.stopped  = m_generation + 1;
	r.rec      = std::make_unique<SPDat_Spell_Struct>();
	std::memcpy(r.rec.get(), &rec, sizeof(SPDat_Spell_Struct));
	v.push_back(std::move(r));
	++m_generation;
	return v.back().since;
}

size_t RetiredSpells::Count() const
{
	size_t n = 0;
	for (const auto& [id, v] : m_records) {
		n += v.size();
	}
	return n;
}

void RetiredSpells::Clear()
{
	m_generation = 1;
	m_all_since  = 0;
	m_changed_at.clear();
	m_records.clear();
}

} // namespace hs::content
