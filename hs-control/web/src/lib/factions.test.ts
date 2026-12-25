import { expect, it, vi } from 'vitest';
import { parseHash } from './router';
import {
	assignmentPage, boundsPreview, checkDetail, editorModel, factionPlan, queryFor, referenced, stageFaction, toggleAssignments,
	targets, updates, type Faction,
} from './factions';

function player(): Faction {
	return {
		row: { id: '31', name: 'Gate', base: '-50' }, primaryName: '', tasks: [],
		counts: { modifiers: '1', primary: '0', standings: '0', items: '0', tasks: '0', associations: '0' },
		base: { client_faction_id: '31', min: '-100', max: '50', unk_hero1: '1', unk_hero2: null, unk_hero3: '3' },
		modifiers: [{ id: '71', faction_id: '31', mod_name: 'r128', mod: '10' }],
	};
}

function npc(): Faction {
	return {
		row: { id: '601', name: 'Gate keepers', primaryfaction: '31', ignore_primary_assist: '0' }, primaryName: 'Gate',
		counts: { entries: '1', npcs: '1', tasks: '0' }, tasks: [],
		npcs: [{ id: '7', name: 'Guard', level: '20', class: '1', race: '1' }],
		entries: [{ row: { npc_faction_id: '601', faction_id: '31', value: '-5', npc_value: '-1', temp: '2' }, name: 'Gate' }],
	};
}

it('uses Hailstone standing semantics, playable race IDs and both agnostic IDs', () => {
	expect(updates).toEqual(['Permanent · Message', 'Temporary · Silent', 'Permanent · Silent', 'Temporary · Message']);
	expect(targets.r['128']).toBe('Iksar');
	expect(targets.c['16']).toBe('Berserker');
	expect(targets.d['396']).toBe('Agnostic');
	expect(targets.d['140']).toBe('Agnostic');
	expect(targets.d['216']).toBe('Veeshan');
});

it('handles deep links, query size and mismatched records', () => {
	expect(parseHash('#/factions?mode=npc&id=601')).toMatchObject({ name: 'factions', query: { mode: 'npc', id: '601' } });
	expect(queryFor('player', ' Gate ', 25)).toEqual({ kind: 'player', q: 'Gate', limit: '25', offset: '25' });
	expect(() => queryFor('npc', 'ê'.repeat(41), 0)).toThrow();
	expect(() => checkDetail('npc', '602', npc())).toThrow();
	const data = player();
	data.base!.client_faction_id = '30';
	expect(() => checkDetail('player', '31', data)).toThrow();
});

it('handles legacy null bounds, clamping and optional deletion without replacing modifiers', () => {
	expect(boundsPreview('55', '-50', '50')).toEqual({ status: 'Base is above maximum', position: 100 });
	expect(boundsPreview('-100', '0', '0').position).toBe(50);
	const record = player();
	const form = editorModel(record);
	expect(() => factionPlan('player', form, record, '72')).toThrow(/No changes/);
	form.bounds.max = '-300';
	expect(() => factionPlan('player', form, record, '72')).toThrow(/Minimum exceeds/);
	form.bounds.max = '100';
	expect(factionPlan('player', form, record, '72').changes.map(c => c.put.row)).toEqual([{ max: '100' }]);
	form.useBounds = false;
	expect(factionPlan('player', form, record, '72').changes[0].put)
		.toEqual({ op: 'delete', table: 'faction_base_data', key: { client_faction_id: '31' } });
});

it('allocates modifier IDs, validates canonical target codes and refuses duplicate target pairs', () => {
	const record = player();
	const form = editorModel(record);
	form.modifiers.push({ id: '', kind: 'c', target: '1', amount: '-100' }, { id: '', kind: 'd', target: '201', amount: '25' });
	const plan = factionPlan('player', form, record, '72');
	expect(plan.changes.map(c => c.put.key)).toEqual([{ id: '72' }, { id: '73' }]);
	expect(plan.changes[1].put.row).toMatchObject({ faction_id: '31', mod_name: 'd201', mod: '25' });
	expect(() => factionPlan('player', form, record, '4294967295')).toThrow(/modifier ID/);
	form.modifiers[1].target = '01';
	expect(() => factionPlan('player', form, record, '72')).toThrow(/Modifier target/);
	form.modifiers[1] = { ...form.modifiers[0], id: '' };
	expect(() => factionPlan('player', form, record, '72')).toThrow(/Duplicate modifier/);
});

it('enforces dense player ID and UTF-8 name limits and prevents deleting referenced records', () => {
	const form = editorModel();
	form.id = '32768';
	form.name = 'Gate';
	expect(() => factionPlan('player', form, undefined, '1')).toThrow(/32767/);
	form.id = '1';
	form.name = 'é'.repeat(25);
	expect(() => factionPlan('player', form, undefined, '1')).toThrow(/49/);
	const record = player();
	expect(factionPlan('player', editorModel(record), record, '72', true).changes.map(c => c.put.table))
		.toEqual(['faction_base_data', 'faction_list_mod', 'faction_list']);
	record.counts.associations = '1';
	expect(() => factionPlan('player', editorModel(record), record, '72', true)).toThrow(/references/);
	expect(referenced('npc', npc())).toBe(true);
});

