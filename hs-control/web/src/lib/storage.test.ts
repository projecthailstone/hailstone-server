import { expect, it } from 'vitest';
import { achievementTabs, mercenaryTabs, storageCell, storageHeading, sameCharacter, storageTabs, storageTime, validCharacter } from './storage';

const player = { name: 'Finch', id: '41' };

it('accepts exact character names and canonical positive uint32 IDs', () => {
	for (const query of ['Finch', 'X'.repeat(64), '1', '4294967295']) expect(validCharacter(query)).toBe(true);
	for (const query of ['', '0', '041', '-1', '4294967296', 'a1', 'X'.repeat(65)]) expect(validCharacter(query)).toBe(false);
});

it('resolves case-insensitive names and pins both ID and name across tabs and pages', () => {
	expect(sameCharacter(player, 'finch', null)).toBe(true);
	expect(sameCharacter(player, '41', null)).toBe(true);
	expect(sameCharacter(player, '42', null)).toBe(false);
	expect(sameCharacter(player, 'Wren', null)).toBe(false);
	expect(sameCharacter(player, '41', player)).toBe(true);
	expect(sameCharacter({ ...player, id: '42' }, '41', player)).toBe(false);
	expect(sameCharacter({ ...player, name: 'Wren' }, '41', player)).toBe(false);
});

it('limits mail display to metadata and renders seconds in UTC', () => {
	expect(storageTabs.find(tab => tab.mode === 'mail')?.keys).toEqual(['id', 'time', 'status']);
	expect(storageTime('1700000000')).toBe('2023-11-14 22:13:20');
	expect(storageTime('')).toBe('Unknown');
});

it('distinguishes completion timestamps and progress flags and keeps large IDs exact', () => {
	const [completed, progress] = achievementTabs;
	expect(storageHeading(completed, 'completed')).toBe('Completed (UTC)');
	expect(storageHeading(progress, 'completed')).toBe('Completed');
	expect(storageCell('completed', 'completed', '1700000000')).toBe('2023-11-14 22:13:20');
	expect(storageCell('progress', 'completed', '1')).toBe('Yes (1)');
	expect(storageCell('progress', 'completed', '0')).toBe('No (0)');
	expect(storageCell('rewards', 'granted', '0')).toBe('—');
	expect(storageCell('pending', 'id', '18446744073709551615')).toBe('18446744073709551615');
	expect(storageCell('progress', 'count', '9007199254740993')).toBe('9007199254740993');
});

it('labels stored codes by table while leaving mail and unknown codes intact', () => {
	expect(storageCell('rewards', 'status', '2')).toBe('Delivery failed (2)');
	expect(storageCell('selections', 'status', '2')).toBe('Retryable failure (2)');
	expect(storageCell('selections', 'status', '3')).toBe('Ambiguous delivery (3)');
	expect(storageCell('pending', 'status', '2')).toBe('Processing (2)');
	expect(storageCell('pending', 'status', '9')).toBe('Unknown (9)');
	expect(storageCell('pending', 'operation', '1')).toBe('Complete (1)');
	expect(storageCell('progress', 'type', '2')).toBe('Optional (2)');
	expect(storageCell('mail', 'status', '2')).toBe('2');
});

it('distinguishes mercenary and buff IDs and exposes only saved roster, model and buff fields', () => {
	const [roster, model, buffs] = mercenaryTabs;
	expect(storageHeading(roster, 'id')).toBe('Mercenary ID');
	expect(storageHeading(model, 'id')).toBe('Mercenary ID');
	expect(storageHeading(buffs, 'id')).toBe('Buff ID');
	expect(storageHeading(buffs, 'merc')).toBe('Mercenary ID');
	expect(model.keys).toContain('hairColor');
	expect(buffs.keys).toContain('spellName');
	expect(storageCell(roster.mode, 'timer', '60000')).toBe('60000');
	expect(storageCell(roster.mode, 'stance', '2')).toBe('Balanced (2)');
	expect(storageCell(roster.mode, 'suspended', '0')).toBe('No (0)');
	expect(storageCell(buffs.mode, 'persistent', '1')).toBe('Yes (1)');
});

it('shows alternate currency IDs and amounts without rounding', () => {
	const tab = storageTabs.find(t => t.mode === 'currency')!;
	expect(tab.keys).toEqual(['currency', 'amount']);
	expect(storageHeading(tab, 'currency')).toBe('Currency ID');
	expect(storageCell(tab.mode, 'amount', '9007199254740993')).toBe('9007199254740993');
});
