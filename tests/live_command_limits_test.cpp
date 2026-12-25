#include "common/hs_live_ops.h"
#include "common/hs_live_positions.h"
#include "common/emu_constants.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <limits>
#include <stdexcept>
#include <vector>

using Limits = hs::live::PlayerCommandLimits;
using ZoneLimits = hs::live::ZoneOperationLimits;

namespace {
void Require(bool value, const char* message)
{
	if (!value) throw std::runtime_error(message);
}
}

int main() try
{
	static_assert(hs::live::kPlayerInventoryMoveSlotBegin == EQ::invslot::EQUIPMENT_BEGIN);
	static_assert(hs::live::kPlayerInventoryMoveSlotEnd == EQ::invslot::GENERAL_END);
	static_assert(EQ::invslot::slotCursor == hs::live::kPlayerInventoryMoveSlotEnd + 1);
	static_assert(hs::live::kPlayerInventoryGeneralBagSlotBegin == 251);
	static_assert(hs::live::kPlayerInventoryGeneralBagSlotEnd == 350);
	static_assert(hs::live::kPlayerInventoryGeneralBagSlotEnd == hs::live::kPlayerInventoryGeneralBagSlotBegin +
		EQ::invslot::GENERAL_COUNT * hs::live::kPlayerInventoryBagSlotCount - 1);
	static_assert(EQ::invslot::BANK_BEGIN > hs::live::kPlayerInventoryMoveSlotEnd);
	static_assert(EQ::invslot::SHARED_BANK_BEGIN > hs::live::kPlayerInventoryMoveSlotEnd);
	static_assert(EQ::invslot::TRADE_BEGIN > hs::live::kPlayerInventoryMoveSlotEnd);
	static_assert(EQ::invslot::WORLD_BEGIN > hs::live::kPlayerInventoryMoveSlotEnd);
	const auto start = Limits::Clock::time_point{};
	Limits per_operator;
	auto first = per_operator.Acquire(1, start);
	auto second = per_operator.Acquire(1, start);
	Require(first && second && !per_operator.Acquire(1, start), "per-operator concurrency must stop at two");
	first.reset();
	Require(bool(per_operator.Acquire(1, start)), "releasing a lease must free one operator slot");

	Limits per_operator_rate;
	for (int i = 0; i < 8; ++i) Require(bool(per_operator_rate.Acquire(7, start)), "operator burst must allow eight starts");
	Require(!per_operator_rate.Acquire(7, start), "operator burst must reject the ninth start");
	Require(bool(per_operator_rate.Acquire(7, start + std::chrono::milliseconds(200))), "operator rate must refill at five per second");

	Limits global_concurrency;
	std::vector<std::shared_ptr<Limits::Lease>> active;
	for (uint64_t i = 1; i <= 16; ++i) active.push_back(global_concurrency.Acquire(i, start));
	for (const auto& lease : active) Require(bool(lease), "global budget must admit sixteen concurrent commands");
	Require(!global_concurrency.Acquire(17, start), "global concurrency must stop at sixteen");

	Limits global_rate;
	for (uint64_t i = 1; i <= 24; ++i) Require(bool(global_rate.Acquire(i, start)), "global burst must allow twenty-four starts");
	Require(!global_rate.Acquire(25, start), "global burst must reject the twenty-fifth start");
	Require(bool(global_rate.Acquire(25, start + std::chrono::milliseconds(63))), "global rate must refill at sixteen per second");
	Require(!global_rate.Acquire(0, start), "missing operator identity must fail closed");
	hs::live::RecentActions no_capacity(0);
	Require(!no_capacity.Remember(1, 1, 10, 1), "zero-capacity replay cache must reject entries");
	Require(hs::live::ValidPlayerResultMessage("Live actions are disabled in this zone."), "known static refusal must pass");
	Require(hs::live::NpcActionAuditMessage("heal", 200, "") == "Live NPC healed.", "successful heal audit must say healed");
	Require(hs::live::NpcActionAuditMessage("heal", 409, "stale_selection") == "Live NPC heal was refused.", "refused heal audit must say refused");
	Require(hs::live::NpcActionAuditMessage("heal", 503, "outcome_unknown") == "Live NPC heal outcome is unknown; inspect before retrying.",
	        "timed-out heal audit must distinguish unknown outcome");
	Require(hs::live::NpcActionAuditMessage("heal", 502, "host_failed") == "Live NPC heal failed; inspect before retrying.",
	        "confirmed host failure audit must say failed");
	Require(hs::live::NpcActionAuditMessage("kill", 200, "") == "Live NPC killed.", "successful kill audit must say killed");
	Require(hs::live::NpcActionAuditMessage("kill", 503, "outcome_unknown") == "Live NPC kill outcome is unknown; inspect before retrying.",
	        "timed-out kill audit must distinguish unknown outcome");
	Require(hs::live::NpcActionAuditMessage("depop", 200, "") == "Live NPC depopped; its existing spawn timer will handle any respawn.",
	        "successful depop audit must report respawn behavior");
	Require(hs::live::NpcActionAuditName("depop", true) == "npc.depop.request" &&
	        hs::live::NpcActionAuditName("depop", false) == "npc.depop", "depop request and outcome audits must use depop action names");
	Require(hs::live::NpcActionAuditName("move", true) == "npc.move.request" &&
	        hs::live::NpcActionAuditName("move", false) == "npc.move", "move request and outcome audits must use move action names");
	Require(hs::live::NpcActionAuditName("kill", true) == "npc.kill.request" &&
	        hs::live::NpcActionAuditName("kill", false) == "npc.kill", "kill request and outcome audits must use kill action names");
	Require(hs::live::ValidLiveNpcAction(1, 2, 2, "Pet", "heal") &&
	        !hs::live::ValidLiveNpcAction(1, 2, 2, "Pet", "kill") &&
	        hs::live::NpcActionAuditName("heal", true, 2) == "pet.heal.request" &&
	        hs::live::NpcActionAuditName("heal", false, 2) == "pet.heal" &&
	        hs::live::NpcActionAuditMessage("heal", 200, "", 2) == "Live pet healed.",
	        "pet heal must use a distinct action allowlist and audit identity");
	Require(hs::live::NpcActionOutcomeUnknown(false, "") && hs::live::NpcActionOutcomeUnknown(true, "timeout") &&
	        !hs::live::NpcActionOutcomeUnknown(true, "bad_request"), "only lost replies and zone execution timeouts must be unknown outcomes");
	const std::string max_wire_name(hs::live::kMaxWireLiveActorNameBytes, 'x');
	const std::string too_long_wire_name(hs::live::kMaxWireLiveActorNameBytes + 1, 'x');
	Require(hs::live::ValidLiveActorName(max_wire_name), "maximum replacement-expanded actor name must pass");
	Require(!hs::live::ValidLiveActorName(too_long_wire_name), "oversized wire actor name must fail");
	Require(hs::live::ValidLiveNpcAction(1, 1, 2, max_wire_name, "heal"), "replacement-expanded action name must pass");
	Require(hs::live::ValidLiveNpcAction(1, 1, 2, max_wire_name, "kill"), "NPC kill must pass shared selection validation");
	Require(hs::live::ValidLiveNpcAction(1, 1, 2, max_wire_name, "depop"), "NPC depop must pass shared selection validation");
	Require(hs::live::ValidLiveNpcAction(1, 1, 2, max_wire_name, "move"), "NPC move must pass shared selection validation");
	Require(hs::live::ValidLiveNpcAction(1, 3, 2, "Rat corpse", "move") &&
	        hs::live::ValidLiveNpcAction(1, 3, 2, "Rat corpse", "remove"), "NPC corpse move and remove must pass shared selection validation");
	Require(!hs::live::ValidLiveNpcAction(1, 3, 2, "Rat corpse", "heal") &&
	        !hs::live::ValidLiveNpcAction(1, 3, 2, "Rat corpse", "kill") &&
	        !hs::live::ValidLiveNpcAction(1, 3, 2, "Rat corpse", "depop"), "NPC corpse actions must exclude combat operations");
	Require(hs::live::NpcActionAuditName("remove", true, 3) == "npc_corpse.remove.request" &&
	        hs::live::NpcActionAuditName("remove", false, 3) == "npc_corpse.remove" &&
	        hs::live::NpcActionAuditMessage("remove", 200, "", 3) == "Live NPC corpse removed.",
	        "NPC corpse removal must use a distinct audit identity and message");
	Require(hs::live::FinitePositionComponent(-100000.0) && hs::live::FinitePositionComponent(100000.0), "bounded move coordinates should pass");
	Require(!hs::live::FinitePositionComponent(100000.1) && !hs::live::FinitePositionComponent(std::numeric_limits<double>::infinity()), "out-of-range and non-finite move coordinates must fail");
	Require(!hs::live::ValidLiveNpcAction(1, 1, 2, too_long_wire_name, "heal"), "oversized action name must fail");
	const std::string expanded_invalid_name = hs::live_positions::SafeText(std::string(43, static_cast<char>(0xff)));
	Require(expanded_invalid_name.size() == 129 && hs::live::ValidLiveActorName(expanded_invalid_name) &&
	        hs::live::ValidLiveNpcAction(1, 1, 2, expanded_invalid_name, "heal"),
	        "43 replacement characters must pass inspect and heal name bounds");
	Require(hs::live::ValidPlayerResultMessage("Inventory changed or stale; refresh before moving items."), "inventory stale refusal must pass");
	Require(hs::live::ValidPlayerResultMessage("Inventory move outcome unknown; inspect before retrying."), "inventory unknown outcome must pass");
	Require(hs::live::ValidPlayerResultMessage("Inventory item request is invalid."), "inventory item request refusal must pass");
	Require(hs::live::ValidPlayerResultMessage("Inventory item is incompatible with the destination slot."), "inventory compatibility refusal must pass");
	Require(hs::live::ValidPlayerResultMessage("Inventory item edit outcome unknown; inspect before retrying."), "inventory item unknown outcome must pass");
	Require(hs::live::ValidPlayerResultMessage("Inventory item updated."), "inventory item success must pass");
	Require(hs::live::ValidPlayerInventoryMove(22, 23, 1001, true), "move into an empty top-level carried slot must pass");
	Require(hs::live::ValidPlayerInventoryMove(0, 32, 1001, true), "equipment-to-last-carried-slot move must pass");
	Require(!hs::live::ValidPlayerInventoryMove(22, 22, 1001, true), "same-slot move must fail");
	Require(hs::live::ValidPlayerInventoryMove(32, EQ::invslot::slotCursor, 1001, true), "cursor slot shares the live edit-slot rules");
	Require(hs::live::ValidPlayerInventoryMove(23, hs::live::kPlayerInventoryGeneralBagSlotBegin, 1001, true), "general bag child destination must pass the slot rules");
	Require(hs::live::ValidPlayerInventoryMove(hs::live::kPlayerInventoryGeneralBagSlotEnd, 0, 1001, true), "last general bag child source must pass the slot rules");
	Require(!hs::live::ValidPlayerInventoryMove(32, EQ::invbag::CURSOR_BAG_BEGIN, 1001, true), "cursor bag child must fail");
	Require(!hs::live::ValidPlayerInventoryMove(32, hs::live::kPlayerInventoryGeneralBagSlotEnd + 1, 1001, true), "slot past the last general bag child must fail");
	Require(!hs::live::ValidPlayerInventoryMove(hs::live::kPlayerInventoryGeneralBagSlotBegin - 1, 0, 1001, true), "slot before the first general bag child must fail");
	Require(hs::live::ValidPlayerInventoryMoveRequest(22, 23, 1001, 0) && hs::live::ValidPlayerInventoryMoveRequest(24, 23, 1001, 2002), "top-level move and carried swap must pass");
	Require(hs::live::ValidPlayerInventoryMoveRequest(251, 260, 1001, 2002), "swap between children of one bag must pass");
	Require(hs::live::ValidPlayerInventoryMoveRequest(EQ::invslot::slotCursor, 251, 1001, 0) &&
	        !hs::live::ValidPlayerInventoryMoveRequest(EQ::invslot::slotCursor, 251, 1001, 2002), "cursor moves must need an empty destination");
	Require(!hs::live::ValidPlayerInventoryMoveRequest(13, 23, 1001, 2002) && hs::live::ValidPlayerInventoryMoveRequest(13, 23, 1001, 0) &&
	        hs::live::ValidPlayerInventoryMoveRequest(23, 13, 1001, 2002) && hs::live::ValidPlayerInventoryMoveRequest(13, 14, 1001, 2002),
	        "a swap may only equip the item that lands on the destination");
	const hs::live::PlayerInventoryHandItem empty_hand{};
	const hs::live::PlayerInventoryHandItem one_hander{true, true, false};
	const hs::live::PlayerInventoryHandItem two_hander{true, true, true};
	const hs::live::PlayerInventoryHandItem shield{true, false, false};
	Require(!hs::live::PlayerInventoryEquipmentAllowed(13, false, two_hander, shield, true) &&
	        !hs::live::PlayerInventoryEquipmentAllowed(14, false, two_hander, shield, true), "a two-hander and an offhand must refuse");
	Require(hs::live::PlayerInventoryEquipmentAllowed(13, false, two_hander, empty_hand, false) &&
	        hs::live::PlayerInventoryEquipmentAllowed(14, false, one_hander, shield, false), "a lone two-hander or a shield offhand must pass");
	Require(!hs::live::PlayerInventoryEquipmentAllowed(14, false, one_hander, one_hander, false) &&
	        hs::live::PlayerInventoryEquipmentAllowed(14, false, one_hander, one_hander, true), "an offhand weapon needs dual wield");
	Require(!hs::live::PlayerInventoryEquipmentAllowed(5, true, empty_hand, empty_hand, true) &&
	        hs::live::PlayerInventoryEquipmentAllowed(23, true, two_hander, shield, false), "augments may be carried but not worn");
	Require(hs::live::ValidPlayerInventoryMoveRequest(251, EQ::invslot::slotCursor, 1001, 0), "bag child to an empty cursor must pass the slot rules");
	Require(!hs::live::ValidPlayerInventoryMoveRequest(251, EQ::invslot::slotCursor, 1001, 2002), "occupied cursor must not be a swap destination");
	Require(hs::live::PlayerInventoryMoveTouchesOwnBag(23, 251) && hs::live::PlayerInventoryMoveTouchesOwnBag(23, 260) &&
	        hs::live::PlayerInventoryMoveTouchesOwnBag(251, 23) && hs::live::PlayerInventoryMoveTouchesOwnBag(260, 23), "a bag and its own children must be detected in both directions");
	Require(!hs::live::PlayerInventoryMoveTouchesOwnBag(24, 251) && !hs::live::PlayerInventoryMoveTouchesOwnBag(23, 261) &&
	        !hs::live::PlayerInventoryMoveTouchesOwnBag(251, 252), "another bag's children must not count as the bag's own");
	Require(!hs::live::ValidPlayerInventoryMoveRequest(23, 251, 1001, 0) && !hs::live::ValidPlayerInventoryMoveRequest(23, 260, 1001, 2002) &&
	        !hs::live::ValidPlayerInventoryMoveRequest(260, 23, 1001, 2002), "moving into or out of the bag's own child slots must fail");
	Require(hs::live::ValidPlayerInventoryMoveRequest(24, 251, 1001, 0), "moving into another bag's child must pass the slot rules");
	Require(hs::live::PlayerInventoryMoveCursorQueueAllowed(22, 23, 5) && hs::live::PlayerInventoryMoveCursorQueueAllowed(EQ::invslot::slotCursor, 23, 1) &&
	        hs::live::PlayerInventoryMoveCursorQueueAllowed(23, EQ::invslot::slotCursor, 0), "visible cursor item and non-cursor moves must pass the queue rule");
	Require(!hs::live::PlayerInventoryMoveCursorQueueAllowed(EQ::invslot::slotCursor, 23, 2) && !hs::live::PlayerInventoryMoveCursorQueueAllowed(23, EQ::invslot::slotCursor, 2),
	        "a queued cursor must be refused on either side");
	const hs::live::PlayerInventoryMoveParent bag{true, true, 6, 3};
	const hs::live::PlayerInventoryMoveParent no_bag{};
	const hs::live::PlayerInventoryMoveParent not_container{true, false, 6, 3};
	Require(hs::live::PlayerInventoryPlacementAllowed(23, {true, 9}, no_bag) && hs::live::PlayerInventoryPlacementAllowed(5, {false, 9}, no_bag), "non-child slots carry no container rule");
	Require(hs::live::PlayerInventoryPlacementAllowed(251, {false, 3}, bag), "item that fits must go in a bag child");
	Require(hs::live::PlayerInventoryPlacementAllowed(251 + 5, {false, 3}, bag), "last declared bag child must accept an item");
	Require(!hs::live::PlayerInventoryPlacementAllowed(251 + 6, {false, 1}, bag), "child beyond the bag's slot count must refuse");
	Require(!hs::live::PlayerInventoryPlacementAllowed(251, {false, 4}, bag), "oversize item must refuse");
	Require(!hs::live::PlayerInventoryPlacementAllowed(251, {true, 1}, bag), "container inside a container must refuse");
	Require(!hs::live::PlayerInventoryPlacementAllowed(251, {false, 1}, no_bag), "child of a missing parent must refuse");
	Require(!hs::live::PlayerInventoryPlacementAllowed(251, {false, 1}, not_container), "child of a non-container parent must refuse");
	Require(hs::live::PlayerInventoryPlacementAllowed(EQ::invslot::slotCursor, {false, 9}, no_bag) && !hs::live::PlayerInventoryPlacementAllowed(EQ::invslot::slotCursor, {true, 1}, no_bag), "cursor must refuse bags only");
	Require(hs::live::PlayerInventoryBagParentSlot(251) == 23 && hs::live::PlayerInventoryBagParentSlot(350) == 32 &&
	        hs::live::PlayerInventoryBagParentSlot(250) == UINT32_MAX && hs::live::PlayerInventoryBagParentSlot(351) == UINT32_MAX, "parent slot mapping must cover exactly 251-350");
	Require(hs::live::ValidPlayerResultMessage("Inventory move is incompatible with the selected slots."), "move incompatibility refusal must be allowlisted");
	Require(!hs::live::ValidPlayerInventoryMove(32, EQ::invslot::BANK_BEGIN, 1001, true), "bank slot must fail");
	Require(!hs::live::ValidPlayerInventoryMove(22, 23, 0, true), "empty source must fail");
	Require(!hs::live::ValidPlayerInventoryMove(22, 23, 1001, false), "missing expected destination must fail");
	Require(hs::live::PlayerInventoryMoveMatches(1001, 0, 1001, 0), "empty destination must match expected item ID zero");
	Require(!hs::live::PlayerInventoryMoveMatches(1001, 2002, 1001, 0), "new destination item must fail stale compare");
	Require(!hs::live::PlayerInventoryMoveMatches(3003, 0, 1001, 0), "changed source item must fail stale compare");
	Require(hs::live::ValidPlayerInventoryRemove(22, 1001), "top-level carried item removal must pass");
	Require(hs::live::ValidPlayerInventoryRemove(32, 1001), "last top-level carried item removal must pass");
	Require(hs::live::ValidPlayerInventoryRemove(0, 1001), "equipped item removal must pass");
	Require(hs::live::ValidPlayerInventoryRemove(EQ::invslot::slotCursor, 1001), "cursor-front removal must pass shared slot validation");
	Require(hs::live::ValidPlayerInventoryRemove(hs::live::kPlayerInventoryGeneralBagSlotBegin, 1001), "general bag child removal must pass");
	Require(hs::live::ValidPlayerInventoryRemove(hs::live::kPlayerInventoryGeneralBagSlotEnd, 1001), "last general bag child removal must pass");
	Require(!hs::live::ValidPlayerInventoryRemove(EQ::invbag::CURSOR_BAG_BEGIN, 1001), "cursor bag child removal must fail");
	Require(!hs::live::ValidPlayerInventoryRemove(EQ::invslot::BANK_BEGIN, 1001), "bank item removal must fail");
	Require(!hs::live::ValidPlayerInventoryRemove(22, 0), "empty item removal must fail");
	const uint64_t limited_possessions = (uint64_t{1} << EQ::invslot::GENERAL_BEGIN) |
		(uint64_t{1} << EQ::invslot::slotCursor);
	Require(hs::live::PlayerInventorySlotEnabled(EQ::invslot::GENERAL_BEGIN, limited_possessions), "enabled general parent slot must pass");
	Require(hs::live::PlayerInventorySlotEnabled(hs::live::kPlayerInventoryGeneralBagSlotBegin, limited_possessions), "child of enabled general parent must pass");
	Require(hs::live::PlayerInventoryNativeSlot(hs::live::kPlayerInventoryGeneralBagSlotBegin) == EQ::invbag::GENERAL_BAGS_BEGIN, "beta child slot 251 must map to EQEmu native general-bag begin");
	Require(hs::live::PlayerInventoryNativeSlot(260) == EQ::invbag::GENERAL_BAGS_BEGIN + 9, "last beta child in a bag must map to native child index nine");
	Require(hs::live::PlayerInventoryNativeSlot(261) == EQ::invbag::GENERAL_BAGS_BEGIN + EQ::invbag::SLOT_COUNT, "next beta parent must advance by EQEmu's native bag stride");
	Require(hs::live::PlayerInventoryNativeSlot(294) == EQ::invbag::GENERAL_BAGS_BEGIN + 4 * EQ::invbag::SLOT_COUNT + 3, "middle beta bag child must map across EQEmu's native stride");
	Require(hs::live::PlayerInventoryNativeSlot(hs::live::kPlayerInventoryGeneralBagSlotEnd) == EQ::invbag::GENERAL_BAGS_BEGIN + 9 * EQ::invbag::SLOT_COUNT + 9, "last beta child must map to the last supported child of the last native bag");
	Require(hs::live::PlayerInventorySlotEnabled(EQ::invslot::slotCursor, limited_possessions), "enabled cursor slot must pass");
	Require(!hs::live::PlayerInventorySlotEnabled(EQ::invslot::GENERAL_BEGIN + 1, limited_possessions), "disabled general slot must fail");
	Require(!hs::live::PlayerInventorySlotEnabled(hs::live::kPlayerInventoryGeneralBagSlotBegin + hs::live::kPlayerInventoryBagSlotCount, limited_possessions), "child of disabled parent must fail");
	Require(!hs::live::PlayerInventorySlotEnabled(EQ::invslot::BANK_BEGIN, limited_possessions), "unsupported bank slot must fail possession validation");
	Require(hs::live::PlayerInventoryBagChildEnabled(hs::live::kPlayerInventoryGeneralBagSlotBegin + 3, 4), "last declared bag child must pass");
	Require(!hs::live::PlayerInventoryBagChildEnabled(hs::live::kPlayerInventoryGeneralBagSlotBegin + 4, 4), "child beyond declared bag size must fail");
	Require(hs::live::PlayerInventoryBagChildEnabled(hs::live::kPlayerInventoryGeneralBagSlotEnd, hs::live::kPlayerInventoryBagSlotCount + 1), "bag size must be capped at supported child slots");
	Require(!hs::live::PlayerInventoryBagChildEnabled(hs::live::kPlayerInventoryGeneralBagSlotEnd, 0), "zero-slot bag must not accept a child");
	Require(hs::live::ValidPlayerUnsignedField(251, INT16_MAX), "valid public bag slot must fit the zone protocol field");
	Require(!hs::live::ValidPlayerUnsignedField(UINT64_C(4294967547), INT16_MAX), "oversized JSON slot must fail before narrowing to uint32");
	Require(!hs::live::ValidPlayerUnsignedField(UINT64_C(4294968297), UINT32_MAX), "oversized JSON item ID must fail before narrowing to uint32");
	Require(hs::live::ValidPlayerPossessionsMask("18446744073709551615"), "maximum uint64 possessions mask must pass");
	Require(!hs::live::ValidPlayerPossessionsMask("18446744073709551616"), "overflow possessions mask must fail");
	Require(!hs::live::ValidPlayerPossessionsMask("+1"), "signed possessions mask must fail");
	Require(!hs::live::ValidPlayerPossessionsMask("1x"), "non-decimal possessions mask must fail");
	Require(!hs::live::ValidPlayerPossessionsMask(""), "empty possessions mask must fail");
	Require(hs::live::ValidPlayerCoin(50, 10, 0, 0), "bounded carried coin values must pass");
	Require(hs::live::ValidPlayerCoin(hs::live::kPlayerCoinDenominationMax, 0, 0, 0), "maximum coin denomination must pass");
	Require(!hs::live::ValidPlayerCoin(hs::live::kPlayerCoinDenominationMax + 1, 0, 0, 0), "coin denomination overflow must fail");
	Require(hs::live::PlayerInventoryRemoveMatches(1001, 1001), "expected item must match for removal");
	Require(!hs::live::PlayerInventoryRemoveMatches(2002, 1001), "changed item must fail stale removal compare");
	Require(!hs::live::PlayerInventoryRemoveMatches(0, 1001), "empty item must fail stale removal compare");
	Require(hs::live::ValidPlayerInventorySet(13, 5001, true, 1, 0), "setting into an empty slot must pass");
	Require(hs::live::ValidPlayerInventorySet(32, 5001, false, 0, 0), "last top-level carried slot must be editable");
	Require(hs::live::ValidPlayerInventorySet(13, 1005, true, 0, 6), "CAS replacement with six augments must pass");
	Require(hs::live::ValidPlayerInventorySet(EQ::invslot::slotCursor, 5001, false, 0, 0), "setting the unlocked cursor item must pass shared slot validation");
	Require(hs::live::ValidPlayerInventorySet(hs::live::kPlayerInventoryGeneralBagSlotBegin, 5001, false, 0, 0), "setting into a general bag child slot must pass shared slot validation");
	Require(hs::live::ValidPlayerInventorySet(hs::live::kPlayerInventoryGeneralBagSlotEnd, 5001, false, 0, 0), "last general bag child slot must be editable");
	Require(!hs::live::ValidPlayerInventorySet(EQ::invbag::CURSOR_BAG_BEGIN, 5001, false, 0, 0), "cursor bag child slots must fail");
	Require(!hs::live::ValidPlayerInventorySet(EQ::invslot::BANK_BEGIN, 5001, false, 0, 0), "bank item slots must fail");
	Require(!hs::live::ValidPlayerInventorySet(13, 0, false, 0, 0), "zero item ID must fail for set");
	Require(hs::live::ValidPlayerInventorySet(13, 5001, true, -1, 0), "set must accept the unlimited-charge sentinel for item-specific validation");
	Require(!hs::live::ValidPlayerInventorySet(13, 5001, false, 0, 7), "more than six augments must fail");
	Require(hs::live::PlayerInventorySetMatches(5001, 5001), "set must compare the current item ID");
	Require(hs::live::PlayerInventorySetMatches(0, 0), "set into an empty slot must compare item ID zero");
	Require(!hs::live::PlayerInventorySetMatches(2002, 1001), "set must reject a stale item ID");
	Require(hs::live::ValidPlayerInventoryUpdate(hs::live::kPlayerInventoryGeneralBagSlotBegin, 5001, true, -1, 6), "bag child update may retain an existing unlimited charge sentinel");
	Require(hs::live::ValidPlayerInventoryUpdate(EQ::invslot::slotCursor, 5001, true, 12, 0), "unlocked cursor-front update must pass shared slot validation");
	Require(hs::live::ValidPlayerInventoryUpdate(hs::live::kPlayerInventoryGeneralBagSlotEnd, 5001, true, 12, 0), "last general bag child update must pass");
	Require(!hs::live::ValidPlayerInventoryUpdate(EQ::invbag::CURSOR_BAG_BEGIN, 5001, true, 12, 0), "cursor bag child update must fail");
	Require(!hs::live::ValidPlayerInventoryUpdate(13, 0, true, 1, 0), "update requires a nonempty CAS item ID");
	Require(!hs::live::ValidPlayerInventoryUpdate(13, 5001, true, -2, 0), "update must reject invalid negative charges");
	Require(!hs::live::ValidPlayerInventoryUpdate(13, 5001, true, 32767, 0), "update must reject the database sentinel");
	Require(hs::live::ValidPlayerInventoryItemCharges(true, 100, 0, 100), "stackable charge limit must use Stackable and StackSize");
	Require(!hs::live::ValidPlayerInventoryItemCharges(false, 100, 1, 2), "nonstackable item must not use StackSize as its charge limit");
	Require(hs::live::ValidPlayerInventoryItemCharges(false, 0, -1, -1), "unlimited nonstackable item must accept the unlimited sentinel");
	Require(!hs::live::ValidPlayerInventoryItemCharges(false, 0, 10, -1), "finite item must reject unlimited charges");
	Require(hs::live::ValidPlayerInventoryItemCharges(false, 0, 10, 10), "finite item must accept its maximum charges");
	Require(!hs::live::ValidPlayerInventoryItemCharges(false, 0, 10, 11), "finite item must reject charges above its maximum");
	Require(hs::live::ValidPlayerInventoryItemCharges(false, 0, 0, 0) && hs::live::ValidPlayerInventoryItemCharges(false, 0, 0, 1), "non-charge item must accept its compatible initial states");
	Require(!hs::live::ValidPlayerInventoryItemCharges(true, 0, 0, 1), "stackable item without a positive stack size must fail closed");
	Require(!hs::live::ValidPlayerInventoryItemCharges(false, 0, -2, 1), "invalid negative MaxCharges metadata must fail closed");
	Require(!hs::live::ValidPlayerInventoryItemCharges(false, 0, 32767, 1), "unsupported MaxCharges metadata must fail closed");
	Require(hs::live::DefaultPlayerInventoryItemCharges(true, 0) == 1, "stackable item default must be one charge");
	Require(hs::live::DefaultPlayerInventoryItemCharges(false, -1) == -1, "unlimited item default must preserve unlimited charges");
	Require(hs::live::DefaultPlayerInventoryItemCharges(false, 10) == 10, "finite item default must use its declared maximum");
	Require(!hs::live::ValidPlayerInventoryItemCharges(false, 0, -2,
		hs::live::DefaultPlayerInventoryItemCharges(false, -2)), "invalid negative MaxCharges default must fail closed");
	Require(!hs::live::ValidPlayerInventoryItemCharges(false, 0, 32767,
		hs::live::DefaultPlayerInventoryItemCharges(false, 32767)), "unsupported MaxCharges default must fail closed");
	Require(!hs::live::ValidPlayerResultMessage("<script>alert(1)</script>"), "unknown refusal text must fail closed");
	Require(hs::live::ValidPlayerResultMessage("Inventory item removed."), "inventory removal success text must be allowlisted");
	Require(hs::live::ValidPlayerResultMessage("Inventory removal was refused; inspect before retrying."), "inventory removal refusal text must be allowlisted");
	Require(hs::live::ValidPlayerResultMessage("Bag contains items; confirm removal of contents."), "nonempty bag removal warning must be allowlisted");
	Require(!hs::live::ValidPlayerResultMessage("Live actions are disabled in this zone.\x1b[31m"), "control suffix must fail closed");
	Require(hs::live::ValidPlayerBanReason("verified test ban"), "valid ban reason must pass");
	Require(!hs::live::ValidPlayerBanReason(""), "empty ban reason must fail closed");
	Require(!hs::live::ValidPlayerBanReason(" \t "), "whitespace-only ban reason must fail closed");
	Require(!hs::live::ValidPlayerBanReason(std::string(201, 'x')), "oversized ban reason must fail closed");
	Require(!hs::live::ValidPlayerBanReason("reason\ncontinued"), "control characters in ban reason must fail closed");
	Require(!hs::live::ValidPlayerBanReason("reason\xC2\x85" "continued"), "Unicode controls in ban reason must fail closed");
	Require(!hs::live::ValidPlayerBanReason("\xE3\x80\x80"), "Unicode whitespace-only ban reason must fail closed");

	ZoneLimits zone_limits;
	auto zone_start = zone_limits.Acquire(1, ZoneLimits::Kind::Start, start);
	Require(bool(zone_start), "zone start should acquire the shared world slot");
	Require(!zone_limits.Acquire(2, ZoneLimits::Kind::Control, start), "restart must serialize with any start");
	zone_start.reset();
	auto zone_control = zone_limits.Acquire(2, ZoneLimits::Kind::Control, start);
	Require(bool(zone_control), "restart should acquire the shared world slot");
	Require(!zone_limits.Acquire(1, ZoneLimits::Kind::Start, start), "zone start must serialize with any restart");
	zone_control.reset();

	ZoneLimits zone_control_rate;
	for (int i = 0; i < 2; ++i) {
		auto lease = zone_control_rate.Acquire(7, ZoneLimits::Kind::Control, start);
		Require(bool(lease), "operator zone-control burst must allow two starts");
	}
	Require(!zone_control_rate.Acquire(7, ZoneLimits::Kind::Control, start), "operator zone-control burst must reject third start");
	Require(bool(zone_control_rate.Acquire(7, ZoneLimits::Kind::Control, start + std::chrono::seconds(1))),
	        "operator zone-control budget must refill at one per second");

	ZoneLimits zone_start_rate;
	{
		auto lease = zone_start_rate.Acquire(9, ZoneLimits::Kind::Start, start);
		Require(bool(lease), "operator start budget must allow its initial token");
	}
	Require(!zone_start_rate.Acquire(9, ZoneLimits::Kind::Start, start + std::chrono::seconds(4)),
	        "operator zone-start budget must wait five seconds");
	Require(bool(zone_start_rate.Acquire(9, ZoneLimits::Kind::Start, start + std::chrono::seconds(5))),
	        "operator zone-start budget must refill at one per five seconds");

	std::cout << "PASS player and zone operation limits and static result-message validation\n";
	return 0;
}
catch (const std::exception& e) {
	std::cerr << e.what() << '\n';
	return 1;
}
