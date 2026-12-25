import { describe, expect, it } from 'vitest';
import { expectedMoveItemId, generalBagChildIndex, generalBagChildSlot, generalBagParentSlot, playerInventoryEditSlot, playerInventoryItemEditable, playerInventorySlotEnabled, PLAYER_CURSOR_SLOT, PLAYER_GENERAL_BAG_SLOT_BEGIN } from './liveInventory';

describe('expectedMoveItemId', () => {
	const rows = [
		{ parent_index: -1, slot: 22, item_id: 1001 },
		{ parent_index: 0, slot: 22, item_id: 1002 },
	];

	it('returns the top-level item ID for an occupied slot', () => {
		expect(expectedMoveItemId(rows, 22, true)).toBe(1001);
	});

	it('finds bag contents by public child slot', () => {
		const bagged = [{ parent_index: -1, slot: 23, item_id: 2001 }, { parent_index: 0, slot: 23, bag_slot: 2, item_id: 2002 }];
		expect(expectedMoveItemId(bagged, 253, false)).toBe(2002);
		expect(expectedMoveItemId(bagged, 251, false)).toBe(0);
		expect(expectedMoveItemId(bagged, 251, true)).toBeUndefined();
	});

	it('returns zero for an empty slot in a complete snapshot', () => {
		expect(expectedMoveItemId(rows, 23, false)).toBe(0);
	});

	it('does not claim an omitted slot is empty in a truncated snapshot', () => {
		expect(expectedMoveItemId(rows, 23, true)).toBeUndefined();
	});
});

describe('playerInventoryEditSlot', () => {
	it('allows carried, cursor-front and general bag child slots', () => {
		expect(playerInventoryEditSlot(32)).toBe(true);
		expect(playerInventoryEditSlot(PLAYER_CURSOR_SLOT)).toBe(true);
		expect(playerInventoryEditSlot(PLAYER_GENERAL_BAG_SLOT_BEGIN)).toBe(true);
		expect(playerInventoryEditSlot(350)).toBe(true);
	});

	it('excludes cursor bag contents and bank or invalid slots', () => {
		expect(playerInventoryEditSlot(34)).toBe(false);
		expect(playerInventoryEditSlot(351)).toBe(false);
		expect(playerInventoryEditSlot(1000)).toBe(false);
		expect(playerInventoryEditSlot(-1)).toBe(false);
	});

	it('maps top-level general bag children to RoF2 slots', () => {
		expect(generalBagChildSlot(23, 0)).toBe(251);
		expect(generalBagChildSlot(32, 9)).toBe(350);
		expect(generalBagParentSlot(251)).toBe(23);
		expect(generalBagParentSlot(350)).toBe(32);
		expect(generalBagChildIndex(259)).toBe(8);
		expect(generalBagChildIndex(350)).toBe(9);
		expect(generalBagParentSlot(250)).toBeUndefined();
		expect(generalBagChildSlot(22, 0)).toBeUndefined();
		expect(generalBagChildSlot(23, 10)).toBeUndefined();
	});
});

describe('playerInventoryItemEditable', () => {
	it('applies the cursor queue and cursor bag restrictions', () => {
		expect(playerInventoryItemEditable(PLAYER_CURSOR_SLOT, false, false)).toBe(true);
		expect(playerInventoryItemEditable(PLAYER_CURSOR_SLOT, true, false)).toBe(false);
		expect(playerInventoryItemEditable(PLAYER_CURSOR_SLOT, false, true)).toBe(false);
		expect(playerInventoryItemEditable(23, true, true)).toBe(true);
	});

	it('applies the possessions mask to parent slots and their bag children', () => {
		const mask = ((1n << 23n) | (1n << 33n)).toString();
		expect(playerInventorySlotEnabled(23, mask)).toBe(true);
		expect(playerInventorySlotEnabled(251, mask)).toBe(true);
		expect(playerInventorySlotEnabled(260, mask)).toBe(true);
		expect(playerInventorySlotEnabled(24, mask)).toBe(false);
		expect(playerInventorySlotEnabled(261, mask)).toBe(false);
		expect(playerInventorySlotEnabled(PLAYER_CURSOR_SLOT, mask)).toBe(true);
		expect(playerInventoryEditSlot(261, mask)).toBe(false);
		expect(playerInventoryItemEditable(261, false, false, mask)).toBe(false);
	});
});
