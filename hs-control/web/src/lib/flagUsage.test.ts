import { expect, it } from 'vitest';
import { referenceChange, usageCounts } from './flagUsage';

const usage = { writable: true, snapshot: 'abc', rows: [
	{ table: 'spawn2', column: 'content_flags', count: 2 },
	{ table: 'spawn2', column: 'content_flags_disabled', count: 3 },
	{ table: 'items', column: 'content_flags', count: 7 },
] };
const before = { id: '1', flag_name: 'fall', enabled: '1', notes: 'Test' };
const replacement = { ...before, id: '2', flag_name: 'winter' };

it('distinguishes required and disabled references within each table', () => {
	expect(usageCounts(usage)).toEqual({ required: 9, disabled: 3, tables: 2 });
});

it('keeps the original snapshot and changes only the renamed token', () => {
	expect(referenceChange(usage, before, 'rename', 'spring', 'fall', '  test ', replacement))
		.toEqual({ action: 'rename', before, row: { ...before, flag_name: 'spring' }, reason: 'test', snapshot: 'abc' });
	expect(referenceChange(usage, before, 'remove', '', 'fall', 'test', replacement))
		.toEqual({ action: 'remove', before, row: before, reason: 'test', snapshot: 'abc' });
	expect(referenceChange(usage, before, 'replace', '', 'fall', 'test', replacement))
		.toEqual({ action: 'replace', before, row: before, reason: 'test', snapshot: 'abc', replacement });
});

it('requires a writable snapshot, exact source confirmation, reason and distinct replacement', () => {
	for (const invalid of [{ writable: false }, { snapshot: '' }, { rows: [] }])
		expect(referenceChange({ ...usage, ...invalid }, before, 'remove', '', 'fall', 'test')).toBeNull();
	expect(referenceChange(usage, before, 'replace', '', 'fall', 'test', before)).toBeNull();
	expect(referenceChange(usage, before, 'replace', '', 'fall', 'test')).toBeNull();
	expect(referenceChange(usage, before, 'remove', '', 'Fall', 'test')).toBeNull();
	expect(referenceChange(usage, before, 'remove', '', 'fall', ' ')).toBeNull();
	for (const token of ['Fall', 'fall', '', 'bad token'])
		expect(referenceChange(usage, before, 'rename', token, 'fall', 'test')).toBeNull();
});
