import type { Api } from './api';
import type { PutRow, RowValues } from './api-types';
import { utf8Bytes } from './columns';
import { paceBatch } from './drafts';

export type LootPage = { total: number; nextId: string; nextDrop: string;
	items: { id: string; name: string; drops: string; npcs: string; mincash: string; maxcash: string }[] };
export type LootDrop = { entry: RowValues; lootdrop: RowValues | null; uses: string;
	items: { entry: RowValues; name: string | null; icon: string | null }[] };
export type LootTable = { id: string; globals: string; loottable: RowValues; drops: LootDrop[];
	npcs: { id: string; name: string; level: string; race: string }[] };
export type LootChoice = { id: string; name: string; icon: string | null; uses: string };
export type LootChoices = { total: number; items: LootChoice[] };
export const lootLimit = 50;
export const choiceLimit = 20;
export const lootTables = ['loottable', 'loottable_entries', 'lootdrop', 'lootdrop_entries'];

export function lootProblems(table: string, row: RowValues) {
	const out: Record<string, string> = {};
	function range(key: string, min: number, max: number, required = false, fraction = false) {
		const v = row[key];
		if (!required && v == null) return;
		if (!v?.trim() || (!fraction && !/^-?\d+$/.test(v)) || !Number.isFinite(Number(v)) || Number(v) < min || Number(v) > max)
			out[key] = 'Use a ' + (fraction ? 'number' : 'whole number') + ' from ' + min + ' to ' + max + '.';
	}
	if (table === 'loottable' || table === 'lootdrop') {
		range('id', 1, 4294967295, true);
		if (table === 'loottable') for (const k of ['mincash', 'maxcash', 'avgcoin']) range(k, 0, 4294967295);
	} else {
		range('lootdrop_id', 1, 4294967295, true);
		range('multiplier', 0, 255);
		if (table === 'loottable_entries') {
			range('loottable_id', 1, 4294967295, true);
			range('probability', 0, 100, false, true);
			range('droplimit', 0, 255);
			range('mindrop', 0, 255);
			return out;
		}
		range('item_id', 1, 2147483647, true);
		range('item_charges', 0, 32767);
		range('equip_item', 0, 1);
		range('chance', 0, 9e16, false, true);
		range('disabled_chance', 0, 100, false, true);
		for (const prefix of ['trivial', 'npc']) {
			const min = prefix + '_min_level';
			const max = prefix + '_max_level';
			range(min, 0, 65535);
			range(max, 0, 65535);
			if (Number(row[max]) > 0 && Number(row[min]) > Number(row[max])) out[max] = 'Below minimum level.';
		}
	}
	range('min_expansion', -1, 127);
	range('max_expansion', -1, 127);
	if (Number(row.max_expansion ?? -1) !== -1 && Number(row.min_expansion ?? -1) > Number(row.max_expansion))
		out.max_expansion = 'Below minimum expansion.';
	return out;
}

export function lootId(id: string | null | undefined): id is string {
	return !!id && /^[1-9]\d*$/.test(id) && Number(id) <= 4294967295;
}

export function invalidLootRow(table: string, row: RowValues) {
	return Object.keys(lootProblems(table, row)).length > 0;
}

export function lockedLink(drop: LootDrop) {
	return !drop.lootdrop || invalidLootRow('loottable_entries', drop.entry);
}

export function lockedItem(drop: LootDrop, item: LootDrop['items'][number]) {
	return !drop.lootdrop || item.name === null || invalidLootRow('lootdrop_entries', item.entry);
}

export function lockedDrop(drop: LootDrop) {
	return !drop.lootdrop || invalidLootRow('lootdrop', drop.lootdrop) ||
		lockedLink(drop) || drop.items.some(item => lockedItem(drop, item));
}

export function lockedTable(card: LootTable) {
	return invalidLootRow('loottable', card.loottable) || card.drops.some(lockedLink);
}

export function lootTerm(input: string, item = false) {
	const q = input.trim();
	const maxId = item ? 2147483647 : 4294967295;
	if (utf8Bytes(q) > 80 || /[\x00-\x1f\x7f]/.test(q) || (/^\d+$/.test(q) && (!Number(q) || Number(q) > maxId)))
		throw new Error('Use a name up to 80 UTF-8 bytes or a positive ID.');
	return q;
}

