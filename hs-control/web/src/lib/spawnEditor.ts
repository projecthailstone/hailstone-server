import type { RowValues } from './api-types';
import { utf8Bytes } from './columns';
import { href } from './router';
import { keyParam } from './rowform';

export type SpawnNpc = { id: string; name: string; level: string; race: string; class: string; groups: string[]; zones: string[] };
export type SpawnPage = { total: number; items: SpawnNpc[] };
export type SpawnGroup = { group: RowValues; entries: { row: RowValues; name: string | null }[]; points: RowValues[] };
export type Selection = { npc: string } | { group: string };

export function spawnId(id?: string | null): id is string {
	return !!id && /^[1-9]\d*$/.test(id) && Number(id) <= 2147483647;
}

export function spawnQuery(name: string, names: string, all: boolean, offset: number) {
	const q = name.trim();
	if (utf8Bytes(q) > 80 || /[\x00-\x1f\x7f]/.test(q) || (/^\d+$/.test(q) && Number(q) > 2147483647))
		throw new Error('Use up to 80 UTF-8 bytes or a valid NPC ID.');
	const zones = names.trim() ? [...new Set(names.split(',').map(z => z.trim().toLowerCase()))] : [];
	if (zones.length > 32 || zones.some(z => !/^[a-z0-9_]{1,32}$/.test(z)))
		throw new Error('Enter up to 32 zone short names using letters, digits or underscores, separated by commas.');
	if (!Number.isInteger(offset) || offset < 0 || offset > 4294967295) throw new Error('Invalid page offset.');
	return { q, zones: zones.join(','), offset, limit: 25, spawned: all ? '0' : '1' };
}

export function spawnRow(table: 'spawnentry' | 'spawn2' | 'spawngroup' | 'npc_types', row: RowValues, copy = false) {
	const key = keyParam(table === 'spawnentry' ? { spawngroupID: row.spawngroupID, npcID: row.npcID } : { id: row.id });
	return href('/content/' + table + '/row', copy ? { new: 1, like: key } : { key });
}

export function spawnMap(point: RowValues) {
	return href('/zone-map', { q: point.zone, version: point.version, spawn: point.id });
}

export function verifyGroups(selection: Selection, items: SpawnGroup[]) {
	for (const { group, entries, points } of items) {
		if (!spawnId(group.id) || ('group' in selection ? group.id !== selection.group : !entries.some(e => e.row.npcID === selection.npc)) ||
			entries.some(e => e.row.spawngroupID !== group.id) || points.some(p => p.spawngroupID !== group.id))
			throw new Error('Unexpected spawn group. Refresh the selection.');
	}
	return items;
}
