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

// Items in play follow a live content change (docs/server/content-registry.md 9.1, slice R4), without the zone
// around it, so the unit tests drive it with their own inventories. zone/zone_content_registry.cpp walks every
// client, bot and ground object at the registry swap, cancels trades, recalculates bonuses and drains the queues.
//
// Every instance whose id the change names is refreshed in place (ItemInstance::RefreshItemData) from the record the
// registry now serves; with "all" (a new base, another set or build) every instance is compared and the ones that
// differ are refreshed. What the client must hear is a list of slots: a changed top-level item or bag content is sent
// at its own slot, a changed augment by the item holding it. The cursor queue is refreshed throughout, but only its
// front (slot cursor) is sent: the client takes a cursor packet as replacing what its cursor holds, so a packet for a
// queued item would put the wrong item there; the queued ones reach it with their new data when they are promoted.
// Trade slots are refreshed and reported, not sent: the zone cancels the trade, which gives them back with packets.

#include "common/types.h"

#include <cstddef>
#include <deque>
#include <functional>
#include <unordered_set>
#include <vector>

namespace EQ {
struct ItemData;
class ItemInstance;
class InventoryProfile;
} // namespace EQ

namespace hs::content {

// The record the registry serves for an id now (nullptr: none).
using ItemLookup = std::function<const EQ::ItemData*(uint32 id)>;

struct ItemChange {
	const std::unordered_set<uint32>* ids = nullptr; // the changed ids
	bool                              all = false;   // every id (compare bytes)

	bool Names(uint32 id) const { return id != 0 && (all || (ids && ids->count(id) != 0)); }
	bool Empty() const { return !all && (!ids || ids->empty()); }
};

// Refreshes inst and everything inside it (bag contents, augments, recursively) that the change names. Returns the
// number of instances whose data changed.
size_t RefreshTree(EQ::ItemInstance* inst, const ItemChange& change, const ItemLookup& fresh);

struct InventoryRefresh {
	std::vector<int16> slots;              // the slots to send, in walk order, each once
	size_t             refreshed     = 0;  // instances whose data changed (cursor queue and trade included)
	size_t             cursor_queued = 0;  // of those, behind the cursor's front (no packet)
	bool               trade         = false; // a trade slot holds a changed item
};

InventoryRefresh RefreshInventory(EQ::InventoryProfile& inv, const ItemChange& change, const ItemLookup& fresh);

// One client's queue of packets owed after a change (Content:ItemRefreshPerTick a tick). Items queue their slots;
// AAs (slice R5, content-registry.md 9.3) queue the changed abilities, then one AaPoints entry (the points and the
// exp bar, OP_RespondAA and OP_AAExpUpdate) that always stays after every ability queued. An entry already waiting is
// not queued twice.
class ClientContentQueue {
public:
	enum class Kind : uint8 { ItemSlot = 1, AaAbility = 2, AaPoints = 3, AaReset = 4 };

	struct Entry {
		Kind  kind = Kind::ItemSlot;
		int32 id   = 0;
	};

	void   Add(Kind kind, int32 id);
	void   AddSlots(const std::vector<int16>& slots);
	// The abilities, then the points once, after them (a points entry still waiting moves to the end).
	void   AddAbilities(const std::vector<uint32>& abilities);
	// The AA table cleared and sent again in full (slice R5b): the AA entries still waiting are dropped (they would go
	// before the reset and be cleared by it), then the reset, every ability given, and the points once. Item slots
	// keep their places.
	void   AddTableReset(const std::vector<uint32>& abilities);
	// Up to budget entries, oldest first (budget 0 counts as 1, so a queue always moves).
	std::vector<Entry> Take(size_t budget);
	bool   Empty() const { return m_entries.empty(); }
	size_t Size() const { return m_entries.size(); }
	void   Clear();

private:
	static uint64 Key(Kind kind, int32 id) { return (static_cast<uint64>(kind) << 32) | static_cast<uint32>(id); }

	std::deque<Entry>          m_entries;
	std::unordered_set<uint64> m_waiting;
};

} // namespace hs::content
