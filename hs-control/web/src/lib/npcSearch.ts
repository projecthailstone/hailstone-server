import { utf8Bytes } from './columns';
import { href } from './router';

export const npcColumns = {
	id: 'ID', name: 'Name', level: 'Level', class: 'Class', race: 'Race', bodytype: 'Body type',
	hp: 'HP', mindmg: 'Min damage', maxdmg: 'Max damage',
};
export const npcDetails = {
	mana: 'Mana', assistradius: 'Assist radius', npc_spells_id: 'Spell list', npc_faction_id: 'Faction list',
	texture: 'Texture', helmtexture: 'Helm texture', gender: 'Gender',
};
export const numericOps = { eq: 'Equal', ne: 'Not equal', lt: 'Below', le: 'At most', gt: 'Above', ge: 'At least' };
export const textOps = { eq: 'Equal', ne: 'Not equal', contains: 'Contains', lacks: 'Does not contain' };
export const pageSizes = ['10', '50', '100', '500'];
// NPCs use the race IDs in common/races.h, distinct from the item mask bit positions.
export const playableIds = {
	classes: Array.from({ length: 16 }, (_, i) => String(i + 1)),
	races: [...Array.from({ length: 12 }, (_, i) => String(i + 1)), '128', '130', '330', '522'],
};

export type NpcRow = Record<keyof typeof npcColumns | 'className' | 'raceName' | 'bodytypeName', string> &
	Partial<Record<keyof typeof npcDetails, string>>;
type ColumnTypes = Record<string, 'number' | 'text'>;
export type NpcOptions = { classes: Record<string, string>; races: Record<string, string>; bodytypes: Record<string, string>; columns?: ColumnTypes };
export type NpcPage = { rows: NpcRow[]; more: boolean; total?: number; options?: NpcOptions };
export type NpcFilter = { field: string; op: string; value: string };
export const npcDefaults = {
	q: '', zone: '', version: '', level: '', levelOp: 'eq', classes: '', races: '', bodytype: '',
	sort: 'id', direction: 'asc', offset: '0', limit: '50',
};
export type NpcQuery = typeof npcDefaults & { filters: NpcFilter[] };

export function zoneNpcs(short: string, version: string) {
	return href('/npc-search', { zone: short.toLowerCase(), version, sort: 'zone_name' });
}

export function selectedNpcs(page: Pick<NpcRow, 'id'>[], selection: string[]) {
	const active = new Set(selection);
	return page.map(row => row.id).filter(id => active.has(id));
}

function unsigned(value: string, max: number) {
	return /^\d+$/.test(value) && Number(value) <= max;
}

function ids(value: string, label: string, max: number) {
	if (!value.trim()) return '';
	const list = value.split(',').map(part => part.trim());
	if (list.some(id => !unsigned(id, max)))
		throw new Error(label + ' IDs must be comma-separated numbers from 0 to ' + max + '.');
	const result = [...new Set(list.map(Number))].join(',');
	if (result.length > 4096) throw new Error(label + ' list exceeds 4096 bytes.');
	return result;
}

export function npcParams(input: NpcQuery, columns?: ColumnTypes) {
	const q = input.q.trim();
	const zone = input.zone.trim().toLowerCase();
	const version = input.version.trim();
	if ((zone || version) && (!/^[a-z0-9_]{1,32}$/.test(zone) || !/^(-1|0|[1-9]\d*)$/.test(version) || Number(version) > 32767))
		throw new Error('Enter a zone short name and exact version (−1 or 0–32767), or leave both empty.');
	if (utf8Bytes(q) > 80 || /[\x00-\x1f\x7f]/.test(q)) throw new Error('Enter up to 80 UTF-8 bytes without control characters.');
	if (/^\d+$/.test(q) && !unsigned(q, 2147483647)) throw new Error('NPC ID must be at most 2147483647.');
	if (input.level && !unsigned(input.level, 255)) throw new Error('Level must be a number from 0 to 255.');
	if (input.bodytype && !unsigned(input.bodytype, 2147483647)) throw new Error('Enter a body type from 0 to 2147483647.');
	if ((!Object.hasOwn(npcColumns, input.sort) && input.sort !== 'zone_name') || !['asc', 'desc'].includes(input.direction) || !Object.hasOwn(numericOps, input.levelOp))
		throw new Error('Invalid sort or level comparison.');
	if (!unsigned(input.offset, 4294967295) || !unsigned(input.limit, 500) || !Number(input.limit))
		throw new Error('Enter a valid offset and a page size from 1 to 500.');
	if (!Array.isArray(input.filters) || input.filters.length > 8) throw new Error('Use up to eight column filters.');
	const filters = input.filters.map((f, i) => {
		if (!f || typeof f.field !== 'string' || !/^[a-zA-Z_][a-zA-Z_0-9]*$/.test(f.field) ||
			(columns && !Object.hasOwn(columns, f.field)) || typeof f.op !== 'string' || typeof f.value !== 'string' ||
			(!f.value.length && !['eq', 'ne'].includes(f.op)) || utf8Bytes(f.value) > 100 || /[\x00-\x1f\x7f]/.test(f.value))
			throw new Error('Check column filter ' + (i + 1) + '. Enter up to 100 UTF-8 bytes.');
		const type = columns?.[f.field];
		if (!Object.hasOwn(type === 'number' ? numericOps : type === 'text' ? textOps : { ...numericOps, ...textOps }, f.op))
			throw new Error('Invalid comparison for column filter ' + (i + 1) + '.');
		if (type === 'number' && !/^-?\d+(\.\d+)?$/.test(f.value))
			throw new Error('Enter a number for column filter ' + (i + 1) + '.');
		return { field: f.field, op: f.op, value: f.value };
	});
	return {
		q, zone, version, level: input.level, levelOp: input.levelOp, classes: ids(input.classes, 'Class', 255),
		races: ids(input.races, 'Race', 65535), bodytype: input.bodytype,
		sort: input.sort, direction: input.direction, limit: String(Number(input.limit)), offset: String(Number(input.offset)),
		...(filters.length ? { filters: JSON.stringify(filters) } : {}),
	};
}

export function npcFromHash(query: Record<string, string>): NpcQuery {
	const result = { ...npcDefaults, filters: [] as NpcFilter[] };
	for (const key of Object.keys(npcDefaults) as (keyof typeof npcDefaults)[]) result[key] = query[key] ?? result[key];
	if (query.filters) {
		try { result.filters = JSON.parse(query.filters); }
		catch { throw new Error('Invalid column filters in the address.'); }
	}
	npcParams(result);
	return result;
}
