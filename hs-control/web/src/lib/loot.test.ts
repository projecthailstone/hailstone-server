import { expect, it, vi } from 'vitest';
import { parseHash } from './router';
import {
	lockedDrop, lockedItem, lockedLink, lockedTable, lootDefaults, lootFilters, lootPlan, lootProblems, lootTerm, stageLoot, validateLoot,
	type LootTable,
} from './loot';

function fixture(): LootTable {
	return {
		id: '21', globals: '0',
		loottable: { id: '21', name: 'Winter', mincash: '1', maxcash: '50', content_flags: 'winter' },
		npcs: [{ id: '7', name: 'Guard', level: '9', race: '3' }],
		drops: [{
			entry: { loottable_id: '21', lootdrop_id: '32', probability: '0', multiplier: '2' },
			lootdrop: { id: '32', name: 'Supplies', content_flags: null }, uses: '2',
			items: [{ entry: { lootdrop_id: '32', item_id: '40', chance: '150', npc_min_level: '50' },
				name: 'Compass', icon: '8' }],
		}],
	};
}

it('round trips selection and validates UTF-8 terms and row identity', () => {
	expect(parseHash('#/loot?id=21')).toMatchObject({ name: 'loot', query: { id: '21' } });
	expect(lootTerm('  winter ')).toBe('winter');
	expect(lootTerm('4294967295')).toBe('4294967295');
	expect(() => lootTerm('2147483648', true)).toThrow();
	expect(() => lootTerm('é'.repeat(41))).toThrow();
	const table = fixture();
	expect(() => validateLoot(table, '22')).toThrow();
	table.drops[0].items[0].entry.lootdrop_id = '33';
	expect(() => validateLoot(table, '21')).toThrow();
	expect(lootFilters(table.loottable)).toContain('winter');
});

it('accepts weighted chances and unbounded maxima while validating probability and level order', () => {
	const row = { item_id: '12', lootdrop_id: '77', chance: '150.01', trivial_min_level: '32', trivial_max_level: '0' };
	expect(lootProblems('lootdrop_entries', row)).toEqual({});
	expect(lootProblems('lootdrop_entries', { ...row, chance: '1e17', trivial_max_level: '10' })).toHaveProperty('chance');
	expect(lootProblems('lootdrop_entries', { ...row, trivial_max_level: '10' })).toHaveProperty('trivial_max_level');
	expect(lootProblems('loottable_entries', { lootdrop_id: '7', loottable_id: '8', probability: '101' })).toHaveProperty('probability');
	expect(lootDefaults('lootdrop_entries', { item_charges: '' }, { lootdrop_id: '7' }))
		.toMatchObject({ lootdrop_id: '7', chance: '10', item_charges: '1' });
});

it('keeps invalid published charges and missing item links out of drop changes', () => {
	const table = fixture();
	const drop = table.drops[0];
	drop.uses = '1';
	const item = drop.items[0];
	item.entry.item_charges = '32767';
	expect(lockedDrop(drop)).toBe(false);
	item.entry.item_charges = '32768';
	expect(lootProblems('lootdrop_entries', item.entry)).toHaveProperty('item_charges');
	expect(lockedItem(drop, item)).toBe(true);
	expect(() => lootPlan(table, { op: 'Clone drop', source: '32' }, '33', 'Copy')).toThrow(/read-only/);
	item.entry.item_charges = '1';
	item.name = null;
	expect(() => lootPlan(table, { op: 'Delete drop', source: '32' })).toThrow(/read-only/);
	expect(lockedLink(drop)).toBe(false);
	expect(lootPlan(table, { op: 'Unlink drop', source: '32' }).changes).toHaveLength(1);
});

it('allows inspecting orphaned links and prevents deleting or cloning them', () => {
	const table = fixture();
	const drop = table.drops[0];
	drop.lootdrop = null;
	expect(validateLoot(table, '21')).toBe(table);
	expect(lockedTable(table)).toBe(true);
	expect(lockedItem(drop, drop.items[0])).toBe(true);
	expect(() => lootPlan(table, { op: 'Remove table' })).toThrow(/read-only/);
	expect(() => lootPlan(table, { op: 'Unlink drop', source: '32' })).toThrow(/read-only/);
	expect(() => lootPlan(table, { op: 'Clone table' }, '22', 'Copy')).toThrow(/read-only/);
	drop.lootdrop = { id: '32', name: '' };
	drop.items = [];
	expect(lockedDrop(drop)).toBe(false);
	drop.entry.probability = '101';
	expect(lockedLink(drop)).toBe(true);
	table.drops = [];
	expect(lockedTable(table)).toBe(false);
});

