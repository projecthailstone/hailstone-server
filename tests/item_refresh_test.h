#pragma once

// Slice R4 of the content registry (docs/server/content-registry.md 9.1): items in play follow a live change.
// ItemInstance::RefreshItemData writes the new record over the instance's own copy (same address), rescales a scaled
// item and says whether anything changed; RefreshInventory walks every slot, bag and augment, reports the slots the
// client must hear (the cursor's front only) and whether a trade holds a changed item; ClientContentQueue spreads the
// packets over ticks.

#include "common/emu_constants.h"
#include "common/eq_constants.h"
#include "common/inventory_profile.h"
#include "common/item_data.h"
#include "common/item_instance.h"
#include "common/item_refresh.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>

class ItemRefreshTest : public Test::Suite {
public:
	ItemRefreshTest()
	{
		TEST_ADD(ItemRefreshTest::RefreshItemDataTest);
		TEST_ADD(ItemRefreshTest::CursorRefreshTest);
		TEST_ADD(ItemRefreshTest::InventoryWalkTest);
		TEST_ADD(ItemRefreshTest::AllTest);
		TEST_ADD(ItemRefreshTest::QueueTest);
	}

private:
	using ItemData = EQ::ItemData;

	static ItemData Record(uint32 id, const char* name, int32 hp = 0, uint8 item_class = EQ::item::ItemClassCommon)
	{
		ItemData d{};
		d.ID        = id;
		d.ItemClass = item_class;
		d.HP        = hp;
		d.Slots     = 0xffffffff;
		std::strncpy(d.Name, name, sizeof(d.Name) - 1);
		if (item_class == EQ::item::ItemClassBag) {
			d.BagSlots = 10;
			d.BagSize  = 4;
		}
		return d;
	}

	// The registry's records after a change, by id.
	struct Served {
		std::map<uint32, ItemData> items;

		hs::content::ItemLookup Lookup() const
		{
			return [this](uint32 id) -> const ItemData* {
				const auto it = items.find(id);
				return it == items.end() ? nullptr : &it->second;
			};
		}
	};

	static void Setup(EQ::InventoryProfile& inv)
	{
		inv.SetInventoryVersion(EQ::versions::MobVersion::Client); // as a zone's client (zone/client_packet.cpp)
	}

	void RefreshItemDataTest()
	{
		const auto      cap = Record(1001, "Cloth Cap", 10);
		EQ::ItemInstance inst(&cap);
		const ItemData* own = inst.GetUnscaledItem();
		TEST_ASSERT(own != nullptr && own != &cap); // the instance holds its own copy

		// equal bytes: nothing changes
		TEST_ASSERT(!inst.RefreshItemData(cap));

		// a new name and hp: written over the same allocation
		auto fresh = Record(1001, "Registry Test Cap", 60);
		TEST_ASSERT(inst.RefreshItemData(fresh));
		TEST_ASSERT(inst.GetUnscaledItem() == own);
		TEST_ASSERT_EQUALS(std::string(inst.GetItem()->Name), std::string("Registry Test Cap"));
		TEST_ASSERT_EQUALS(inst.GetItem()->HP, 60);
		TEST_ASSERT(!inst.RefreshItemData(fresh)); // a second refresh with the same data changes nothing

		// a scaled item (a charm: CharmFileID set, scaling on as Initialize sets it) is scaled again from the new data
		auto charm        = Record(1002, "Scaling Charm", 100);
		charm.CharmFileID = 7;
		EQ::ItemInstance scaled(&charm);
		scaled.SetExp(5000); // half
		scaled.SetScaling(true);
		scaled.ScaleItem();
		TEST_ASSERT_EQUALS(scaled.GetItem()->HP, 50);
		const ItemData* scaled_own  = scaled.GetUnscaledItem();
		const ItemData* scaled_view = scaled.GetItem();
		auto charm300 = Record(1002, "Scaling Charm", 300);
		charm300.CharmFileID = 7;
		TEST_ASSERT(scaled.RefreshItemData(charm300));
		TEST_ASSERT(scaled.GetUnscaledItem() == scaled_own);
		TEST_ASSERT(scaled.GetItem() == scaled_view); // the scaled copy is reused, not reallocated
		TEST_ASSERT_EQUALS(scaled.GetUnscaledItem()->HP, 300);
		TEST_ASSERT_EQUALS(scaled.GetItem()->HP, 150);

		// the charm loses its CharmFileID: scaling goes off, GetItem serves the full record (same address)
		TEST_ASSERT(scaled.RefreshItemData(Record(1002, "Scaling Charm", 300)));
		TEST_ASSERT(!scaled.IsScaling());
		TEST_ASSERT(scaled.GetItem() == scaled_view);
		TEST_ASSERT_EQUALS(scaled.GetItem()->HP, 300);
		// and a later edit is not scaled either
		TEST_ASSERT(scaled.RefreshItemData(Record(1002, "Scaling Charm", 400)));
		TEST_ASSERT_EQUALS(scaled.GetItem()->HP, 400);

		// an item that gains a CharmFileID starts scaling, by its exp
		const auto      plain = Record(1003, "Plain Charm", 100);
		EQ::ItemInstance gains(&plain);
		gains.SetExp(2500); // a quarter
		TEST_ASSERT(!gains.IsScaling());
		TEST_ASSERT_EQUALS(gains.GetItem()->HP, 100);
		auto now_charm        = Record(1003, "Plain Charm", 100);
		now_charm.CharmFileID = 7;
		TEST_ASSERT(gains.RefreshItemData(now_charm));
		TEST_ASSERT(gains.IsScaling());
		TEST_ASSERT_EQUALS(gains.GetUnscaledItem()->HP, 100);
		TEST_ASSERT_EQUALS(gains.GetItem()->HP, 25);

		// an empty instance refreshes nothing
		EQ::ItemInstance empty;
		TEST_ASSERT(!empty.RefreshItemData(fresh));
	}

