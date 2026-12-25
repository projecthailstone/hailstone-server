import type { Api } from './api';
import { paceBatch } from './drafts';
import type { ChangeSetRow, ContentItem, RowValues } from './api-types';

export const evolutionTable = 'items_evolving_details';
export const evolutionTypes: Record<string, string> = {
	1: 'Experience', 2: 'Kills', 3: 'Mob race', 4: 'Zone', 99: 'Unknown (inactive)',
};
export const experienceTypes = ['All EXP', 'Solo EXP', 'Group EXP', 'Raid EXP'];

export function evolutionHint(field: string, type: string | null) {
	if (field === 'sub_type') {
		switch (type) {
			case '1': return 'Experience source';
			case '2': return 'Minimum mob level (0 allows all levels)';
			case '3': return 'Mob race IDs separated by periods, e.g. 1.2.3';
			case '4': return 'Zone IDs separated by periods, e.g. 2.9.10';
		}
	}
	if (field === 'item_evo_id') return 'Evolution ID (item evoid)';
	if (field === 'item_evolve_level') return 'Stage level (1–127)';
	if (field === 'required_amount') return (type === '1' ? 'EXP' : 'Kills') + ' to advance (0 stops progression)';
	if (field === 'type') return 'Evolution type';
}

export function stageGoal(row: Pick<ContentItem, 'type' | 'sub_type' | 'required_amount'>) {
	const sub = row.sub_type ?? '';
	const amount = row.required_amount;
	if (row.type === '99') return evolutionTypes[99];
	if (amount === '0') return 'Progression disabled';
	switch (row.type) {
		case '1': return amount + ' · ' + (experienceTypes[Number(sub)] ?? 'Unknown EXP');
		case '2': return amount + ' kills · ' + (sub === '0' ? 'any level' : 'level ' + sub + '+');
		case '3': return amount + ' kills · mob races ' + sub.split('.').join(', ');
		case '4': return amount + ' kills · zones ' + sub.split('.').join(', ');
		default: return 'Unknown type';
	}
}

export function stageProblems(row: RowValues) {
	const problems: Record<string,string> = {};
	for (const key of ['id', 'item_evo_id', 'item_id', 'item_evolve_level']) {
		const max = key === 'item_evolve_level' ? 127 : 4294967295;
		if (!/^[1-9]\d*$/.test(row[key] ?? '') || Number(row[key]) > max) problems[key] = 'Enter an ID or level from 1 to ' + max + '.';
	}
	if (!/^\d{1,19}$/.test(row.required_amount ?? '') || BigInt(row.required_amount!) > 9223372036854775807n)
		problems.required_amount = 'Enter a whole amount from 0 to 9223372036854775807.';
	const sub = row.sub_type ?? '';
	if (row.type === '1') {
		if (!/^[0-3]$/.test(sub)) problems.sub_type = 'Select an experience source.';
	} else if (row.type === '3' || row.type === '4') {
		// zone/client_evolving_items.cpp splits only on periods and matches decimal strings exactly.
		const ids = sub.split('.');
		if (sub.length > 200 || new Set(ids).size !== ids.length || ids.some(id => !/^[1-9]\d*$/.test(id) || Number(id) > 65535))
			problems.sub_type = 'Use distinct IDs from 1 to 65535 separated by periods (200 characters maximum).';
	} else if (row.type === '2' || row.type === '99') {
		const max = row.type === '2' ? 255 : 4294967295;
		if (!/^(0|[1-9]\d*)$/.test(sub) || Number(sub) > max) problems.sub_type = 'Enter one number from 0 to ' + max + '.';
	} else problems.type = 'Choose an evolution type.';
	return problems;
}


function mergedStages(published: ContentItem[], changes: ChangeSetRow[], extraNames?: Catalog) {
	const stages = new Map(published.map(row => [row.key.id, row]));
	const names = new Map(published.map(row => [row.label ?? row.item_id, row.item_name]));
	for (const [id,name] of extraNames ?? []) names.set(id,name);
	for (const change of changes) {
		if (change.table === 'items' && (!change.after || 'Name' in change.after))
			names.set(change.key.id,change.after?.Name ?? undefined);
		if (change.table !== evolutionTable) continue;
		stages.delete(change.key.id);
		const after = change.after;
		if (change.op !== 'delete' && after)
			stages.set(change.key.id, { ...after, key:change.key, label:after.item_id, draft:true });
	}
	return [...stages.values()].map(row => ({ ...row,item_name:names.get(row.label ?? row.item_id) }))
		.sort((a,b) => Number(a.item_evo_id) - Number(b.item_evo_id) ||
			Number(a.item_evolve_level) - Number(b.item_evolve_level) || Number(a.key.id) - Number(b.key.id));
}

