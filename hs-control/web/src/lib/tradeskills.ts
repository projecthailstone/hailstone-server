import type { Api } from './api';
import type { PutRow, RowValues } from './api-types';
import { utf8Bytes } from './columns';
import { paceBatch } from './drafts';
import { entryDefaults, recipeProblems, roles } from './recipes';

export const recipeTable = 'tradeskill_recipe', entriesTable = 'tradeskill_recipe_entries';
export type Role = keyof typeof roles;
export const sorts: Record<string, string> = { name:'Name', id:'ID', trivial:'Trivial', skillneeded:'Skill needed' };
export const limit = 25;
export type RecipePage = {
	total: number; counts: Record<string,number>; nextId: string; nextEntry: string;
	items: { id:string; name:string; tradeskill:string; skillneeded:string; trivial:string; enabled:string; quest:string; entries:string }[];
};
export type Item = { name: string; icon: string | null };
export type RecipeData = { row: RowValues; entries: RowValues[]; items: Record<string,Item>; nextId:string; nextEntry:string };
export type RecipeModel = { row: RowValues; entries: RowValues[]; removed: string[] };
export type RecipePlan = { title: string; changes: { before?: RowValues; put: PutRow }[] };

// Common item_data.h BagType names take precedence where beta labels differ.
// 60 and 255 are extra legacy labels outside the runtime BagType enum.
export const containers: Record<string,string> = {
	0:'Small Bag', 1:'Large Bag', 2:'Quiver', 3:'Belt Pouch', 4:'Wrist Pouch', 5:'Backpack', 6:'Small Chest',
	7:'Large Chest', 8:'Bandolier', 9:'Medicine Bag', 10:'Tool Box (Tinkering Table)', 11:'Lexicon',
	12:'Mortar (Poison Making Table)', 13:'Quest Container', 14:'Mixing Bowl', 15:'Oven', 16:'Sewing Kit (Loom)',
	17:'Forge', 18:'Fletching Kit', 19:'Brew Barrel', 20:"Jeweler's Kit", 21:'Pottery Wheel', 22:'Kiln',
	23:'Keymaker', 24:'Wizard Lexicon', 25:'Magician Lexicon', 26:'Necromancer Lexicon', 27:'Enchanter Lexicon',
	28:'Unknown (28)', 29:'Concordance of Research', 30:'Always Works (Alchemy Table)', 31:'High Elf Forge',
	32:'Dark Elf Forge', 33:'Ogre Forge', 34:'Dwarf Forge', 35:'Gnome Forge', 36:'Barbarian Forge',
	37:'Unknown (37)', 38:'Iksar Forge', 39:'Human Forge (Freeport)', 40:'Human Forge (Qeynos)',
	41:'Halfling Tailoring', 42:'Erudite Tailoring', 43:'Wood Elf Tailoring', 44:'Wood Elf Fletching',
	45:'Iksar Pottery', 46:'Tackle Box', 47:'Troll Forge', 48:'Wood Elf Forge', 49:'Halfling Forge',
	50:'Erudite Forge', 51:"Trader's Satchel", 52:'Froglok Forge', 53:'Augmentation Sealer', 54:'Ice Cream Churn',
	55:'Transformation Mold', 56:'Detransformation Mold', 57:'Unattuner', 58:'Tradeskill Bag', 59:'Collectible Bag',
	60:'No Deposit (legacy)', 255:'Taanan (legacy)',
};
export const suggestions: Record<string,number[]> = {
	55:[46], 56:[12], 57:[10], 58:[11,24,25,26,27,29], 59:[9,30], 60:[15,14,54], 61:[16,41,42,43],
	63:[17,31,32,33,34,35,36,38,39,40,47,48,49,50,52], 64:[18,44], 65:[19], 68:[20], 69:[21,22,45], 75:[13],
};