	// Two caps on the cursor (one in front, one queued): both refreshed, one packet, for the front.
	void CursorRefreshTest()
	{
		EQ::InventoryProfile inv;
		Setup(inv);
		const auto       cap = Record(1001, "Cloth Cap", 10);
		EQ::ItemInstance inst(&cap);
		inv.PushCursor(inst);
		inv.PushCursor(inst);
		TEST_ASSERT_EQUALS(inv.CursorSize(), 2);

		Served served;
		served.items[1001] = Record(1001, "Registry Test Cap", 60);
		const std::unordered_set<uint32> changed{1001};
		const auto r = hs::content::RefreshInventory(inv, {&changed, false}, served.Lookup());

		TEST_ASSERT_EQUALS(r.refreshed, static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(r.cursor_queued, static_cast<size_t>(1));
		TEST_ASSERT((r.slots == std::vector<int16>{EQ::invslot::slotCursor}));
		TEST_ASSERT(!r.trade);
		for (auto it = inv.cursor_cbegin(); it != inv.cursor_cend(); ++it) {
			TEST_ASSERT_EQUALS(std::string((*it)->GetItem()->Name), std::string("Registry Test Cap"));
		}

		// only the queued one changed (the front was refreshed already): it is refreshed, no packet at all
		auto* queued = *std::next(inv.cursor_cbegin());
		queued->RefreshItemData(cap);
		const auto again = hs::content::RefreshInventory(inv, {&changed, false}, served.Lookup());
		TEST_ASSERT_EQUALS(again.refreshed, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(again.cursor_queued, static_cast<size_t>(1));
		TEST_ASSERT(again.slots.empty());
	}

	// Worn, general, bag contents, augments, bank and trade.
	void InventoryWalkTest()
	{
		namespace slot = EQ::invslot;
		EQ::InventoryProfile inv;
		Setup(inv);

		const auto cap   = Record(1001, "Cloth Cap", 10);
		const auto sword = Record(2001, "Sword");
		const auto aug   = Record(3001, "Augment");
		const auto bag   = Record(4001, "Bag", 0, EQ::item::ItemClassBag);
		const auto other = Record(5001, "Other");

		inv.PutItem(slot::slotHead, EQ::ItemInstance(&cap));          // changed itself
		EQ::ItemInstance augmented(&sword);
		augmented.PutAugment(0, EQ::ItemInstance(&aug));
		inv.PutItem(slot::slotPrimary, augmented);                     // its augment changes
		inv.PutItem(slot::GENERAL_BEGIN, EQ::ItemInstance(&bag));      // a bag that did not change
		const int16 in_bag = EQ::InventoryProfile::CalcSlotId(slot::GENERAL_BEGIN, 2);
		inv.PutItem(in_bag, EQ::ItemInstance(&cap));                   // a cap inside it
		inv.PutItem(EQ::InventoryProfile::CalcSlotId(slot::GENERAL_BEGIN, 3), EQ::ItemInstance(&other));
		inv.PutItem(slot::GENERAL_BEGIN + 1, EQ::ItemInstance(&other)); // not changed
		inv.PutItem(slot::BANK_BEGIN, EQ::ItemInstance(&cap));         // in the bank
		inv.PutItem(slot::TRADE_BEGIN, EQ::ItemInstance(&cap));        // in an open trade

		Served served;
		served.items[1001] = Record(1001, "Registry Test Cap", 60);
		served.items[3001] = Record(3001, "Better Augment", 5);
		served.items[5001] = other; // unchanged id: never compared without "all"
		const std::unordered_set<uint32> changed{1001, 3001};
		const auto r = hs::content::RefreshInventory(inv, {&changed, false}, served.Lookup());

		TEST_ASSERT_EQUALS(r.refreshed, static_cast<size_t>(5)); // head, augment, cap in bag, bank, trade
		TEST_ASSERT(r.trade);
		const std::vector<int16> want{slot::slotPrimary, slot::slotHead, in_bag, slot::BANK_BEGIN};
		std::vector<int16>       got = r.slots;
		std::sort(got.begin(), got.end());
		auto sorted = want;
		std::sort(sorted.begin(), sorted.end());
		TEST_ASSERT((got == sorted)); // the trade slot is not sent (the trade is cancelled)
		TEST_ASSERT_EQUALS(std::string(inv.GetItem(in_bag)->GetItem()->Name), std::string("Registry Test Cap"));
		TEST_ASSERT_EQUALS(inv.GetItem(slot::slotPrimary)->GetAugment(0)->GetItem()->HP, 5);

		// the bag itself changes: it is sent whole, not each content
		served.items[4001] = Record(4001, "Bigger Bag", 0, EQ::item::ItemClassBag);
		served.items[1001] = Record(1001, "Registry Test Cap", 70);
		const std::unordered_set<uint32> bag_too{1001, 4001};
		const auto b = hs::content::RefreshInventory(inv, {&bag_too, false}, served.Lookup());
		TEST_ASSERT(std::find(b.slots.begin(), b.slots.end(), slot::GENERAL_BEGIN) != b.slots.end());
		TEST_ASSERT(std::find(b.slots.begin(), b.slots.end(), in_bag) == b.slots.end());

		// a retired or unknown id: the registry still serves the last record (equal bytes) or none: nothing changes
		const std::unordered_set<uint32> gone{9999};
		TEST_ASSERT_EQUALS(hs::content::RefreshInventory(inv, {&gone, false}, served.Lookup()).refreshed, static_cast<size_t>(0));
		// an empty change walks nothing
		TEST_ASSERT(hs::content::RefreshInventory(inv, {}, served.Lookup()).slots.empty());
	}

	// "all" (a new base): every instance is compared and only the ones that differ are refreshed and sent.
	void AllTest()
	{
		namespace slot = EQ::invslot;
		EQ::InventoryProfile inv;
		Setup(inv);
		const auto cap   = Record(1001, "Cloth Cap", 10);
		const auto other = Record(5001, "Other");
		inv.PutItem(slot::slotHead, EQ::ItemInstance(&cap));
		inv.PutItem(slot::GENERAL_BEGIN, EQ::ItemInstance(&other));

		Served served;
		served.items[1001] = Record(1001, "Cloth Cap", 20);
		served.items[5001] = other;
		const auto r = hs::content::RefreshInventory(inv, {nullptr, true}, served.Lookup());
		TEST_ASSERT_EQUALS(r.refreshed, static_cast<size_t>(1));
		TEST_ASSERT((r.slots == std::vector<int16>{slot::slotHead}));
	}

	void QueueTest()
	{
		using Q = hs::content::ClientContentQueue;
		Q q;
		q.AddSlots({2, 13, 2, 30}); // 2 twice: queued once
		TEST_ASSERT_EQUALS(q.Size(), static_cast<size_t>(3));
		auto first = q.Take(2);
		TEST_ASSERT_EQUALS(first.size(), static_cast<size_t>(2));
		TEST_ASSERT(first[0].kind == Q::Kind::ItemSlot && first[0].id == 2 && first[1].id == 13);
		q.Add(Q::Kind::ItemSlot, 2); // sent already: may be queued again
		auto rest = q.Take(0);       // a budget of 0 still moves one
		TEST_ASSERT_EQUALS(rest.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(rest[0].id, 30);
		TEST_ASSERT_EQUALS(q.Take(50).size(), static_cast<size_t>(1));
		TEST_ASSERT(q.Empty());
		q.AddSlots({1, 2});
		q.Clear();
		TEST_ASSERT(q.Empty() && q.Take(5).empty());
	}
};