it('changes standing keys via insert and delete, verifies new targets and reassigns only selected NPCs', () => {
	const data = npc();
	const form = editorModel(data);
	form.entries[0].faction_id = '32';
	form.target = '602';
	form.selected = ['7'];
	const plan = factionPlan('npc', form, data, '');
	expect(plan.verify).toEqual([{ table: 'faction_list', id: '32' }, { table: 'npc_faction', id: '602' }]);
	expect(plan.changes.map(c => c.put.op)).toEqual(['insert', 'delete', 'update']);
	expect(plan.changes[2].put).toMatchObject({ table: 'npc_types', key: { id: '7' }, row: { npc_faction_id: '602' } });
	form.selected = ['8'];
	expect(() => factionPlan('npc', form, data, '')).toThrow(/selection/);
	form.entries.push({ ...form.entries[0] });
	expect(() => factionPlan('npc', form, data, '')).toThrow(/Duplicate standing/);
});

it('rechecks full snapshots and current NPC ownership before creating a draft, without retry', async () => {
	const data = npc();
	const model = editorModel(data);
	model.selected = ['7'];
	const plan = factionPlan('npc', model, data, '');
	const api = {
		call: vi.fn().mockResolvedValueOnce({ ...data, npcs: [] }).mockResolvedValue(data),
		contentRow: vi.fn().mockResolvedValueOnce({ row: { id: '7', npc_faction_id: '999' }, editable: true, base_hash: 'a' })
			.mockResolvedValue({ row: { id: '7', npc_faction_id: '601' }, editable: true, base_hash: 'b' }),
		createChangeset: vi.fn().mockResolvedValue({ id: 30 }),
		putRow: vi.fn().mockRejectedValueOnce(new Error('Network error')),
	};
	const progress = vi.fn();
	const stage = () => stageFaction(api, 'npc', data, plan, progress, () => false);
	await expect(stage()).rejects.toThrow(/changed/);
	await expect(stage()).rejects.toThrow(/changed/);
	expect(api.createChangeset).not.toHaveBeenCalled();
	await expect(stage()).rejects.toThrow(/Network/);
	expect(api.putRow).toHaveBeenCalledTimes(1);
	expect(api.putRow).toHaveBeenCalledWith(30, { ...plan.changes[0].put, base_hash: 'b' });
	expect(progress).toHaveBeenLastCalledWith(30, 0);
});

it('pages and searches all 8295 assignments without losing selected rows across filters', () => {
	const data = npc();
	const rows = Array.from({ length: 8295 }, (_, i) => ({
		...data.npcs![0], id: String(i + 1), name: i === 8294 ? 'Last sentinel' : 'Guard',
	}));
	data.npcs = rows;
	data.counts.npcs = String(rows.length);
	const form = editorModel(data);
	const page = (q: string, index: number, selectedOnly = false) =>
		assignmentPage(rows, q, index, new Set(form.selected), selectedOnly);
	expect(page('', 1)).toMatchObject({ total: 8295, current: 1, pages: 83 });
	expect(page('', 1).rows).toHaveLength(100);
	expect(page('', 83).rows).toHaveLength(95);
	form.selected = toggleAssignments([], page('', 1).rows, true);
	form.selected = toggleAssignments(form.selected, page('SENTINEL', 1).rows, true);
	expect(page('8295', 1).checked).toBe(1);
	expect(page('', 2, true).rows.map(r => r.id)).toEqual(['8295']);
	expect(factionPlan('npc', form, data, '').changes).toHaveLength(101);
	form.selected = toggleAssignments(form.selected, page('', 1).rows, false);
	expect(form.selected).toEqual(['8295']);
	expect(page('', 2, true).current).toBe(1);
	data.npcs = rows.slice(0, 5000);
	expect(() => factionPlan('npc', form, data, '')).toThrow(/selection changed/);
});

it('rejects excess selections before staging and never silently truncates a page', () => {
	const data = npc();
	const rows = Array.from({ length: 10000 }, (_, i) => ({ ...data.npcs![0], id: String(i + 1) }));
	data.npcs = rows;
	data.counts.npcs = String(rows.length);
	const form = editorModel(data);
	form.selected = toggleAssignments([], rows.slice(0, 500), true);
	expect(factionPlan('npc', form, data, '').changes).toHaveLength(500);
	const page = assignmentPage(rows, '', 100, new Set(form.selected), false);
	expect(page.canSelectPage).toBe(false);
	expect(() => toggleAssignments(form.selected, page.rows, true)).toThrow(/500/);
	expect(form.selected).toHaveLength(500);
	form.selected.push('10000');
	expect(() => factionPlan('npc', form, data, '')).toThrow(/500/);
});