export function recipeFilters(query: Record<string,string> = {}) {
	return { q:query.q ?? '', skill:query.skill ?? '', maxTrivial:query.maxTrivial ?? '',
		sort:query.sort ?? 'name', direction:query.direction ?? 'asc' };
}
export function recipeQuery(filter: ReturnType<typeof recipeFilters>, start: number) {
	const q = filter.q.trim();
	if (utf8Bytes(q) > 80 || /[\x00-\x1f\x7f]/.test(q)) throw new Error('Enter up to 80 UTF-8 bytes.');
	if (![filter.skill,filter.maxTrivial].every(v => v === '' || (/^(0|[1-9]\d*)$/.test(v) && Number(v) <= 32767)))
		throw new Error('Use a skill ID and maximum trivial between 0 and 32767.');
	if (!Object.hasOwn(sorts, filter.sort) || !['asc','desc'].includes(filter.direction) ||
		!Number.isInteger(start) || start < 0 || start > 4294967295) throw new Error('Invalid recipe sort or offset.');
	return { ...filter, q, offset:String(start), limit:String(limit) };
}

function positive(id: string | null): id is string {
	return !!id && /^[1-9]\d*$/.test(id) && Number(id) <= 2147483647;
}
export function checkRecipe(data: RecipeData, id: string) {
	const ids = new Set<string>();
	if (!positive(id) || data.row.id !== id) throw new Error('Recipe selection changed. Reload the record.');
	for (const entry of data.entries) {
		if (!positive(entry.id) || entry.recipe_id !== id || ids.has(entry.id))
			throw new Error('Recipe entry selection changed. Reload the record.');
		ids.add(entry.id);
	}
	return data;
}
export function recipeModel(next: string, skill: string, source?: RecipeData): RecipeModel {
	if (source) return { row:{ ...source.row }, entries:source.entries.map(entry => ({ ...entry })), removed:[] };
	return {
		row: { id:next, name:'', tradeskill:skill || '60', skillneeded:'0', trivial:'0', enabled:'0', quest:'0', nofail:'0',
			replace_container:'0', must_learn:'0', learned_by_item_id:'0', notes:'', min_expansion:'-1', max_expansion:'-1',
			content_flags:'', content_flags_disabled:'' },
		entries:[], removed:[],
	};
}
export function currentEntries(model: RecipeModel) {
	const removed = new Set(model.removed);
	return model.entries.filter(e => !removed.has(e.id!));
}
function entryId(first: string, index: number) {
	if (!positive(first) || Number(first) + index > 2147483647) throw new Error('No entry IDs available.');
	return String(Number(first) + index);
}
export function cloneRecipe(model: RecipeModel, next: string, first: string): RecipeModel {
	return {
		row: { ...model.row, id:next, name:(model.row.name ?? '') + ' (Clone)', enabled:'0' },
		entries:currentEntries(model).map((e,i) => ({ ...e, recipe_id:next, id:entryId(first,i) })),
		removed:[],
	};
}
export function newEntry(model: RecipeModel, first: string, role: Role, item: string): RowValues {
	if (role === 'iscontainer' && currentEntries(model).some(e => e.iscontainer === '1' && e.item_id === item))
		throw new Error('Container already selected.');
	const used = new Set(model.entries.map(e => e.id));
	let index = 0;
	while (used.has(entryId(first, index))) index++;
	return { id:entryId(first,index), item_id:item, ...entryDefaults(model.row.id ?? '',role) };
}