export function lootFilters(row: RowValues) {
	const labels = [];
	if (Number(row.min_expansion ?? -1) >= 0 || Number(row.max_expansion ?? -1) >= 0)
		labels.push('Expansions ' + (row.min_expansion ?? -1) + ' to ' + (row.max_expansion ?? -1));
	if (row.content_flags) labels.push('Required ' + row.content_flags);
	if (row.content_flags_disabled) labels.push('Disabled ' + row.content_flags_disabled);
	return labels.join(' · ') || 'No expansion or flag restrictions';
}

export function lootDefaults(table: string, values: RowValues, query: Record<string, string>) {
	const row: RowValues = { ...values };
	const defaults: RowValues = { min_expansion: '-1', max_expansion: '-1' };
	if (table === 'loottable' || table === 'lootdrop') {
		row.id = query.id ?? '';
		if (table === 'loottable') Object.assign(defaults, { mincash: '0', maxcash: '0', avgcoin: '0', done: '0' });
	} else if (table === 'loottable_entries') {
		row.loottable_id = query.loottable_id ?? '';
		row.lootdrop_id = query.lootdrop_id ?? '';
		Object.assign(defaults, { multiplier: '1', droplimit: '0', mindrop: '0', probability: '100' });
	} else if (table === 'lootdrop_entries') {
		row.lootdrop_id = query.lootdrop_id ?? '';
		row.item_id = query.item_id ?? '';
		row.chance = '10';
		Object.assign(defaults, { equip_item: '0', disabled_chance: '0', multiplier: '1', item_charges: '1',
			npc_min_level: '0', npc_max_level: '0', trivial_min_level: '0', trivial_max_level: '0' });
	}
	for (const key in defaults) if (row[key] === '') row[key] = defaults[key];
	return row;
}

export function validateLoot(card: LootTable, expected: string) {
	const invalid = 'Loot selection changed. Refresh the table.';
	if (!lootId(expected) || card.id !== expected || card.loottable.id !== expected) throw new Error(invalid);
	const ids = new Set<string>();
	for (const drop of card.drops) {
		const id = drop.entry.lootdrop_id;
		if ((id !== '0' && !lootId(id)) || drop.entry.loottable_id !== expected || ids.has(id) ||
			(drop.lootdrop && drop.lootdrop.id !== id)) throw new Error(invalid);
		ids.add(id);
		const items = new Set<string>();
		for (const { entry } of drop.items) {
			if (entry.lootdrop_id !== id || !entry.item_id || items.has(entry.item_id)) throw new Error(invalid);
			items.add(entry.item_id);
		}
	}
	if (card.npcs.some(n => !lootId(n.id)) || new Set(card.npcs.map(n => n.id)).size !== card.npcs.length)
		throw new Error(invalid);
	return card;
}

export type Operation = 'Clone table' | 'Remove table' | 'Add drop' | 'Link drop' | 'Unlink NPC' |
	'Clone drop' | 'Unlink drop' | 'Delete drop' | 'Add item';
export type Action = { op: Operation; source?: string };
type Change = { put: PutRow; before?: RowValues };
export type LootPlan = { title: string; changes: Change[]; choice?: LootChoice };

