import type { Api } from './api';
import { suggestNpcSpellType } from './npcSpells';
import { paceBatch } from './drafts';
import type { ChangeSetRow, ContentItem, RowValues } from './api-types';

// zone/bot.cpp uses class number + 3000. Custom parents can use other IDs.
export const botLists: Record<string, string> = {
	3001: 'Warrior', 3002: 'Cleric', 3003: 'Paladin', 3004: 'Ranger',
	3005: 'Shadow Knight', 3006: 'Druid', 3007: 'Monk', 3008: 'Bard',
	3009: 'Rogue', 3010: 'Shaman', 3011: 'Necromancer', 3012: 'Wizard',
	3013: 'Magician', 3014: 'Enchanter', 3015: 'Beastlord', 3016: 'Berserker',
};

// common/spdat.h, including the depart and discipline commands
export const botTypes: Record<string, string> = {
	0: 'Nuke', 1: 'Regular Heal', 2: 'Root', 3: 'Buff',
	4: 'Escape', 5: 'Pet', 6: 'Lifetap', 7: 'Snare',
	8: 'DoT', 9: 'Dispel', 10: 'In-Combat Buff', 11: 'Mez',
	12: 'Charm', 13: 'Slow', 14: 'Debuff', 15: 'Cure',
	16: 'Resurrect', 17: 'Hate Reduction', 18: 'In-Combat Buff Song', 19: 'Out-of-Combat Buff Song',
	20: 'Pre-Combat Buff', 21: 'Pre-Combat Buff Song', 22: 'Fear', 23: 'Stun',
	24: 'Hate Line', 25: 'Group Cure', 26: 'Complete Heal', 27: 'Fast Heal',
	28: 'Very Fast Heal', 29: 'Group Heal', 30: 'Group Complete Heal', 31: 'Group HoT Heal',
	32: 'HoT Heal', 33: 'AE Nuke', 34: 'AE Rain', 35: 'AE Mez',
	36: 'AE Stun', 37: 'AE Debuff', 38: 'AE Slow', 39: 'AE Snare',
	40: 'AE Fear', 41: 'AE Dispel', 42: 'AE Root', 43: 'AE DoT',
	44: 'AE Lifetap', 45: 'AE Hate Line', 46: 'PBAE Nuke', 47: 'Pet Buff',
	48: 'Pet Regular Heal', 49: 'Pet Complete Heal', 50: 'Pet Fast Heal', 51: 'Pet Very Fast Heal',
	52: 'Pet HoT Heal', 53: 'Pet Cure', 54: 'Damage Shield', 55: 'Resist Buff',
	56: 'Pet Damage Shield', 57: 'Pet Resist Buff', 100: 'Teleport', 101: 'Lull', 102: 'Succor',
	103: 'Bind Affinity', 104: 'Identify', 105: 'Levitate', 106: 'Rune',
	107: 'Water Breathing', 108: 'Size', 109: 'Invisibility', 110: 'Movement Speed',
	111: 'Send Home', 112: 'Summon Corpse', 113: 'AE Lull',
	200: 'Discipline', 201: 'Aggressive discipline', 202: 'Defensive discipline', 203: 'Utility discipline',
};

export const comparisons = ['Equal', 'Not equal', 'At least', 'At most', 'Greater', 'Less', 'Any', 'Not any', 'Between', 'Not between'];

export function botSpellProblems(row: RowValues) {
	const problems: Record<string, string> = {};
	function range(key: string, low: number, high: number) {
		const value = row[key] ?? '';
		if (!/^-?\d+$/.test(value) || Number(value) < low || Number(value) > high)
			problems[key] = `Enter a whole number from ${low} to ${high}.`;
	}
	range('id', 1, 4294967295);
	range('npc_spells_id', 1, 2147483647);
	range('spell_id', 2, 2147483647);
	range('minlevel', 0, 255);
	range('maxlevel', 0, 255);
	range('min_hp', 0, 100);
	range('max_hp', 0, 100);
	range('resist_adjust', -32768, 32767);
	range('bucket_comparison', 0, comparisons.length - 1);
	if (!Object.hasOwn(botTypes, row.type ?? '')) problems.type = 'Choose a bot spell type.';
	if (Number(row.minlevel) > Number(row.maxlevel)) problems.maxlevel = 'Below minimum level.';
	if (Number(row.max_hp) && Number(row.min_hp) > Number(row.max_hp)) problems.max_hp = 'Below minimum HP.';
	if (!!row.bucket_name !== !!row.bucket_value) problems.bucket_name = 'Provide both bucket name and value or neither.';
	return problems;
}

// AI_AddBotSpells suppresses a parent spell by ID before checking the child's
// level or bucket. This is list composition, independent of a particular bot.
export function previewBotSpells(list: string, parent: string, published: ContentItem[], changes: ChangeSetRow[], showOverridden = false) {
	const entries = new Map(published.map(row => [Number(row.key.id), row]));
	const spells = new Map(published.map(row => [Number(row.label), {
		spell_name:row.spell_name, spell_mana:row.spell_mana, spell_recast:row.spell_recast,
	}]));
	for (const change of changes) {
		if (change.table === 'spells_new') {
			const key = Number(change.key.id);
			const data = change.after;
			if (!data) spells.delete(key);
			else spells.set(key,{ spell_name:data.name ?? undefined,spell_mana:data.mana,spell_recast:data.recast_time });
		}
		if (change.table !== 'bot_spells_entries') continue;
		const id = Number(change.key.id);
		entries.delete(id);
		const after = change.after;
		if (after) entries.set(id, { ...after, key: change.key, label: after.spell_id, draft: true });
	}
	const rows = [...entries.values()];
	const direct = rows.filter(row => row.npc_spells_id === list);
	const overrides = new Set(direct.map(row => row.label));
	const inherited = Number(parent) && parent !== list
		? rows.filter(row => row.npc_spells_id === parent && (showOverridden || !overrides.has(row.label))) : [];
	return [...direct, ...inherited].map(row => {
		const spell = spells.get(Number(row.label));
		return {
			...row, spell_name:spell?.spell_name, spell_mana:spell?.spell_mana, spell_recast:spell?.spell_recast,
			inherited:row.npc_spells_id !== list, overridden:row.npc_spells_id !== list && overrides.has(row.label),
		};
	});
}

