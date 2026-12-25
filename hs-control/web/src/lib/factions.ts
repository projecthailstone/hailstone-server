import type { Api } from './api';
import type { PutRow, RowValues } from './api-types';
import { calculators } from './bitmasks';
import { utf8Bytes } from './columns';
import { paceBatch } from './drafts';
import { playableIds } from './npcSearch';

export type Kind = 'player' | 'npc';
export type Summary = { row: RowValues; counts: Record<string, string>; primaryName: string };
export type Directory = { total: number; nextId: string; nextMod: string; items: Summary[] };
export type Reference = { id: string; name: string; extra: string };
export type Faction = Summary & {
	base?: RowValues | null; modifiers?: RowValues[]; templates?: Reference[]; items?: Reference[]; tasks: Reference[];
	entries?: { row: RowValues; name: string | null }[];
	npcs?: { id: string; name: string; level: string; race: string; class: string }[];
};
export const limit = 25;
export const assignmentLimit = 500;
export const pageSize = 100;
type Assignment = NonNullable<Faction['npcs']>[number];

export function assignmentPage(npcs: Assignment[], search: string, page: number, selected: Set<string>, selectedOnly: boolean) {
	const term = search.trim().toLowerCase();
	const matches = npcs.filter(n => (!selectedOnly || selected.has(n.id)) &&
		(!term || n.id === term || n.name.toLowerCase().includes(term)));
	const pages = Math.max(1, Math.ceil(matches.length / pageSize));
	const current = Math.max(1, Math.min(pages, page));
	const rows = matches.slice((current - 1) * pageSize, current * pageSize);
	const checked = rows.filter(n => selected.has(n.id)).length;
	return { rows, current, pages, total: matches.length, checked,
		canSelectPage: selected.size + rows.length - checked <= assignmentLimit };
}

export function toggleAssignments(selection: string[], rows: Assignment[], checked: boolean) {
	const ids = new Set(selection);
	for (const npc of rows) {
		if (checked) ids.add(npc.id);
		else ids.delete(npc.id);
	}
	if (ids.size > assignmentLimit) throw new Error('Select up to 500 NPCs per draft.');
	return Array.from(ids);
}
export const playerTables = ['faction_list', 'faction_base_data', 'faction_list_mod', 'faction_association'];
export const templateTables = ['npc_faction', 'npc_faction_entries'];
export const modifierKinds = { r: 'Race', c: 'Class', d: 'Deity' };
export const presets = [-2000, -1000, -500, -200, -100, -50, 0, 50, 100, 500, 1000];
// zone/zonedb.cpp persists 2 as 0 and 3 as 1. zone/client.cpp suppresses messages for 1 and 2.
export const updates = ['Permanent · Message', 'Temporary · Silent', 'Permanent · Silent', 'Temporary · Message'];
export const reactions: Record<string, string> = { '-1': 'Hostile', '0': 'Neutral', '1': 'Ally' };
export const boundKeys = ['min', 'max', 'unk_hero1', 'unk_hero2', 'unk_hero3'] as const;
export const blankBounds = () => ({ min: '-2000', max: '2000', unk_hero1: '0', unk_hero2: '0', unk_hero3: '0' });

function labels(name: string, ids: string[]) {
	const bits = calculators.find(c => c.name === name + ' bitmask')!.bits;
	return Object.fromEntries(ids.map((id, i) => [id, bits[i].label]));
}

export const targets: Record<string, Record<string, string>> = {
	r: labels('Race', playableIds.races),
	c: labels('Class', playableIds.classes),
	d: { '140': 'Agnostic', ...labels('Deity', ['396', ...Array.from({ length: 16 }, (_, i) => String(201 + i))]) },
};

export function queryFor(kind: Kind, raw: string, offset: number) {
	const q = raw.trim();
	if (utf8Bytes(q) > 80 || /[\x00-\x1f\x7f]/.test(q) || (/^\d+$/.test(q) && Number(q) > 4294967295))
		throw new Error('Use a name up to 80 UTF-8 bytes or an ID up to 4294967295.');
	if (!Number.isInteger(offset) || offset < 0 || offset > 4294967295) throw new Error('Invalid page offset.');
	return { kind, q, offset: String(offset), limit: String(limit) };
}

export function boundsPreview(base: string, min: string, max: string) {
	const [n, low, high] = [base, min, max].map(Number);
	if (![base, min, max].every(v => /^-?\d+$/.test(v))) return { position: 0, status: 'Enter a base and both bounds.' };
	if (low > high) return { position: 0, status: 'Minimum exceeds maximum.' };
	const position = low === high ? 50 : Math.min(100, Math.max(0, 100 * (n - low) / (high - low)));
	return { position, status: n < low ? 'Base is below minimum' : n > high ? 'Base is above maximum' : 'Within client bounds' };
}

export type Modifier = { id: string; kind: string; target: string; amount: string };
export type Standing = { faction_id: string; value: string; npc_value: string; temp: string };