export function lootPlan(card: LootTable, action: Action, id = '', name = '', choice?: LootChoice): LootPlan {
	validateLoot(card, card.id);
	const { op, source } = action;
	if ((op === 'Clone table' || op === 'Remove table') && lockedTable(card))
		throw new Error('The table or a drop link is read-only. Check for invalid fields or a missing drop.');
	const changes: Change[] = [];
	function insert(table: string, key: RowValues, data: RowValues) {
		changes.push({ put: { table, key, op: 'insert', partial: true, row: { ...data, ...key } } });
	}
	function remove(table: string, key: RowValues, before: RowValues) {
		changes.push({ put: { table, key, op: 'delete' }, before });
	}
	function unassign(npc: string) {
		changes.push({ put: { table: 'npc_types', key: { id: npc }, op: 'update', partial: true, row: { loottable_id: '0' } },
			before: { id: npc, loottable_id: card.id } });
	}
	function unlink(drop: LootDrop) {
		remove('loottable_entries', { loottable_id: card.id, lootdrop_id: drop.entry.lootdrop_id }, drop.entry);
	}
	function link(target: string, entry: RowValues = { probability: '100', multiplier: '1', droplimit: '0', mindrop: '0' }) {
		if (card.drops.some(d => d.entry.lootdrop_id === target)) throw new Error('The drop is already linked.');
		insert('loottable_entries', { loottable_id: card.id, lootdrop_id: target }, entry);
	}

	if (op === 'Clone table' || op === 'Add drop' || op === 'Clone drop') {
		if (!lootId(id) || !name.trim()) throw new Error('Provide a positive target ID and a name.');
		name = name.trim();
	}
	if (op === 'Link drop' || op === 'Add item') {
		if (!choice || !lootId(choice.id)) throw new Error('Choose a published record.');
		if (op === 'Add item' && Number(choice.id) > 2147483647) throw new Error('Choose a supported item ID.');
		id = choice.id;
	}
	if (op === 'Clone table') {
		if (id === card.id) throw new Error('Choose a new ID for the table.');
		insert('loottable', { id }, { ...card.loottable, name });
		for (const d of card.drops) insert('loottable_entries', { loottable_id: id, lootdrop_id: d.entry.lootdrop_id }, d.entry);
	} else if (op === 'Remove table') {
		if (card.globals !== '0') throw new Error('Resolve global loot references first.');
		for (const npc of card.npcs) unassign(npc.id);
		for (const d of card.drops) unlink(d);
		remove('loottable', { id: card.id }, card.loottable);
	} else if (op === 'Unlink NPC') {
		if (!source || !card.npcs.some(n => n.id === source)) throw new Error('NPC link changed.');
		unassign(source);
	} else if (op === 'Link drop' || op === 'Add drop') {
		if (op === 'Add drop') insert('lootdrop', { id }, { name });
		link(id);
	} else {
		const d = card.drops.find(drop => drop.entry.lootdrop_id === source);
		if (!d || !source) throw new Error('Drop link changed.');
		if (op === 'Unlink drop' && lockedLink(d)) throw new Error('This drop link is read-only.');
		if ((op === 'Clone drop' || op === 'Delete drop') && lockedDrop(d))
			throw new Error('The drop includes read-only records. Check for invalid fields or missing items.');
		if (op === 'Unlink drop') unlink(d);
		else if (!d.lootdrop) throw new Error('Missing drop.');
		else if (op === 'Clone drop') {
			insert('lootdrop', { id }, { ...d.lootdrop, name });
			link(id, d.entry);
			for (const { entry } of d.items)
				insert('lootdrop_entries', { lootdrop_id: id, item_id: entry.item_id }, entry);
		} else if (op === 'Delete drop') {
			if (d.uses !== '1') throw new Error('Shared drops can only be unlinked.');
			unlink(d);
			for (const { entry } of d.items)
				remove('lootdrop_entries', { lootdrop_id: source, item_id: entry.item_id }, entry);
			remove('lootdrop', { id: source }, d.lootdrop);
		} else if (op === 'Add item') {
			if (d.items.some(i => i.entry.item_id === id)) throw new Error('This item is already in the drop.');
			insert('lootdrop_entries', { lootdrop_id: source, item_id: id },
				{ item_charges: '1', equip_item: '0', chance: '10', multiplier: '1', npc_min_level: '0', npc_max_level: '0',
					trivial_min_level: '0', trivial_max_level: '0' });
		}
	}
	return { title: op + (source ? ' #' + source : '') + ' · loot table #' + card.id, changes, choice };
}

export async function stageLoot(api: Pick<Api, 'call' | 'contentRow' | 'putRow' | 'createChangeset'>,
	card: LootTable, plan: LootPlan, progress: (draft: number, count: number) => void, disposed: () => boolean) {
	const current = await api.call<LootTable>('GET loot-table', { query: { id: card.id } });
	const stale = 'Loot data changed. Refresh the table before staging.';
	if (JSON.stringify(current) !== JSON.stringify(card)) throw new Error(stale);
	if (disposed()) return;
	if (plan.choice) {
		const kind = plan.changes[0].put.table === 'lootdrop_entries' ? 'item' : 'drop';
		const choices = await api.call<LootChoices>('GET loot-choices', { query: { kind, q: plan.choice.id, offset: 0, limit: choiceLimit } });
		if (choices.total !== 1 || choices.items[0]?.id !== plan.choice.id || choices.items[0]?.name !== plan.choice.name)
			throw new Error(stale);
	}
	const puts: PutRow[] = [];
	let checked = 0;
	for (const { put, before } of plan.changes) {
		if (!before) { puts.push(put); continue; }
		await paceBatch(checked++);
		if (disposed()) return;
		const stored = await api.contentRow(put.table, put.key);
		if (!stored.editable || !stored.base_hash || Object.keys(before).some(k => before[k] !== stored.row[k])) throw new Error(stale);
		puts.push({ ...put, base_hash: stored.base_hash });
	}
	if (disposed()) return;
	const { id } = await api.createChangeset(plan.title, 'Loot editor');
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
