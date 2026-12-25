import type { Api } from './api';
import type { PutRow, RowValues } from './api-types';
import { spawnId, type SpawnGroup } from './spawnEditor';
import { utf8Bytes } from './columns';
import { paceBatch } from './drafts';

export type Plan = { title: string; rows: PutRow[] };
export type Operation = 'clone' | 'balance' | 'remove';

function newGroup(id: string, name: string, source: RowValues = {}): PutRow {
	if (!spawnId(id) || !name.trim() || utf8Bytes(name.trim()) > 200)
		throw new Error('Enter an unused positive group ID and a name up to 200 bytes.');
	return { table: 'spawngroup', op: 'insert', partial: true, key: { id }, row: { ...source, id, name: name.trim() } };
}

export function newSpawn(id: string, name: string, npc: string, point: RowValues): Plan {
	const group = newGroup(id, name);
	if (!spawnId(npc) || !spawnId(point.id) || !/^[a-z0-9_]{1,32}$/.test(point.zone ?? ''))
		throw new Error('Check the NPC ID, point ID and zone short name.');
	for (const field of ['x', 'y', 'z', 'heading']) {
		const v = point[field] ?? '';
		if (!/^-?(?:\d+\.?\d*|\.\d+)$/.test(v) || !Number.isFinite(Number(v))) throw new Error('Check ' + field + '.');
	}
	if (!/^(?:-1|\d+)$/.test(point.version ?? '') || Number(point.version) > 32767 ||
		!/^\d+$/.test(point.respawntime ?? '') || Number(point.respawntime) > 2147483647)
		throw new Error('Use version −1 or 0–32767 and a nonnegative respawn time in seconds.');
	const key = { spawngroupID: id, npcID: npc };
	return { title: 'Create spawn group #' + id, rows: [
		group,
		{ table: 'spawnentry', op: 'insert', partial: true, key, row: { ...key, chance: '100', condition_value_filter: '1' } },
		{ table: 'spawn2', op: 'insert', partial: true, key: { id: point.id }, row: { ...point, spawngroupID: id } },
	] };
}

export function groupPlan(card: SpawnGroup, action: Operation, target = '', name = ''): Plan {
	const id = card.group.id;
	if (!spawnId(id)) throw new Error('Reload the selected group.');
	const rows: PutRow[] = [];
	const n = card.entries.length;
	if (action === 'clone') {
		if (target === id) throw new Error('Choose a different group ID.');
		rows.push(newGroup(target, name, card.group));
	}
	if (action === 'balance' && (!n || n > 100))
		throw new Error('Balancing 100 weight units requires 1–100 entries.');
	for (const [i, { row }] of card.entries.entries()) {
		if (row.spawngroupID !== id || !spawnId(row.npcID)) throw new Error('Reload the selected entries.');
		const key = { spawngroupID: action === 'clone' ? target : id, npcID: row.npcID };
		const table = 'spawnentry';
		if (action === 'clone') rows.push({ table, key, op: 'insert', row: { ...row, ...key } });
		else if (action === 'remove') rows.push({ table, key, op: 'delete' });
		else {
			const chance = String(Math.floor(100 / n) + (i < 100 % n ? 1 : 0));
			if (chance !== row.chance) rows.push({ table, key, op: 'update', partial: true, row: { chance } });
		}
	}
	if (action === 'remove') {
		for (const point of card.points) {
			if (point.spawngroupID !== id || !spawnId(point.id)) throw new Error('Reload the selected points.');
			rows.push({ table: 'spawn2', key: { id: point.id }, op: 'delete' });
		}
		rows.push({ table: 'spawngroup', key: { id }, op: 'delete' });
	}
	if (!rows.length) throw new Error('Weights are already balanced.');
	return { title: ({ clone: 'Clone', balance: 'Balance', remove: 'Remove' })[action] + ' spawn group #' + id, rows };
}

// Keep multi-row work out of the current draft. A failed PUT can leave a
// partial draft, so surface its ID immediately and never submit or retry it.
export async function stageSpawn(api: Pick<Api, 'call' | 'contentRow' | 'createChangeset' | 'putRow'>,
	plan: Plan, card: SpawnGroup | undefined, progress: (id: number, count: number) => void) {
	const rows = plan.rows.map(row => ({ ...row }));
	if (card) {
		const current = await api.call<{ items: SpawnGroup[] }>('GET spawn-groups', { query: { group: card.group.id } });
		if (current.items.length !== 1 || JSON.stringify(current.items[0]) !== JSON.stringify(card))
			throw new Error('This group changed. Refresh it before staging.');
		let checked = 0;
		for (const put of rows) {
			if (put.op === 'insert') continue;
			await paceBatch(checked++);
			const before = put.table === 'spawn2' ? card.points.find(p => p.id === put.key.id) :
				put.table === 'spawnentry' ? card.entries.find(e => e.row.npcID === put.key.npcID)?.row : card.group;
			const stored = await api.contentRow(put.table, put.key);
			if (!stored.editable || !before || Object.keys(before).some(k => before[k] !== stored.row[k]))
				throw new Error('A spawn row changed or is read-only. Refresh before staging.');
			put.base_hash = stored.base_hash;
		}
	}
	const { id } = await api.createChangeset(plan.title, 'Spawn editor');
	let staged = 0;
	progress(id, staged);
	for (const put of rows) {
		await paceBatch(staged);
		const answer = await api.putRow(id, put);
		progress(id, ++staged);
		if (answer.problems?.length) throw new Error('Resolve row problems in the draft before continuing.');
	}
}