export function chainStages(chain: string, published: ContentItem[], changes: ChangeSetRow[]) {
	return mergedStages(published,changes).filter(row => row.item_evo_id === chain);
}

export type EvolutionGroup = { id:string; stages:ContentItem[]; types:string[]; summary:string; search:string };

export function evolutionGroups(published: ContentItem[], changes: ChangeSetRow[], extraNames?: Catalog) {
	const rows = mergedStages(published,changes,extraNames);
	const byChain = new Map<string,ContentItem[]>();
	for (const row of rows) {
		const id = row.item_evo_id!;
		if (!byChain.has(id)) byChain.set(id,[]);
		byChain.get(id)!.push(row);
	}
	const groups:EvolutionGroup[] = [...byChain].map(([id,stages]) => ({
		id, stages, types:[...new Set(stages.map(stage => stage.type ?? ''))],
		summary:stages.slice(0,3).map(row => row.item_name || 'Item #' + (row.label ?? row.item_id)).join(', ') +
			(stages.length > 3 ? ' +' + (stages.length - 3) + ' more' : ''),
		search:[id,...stages.map(row => row.label ?? row.item_id),...stages.map(row => row.item_evolve_level),
			...stages.map(row => row.item_name)].join(' ').toLowerCase(),
	}));
	// Retain the published high-water mark when a draft removes or moves its last stage.
	function next(field: (row: ContentItem) => string | null | undefined) {
		const max = [...published,...rows].reduce((n,row) => Math.max(n,Number(field(row))),0);
		return max < 4294967295 ? String(max + 1) : '';
	}
	return { groups, nextId:next(row => row.key.id), nextChain:next(row => row.item_evo_id) };
}

export function matchingChains(groups: EvolutionGroup[], search:string, type:string) {
	const q = search.trim().toLowerCase();
	return groups.filter(group => (!type || group.types.includes(type)) && group.search.includes(q));
}

export function stageSeed(id:string, chain:string, last?:ContentItem) {
	return {
		new:1, stage:id, item_evo_id:chain, item_evolve_level:String(Number(last?.item_evolve_level ?? 0) + 1),
		type:last?.type ?? '1', sub_type:last?.sub_type ?? '0', required_amount:last?.required_amount ?? '1',
	};
}

export type Catalog = Map<string,string>;
export function stageSubtype(stage:Pick<ContentItem,'type' | 'sub_type'>, names?:Catalog) {
	const sub = stage.sub_type ?? '';
	if (stage.type === '1') return experienceTypes[Number(sub)] ?? sub;
	if (stage.type === '2') return sub === '0' ? 'Any level' : 'Level ' + sub + '+';
	if (stage.type === '3' || stage.type === '4')
		return sub.split('.').map(id => names?.has(id) ? names.get(id) + ' (#' + id + ')' : '#' + id).join(', ');
	return sub;
}

export async function loadEvolutionRows(api: Pick<Api,'contentSearch'>, stopped: () => boolean) {
	const rows:ContentItem[] = [];
	const seen = new Set<string>();
	let after:string | undefined;
	let calls = 0;
	do {
		await paceBatch(calls++);
		if (stopped()) return [];
		const page = await api.contentSearch(evolutionTable,{ limit:500,after });
		for (const row of page.items) {
			if (!row.key.id || !row.item_evo_id || seen.has(row.key.id))
				throw new Error('Stage selection changed. Refresh chains.');
			seen.add(row.key.id);
			rows.push(row);
		}
		if (page.next && (!page.items.length || page.next === after || rows.length >= 20000))
			throw new Error('Cannot show complete chains. Open the paged stage list.');
		after = page.next ?? undefined;
	} while (after);
	return rows;
}

// Existing stages already carry item names. Resolve only new item links in this draft.
// Missing items and failed lookups leave the ID available for inspection.
export async function draftItemNames(api: Pick<Api,'contentRow'>, published: ContentItem[], changes: ChangeSetRow[], stopped: () => boolean) {
	const names:Catalog = new Map();
	const known = new Set(published.map(row => row.label ?? row.item_id));
	for (const change of changes) if (change.table === 'items' && (!change.after || 'Name' in change.after)) known.add(change.key.id);
	let calls = 0;
	for (const change of changes) {
		const id = change.after?.item_id;
		if (change.table !== evolutionTable || !id || known.has(id)) continue;
		known.add(id);
		if (stopped()) break;
		await paceBatch(calls++);
		if (stopped()) break;
		try {
			const item = await api.contentRow('items',{id});
			if (item.key.id === id && item.row.Name) names.set(id,item.row.Name);
		} catch { /* The stage remains usable by ID. */ }
	}
	return names;
}
