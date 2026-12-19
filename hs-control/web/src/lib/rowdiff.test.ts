import { describe, expect, it } from 'vitest';
import { conflictOf, diffSummary, insertAsUpdatePut, rebasePut, rebaseRow, rowDiff } from './rowdiff';
import { npcTypes } from './testing';

const before = { id: '7', name: 'a_guard', level: '10', runspeed: '1.25', lastname: null };
const after = { id: '7', name: 'a_captain', level: '10', runspeed: '1.25', lastname: 'Bob' };

describe('rowdiff.ts (the diff view)', () => {
	it('shows an update as its changed columns, in the descriptor order', () => {
		const d = rowDiff('update', before, after, { columns: npcTypes().columns });
		expect(d.map((c) => [c.column, c.before, c.after])).toEqual([
			['name', 'a_guard', 'a_captain'],
			['lastname', null, 'Bob'],
		]);
		expect(d.every((c) => c.changed)).toBe(true);
		const all = rowDiff('update', before, after, { all: true, columns: npcTypes().columns });
		expect(all.map((c) => c.column)).toEqual(['id', 'name', 'level', 'runspeed', 'lastname']);
		expect(all.filter((c) => !c.changed).map((c) => c.column)).toEqual(['id', 'level', 'runspeed']);
	});

	it('shows an insert and a delete as whole rows', () => {
		const ins = rowDiff('insert', null, after);
		expect(ins).toHaveLength(5);
		expect(ins.every((c) => c.before === null && c.changed)).toBe(true);
		const del = rowDiff('delete', before, null);
		expect(del.every((c) => c.after === null && c.changed)).toBe(true);
		expect(del.find((c) => c.column === 'name')?.before).toBe('a_guard');
	});

	it('is order-stable without a descriptor (columns by name)', () => {
		expect(rowDiff('update', { b: '1', a: '1' }, { b: '2', a: '2' }).map((c) => c.column)).toEqual(['a', 'b']);
	});

	it('diffs long text by line', () => {
		const a = { id: '1', description: 'line one\nline two\nline three' };
		const b = { id: '1', description: 'line one\nline 2\nline three' };
		const [cell] = rowDiff('update', a, b);
		expect(cell.long).toBe(true);
		expect(cell.lines?.filter((l) => l.kind !== 'same').map((l) => `${l.kind}:${l.text}`)).toEqual(['del:line two', 'add:line 2']);
		// a short value is not long; a text column from the descriptor is, even when short
		expect(rowDiff('update', before, after)[0].long).toBe(false);
		expect(rowDiff('update', before, after, { columns: npcTypes().columns })[0].long).toBe(true);
	});

	it('summarises a row', () => {
		expect(diffSummary({ op: 'update', before, after })).toBe('2 of 5 columns changed');
		expect(diffSummary({ op: 'insert', before: null, after })).toBe('new row, 5 columns');
		expect(diffSummary({ op: 'delete', before, after: null })).toBe('deleted row');
	});
});

describe('rowdiff.ts (conflicts)', () => {
	const base = { id: '7', name: 'a_guard', level: '10', runspeed: '1.25', hp: '100' };

	it('takes theirs and reapplies mine column by column', () => {
		const mine = { ...base, name: 'a_captain', hp: '150' };
		const theirs = { ...base, level: '12', hp: '200', updated: 'kept by the server' };
		const r = rebaseRow(base, mine, theirs);
		expect(r.row).toEqual({ id: '7', name: 'a_captain', level: '12', runspeed: '1.25', hp: '150' });
		expect(r.mine.sort()).toEqual(['hp', 'name']);
		expect(r.theirs).toEqual(['level']);
		expect(r.clashes).toEqual([{ column: 'hp', base: '100', mine: '150', theirs: '200' }]);
		expect(r.row).not.toHaveProperty('updated'); // only the draft's columns
	});

	it('has no clash when both made the same change', () => {
		const r = rebaseRow(base, { ...base, level: '12' }, { ...base, level: '12' });
		expect(r.clashes).toEqual([]);
		expect(r.row.level).toBe('12');
	});

	it('builds the rebase put for an update and a delete', () => {
		const merged = rebaseRow(base, { ...base, name: 'x' }, { ...base, level: '12' });
		const put = rebasePut({ table: 'npc_types', key: { id: '7' }, op: 'update' }, 'c'.repeat(64), merged, ['id']);
		expect(put).toEqual({
			table: 'npc_types',
			key: { id: '7' },
			op: 'update',
			base_hash: 'c'.repeat(64),
			row: { id: '7', name: 'x', level: '12', runspeed: '1.25', hp: '100' },
			partial: true,
			rebase: true,
		});
		expect(rebasePut({ table: 'npc_types', key: { id: '7' }, op: 'delete' }, 'd', null, ['id'])).toEqual({
			table: 'npc_types',
			key: { id: '7' },
			op: 'delete',
			base_hash: 'd',
			rebase: true,
		});
	});

	it('makes a drafted insert an update of the row that now has its key in one put', () => {
		const put = insertAsUpdatePut({ table: 'npc_types', key: { id: '7' }, after }, 'e'.repeat(64), ['id']);
		expect(put).toEqual({
			table: 'npc_types',
			key: { id: '7' },
			op: 'update',
			base_hash: 'e'.repeat(64),
			row: after,
			partial: true,
			rebase: true,
		});
	});

	it('finds a row in the validation conflicts by table and key', () => {
		const conflicts = [{ table: 'npc_types', key: { id: '7' }, op: 'update', why: 'changed since it was drafted' }];
		expect(conflictOf(conflicts, { table: 'npc_types', key: { id: '7' } })).toBe('changed since it was drafted');
		expect(conflictOf(conflicts, { table: 'npc_types', key: { id: '8' } })).toBe('');
		expect(conflictOf(conflicts, { table: 'spawn2', key: { id: '7' } })).toBe('');
		expect(conflictOf(undefined, { table: 'npc_types', key: { id: '7' } })).toBe('');
	});
});
