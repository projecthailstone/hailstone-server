import { describe, expect, it } from 'vitest';
import type { PolicyAnswer } from './api-types';
import { nameProblem, policyDelete, policyModel, policyPut, valueProblem } from './policy';

const judged = (entries: PolicyAnswer['current']['entries']) => ({ entries, ok: true, errors: [], warnings: [], client: '', client_bytes: 0, server: '' });

const answer: PolicyAnswer = {
	schema: {
		sections: [
			{ name: 'qol', keys: [{ name: 'npc_level', kind: 'boolean', server: false }, { name: 'auto_loot', kind: 'boolean', server: false }] },
			{ name: 'client', keys: [{ name: 'min_build', kind: 'version', server: true }] },
		],
		max_client_bytes: 16384,
		max_value_bytes: 8192,
	},
	current: judged([
		{ section: 'qol', name: 'npc_level', value: 'on', kind: 'boolean', server: false },
		{ section: 'zzz', name: 'mystery', value: '1', kind: '', server: false },
	]),
	after: judged([
		{ section: 'qol', name: 'npc_level', value: 'off', kind: 'boolean', server: false },
		{ section: 'qol', name: 'extra', value: 'x', kind: '', server: false },
	]),
	changeset: {
		id: 12,
		state: 'draft',
		rows: [
			{ table: 'hs_client_policy', key: { section: 'qol', name: 'npc_level' }, op: 'update', base_hash: 'h', before: null, after: null, seq: 1 },
			{ table: 'hs_client_policy', key: { section: 'qol', name: 'extra' }, op: 'insert', base_hash: null, before: null, after: null, seq: 2 },
			{ table: 'hs_client_policy', key: { section: 'zzz', name: 'mystery' }, op: 'delete', base_hash: 'h', before: null, after: null, seq: 3 },
		],
	},
};

describe('policy.ts (the Policy page)', () => {
	it('lists the schema in order, then unknown sections, with now and after', () => {
		const m = policyModel(answer);
		expect(m.map((s) => [s.name, s.known])).toEqual([
			['qol', true],
			['client', true],
			['zzz', false],
		]);
		const qol = m[0].lines;
		expect(qol.map((l) => l.name)).toEqual(['auto_loot', 'extra', 'npc_level']);
		const level = qol.find((l) => l.name === 'npc_level')!;
		expect(level).toMatchObject({ kind: 'boolean', known: true, now: 'on', after: 'off' });
		expect(level.drafted?.op).toBe('update');
		expect(qol.find((l) => l.name === 'auto_loot')).toMatchObject({ now: null, after: null, drafted: null });
		expect(qol.find((l) => l.name === 'extra')).toMatchObject({ known: false, now: null, after: 'x' });
		expect(m[1].lines[0]).toMatchObject({ name: 'min_build', server: true });
		expect(m[2].lines[0]).toMatchObject({ name: 'mystery', now: '1', after: null });
	});

	it('shows now as after without a draft', () => {
		const m = policyModel({ ...answer, after: undefined, changeset: undefined });
		expect(m[0].lines.find((l) => l.name === 'npc_level')).toMatchObject({ now: 'on', after: 'on', drafted: null });
		expect(m.map((s) => s.name)).toEqual(['qol', 'client', 'zzz']);
	});

	it('makes the change set rows of an edit', () => {
		expect(policyPut({ section: 'qol', name: 'npc_level', now: 'on' }, 'off')).toEqual({
			table: 'hs_client_policy',
			key: { section: 'qol', name: 'npc_level' },
			op: 'update',
			row: { value: 'off' },
			partial: true,
		});
		expect(policyPut({ section: 'qol', name: 'auto_loot', now: null }, 'on').op).toBe('insert');
		expect(policyDelete({ section: 'zzz', name: 'mystery' })).toEqual({ table: 'hs_client_policy', key: { section: 'zzz', name: 'mystery' }, op: 'delete' });
	});

	it('checks values and names before the put', () => {
		expect(valueProblem('on', 8192)).toBe('');
		expect(valueProblem('a\nb', 8192)).toBe('a value is one line');
		expect(valueProblem('é'.repeat(5), 9)).toBe('is 10 bytes, longer than 9');
		expect(nameProblem('npc_level')).toBe('');
		expect(nameProblem('NPC')).not.toBe('');
		expect(nameProblem('')).not.toBe('');
	});
});