export function editorModel(source?: Faction) {
	const row = source?.row;
	const bounds = blankBounds();
	for (const key of boundKeys) if (source?.base) bounds[key] = source.base[key] ?? '';
	const modifiers: Modifier[] = (source?.modifiers ?? []).map(m => ({
		id: m.id!, kind: (m.mod_name ?? '').slice(0, 1), target: (m.mod_name ?? '').slice(1), amount: m.mod ?? '0',
	}));
	const entries: Standing[] = (source?.entries ?? []).map(({ row }) => ({
		faction_id: row.faction_id!, value: row.value ?? '0', npc_value: row.npc_value ?? '0', temp: row.temp ?? '0',
	}));
	return {
		id: row?.id ?? '', name: row?.name ?? '', base: row?.base ?? '0', useBounds: !!source?.base, bounds, modifiers,
		primary: row?.primaryfaction ?? '0', ignore: row?.ignore_primary_assist === '1', entries,
		selected: [] as string[], target: '0',
	};
}
export type Model = ReturnType<typeof editorModel>;

export function checkDetail(kind: Kind, id: string, data: Faction) {
	const stale = 'Faction selection changed. Reload the record.';
	if (data.row.id !== id || !/^[1-9]\d*$/.test(id)) throw new Error(stale);
	if (kind === 'player') {
		if (!data.modifiers || data.modifiers.length !== Number(data.counts.modifiers) ||
			data.modifiers.some(m => !m.id || m.faction_id !== id) ||
			new Set(data.modifiers.map(m => m.id)).size !== data.modifiers.length ||
			(data.base && data.base.client_faction_id !== id)) throw new Error(stale);
	} else if (!data.entries || !data.npcs || data.entries.length !== Number(data.counts.entries) ||
		data.npcs.length !== Number(data.counts.npcs) || data.entries.some(e => e.row.npc_faction_id !== id || !e.row.faction_id) ||
		new Set(data.entries.map(e => e.row.faction_id)).size !== data.entries.length ||
		new Set(data.npcs.map(n => n.id)).size !== data.npcs.length) throw new Error(stale);
	return data;
}

type Change = { put: PutRow; before?: RowValues };
export type Plan = { title: string; changes: Change[]; verify: { table: string; id: string }[] };

function integer(value: string, label: string, min = -32768, max = 32767) {
	if (!/^(?:0|-?[1-9]\d*)$/.test(value) || Number(value) < min || Number(value) > max)
		throw new Error(label + ' must be a whole number from ' + min + ' to ' + max + '.');
	return value;
}

export function referenced(kind: Kind, data: Faction) {
	const fields = kind === 'player' ? ['primary', 'standings', 'items', 'tasks', 'associations'] : ['npcs', 'tasks'];
	return fields.some(key => data.counts[key] !== '0');
}