export function recipePlan(model: RecipeModel, source?: RecipeData, clone = false, remove = false): RecipePlan {
	const { row } = model;
	const old = clone ? undefined : source;
	if (source) checkRecipe(source,source.row.id!);
	if (!positive(row.id)) throw new Error('Use a positive recipe ID up to 2147483647.');
	if (old && old.row.id !== row.id) throw new Error('Recipe ID cannot change.');
	if (clone && (!source || source.row.id === row.id)) throw new Error('Choose a new ID for the clone.');
	if (remove && !old) throw new Error('Select a published recipe to delete.');
	const changes: RecipePlan['changes'] = [];
	function change(table: string, id: string, before?: RowValues, after?: RowValues) {
		const key = { id };
		if (!after) {
			if (before) changes.push({ before, put:{ table,key,op:'delete' } });
		} else if (!before) {
			changes.push({ put:{ table,key,op:'insert',row:{ ...after },partial:true } });
		} else {
			const fields = Object.fromEntries(Object.entries(after).filter(([k,v]) => k !== 'id' && v !== before[k]));
			if (Object.keys(fields).length) changes.push({ before,put:{ table,key,op:'update',row:fields,partial:true } });
		}
	}
	const previous = new Map(old?.entries.map(e => [e.id!,e]));
	if (!remove) {
		const issues = Object.entries(recipeProblems(recipeTable,row));
		if (issues.length) throw new Error(issues[0][0] + ' · ' + issues[0][1]);
		for (const k of ['tradeskill','trivial','skillneeded']) {
			if (!/^\d+$/.test(row[k] ?? '') || Number(row[k]) > 32767) throw new Error(k + ' must be between 0 and 32767.');
		}
		change(recipeTable,row.id,old?.row,row);
		const entries = currentEntries(model);
		const ids = new Set<string>();
		for (const e of entries) {
			if (!positive(e.id) || ids.has(e.id)) throw new Error('Invalid or duplicate entry ID.');
			ids.add(e.id);
			const after = { ...e,recipe_id:row.id };
			const errors = Object.entries(recipeProblems(entriesTable,after));
			if (errors.length) throw new Error('Entry #' + e.id + ' · ' + errors[0][0] + ' · ' + errors[0][1]);
			change(entriesTable,e.id,previous.get(e.id),after);
			previous.delete(e.id);
		}
		if (row.enabled === '1') {
			if (!entries.some(e => e.iscontainer === '1')) throw new Error('Add a container.');
			const count = entries.reduce((n,e) => n + Number(e.componentcount),0);
			if (!count || count > 10) throw new Error('Use 1 to 10 components in total.');
			if (row.quest !== '1' && !entries.some(e => Number(e.successcount) > 0))
				throw new Error('Add a success product or mark the recipe as a quest.');
		}
	}
	for (const [id,before] of previous) change(entriesTable,id,before);
	if (remove) change(recipeTable,row.id,old?.row);
	if (!changes.length) throw new Error('No changes to stage.');
	return { title:(remove ? 'Delete' : clone ? 'Clone' : old ? 'Edit' : 'Create') + ' recipe #' + row.id, changes };
}

export async function stageRecipe(api: Pick<Api, 'call' | 'contentRow' | 'createChangeset' | 'putRow'>, source: RecipeData | undefined,
	plan: RecipePlan, progress: (draft: number, count: number) => void, disposed: () => boolean) {
	const stale = 'Recipe data changed. Reload before staging.';
	if (source) {
		const fresh = await api.call<RecipeData>('GET recipe', { query: { id: source.row.id! } });
		if (JSON.stringify(fresh) !== JSON.stringify(source)) throw new Error(stale);
	}
	const puts: PutRow[] = [];
	let checked = 0;
	for (const { before, put } of plan.changes) {
		if (!before) { puts.push(put); continue; }
		await paceBatch(checked++);
		if (disposed()) return;
		const stored = await api.contentRow(put.table, put.key);
		if (!stored.editable || !stored.base_hash || Object.keys(before).some(k => before[k] !== stored.row[k])) throw new Error(stale);
		puts.push({ ...put, base_hash: stored.base_hash });
	}
	if (disposed()) return;
	const { id } = await api.createChangeset(plan.title, 'Tradeskill editor');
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

export function checkLearningBit(value:string | null, bit:number, checked:boolean) {
	if (bit === 1 || bit === 2) {
		// Keep the legacy 5/6 family on a mode switch. Mode 4 by itself is invalid.
		return String(checked ? (Number(value) & ~3) | bit : Number(value) & ~15);
	}
	return String(checked ? Number(value) | bit : Number(value) & ~bit);
}
