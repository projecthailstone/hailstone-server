import { expect, it } from 'vitest';
import { catalogPageSize, catalogProblem, catalogRows, worldStatus, type RuleCatalog } from './storedRules';

const page: RuleCatalog = {
	sets: ['0', '12'],
	rows: [
		{ id: '0', name: 'Zone:Test', type: 'int', value: '0', notes: 'Default zone count', notesHidden: false },
		{ id: '12', name: 'Zone:Test', type: 'int', value: null, notes: 'Excluded text', notesHidden: true },
	],
	more: false,
};

it('accepts literal search text and checks the UTF-8 and ruleset boundaries', () => {
	for (const set of ['', '0', '255']) expect(catalogProblem('%_é' + 'é'.repeat(38), set)).toBe('');
	for (const set of ['00', '025', '256', '-1', '2.5']) expect(catalogProblem('', set)).toBeTruthy();
	for (const query of ['é'.repeat(41), 'zone\t', '\x7f']) expect(catalogProblem(query, '')).toBeTruthy();
});

it('keeps world scope distinct from unavailable runtime status, even for ID zero', () => {
	expect(worldStatus('0', 0)).toBe('Active in world');
	expect(worldStatus('12', 0)).toBe('Inactive in world');
	expect(worldStatus('0')).toBe('Unknown');
});

it('separates identical names by ruleset and never exposes withheld notes', () => {
	const rows = catalogRows(page, '');
	expect(rows[0]).toMatchObject({ id: '0', value: '0', notes: 'Default zone count' });
	expect(rows[1]).toMatchObject({ id: '12', value: 'Hidden', notes: 'Hidden' });
	expect(JSON.stringify(rows)).not.toContain('Excluded text');
	expect(catalogRows({ ...page, rows: [{ ...page.rows[0], notes: '' }] }, '0')[0].notes).toBe('—');
});

it('keeps stored boolean representations available for compare-and-swap editing', () => {
	const rows = catalogRows({ ...page, rows: [
		{ id: '12', name: 'Zone:Enabled', type: 'bool', value: '0', notes: '', notesHidden: false },
	] }, '');
	expect(rows[0]).toMatchObject({ id: '12', type: 'bool', value: '0' });
});

it('shows a compiled string rule for editing while retaining UTF-8 values', () => {
	const rows = catalogRows({ ...page, rows: [
		{ id: '12', name: 'World:MOTD', type: 'string', value: 'Welcome|traveler', notes: '', notesHidden: false },
	] }, '');
	expect(rows[0]).toMatchObject({ id: '12', type: 'string', value: 'Welcome|traveler' });
});

it('rejects mismatched selections, unrecognized types and oversized responses', () => {
	expect(() => catalogRows(page, '0')).toThrow();
	expect(() => catalogRows({ ...page, sets: ['256'] }, '')).toThrow();
	expect(() => catalogRows({ ...page, rows: [{ ...page.rows[0], type: 'custom' as never }] }, '')).toThrow();
	expect(() => catalogRows({ ...page, rows: Array(catalogPageSize + 1).fill(page.rows[0]) }, '')).toThrow();
});
