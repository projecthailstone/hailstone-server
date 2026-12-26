import { expect, it, vi } from 'vitest';
import {
	assignPathPlan,
	createPathPlan,
	deletePathPlan,
	editPathPlan,
	loadPath,
	parseWaypoints,
	stagePath,
	type LoadedPath,
	type WaypointDraft,
} from './pathDraft';
import type { Api } from './api';
import type { ZoneSummary } from './api-types';

const zone: ZoneSummary = {
	id: '100', number: '9', version: '0', short: 'freportw', long: 'West Freeport',
	expansion: '0', bind: '1', combat: '1', min: '0', max: '0',
	x: '0', y: '0', z: '0', type: '4', outdoor: '1', hotzone: '0', levitate: '1',
};

const wp = (x: string, y = '0', z = '0', heading = '0', pause = '0', centerpoint = '0'): WaypointDraft =>
	({ x, y, z, heading, pause, centerpoint });

const loaded: LoadedPath = {
	zoneid: '9',
	gridId: '12',
	grid: { zoneid: '9', id: '12', type: '0', type2: '1' },
	entries: [
		{ number: '1', x: '10', y: '20', z: '5', heading: '0', pause: '10', centerpoint: '0' },
		{ number: '2', x: '30', y: '40', z: '5', heading: '128', pause: '0', centerpoint: '1' },
	],
	complete: true,
};

it('plans a new path with grid first and waypoints numbered 1..n using zoneidnumber', () => {
	const plan = createPathPlan('9', '7', '3', '2', [wp('1', '2', '3', '-1', '5', '1'), wp('4', '5', '6')]);
	expect(plan.rows.map(r => [r.op, r.table, r.key])).toEqual([
		['insert', 'grid', { zoneid: '9', id: '7' }],
		['insert', 'grid_entries', { zoneid: '9', gridid: '7', number: '1' }],
		['insert', 'grid_entries', { zoneid: '9', gridid: '7', number: '2' }],
	]);
	expect(plan.rows[0].row).toEqual({ zoneid: '9', id: '7', type: '3', type2: '2' });
	expect(plan.rows[1].row).toMatchObject({ x: '1', y: '2', z: '3', heading: '-1', pause: '5', centerpoint: '1' });
});

it('refuses invalid grid headers, waypoint bounds, empty lists and over 500 waypoints', () => {
	expect(() => createPathPlan('0', '7', '0', '0', [wp('1')])).toThrow();
	expect(() => createPathPlan('9', '0', '0', '0', [wp('1')])).toThrow();
	expect(() => createPathPlan('9', '7', '10', '0', [wp('1')])).toThrow();
	expect(() => createPathPlan('9', '7', '0', '3', [wp('1')])).toThrow();
	expect(() => createPathPlan('9', '7', '0', '0', [])).toThrow();
	expect(() => createPathPlan('9', '7', '0', '0', Array(501).fill(wp('1')))).toThrow(/500/);
	expect(() => createPathPlan('9', '7', '0', '0', [wp('NaN')])).toThrow();
	expect(() => createPathPlan('9', '7', '0', '0', [wp('1', '0', '0', '-2')])).toThrow();
	expect(() => createPathPlan('9', '7', '0', '0', [wp('1', '0', '0', '513')])).toThrow();
	expect(() => createPathPlan('9', '7', '0', '0', [wp('1', '0', '0', '0', '-2')])).toThrow();
	expect(() => createPathPlan('9', '7', '0', '0', [wp('1', '0', '0', '0', '0', '2')])).toThrow();
});

it('stages only the diff on edit: updated, inserted, deleted, and refuses no-op or incomplete loads', () => {
	const plan = editPathPlan(loaded, '4', '1', [
		wp('10', '20', '5', '0', '10', '0'), // unchanged #1
		wp('35', '40', '5', '128', '0', '1'), // changed x on #2
		wp('50', '60', '5', '64', '2', '0'), // inserted #3
	]);
	expect(plan.rows).toEqual([
		{ table: 'grid', op: 'update', partial: true, key: { zoneid: '9', id: '12' }, row: { type: '4' } },
		{ table: 'grid_entries', op: 'update', partial: true, key: { zoneid: '9', gridid: '12', number: '2' }, row: { x: '35' } },
		{
			table: 'grid_entries', op: 'insert', partial: true,
			key: { zoneid: '9', gridid: '12', number: '3' },
			row: { zoneid: '9', gridid: '12', number: '3', x: '50', y: '60', z: '5', heading: '64', pause: '2', centerpoint: '0' },
		},
	]);

	const shrunk = editPathPlan(loaded, '0', '1', [wp('10', '20', '5', '0', '10', '0')]);
	expect(shrunk.rows).toEqual([
		{ table: 'grid_entries', op: 'delete', key: { zoneid: '9', gridid: '12', number: '2' } },
	]);

	expect(() => editPathPlan(loaded, '0', '1', [
		wp('10', '20', '5', '0', '10', '0'),
		wp('30', '40', '5', '128', '0', '1'),
	])).toThrow(/No changes/);
	expect(() => editPathPlan({ ...loaded, complete: false }, '4', '1', [wp('1')])).toThrow(/incomplete/);
});

