export type InventorySlotItem = { parent_index: number; slot: number; bag_slot?: number; item_id: number };
export const PLAYER_MOVE_SLOT_BEGIN = 0;
export const PLAYER_MOVE_SLOT_END = 32;
export const PLAYER_CURSOR_SLOT = 33;
export const PLAYER_GENERAL_BAG_SLOT_BEGIN = 251;
export const PLAYER_GENERAL_BAG_PARENT_BEGIN = 23;
export const PLAYER_BAG_SLOT_COUNT = 10;
export const PLAYER_GENERAL_BAG_SLOT_END = PLAYER_GENERAL_BAG_SLOT_BEGIN +
	(PLAYER_MOVE_SLOT_END - PLAYER_GENERAL_BAG_PARENT_BEGIN + 1) * PLAYER_BAG_SLOT_COUNT - 1;

export function generalBagChildSlot(parentSlot: number, bagSlot: number): number | undefined {
	if (!Number.isInteger(parentSlot) || parentSlot < PLAYER_GENERAL_BAG_PARENT_BEGIN || parentSlot > PLAYER_MOVE_SLOT_END ||
		!Number.isInteger(bagSlot) || bagSlot < 0 || bagSlot >= PLAYER_BAG_SLOT_COUNT) return undefined;
	return PLAYER_GENERAL_BAG_SLOT_BEGIN + (parentSlot - PLAYER_GENERAL_BAG_PARENT_BEGIN) * PLAYER_BAG_SLOT_COUNT + bagSlot;
}

export function generalBagParentSlot(childSlot: number): number | undefined {
	if (!Number.isInteger(childSlot) || childSlot < PLAYER_GENERAL_BAG_SLOT_BEGIN || childSlot > PLAYER_GENERAL_BAG_SLOT_END) return undefined;
	return PLAYER_GENERAL_BAG_PARENT_BEGIN + Math.floor((childSlot - PLAYER_GENERAL_BAG_SLOT_BEGIN) / PLAYER_BAG_SLOT_COUNT);
}

export function generalBagChildIndex(childSlot: number): number | undefined {
	if (!Number.isInteger(childSlot) || childSlot < PLAYER_GENERAL_BAG_SLOT_BEGIN || childSlot > PLAYER_GENERAL_BAG_SLOT_END) return undefined;
	return (childSlot - PLAYER_GENERAL_BAG_SLOT_BEGIN) % PLAYER_BAG_SLOT_COUNT;
}

export function playerInventorySlotEnabled(slot: number, possessionsMask?: string): boolean {
	if (!Number.isInteger(slot)) return false;
	let parentSlot = slot;
	if (slot >= PLAYER_GENERAL_BAG_SLOT_BEGIN && slot <= PLAYER_GENERAL_BAG_SLOT_END) {
		parentSlot = PLAYER_GENERAL_BAG_PARENT_BEGIN + Math.floor((slot - PLAYER_GENERAL_BAG_SLOT_BEGIN) / PLAYER_BAG_SLOT_COUNT);
	} else if (slot < PLAYER_MOVE_SLOT_BEGIN || slot > PLAYER_CURSOR_SLOT) return false;
	if (!possessionsMask) return true;
	try { return (BigInt(possessionsMask) & (1n << BigInt(parentSlot))) !== 0n; }
	catch { return true; }
}

export function playerInventoryEditSlot(slot: number, possessionsMask?: string): boolean {
	return playerInventorySlotEnabled(slot, possessionsMask);
}

export function playerInventoryItemEditable(slot: number, cursorLocked: boolean, selectedItemIsBag = false, possessionsMask?: string): boolean {
	return playerInventoryEditSlot(slot, possessionsMask) && (slot !== PLAYER_CURSOR_SLOT || (!cursorLocked && !selectedItemIsBag));
}

// A truncated snapshot can prove a destination is occupied when its row is
// present, but cannot prove that an omitted destination is empty.
export function expectedMoveItemId(
	items: readonly InventorySlotItem[],
	slot: number,
	truncated: boolean,
): number | undefined {
	// Bag contents are reported with the parent's slot and their position inside it.
	const parentSlot = generalBagParentSlot(slot);
	const item = items.find(candidate => parentSlot === undefined
		? candidate.parent_index === -1 && candidate.slot === slot
		: candidate.parent_index >= 0 && candidate.slot === parentSlot && candidate.bag_slot === generalBagChildIndex(slot));
	if (!item && truncated) return undefined;
	return item?.item_id ?? 0;
}
