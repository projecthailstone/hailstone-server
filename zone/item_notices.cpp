/*
	Per-instance item notices for RoF2 clients (Hailstone parity, group find-misc):

	  0x4c89 ItemPower        (Z->C, 12 bytes): an item instance's current power
	  0x1a9e PowerSourceDrain (Z->C, 4 bytes):  the equipped power source's drain per second
	  0x4223 ItemMaker        (Z->C):           who made a crafted item

	Power: the serializer sends the item's maximum (items.powersourcecapacity) as Power; the current
	power of an instance lives in its custom data under "power" (absent = full). An equipped power
	source drains Rule Items:PowerSourceDrainPerSecond (0 = never, the default: how live drained power
	sources is not established by the client or the decompilation).

	Crafter names: a successful tradeskill combine stores the crafter's name in the product's custom
	data under "crafter" (zone/tradeskills.cpp, Client::SummonItem).
*/
#include "common/eq_packet.h"
#include "common/item_instance.h"
#include "common/rulesys.h"
#include "common/strings.h"
#include "zone/client.h"

#include <algorithm>
#include <cstring>
#include <memory>

namespace {

constexpr const char *kPowerKey   = "power";
constexpr const char *kCrafterKey = "crafter";

constexpr size_t kMaxMaker = 255; // client src/net/commerce_compat_packets.cpp:11

// The instance key the RoF2 serializer gives the client (common/patches/rof2.cpp SerializeItem:
// hdr.instance_id / hdr.parcel_item_id), which the client matches these notices against.
void InstanceKey(const EQ::ItemInstance *inst, uint32 &lo, uint32 &hi)
{
	if (inst->GetItem() && inst->GetItem()->EvolvingItem) {
		lo = static_cast<uint32>(inst->GetEvolveUniqueID() & 0xFFFFFFFF);
		hi = static_cast<uint32>(inst->GetEvolveUniqueID() >> 32);
		return;
	}
	lo = static_cast<uint32>(inst->GetSerialNumber());
	hi = 0;
}

bool HasPower(const EQ::ItemInstance *inst)
{
	return inst && inst->GetItem() && inst->GetItem()->PowerSourceCapacity > 0;
}

} // namespace

uint32 Client::GetItemPower(const EQ::ItemInstance *inst) const
{
	if (!HasPower(inst)) {
		return 0;
	}

	const uint32 capacity = inst->GetItem()->PowerSourceCapacity;
	const auto   stored   = const_cast<EQ::ItemInstance *>(inst)->GetCustomData(kPowerKey);
	if (stored.empty() || !Strings::IsNumber(stored)) {
		return capacity;
	}

	return static_cast<uint32>(std::clamp<int64>(Strings::ToBigInt(stored), 0, capacity));
}

// 0x4c89 ItemPower (Z->C): {u32 instance id, u32 instance id high, u32 power}; the client takes at most the
// item's Power (client src/net/game_connection_item_transactions.cpp:63, item_transaction_packets.cpp:41).
void Client::SendItemPower(const EQ::ItemInstance *inst)
{
	if (!HasPower(inst)) {
		return;
	}

	uint32 lo = 0, hi = 0;
	InstanceKey(inst, lo, hi);
	if (!lo && !hi) {
		return;
	}

	const uint32 power = std::min<uint32>(GetItemPower(inst), INT32_MAX);

	EQApplicationPacket outapp(OP_ItemPower, 12);
	memcpy(outapp.pBuffer, &lo, 4);
	memcpy(outapp.pBuffer + 4, &hi, 4);
	memcpy(outapp.pBuffer + 8, &power, 4);
	QueuePacket(&outapp);
}

// 0x1a9e PowerSourceDrain (Z->C): i32 the equipped power source's drain per second, shown in its item
// display (client src/net/game_connection_item_transactions.cpp:57, item_transaction_packets.cpp:54).
void Client::SendPowerSourceDrain()
{
	const int rate = RuleI(Items, PowerSourceDrainPerSecond);
	if (rate <= 0 || !HasPower(m_inv[EQ::invslot::slotPowerSource])) {
		return;
	}

	const int32 value = rate;
	EQApplicationPacket outapp(OP_PowerSourceDrain, sizeof(int32));
	memcpy(outapp.pBuffer, &value, sizeof(value));
	QueuePacket(&outapp);
}

