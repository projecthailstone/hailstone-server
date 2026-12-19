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

// Running buffs keep the spell data they were cast with (docs/server/content-registry.md 9.2, slice R7; the
// owner's option A). A zone counts its registry swaps in generations (1 at boot, +1 at every swap that took a
// registry version). A buff carries the generation it was pinned at (Buffs_Struct::spell_version, zone/common.h):
// 0 for a buff that landed since the last swap (it reads the current record), and at each swap every buff still at
// 0 is pinned to the generation being left. When a swap changes a spell some pinned buff still reads, the outgoing
// record is copied here (a private copy, so the old segment can go) with the generations it was current in
// [since, stopped). BuffSpell (zone/common.h) reads a buff's record through Find: the retired record that was current
// at the buff's generation, else the current one. A sweep drops records no buff reads any more.
//
// Zone-local generations, not registry version numbers: versions restart at 1 with a new set and need not be
// consecutive, a generation is just "which swap", so the ranges stay ordered whatever world sends.

#include "common/spdat.h"
#include "common/types.h"

#include <functional>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace hs::content {

class RetiredSpells {
public:
	// One buff as the swap and the sweep see it: its spell id and its spell_version (the swap may pin it).
	using BuffVisitor = std::function<void(int32 spell_id, uint32& spell_version)>;
	// Calls the visitor for every running buff the zone holds (every mob's buff slots).
	using EachBuff = std::function<void(const BuffVisitor&)>;
	// The outgoing version's record for a spell id.
	using Outgoing = std::function<const SPDat_Spell_Struct&(int32 spell_id)>;

	struct Record {
		int32                               spell_id = 0;
		uint32                              since    = 0; // first generation it was current in
		uint32                              stopped  = 0; // the generation that replaced it
		std::unique_ptr<SPDat_Spell_Struct> rec;          // own allocation: its address outlives vector growth
	};

	// The generation the zone plays in now (1 before the first swap).
	uint32 Generation() const { return m_generation; }

	// The record a buff pinned at `spell_version` reads for spell_id, or null when that is the current record
	// (spell_version 0, or no change since it was pinned that a record was kept for).
	const SPDat_Spell_Struct* Find(int32 spell_id, uint32 spell_version) const;

	// A registry swap changed `changed` (or every spell, `all`). Pins every buff at 0 to the generation being left,
	// keeps the outgoing record of each changed spell some buff still reads at its current record, then moves to the
	// next generation. Returns the number of records kept.
	size_t Swap(const std::unordered_set<uint32>& changed, bool all, const Outgoing& outgoing, const EachBuff& each_buff);

	// Drops the records no buff reads. Returns the number dropped.
	size_t Sweep(const EachBuff& each_buff);

	// A record a saved zone state carried for a running buff (zone-state.md 3.2, slice S5-4): the spell_version a loaded
	// buff takes so that it reads exactly `rec`. A kept record of this spell with the same bytes is reused (a load of
	// this zone's own state); otherwise `rec` is kept under a generation of its own, the next one, and the zone moves
	// past it, so no buff the zone already holds (pinned at an earlier generation, or at 0) reads it. Never 0.
	uint32 Adopt(int32 spell_id, const SPDat_Spell_Struct& rec);

	size_t Count() const;
	void   Clear(); // tests

	// The zone's table: one per zone thread (thread_local), so each zone of a host keeps its own.
	static RetiredSpells& Zone();

private:
	// The first generation the current record of spell_id was current in.
	uint32 CurrentSince(int32 spell_id) const;

	uint32                                           m_generation = 1;
	uint32                                           m_all_since  = 0; // the last swap that changed every spell
	std::unordered_map<int32, uint32>                m_changed_at;     // spell id -> the last swap that changed it
	std::unordered_map<int32, std::vector<Record>>   m_records;
};

} // namespace hs::content