// Compare per primary key. A standing retarget is a delete plus insert. Never
// replace an entire set of modifiers or silently renumber surviving rows.
export function factionPlan(kind: Kind, model: Model, source: Faction | undefined, nextMod: string, remove = false): Plan {
	const player = kind === 'player';
	const header = player ? 'faction_list' : 'npc_faction';
	const id = integer(model.id, 'ID', 1, player ? 32767 : 2147483647);
	if (source) checkDetail(kind, id, source);
	if (remove && (!source || referenced(kind, source))) throw new Error('Resolve references before deleting.');
	const title = (remove ? 'Delete' : source ? 'Edit' : 'Create') + (player ? ' player faction #' : ' NPC template #') + id;
	const changes: Change[] = [];
	const verify = new Map<string, { table: string; id: string }>();
	function requireTarget(table: string, target: string) {
		if (target !== '0') verify.set(table + '/' + target, { table, id: target });
	}
	function diff(table: string, key: RowValues, before?: RowValues | null, after?: RowValues) {
		if (!after) {
			if (before) changes.push({ before, put: { table, key, op: 'delete' } });
		} else if (!before) {
			changes.push({ put: { table, key, op: 'insert', partial: true, row: { ...key, ...after } } });
		} else {
			const row = Object.fromEntries(Object.entries(after).filter(([k, v]) => v !== before[k]));
			if (Object.keys(row).length) changes.push({ before, put: { table, key, op: 'update', partial: true, row } });
		}
	}
	if (!remove) {
		const name = model.name === source?.row.name ? model.name : model.name.trim();
		const bytes = player ? 49 : 64;
		if (!name.trim() || /[\x00-\x1f\x7f]/.test(name) || utf8Bytes(name) > bytes) throw new Error('Provide a name up to ' + bytes + ' UTF-8 bytes.');
		if (player) diff(header, { id }, source?.row, { name, base: integer(model.base, 'Base') });
		else {
			const primary = integer(model.primary, 'Primary faction', 0, 32767);
			if (source?.row.primaryfaction !== primary) requireTarget('faction_list', primary);
			diff(header, { id }, source?.row, { name, primaryfaction: primary, ignore_primary_assist: model.ignore ? '1' : '0' });
		}
	}
	if (player) {
		let bounds: RowValues | undefined;
		if (model.useBounds && !remove) {
			bounds = {};
			for (const key of boundKeys) {
				const value = model.bounds[key];
				bounds[key] = value === '' && source?.base?.[key] === null ? null : integer(value, key);
			}
			if (bounds.min != null && bounds.max != null && Number(bounds.min) > Number(bounds.max))
				throw new Error('Minimum exceeds maximum.');
		}
		diff('faction_base_data', { client_faction_id: id }, source?.base, bounds);
		const old = new Map(source?.modifiers?.map(m => [m.id!, m]));
		const seen = new Set<string>();
		let next = Number(nextMod);
		for (const m of remove ? [] : model.modifiers) {
			const before = old.get(m.id);
			if (m.id && !before) throw new Error('Modifier selection changed.');
			const key = m.id || integer(String(next++), 'New modifier ID', 1, 4294967295);
			const code = m.kind + m.target;
			if (seen.has(code)) throw new Error('Duplicate modifier ' + code + '.');
			seen.add(code);
			if (code !== before?.mod_name) {
				if (!Object.hasOwn(modifierKinds, m.kind)) throw new Error('Choose a modifier type.');
				integer(m.target, 'Modifier target', 1, m.kind === 'c' ? 255 : 65535);
			}
			diff('faction_list_mod', { id: key }, before, { faction_id: id, mod_name: code, mod: integer(m.amount, 'Modifier amount') });
			old.delete(key);
		}
		for (const [key, before] of old) diff('faction_list_mod', { id: key }, before);
	} else {
		const old = new Map(source?.entries?.map(e => [e.row.faction_id!, e.row]));
		const seen = new Set<string>();
		for (const e of remove ? [] : model.entries) {
			const faction = integer(e.faction_id, 'Standing faction ID', 1, 32767);
			if (seen.has(faction)) throw new Error('Duplicate standing for #' + faction + '.');
			seen.add(faction);
			if (!old.has(faction)) requireTarget('faction_list', faction);
			diff('npc_faction_entries', { npc_faction_id: id, faction_id: faction }, old.get(faction), {
				value: integer(e.value, 'Player change', -2147483647, 2147483647),
				npc_value: integer(e.npc_value, 'NPC reaction', -128, 127), temp: integer(e.temp, 'Standing update', 0, 3),
			});
			old.delete(faction);
		}
		for (const [faction_id, before] of old) diff('npc_faction_entries', { npc_faction_id: id, faction_id }, before);
		if (model.selected.length && !remove) {
			if (model.selected.length > assignmentLimit) throw new Error('Select up to 500 NPCs per draft.');
			const target = integer(model.target, 'Target template ID', 0, 2147483647);
			if (target === id) throw new Error('Choose a different template or 0 to unassign.');
			requireTarget('npc_faction', target);
			const allowed = new Set(source?.npcs?.map(n => n.id));
			for (const npc of model.selected) {
				if (!allowed.delete(npc)) throw new Error('NPC selection changed.');
				diff('npc_types', { id: npc }, { id: npc, npc_faction_id: id }, { npc_faction_id: target });
			}
		}
	}
	if (remove) diff(header, { id }, source?.row);
	if (!changes.length) throw new Error('No changes to stage.');
	return { title, changes, verify: Array.from(verify.values()) };
}

export async function stageFaction(api: Pick<Api, 'call' | 'contentRow' | 'putRow' | 'createChangeset'>, kind: Kind,
	source: Faction | undefined, plan: Plan, progress: (draft: number, count: number) => void, disposed: () => boolean) {
	const stale = 'Faction data changed. Reload before staging.';
	if (source) {
		const fresh = await api.call<Faction>('GET faction', { query: { kind, id: source.row.id! } });
		if (JSON.stringify(fresh) !== JSON.stringify(source)) throw new Error(stale);
	}
	const puts: PutRow[] = [];
	let checked = 0;
	for (const { table, id } of plan.verify) {
		await paceBatch(checked++);
		if (disposed()) return;
		const record = await api.contentRow(table, { id });
		if (record.row.id !== id) throw new Error(stale);
	}
	for (const { put, before } of plan.changes) {
		if (!before) { puts.push(put); continue; }
		await paceBatch(checked++);
		if (disposed()) return;
		const stored = await api.contentRow(put.table, put.key);
		if (!stored.editable || !stored.base_hash || Object.keys(before).some(k => before[k] !== stored.row[k])) throw new Error(stale);
		puts.push({ ...put, base_hash: stored.base_hash });
	}
	if (disposed()) return;
	const { id } = await api.createChangeset(plan.title, 'Faction editor');
	let count = 0;
	progress(id, 0);
	for (const put of puts) {
		await paceBatch(count);
		if (disposed()) return;
		const result = await api.putRow(id, put);
		progress(id, ++count);
		if (result.problems?.length) throw new Error('Resolve row problems in the draft.');
	}
}
