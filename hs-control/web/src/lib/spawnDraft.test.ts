import { expect, it, vi } from 'vitest';
import { groupPlan, newSpawn, stageSpawn } from './spawnDraft';
import type { Api } from './api';

const point = { id: '25', zone: 'east', x: '0', y: '-1.5', z: '88', heading: '0', version: '-1', respawntime: '300', spawngroupID: '44' };
const card = {
	group: { id: '44', name: 'Guard', spawn_limit: '2' },
	entries: ['9','17','29'].map(npcID => ({ name: null, row: { npcID, spawngroupID: '44', chance: '1', min_time: '10' } })),
	points: [point],
};

it('copies entries with conditions and sibling keys and leaves the points on the source', () => {
	const plan = groupPlan(card, 'clone', '45', 'Guard B');
	expect(plan.rows.map(r => r.table)).toEqual(['spawngroup', 'spawnentry', 'spawnentry', 'spawnentry']);
	expect(plan.rows[1].row).toMatchObject({ spawngroupID: '45', min_time: '10' });
	expect(plan.rows[2].key).toEqual({ spawngroupID: '45', npcID: '17' });
	expect(card.entries[0].row.spawngroupID).toBe('44');
	expect(() => groupPlan(card, 'clone', '44', 'Guard B')).toThrow();
});

it('balances weights deterministically and avoids silencing entries beyond 100', () => {
	expect(groupPlan(card, 'balance').rows.map(r => r.row?.chance)).toEqual(['34','33','33']);
	expect(() => groupPlan({ ...card, entries: Array(101).fill(card.entries[0]) }, 'balance')).toThrow();
});

it('plans removal of points and entries before their group, preserving NPCs', () => {
	const rows = groupPlan(card, 'remove').rows;
	expect(rows.map(r => r.table)).toEqual(['spawnentry','spawnentry','spawnentry','spawn2','spawngroup']);
	expect(rows.every(r => r.op === 'delete')).toBe(true);
});

it('creates a complete group with an unconditioned entry at signed coordinates', () => {
	const rows = newSpawn('81', 'Watch', '42', point).rows;
	expect(rows[1].row).toEqual({ spawngroupID: '81', npcID: '42', chance: '100', condition_value_filter: '1' });
	expect(rows[2].row?.spawngroupID).toBe('81');
	for (const patch of [{ id: '0' }, { x: 'NaN' }, { zone: '' }, { version: '-2' }, { respawntime: '-1' }])
		expect(() => newSpawn('81', 'Watch', '42', { ...point, ...patch })).toThrow();
});

it('refuses a changed group before creating a draft', async () => {
	const api = { call: vi.fn().mockResolvedValue({ items: [] }), createChangeset: vi.fn() };
	await expect(stageSpawn(api as unknown as Api, groupPlan(card, 'balance'), card, vi.fn())).rejects.toThrow(/changed/);
	expect(api.createChangeset).not.toHaveBeenCalled();
});

it('stops on a failed write and reports the partial draft without retries', async () => {
	const api = { call: vi.fn().mockResolvedValue({ items: [card] }), createChangeset: vi.fn().mockResolvedValue({ id: 17 }),
		putRow: vi.fn().mockResolvedValueOnce({}).mockRejectedValueOnce(new Error('late conflict')) };
	const progress = vi.fn();
	await expect(stageSpawn(api as unknown as Api, groupPlan(card, 'clone', '45', 'Copy'), card, progress)).rejects.toThrow(/conflict/);
	expect(api.putRow).toHaveBeenCalledTimes(2);
	expect(progress).toHaveBeenLastCalledWith(17, 1);
});