it('clones table links only and clones drop items with restrictions and zero probability intact', () => {
	const table = fixture();
	const clone = lootPlan(table, { op: 'Clone table' }, '22', 'Summer');
	expect(clone.changes.map(c => c.put.table)).toEqual(['loottable', 'loottable_entries']);
	expect(clone.changes[1].put.key).toEqual({ loottable_id: '22', lootdrop_id: '32' });
	const copy = lootPlan(table, { op: 'Clone drop', source: '32' }, '33', 'Rations');
	expect(copy.changes[1].put.row).toMatchObject({ loottable_id: '21', lootdrop_id: '33', probability: '0' });
	expect(copy.changes[2].put.row).toEqual({ lootdrop_id: '33', item_id: '40', chance: '150', npc_min_level: '50' });
	expect(table).toEqual(fixture());
});

it('guards shared drops, keeps drop masters when unlinking and protects global loot', () => {
	const table = fixture();
	expect(() => lootPlan(table, { op: 'Delete drop', source: '32' })).toThrow(/Shared/);
	expect(lootPlan(table, { op: 'Unlink drop', source: '32' }).changes.map(c => c.put.table)).toEqual(['loottable_entries']);
	table.drops[0].uses = '1';
	expect(lootPlan(table, { op: 'Delete drop', source: '32' }).changes.map(c => c.put.table))
		.toEqual(['loottable_entries', 'lootdrop_entries', 'lootdrop']);
	const remove = lootPlan(table, { op: 'Remove table' });
	expect(remove.changes.map(c => c.put.table)).toEqual(['npc_types', 'loottable_entries', 'loottable']);
	expect(remove.changes[0].put.row).toEqual({ loottable_id: '0' });
	table.globals = '1';
	expect(() => lootPlan(table, { op: 'Remove table' })).toThrow(/global/);
});

it('prevents duplicate item and drop links and stages new records separately', () => {
	const choice = { id: '40', name: 'Compass', uses: '1', icon: '8' };
	const table = fixture();
	const item = { op: 'Add item', source: '32' } as const;
	expect(() => lootPlan(table, item, '', '', choice)).toThrow(/already/);
	expect(() => lootPlan(table, { op: 'Link drop' }, '', '', { ...choice, id: '32' })).toThrow(/already/);
	expect(lootPlan(table, item, '', '', { ...choice, id: '41' }).changes[0].put.row)
		.toMatchObject({ lootdrop_id: '32', item_id: '41', chance: '10', multiplier: '1', item_charges: '1' });
	expect(lootPlan(table, { op: 'Add drop' }, '90', 'Supplies').changes.map(c => c.put.table))
		.toEqual(['lootdrop', 'loottable_entries']);
});

it('checks the live table and owner before opening a draft and reports partial failures', async () => {
	const table = fixture();
	const plan = lootPlan(table, { op: 'Remove table' });
	const api = {
		call: vi.fn().mockResolvedValueOnce({ ...table, globals: '1' }).mockResolvedValue(table),
		contentRow: vi.fn().mockResolvedValueOnce({ editable: true, base_hash: 'a', row: { id: '7', loottable_id: '99' } }),
		createChangeset: vi.fn().mockResolvedValue({ id: 16 }),
		putRow: vi.fn().mockResolvedValueOnce({}).mockRejectedValueOnce(new Error('Offline')),
	};
	const progress = vi.fn();
	const stage = () => stageLoot(api, table, plan, progress, () => false);
	await expect(stage()).rejects.toThrow(/changed/);
	await expect(stage()).rejects.toThrow(/changed/);
	expect(api.createChangeset).not.toHaveBeenCalled();
	for (const change of plan.changes) api.contentRow.mockResolvedValueOnce({ editable: true, base_hash: 'b', row: change.before });
	await expect(stage()).rejects.toThrow(/Offline/);
	expect(api.putRow).toHaveBeenCalledTimes(2);
	expect(api.putRow).toHaveBeenCalledWith(16, { ...plan.changes[0].put, base_hash: 'b' });
	expect(progress).toHaveBeenLastCalledWith(16, 1);
});