export type BotSpellDirectory = { items: { id:string; name:string; parent_list:string; spell_count:string }[]; nextId:string };
export function botDirectory(directory: BotSpellDirectory, q: string) {
	const term = q.trim().toLowerCase();
	return directory.items.filter(item => Object.hasOwn(botLists,item.id) && (/^\d+$/.test(term)
		? Number(item.id) === Number(term)
		: item.name.toLowerCase().includes(term) || botLists[item.id].toLowerCase().includes(term)));
}

export function nextBotEntry(nextId: string, changes: ChangeSetRow[]) {
	if (!/^[1-9]\d*$/.test(nextId)) return '';
	const used = new Set(changes.filter(c => c.table === 'bot_spells_entries').map(c => Number(c.key.id)));
	let id = Number(nextId);
	while (id <= 4294967295 && used.has(id)) id++;
	return id <= 4294967295 ? String(id) : '';
}

// Map NPC spell flags to distinct bot categories. Special command types need manual selection.
export function suggestBotSpellType(spell: RowValues) {
	const mapping: Record<string,string> = {
		1:'0', 2:'1', 4:'2', 8:'3', 32:'5', 128:'7', 256:'8', 512:'9', 2048:'11', 4096:'12', 8192:'13',
	};
	return mapping[suggestNpcSpellType(spell)] ?? '';
}

export async function loadBotEntries(api: Pick<Api,'contentSearch'>, list: string, stopped: () => boolean) {
	const result: ContentItem[] = [];
	const seen = new Set<string>();
	let after: string | undefined;
	let calls = 0;
	do {
		await paceBatch(calls++ * 2);
		if (stopped()) return [];
		const page = await api.contentSearch('bot_spells_entries', { filters:{ npc_spells_id:list },limit:500,after });
		for (const item of page.items) {
			const id = item.key.id;
			if (!id || seen.has(id) || item.npc_spells_id !== list) throw new Error('Bot spell entries changed. Refresh the list.');
			seen.add(id);
			result.push(item);
		}
		if (page.next && (!page.items.length || page.next === after || result.length >= 20000))
			throw new Error('Cannot show the full list. Open the paged entries.');
		after = page.next ?? undefined;
	} while (after);
	return result;
}

export function botCast(row: ContentItem) {
	const mana = row.manacost === '-1' ? (row.spell_mana != null ? row.spell_mana + ' (spell)' : 'Spell') :
		row.manacost === '-2' ? 'Free' : row.manacost ?? '—';
	const recast = row.recast_delay == null ? '—' : Number(row.recast_delay) < 0 ?
		(row.spell_recast != null ? Number(row.spell_recast) / 1000 + ' s (spell)' : 'Spell') :
		Number(row.recast_delay) >= 10000 ? 'Ignored by zone' : row.recast_delay + ' s';
	return { mana, recast, resist:row.resist_adjust === '0' ? 'Spell' : row.resist_adjust ?? '—' };
}
export const botColumns = {
	spell_name:'Spell', type:'Type', manacost:'Mana', priority:'Priority', recast_delay:'Recast', minlevel:'Minimum level',
	maxlevel:'Maximum level', min_hp:'Minimum HP', max_hp:'Maximum HP', resist_adjust:'Resist',
	bucket_name:'Bucket name', bucket_value:'Bucket value', bucket_comparison:'Comparison',
};
export type BotColumn = keyof typeof botColumns;
type Preview = ReturnType<typeof previewBotSpells>[number];
export function botSpellPage(rows: Preview[], q: string, key: BotColumn, descending: boolean) {
	const term = q.trim().toLowerCase();
	function compare(a: Preview,b: Preview) {
		const label = (row: Preview) => row.spell_name ?? '';
		const name = label(a).localeCompare(label(b));
		if (key === 'spell_name') return name;
		if (key === 'type') return (botTypes[a.type ?? ''] ?? '').localeCompare(botTypes[b.type ?? ''] ?? '');
		if (key === 'bucket_name' || key === 'bucket_value') return (a[key] ?? '').localeCompare(b[key] ?? '');
		function value(row: Preview) {
			if (key === 'manacost' && row.manacost === '-1') return Number(row.spell_mana ?? -1);
			if (key === 'recast_delay' && Number(row.recast_delay) < 0) return Number(row.spell_recast ?? -1000) / 1000;
			return Number(row[key]);
		}
		return value(a) - value(b) || name;
	}
	return rows.filter(row => !term || row.label === term || row.spell_name?.toLowerCase().includes(term))
		.sort((a,b) => compare(a,b) * (descending ? -1 : 1) || Number(a.key.id) - Number(b.key.id));
}
