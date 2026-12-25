import { describe, expect, it } from 'vitest';
import {
	buffNote,
	buildPut,
	changedColumns,
	copyAsNew,
	defaultsOf,
	deletePut,
	editableColumns,
	fieldProblems,
	groupColumns,
	keyParam,
	parseKeyParam,
	refLink,
	staleBase,
	valuesOf,
} from './rowform';
import type { RowValues } from './api-types';
import { lootTable, npcTypes } from './testing';

const stored = { id: '7', name: 'a_guard', level: '10', loottable_id: '0', runspeed: '1.25', lastname: null, bodytype: 'humanoid', updated: '2026-12-01 00:00:00' };

describe('rowform.ts (the row form)', () => {
	it('groups the columns by the descriptor and keeps server columns apart', () => {
		const g = groupColumns(npcTypes());
		expect(g.map((x) => x.title)).toEqual(['Key', 'Name and search', 'References', 'Columns', 'Kept by the server']);
		expect(g[0].columns.map((c) => c.name)).toEqual(['id']);
		expect(g[1].columns.map((c) => c.name)).toEqual(['name']); // search's id is already the key
		expect(g[2].columns.map((c) => c.name)).toEqual(['loottable_id']);
		expect(g[3].columns.map((c) => c.name)).toEqual(['level', 'runspeed', 'lastname', 'bodytype']);
		expect(g[4]).toMatchObject({ readOnly: true });
		expect(g[4].columns.map((c) => c.name)).toEqual(['updated']);
		// every column once
		expect(g.flatMap((x) => x.columns).length).toBe(npcTypes().columns.length);
		expect(editableColumns(npcTypes()).map((c) => c.name)).not.toContain('updated');
	});

	it('starts a new row from the defaults, the key empty', () => {
		const v = defaultsOf(npcTypes());
		expect(v).toEqual({ id: '', name: '', level: '0', loottable_id: '0', runspeed: '0', lastname: null, bodytype: 'humanoid' });
		expect(fieldProblems(npcTypes(), v, 'insert')).toEqual({ id: 'the key needs a value' });
	});

	it('checks columns as you type', () => {
		const t = npcTypes();
		const v = valuesOf(t, stored);
		expect(v).not.toHaveProperty('updated');
		expect(fieldProblems(t, v, 'update')).toEqual({});
		expect(fieldProblems(t, { ...v, level: '300' }, 'update')).toEqual({ level: '300 is above 255' });
		expect(fieldProblems(t, { ...v, runspeed: 'fast' }, 'update')).toEqual({ runspeed: "'fast' is not a number" });
		expect(fieldProblems(t, { ...v, name: null }, 'update')).toEqual({ name: 'must not be NULL' });
		expect(fieldProblems(t, { ...v, lastname: null }, 'update')).toEqual({});
		expect(fieldProblems(t, { ...v, bodytype: 'dragon' }, 'update').bodytype).toContain("'dragon' is not one of");
	});

	it('sends an update as the changed columns only, with its base', () => {
		const t = npcTypes();
		const original = valuesOf(t, stored);
		const values = { ...original, name: 'a_captain', level: '12' };
		expect(changedColumns(t, original, values)).toEqual(['name', 'level']);
		const b = buildPut(t, 'update', values, { original, baseHash: 'ab'.repeat(32) });
		expect(b).toEqual({
			ok: true,
			put: { table: 'npc_types', key: { id: '7' }, op: 'update', row: { name: 'a_captain', level: '12' }, partial: true, base_hash: 'ab'.repeat(32) },
		});
		// NULL is a value too
		const n = buildPut(t, 'update', { ...original, lastname: 'Bob' }, { original });
		expect(n.ok && n.put.row).toEqual({ lastname: 'Bob' });
		expect(n.ok && 'base_hash' in n.put).toBe(false);
	});

	it('refuses what the server would refuse', () => {
		const t = npcTypes();
		const original = valuesOf(t, stored);
		expect(buildPut(t, 'update', original, { original })).toEqual({ ok: false, error: 'nothing changed' });
		const bad = buildPut(t, 'update', { ...original, level: '-1' }, { original });
		expect(bad.ok).toBe(false);
		expect(!bad.ok && bad.problems).toEqual({ level: '-1 is below 0' });
		const rekey = buildPut(t, 'update', { ...original, id: '8' }, { original });
		expect(!rekey.ok && rekey.error).toContain('the key (id) cannot change');
		expect(buildPut(t, 'update', original, {})).toEqual({ ok: false, error: 'the row to update was not read' });
		const ro = buildPut({ ...t, editable: false, read_only_why: 'registry' }, 'update', { ...original, level: '1' }, { original });
		expect(ro).toEqual({ ok: false, error: 'npc_types is read-only: registry' });
	});

	it('sends an insert as every editable column, keyed by the form', () => {
		const t = npcTypes();
		const v: RowValues = { ...copyAsNew(t, stored), id: '9001' };
		expect(v.name).toBe('a_guard');
		const b = buildPut(t, 'insert', v);
		expect(b.ok).toBe(true);
		if (!b.ok) return;
		expect(b.put.op).toBe('insert');
		expect(b.put.key).toEqual({ id: '9001' });
		expect(Object.keys(b.put.row ?? {}).sort()).toEqual(['bodytype', 'id', 'lastname', 'level', 'loottable_id', 'name', 'runspeed']);
		expect(b.put.partial).toBe(true);
	});

	it('makes deletes, reference links and keys for the address', () => {
		const t = npcTypes();
		expect(deletePut(t, { id: '7' }, 'h')).toEqual({ table: 'npc_types', key: { id: '7' }, op: 'delete', base_hash: 'h' });
		const ref = t.refs[0];
		const tables = [t, lootTable()];
		expect(refLink(ref, '0', tables)).toBeNull(); // 0 is none
		expect(refLink(ref, '', tables)).toBeNull();
		expect(refLink(ref, '55', tables)).toEqual({ table: 'loottable', key: { id: '55' } });
		// a target that is not the whole key: the target table filtered on it
		expect(refLink({ column: 'item', table: 'lootdrop_entries', target: 'item_id', zero_is_none: false }, '5', tables)).toEqual({
			table: 'lootdrop_entries',
			filters: { item_id: '5' },
		});
		expect(refLink({ column: 'zone_id_list', table: 'zone', target: 'zoneidnumber', zero_is_none: true, list_separator: '|' }, '1|2', tables)).toBeNull();
		expect(parseKeyParam(t, keyParam({ id: '7' }))).toEqual({ id: '7' });
		expect(parseKeyParam(t, '{"id":7}')).toEqual({ id: '7' });
		expect(parseKeyParam(t, '{"name":"x"}')).toBeNull();
		expect(parseKeyParam(t, 'not json')).toBeNull();
		expect(parseKeyParam(null, '[1]')).toBeNull();
	});

	it('flags spells as affecting running buffs', () => {
		expect(buffNote({ ...npcTypes(), name: 'spells_new' })).toContain('running buffs');
		expect(buffNote(npcTypes())).toBe('');
	});

	it('offers "Rebase my edits" only for a stale base_hash on an update', () => {
		expect(staleBase('update', 'conflict', 'npc_types {"id":"7"} changed since it was read (base_hash differs)')).toBe(true);
		// an insert whose key exists, a missing row, a draft no longer editable: plain errors
		expect(staleBase('insert', 'conflict', 'npc_types {"id":"7"} already exists: update it')).toBe(false);
		expect(staleBase('update', 'conflict', 'npc_types {"id":"7"} does not exist')).toBe(false);
		expect(staleBase('update', 'conflict', 'change set 4 is submitted: only a draft is edited')).toBe(false);
		expect(staleBase('update', 'not_editable', 'changed since it was read (base_hash differs)')).toBe(false);
	});
});
