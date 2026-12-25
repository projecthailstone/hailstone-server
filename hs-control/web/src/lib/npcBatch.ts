import type { Api } from './api';
import type { ColumnDesc, ContentRow, PutRow } from './api-types';
import { checkValue, dataType, intBits } from './columns';
import { paceBatch } from './drafts';

export type Operation = 'set' | 'range' | 'percent';
export type Edit = { id: string; name: string; before: string | null; after: string; put: PutRow };

export function numeric(c: ColumnDesc) {
	return intBits(c) > 0 || ['float', 'double', 'decimal'].includes(dataType(c));
}

function number(value: string) {
	if (!/^[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?$/.test(value) || !(Math.abs(Number(value)) <= Number.MAX_SAFE_INTEGER))
		throw new Error('Use a number within the safe arithmetic range.');
	return Number(value);
}

export function npcEdit(c: ColumnDesc, mode: Operation, value: string, maximum: string, source: ContentRow, random = Math.random): Edit {
	const { id } = source.key;
	const before = source.row[c.name];
	if (source.table !== 'npc_types' || !source.editable || !id || source.row.id !== id || !source.base_hash ||
		!c.hashed || !c.writable || c.name === 'id' || before === undefined)
		throw new Error('NPC or field unavailable. Refresh the results.');
	let after = value;
	if (mode !== 'set') {
		if (!numeric(c)) throw new Error('Select a numeric field.');
		const n = number(value);
		let next: number;
		if (mode === 'range') {
			const high = number(maximum);
			if (high < n) throw new Error('Maximum is below minimum.');
			next = Math.round(n + (high - n) * random());
		} else {
			if (before === null) throw new Error('Cannot scale NULL on NPC #' + id);
			next = Math.round(number(before) * n / 100);
		}
		if (!Number.isSafeInteger(next)) throw new Error('Result exceeds the safe arithmetic range.');
		after = String(next);
	}
	const problem = checkValue(c, after);
	if (problem) throw new Error('NPC #' + id + ' ' + c.name + ' · ' + problem);
	return {
		id, name: source.row.name ?? '', before, after,
		put: { table: 'npc_types', key: { id }, base_hash: source.base_hash, partial: true, op: 'update', row: { [c.name]: after } },
	};
}

export async function previewNpcs(api: Pick<Api, 'contentRow'>, ids: string[], c: ColumnDesc, mode: Operation,
	value: string, maximum: string, cancelled: () => boolean) {
	if (!ids.length || ids.length > 500 || new Set(ids).size !== ids.length || ids.some(id => !/^[1-9]\d*$/.test(id)))
		throw new Error('Select up to 500 distinct NPCs on this page.');
	const edits: Edit[] = [];
	for (let i = 0; i < ids.length; i += 4) {
		await paceBatch(i);
		if (cancelled()) return [];
		const rows = await Promise.all(ids.slice(i, i + 4).map(id => api.contentRow('npc_types', { id })));
		for (const row of rows) {
			if (row.key.id !== ids[edits.length]) throw new Error('Unexpected NPC. Refresh the selection.');
			edits.push(npcEdit(c, mode, value, maximum, row));
		}
	}
	return edits;
}