// 0x4223 ItemMaker (Z->C): {u32 item id, u32 length, char[length] name}, no terminator; the client keeps
// one maker per item id and adds "Made by <name>" to that item's description (client
// src/net/game_connection_commerce_compat.cpp:33, commerce_compat_packets.cpp:22).
void Client::SendItemMaker(const EQ::ItemInstance *inst)
{
	if (!inst || !inst->GetItem()) {
		return;
	}

	auto maker = const_cast<EQ::ItemInstance *>(inst)->GetCustomData(kCrafterKey);
	if (maker.empty()) {
		return;
	}
	maker = maker.substr(0, kMaxMaker);

	const uint32 item_id = inst->GetID();
	const uint32 length  = static_cast<uint32>(maker.size());

	EQApplicationPacket outapp(OP_ItemMaker, 8 + length);
	memcpy(outapp.pBuffer, &item_id, 4);
	memcpy(outapp.pBuffer + 4, &length, 4);
	memcpy(outapp.pBuffer + 8, maker.data(), length);
	QueuePacket(&outapp);
}

void Client::SetItemCrafter(EQ::ItemInstance *inst, const std::string &name)
{
	// Only items that do not stack: a stack has one custom data for all its items. Custom data is
	// '^'-delimited; character names never hold one.
	if (inst && !inst->IsStackable() && !name.empty() && name.find('^') == std::string::npos) {
		inst->SetCustomData(kCrafterKey, name);
	}
}

// After an item packet: the notices that go with that instance.
void Client::SendItemInstanceNotices(const EQ::ItemInstance *inst)
{
	if (!inst) {
		return;
	}

	SendItemMaker(inst);
	if (HasPower(inst) && GetItemPower(inst) < inst->GetItem()->PowerSourceCapacity) {
		SendItemPower(inst);
	}

	if (inst->IsClassBag()) {
		for (uint8 i = EQ::invbag::SLOT_BEGIN; i <= EQ::invbag::SLOT_END; ++i) {
			const auto *sub = inst->GetItem(i);
			if (sub) {
				SendItemMaker(sub);
				if (HasPower(sub) && GetItemPower(sub) < sub->GetItem()->PowerSourceCapacity) {
					SendItemPower(sub);
				}
			}
		}
	}
}

// At zone entry, after the inventory: the notices for everything carried and banked.
void Client::SendInventoryItemNotices()
{
	for (int16 slot = EQ::invslot::POSSESSIONS_BEGIN; slot <= EQ::invslot::POSSESSIONS_END; ++slot) {
		SendItemInstanceNotices(m_inv[slot]);
	}
	if (!RuleB(Inventory, LazyLoadBank)) {
		for (int16 slot = EQ::invslot::BANK_BEGIN; slot <= EQ::invslot::BANK_END; ++slot) {
			SendItemInstanceNotices(m_inv[slot]);
		}
		for (int16 slot = EQ::invslot::SHARED_BANK_BEGIN; slot <= EQ::invslot::SHARED_BANK_END; ++slot) {
			SendItemInstanceNotices(m_inv[slot]);
		}
	}

	m_power_source_serial = 0;
	ProcessPowerSource(true);
}

// Every second from Client::Process: a newly equipped power source gets the drain rate, and every
// sixth second the equipped one drains.
void Client::ProcessPowerSource(bool force)
{
	if (!force && !m_power_source_timer.Check()) {
		return;
	}

	const auto *inst = m_inv[EQ::invslot::slotPowerSource];
	const int   rate = RuleI(Items, PowerSourceDrainPerSecond);
	if (!HasPower(inst) || rate <= 0) {
		m_power_source_serial = 0;
		m_power_source_ticks  = 0;
		return;
	}

	if (m_power_source_serial != inst->GetSerialNumber()) {
		m_power_source_serial = inst->GetSerialNumber();
		m_power_source_ticks  = 0;
		SendPowerSourceDrain();
	}

	if (force || ++m_power_source_ticks < 6) {
		return;
	}
	m_power_source_ticks = 0;

	if (RuleB(Items, PowerSourceDrainInCombatOnly) && !GetAggroCount() && !AutoAttackEnabled()) {
		return;
	}

	const uint32 power = GetItemPower(inst);
	if (!power) {
		return;
	}

	const uint32 drain = static_cast<uint32>(std::min<int64>(static_cast<int64>(rate) * 6, power));
	m_inv.SetCustomItemData(CharacterID(), EQ::invslot::slotPowerSource, kPowerKey, static_cast<int>(power - drain));
	SendItemPower(inst);
}

// Quest API: set an item's current power (0..its capacity) and tell the client.
bool Client::SetItemPower(int16 slot_id, uint32 power)
{
	auto *inst = m_inv.GetItem(slot_id);
	if (!HasPower(inst)) {
		return false;
	}

	power = std::min(power, inst->GetItem()->PowerSourceCapacity);
	m_inv.SetCustomItemData(CharacterID(), slot_id, kPowerKey, static_cast<int>(power));
	SendItemPower(inst);
	return true;
}
