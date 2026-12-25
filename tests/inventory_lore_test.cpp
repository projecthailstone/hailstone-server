#include "common/emu_versions.h"
#include "common/inventory_profile.h"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {

void Require(bool condition, const char* message)
{
	if (!condition) throw std::runtime_error(message);
}

EQ::ItemData Record(uint32_t id, const char* name, int32_t lore_group = 0)
{
	EQ::ItemData item{};
	item.ID = id;
	item.ItemClass = EQ::item::ItemClassCommon;
	item.Slots = UINT32_MAX;
	item.LoreGroup = lore_group;
	item.LoreFlag = lore_group != 0;
	std::strncpy(item.Name, name, sizeof(item.Name) - 1);
	return item;
}

EQ::ItemData BagRecord()
{
	auto item = Record(3001, "Lore Test Bag");
	item.ItemClass = EQ::item::ItemClassBag;
	item.BagSlots = EQ::invbag::SLOT_COUNT;
	item.BagSize = 4;
	return item;
}

void Run()
{
	namespace slot = EQ::invslot;
	EQ::InventoryProfile inventory;
	inventory.SetInventoryVersion(EQ::versions::MobVersion::Client);

	const auto standard = Record(1001, "Standard Lore", -1);
	Require(inventory.PutItem(slot::slotHead, EQ::ItemInstance(&standard)) == slot::slotHead,
		"standard lore fixture did not enter the head slot");
	Require(inventory.HasItem(1001, 0, ~invWhereSharedBank, slot::slotHead) == slot::SLOT_INVALID,
		"excluded standard lore root still conflicts with itself");
	Require(inventory.PutItem(slot::BANK_BEGIN, EQ::ItemInstance(&standard)) == slot::BANK_BEGIN,
		"standard lore duplicate did not enter the bank");
	Require(inventory.HasItem(1001, 0, ~invWhereSharedBank, slot::slotHead) == slot::BANK_BEGIN,
		"excluding one standard lore root hid a duplicate in another slot");
	Require(inventory.PutItem(slot::SHARED_BANK_BEGIN, EQ::ItemInstance(&standard)) == slot::SHARED_BANK_BEGIN,
		"standard lore fixture did not enter the shared bank");
	Require(inventory.HasItem(1001, 0, ~invWhereSharedBank, slot::slotHead) == slot::BANK_BEGIN,
		"shared-bank exclusion changed while adding slot exclusion");

	const auto grouped = Record(2001, "Grouped Lore", 77);
	const auto bag = BagRecord();
	Require(inventory.PutItem(slot::GENERAL_BEGIN, EQ::ItemInstance(&bag)) == slot::GENERAL_BEGIN,
		"lore bag did not enter a general slot");
	const auto bag_child = EQ::InventoryProfile::CalcSlotId(slot::GENERAL_BEGIN, 2);
	Require(inventory.PutItem(bag_child, EQ::ItemInstance(&grouped)) == bag_child,
		"grouped lore item did not enter the bag child slot");
	Require(inventory.HasItem(2001) == bag_child, "default item lookup missed a bag child");
	Require(inventory.HasItemByLoreGroup(77, ~invWhereSharedBank, bag_child) == slot::SLOT_INVALID,
		"excluded bag child still conflicts with itself");
	Require(inventory.PutItem(slot::TRADE_BEGIN, EQ::ItemInstance(&grouped)) == slot::TRADE_BEGIN,
		"grouped lore duplicate did not enter the trade slot");
	Require(inventory.HasItemByLoreGroup(77, ~invWhereSharedBank, bag_child) == slot::TRADE_BEGIN,
		"excluding one bag child hid a duplicate elsewhere");

	const auto augment_lore = Record(7001, "Augment Lore", 99);
	const auto neutral_base = Record(8001, "Neutral Base");
	EQ::ItemInstance augmented(&neutral_base);
	augmented.PutAugment(0, EQ::ItemInstance(&augment_lore));
	Require(inventory.PutItem(slot::slotPrimary, augmented) == slot::slotPrimary,
		"augmented item did not enter the primary slot");
	Require(inventory.HasItemByLoreGroup(99, ~invWhereSharedBank, slot::slotHead) != slot::SLOT_INVALID,
		"existing augment conflict was missed after excluding another slot");
	Require(inventory.HasItemByLoreGroup(99, ~invWhereSharedBank, slot::slotPrimary) == slot::SLOT_INVALID,
		"excluded item's own augment still conflicts with itself");

	const auto cursor_lore = Record(4001, "Cursor Lore", -1);
	Require(inventory.PushCursor(EQ::ItemInstance(&cursor_lore)) == slot::slotCursor,
		"cursor lore fixture did not enter the cursor");
	Require(inventory.HasItem(4001, 0, ~invWhereSharedBank) == slot::slotCursor,
		"default lookup missed the visible cursor item");
	Require(inventory.HasItem(4001, 0, ~invWhereSharedBank, slot::slotCursor) == slot::SLOT_INVALID,
		"excluded cursor-front item still conflicts with itself");

	const auto same_group = Record(5001, "Same Lore Group", 77);
	const auto same_standard = Record(1001, "Same Standard Lore ID", -1);
	const auto other_standard = Record(1002, "Other Standard Lore ID", -1);
	Require(EQ::ItemData::CheckLoreConflict(&grouped, &same_group), "same positive lore group was not detected");
	Require(!EQ::ItemData::CheckLoreConflict(&grouped, &standard), "different lore groups conflicted");
	Require(EQ::ItemData::CheckLoreConflict(&standard, &same_standard), "same standard lore ID was not detected");
	Require(!EQ::ItemData::CheckLoreConflict(&standard, &other_standard), "different standard lore IDs conflicted");
}

} // namespace

int main()
{
	try {
		Run();
		std::cout << "PASS inventory lore exclusion and candidate checks\n";
		return 0;
	}
	catch (const std::exception& error) {
		std::cerr << "FAIL inventory lore exclusion: " << error.what() << '\n';
		return 1;
	}
}