it('plans path deletion with entries before grid and refuses incomplete loads', () => {
	const plan = deletePathPlan(loaded);
	expect(plan.rows).toEqual([
		{ table: 'grid_entries', op: 'delete', key: { zoneid: '9', gridid: '12', number: '1' } },
		{ table: 'grid_entries', op: 'delete', key: { zoneid: '9', gridid: '12', number: '2' } },
		{ table: 'grid', op: 'delete', key: { zoneid: '9', id: '12' } },
	]);
	expect(() => deletePathPlan({ ...loaded, complete: false })).toThrow(/incomplete/);
});

it('plans assigning or clearing a path on a spawn2 row and refuses invalid IDs', () => {
	expect(assignPathPlan('401', '12').rows).toEqual([
		{ table: 'spawn2', op: 'update', partial: true, key: { id: '401' }, row: { pathgrid: '12' } },
	]);
	expect(assignPathPlan('401', '0').rows).toEqual([
		{ table: 'spawn2', op: 'update', partial: true, key: { id: '401' }, row: { pathgrid: '0' } },
	]);
	expect(() => assignPathPlan('0', '12')).toThrow();
	expect(() => assignPathPlan('401', '-1')).toThrow();
	expect(() => assignPathPlan('401', '01')).toThrow();
});

it('parses pasted waypoint lines and rejects malformed lines or over-limit pastes', () => {
	expect(parseWaypoints('1 2 3\n4.5 -6 7 180\n8 9 10 -1 30\n')).toEqual([
		wp('1', '2', '3', '0', '0', '0'),
		wp('4.5', '-6', '7', '180', '0', '0'),
		wp('8', '9', '10', '-1', '30', '0'),
	]);
	expect(() => parseWaypoints('   \n  ')).toThrow();
	expect(() => parseWaypoints('1 2')).toThrow(/Line 1/);
	expect(() => parseWaypoints('1 2 3 4 5 6')).toThrow(/Line 1/);
	expect(() => parseWaypoints(Array(501).fill('1 2 3').join('\n'))).toThrow(/500/);
});

it('pages through zone-paths until all waypoints for the target grid are loaded', async () => {
	const api = {
		contentRow: vi.fn().mockResolvedValue({ editable: true, base_hash: 'h0', row: loaded.grid }),
		call: vi.fn()
			.mockResolvedValueOnce({
				zone,
				more: true,
				paths: [{ grid: '12', number: '1', x: '10', y: '20', z: '5', heading: '0', pause: '10', center: '0' }],
			})
			.mockResolvedValueOnce({
				zone,
				more: true,
				paths: [
					{ grid: '12', number: '2', x: '30', y: '40', z: '5', heading: '128', pause: '0', center: '1' },
					{ grid: '13', number: '1', x: '0', y: '0', z: '0', heading: '0', pause: '0', center: '0' },
				],
			}),
	};
	const result = await loadPath(api as unknown as Api, zone, '12');
	expect(result.complete).toBe(true);
	expect(result.entries).toEqual(loaded.entries);
	expect(api.call).toHaveBeenCalledTimes(2);
	expect(api.call).toHaveBeenLastCalledWith('GET zone-paths', { query: { id: '100', after: '12:1' } });
});

it('fetches base_hash for updates/deletes, stops on problems and reports partial draft progress', async () => {
	const plan = editPathPlan(loaded, '4', '1', [wp('10', '20', '5', '0', '10', '0')]);
	const api = {
		contentRow: vi.fn()
			.mockResolvedValueOnce({ editable: true, base_hash: 'hash-grid', row: loaded.grid })
			.mockResolvedValueOnce({ editable: true, base_hash: 'hash-entry', row: {} }),
		createChangeset: vi.fn().mockResolvedValue({ id: 42 }),
		putRow: vi.fn()
			.mockResolvedValueOnce({ problems: [] })
			.mockResolvedValueOnce({ problems: [{ message: 'bad row', error: true }] }),
	};
	const progress = vi.fn();
	await expect(stagePath(api as unknown as Api, plan, progress)).rejects.toThrow(/problems/);
	expect(api.putRow).toHaveBeenNthCalledWith(1, 42, expect.objectContaining({ table: 'grid', base_hash: 'hash-grid' }));
	expect(api.putRow).toHaveBeenNthCalledWith(2, 42, expect.objectContaining({ table: 'grid_entries', base_hash: 'hash-entry' }));
	expect(progress).toHaveBeenLastCalledWith(42, 2);
});
