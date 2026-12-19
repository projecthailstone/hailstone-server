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
#include "common/item_refresh.h"

#include "common/emu_constants.h"
#include "common/eq_constants.h"
#include "common/inventory_profile.h"
#include "common/item_data.h"
#include "common/item_instance.h"

#include <algorithm>

namespace hs::content {

namespace {

// The instance alone (not what it holds).
bool RefreshOne(EQ::ItemInstance* inst, const ItemChange& change, const ItemLookup& fresh)
{
	if (!inst) {
		return false;
	}
	const auto* own = inst->GetUnscaledItem();
	if (!own || !change.Names(own->ID)) {
		return false;
	}
	const auto* now = fresh ? fresh(own->ID) : nullptr;
	return now && inst->RefreshItemData(*now);
}

bool InTrade(int16 slot)
{
	return slot >= EQ::invslot::TRADE_BEGIN && slot <= EQ::invslot::TRADE_END;
}

} // namespace

size_t RefreshTree(EQ::ItemInstance* inst, const ItemChange& change, const ItemLookup& fresh)
{
	if (!inst) {
		return 0;
	}
	size_t n = RefreshOne(inst, change, fresh) ? 1 : 0;
	auto*  contents = inst->GetContents();
	for (auto& [index, child] : *contents) {
		n += RefreshTree(child, change, fresh);
	}
	return n;
}

InventoryRefresh RefreshInventory(EQ::InventoryProfile& inv, const ItemChange& change, const ItemLookup& fresh)
{
	InventoryRefresh           out;
	std::unordered_set<int16>  queued;
	const auto push = [&](int16 slot) {
		if (queued.insert(slot).second) {
			out.slots.push_back(slot);
		}
	};
	if (change.Empty()) {
		return out;
	}

	inv.ForEachTopLevel([&](int16 slot, EQ::ItemInstance* inst) {
		if (slot == INVALID_INDEX) { // queued behind the cursor's front: refreshed, never sent
			const size_t n = RefreshTree(inst, change, fresh);
			out.refreshed += n;
			out.cursor_queued += n;
			return;
		}
		if (InTrade(slot)) { // the zone cancels the trade, which gives these back with their packets
			const size_t n = RefreshTree(inst, change, fresh);
			out.refreshed += n;
			out.trade = out.trade || n > 0;
			return;
		}
		if (slot == EQ::invslot::slotCursor || !inst->IsClassBag()) {
			// the item and its augments (a cursor bag with its contents) go in one packet at the slot
			const size_t n = RefreshTree(inst, change, fresh);
			out.refreshed += n;
			if (n > 0) {
				push(slot);
			}
			return;
		}
		// a bag: sent whole when it changed itself, else each changed content at its own bag slot
		const bool self = RefreshOne(inst, change, fresh);
		out.refreshed += self ? 1 : 0;
		std::vector<int16> inside;
		for (auto& [index, child] : *inst->GetContents()) {
			const size_t n = RefreshTree(child, change, fresh);
			if (n == 0) {
				continue;
			}
			out.refreshed += n;
			const int16 sub = EQ::InventoryProfile::CalcSlotId(slot, index);
			inside.push_back(sub == INVALID_INDEX ? slot : sub);
		}
		if (self) {
			push(slot);
			return;
		}
		for (const auto s : inside) {
			push(s);
		}
	});
	return out;
}

void ClientContentQueue::Add(Kind kind, int32 id)
{
	if (m_waiting.insert(Key(kind, id)).second) {
		m_entries.push_back({kind, id});
	}
}

void ClientContentQueue::AddSlots(const std::vector<int16>& slots)
{
	for (const auto s : slots) {
		Add(Kind::ItemSlot, s);
	}
}

void ClientContentQueue::AddAbilities(const std::vector<uint32>& abilities)
{
	if (abilities.empty()) {
		return;
	}
	if (m_waiting.erase(Key(Kind::AaPoints, 0))) {
		m_entries.erase(
			std::remove_if(
				m_entries.begin(), m_entries.end(), [](const Entry& e) { return e.kind == Kind::AaPoints; }
			),
			m_entries.end()
		);
	}
	for (const auto id : abilities) {
		Add(Kind::AaAbility, static_cast<int32>(id));
	}
	Add(Kind::AaPoints, 0);
}

void ClientContentQueue::AddTableReset(const std::vector<uint32>& abilities)
{
	const auto is_aa = [](const Entry& e) {
		return e.kind == Kind::AaAbility || e.kind == Kind::AaPoints || e.kind == Kind::AaReset;
	};
	for (const auto& e : m_entries) {
		if (is_aa(e)) {
			m_waiting.erase(Key(e.kind, e.id));
		}
	}
	m_entries.erase(std::remove_if(m_entries.begin(), m_entries.end(), is_aa), m_entries.end());
	Add(Kind::AaReset, 0);
	for (const auto id : abilities) {
		Add(Kind::AaAbility, static_cast<int32>(id));
	}
	Add(Kind::AaPoints, 0);
}

std::vector<ClientContentQueue::Entry> ClientContentQueue::Take(size_t budget)
{
	const size_t             n = std::min(std::max<size_t>(budget, 1), m_entries.size());
	std::vector<Entry>       out(m_entries.begin(), m_entries.begin() + static_cast<std::ptrdiff_t>(n));
	for (const auto& e : out) {
		m_waiting.erase(Key(e.kind, e.id));
	}
	m_entries.erase(m_entries.begin(), m_entries.begin() + static_cast<std::ptrdiff_t>(n));
	return out;
}

void ClientContentQueue::Clear()
{
	m_entries.clear();
	m_waiting.clear();
}

} // namespace hs::content
