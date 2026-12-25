import type { ContentItem, RowValues } from './api-types';
import { utf8Bytes } from './columns';

export type SpellList = { id: string; name: string; parent_list: string; spell_count: string; npc_count: string };
export type SpellUser = { id: string; name: string; level: string; zones: string[] };
export type SpellPage<T> = { total: number; items: T[] };
export const listHeadings = { id: 'ID', name: 'Name', parent_list: 'Parent', spell_count: 'Direct spells', npc_count: 'NPCs' };
export type ListSort = { field: keyof SpellList; descending: boolean };

export function sortSpellLists(rows: SpellList[], sort?: ListSort) {
	if (!sort) return rows;
	const { field, descending } = sort;
	return [...rows].sort((left, right) => {
		const a = left[field].trim().toLowerCase();
		const b = right[field].trim().toLowerCase();
		const order = field === 'name' ? (a < b ? -1 : a > b ? 1 : 0) : Number(a) - Number(b);
		return descending ? -order : order;
	});
}

export function castLabels(row: ContentItem) {
	const delay = row.recast_delay;
	return {
		mana: row.manacost === '-2' ? 'Free and instant' : row.manacost === '-1' ? 'Spell' : row.manacost ?? '—',
		recast: !delay ? '—' : Number(delay) < 0 ? 'Spell' : Number(delay) >= 10000 ? 'Ignored by zone' : delay + ' s',
		resist: !row.resist_adjust || row.resist_adjust === '0' ? 'Spell' : row.resist_adjust,
	};
}
export const entries = 'npc_spells_entries';

// Numeric values from common/spdat.h. The NPC casting switch handles Nuke through Debuff.
export const npcSpellTypes: Record<string, string> = {
	1: 'Nuke', 2: 'Heal', 4: 'Root', 8: 'Buff', 16: 'Escape', 32: 'Pet', 64: 'Lifetap', 128: 'Snare',
	256: 'Damage over time', 512: 'Dispel', 1024: 'In-combat buff', 2048: 'Mez', 4096: 'Charm', 8192: 'Slow', 16384: 'Debuff',
	32768: 'Cure', 65536: 'Resurrect', 131072: 'Hate reduction', 262144: 'In-combat buff song',
	524288: 'Out-of-combat buff song', 1048576: 'Pre-combat buff', 2097152: 'Pre-combat buff song',
};

export function npcSpellProblems(row: RowValues) {
	const problems: Record<string, string> = {};
	if (!Object.hasOwn(npcSpellTypes, row.type ?? '')) problems.type = 'Choose one spell type.';
	for (const [field, min, max] of [
		['id', 1, 4294967295], ['npc_spells_id', 1, 2147483647], ['spellid', 2, 2147483647],
		['minlevel', 0, 255], ['maxlevel', 0, 255], ['min_hp', 0, 100], ['max_hp', 0, 100],
		['resist_adjust', -32768, 32767],
	] as const) {
		if (!(field in row) || (['min_hp', 'max_hp', 'resist_adjust'].includes(field) && row[field] === null)) continue;
		const value = row[field] ?? '';
		if (!/^-?\d+$/.test(value) || Number(value) < min || Number(value) > max)
			problems[field] = 'Enter an integer from ' + min + ' to ' + max + '.';
	}
	if (Number(row.maxlevel) < Number(row.minlevel)) problems.maxlevel = 'Maximum level must cover the minimum.';
	if (Number(row.max_hp) && Number(row.max_hp) < Number(row.min_hp)) problems.max_hp = 'Use zero or at least the minimum HP.';
	return problems;
}

export function listQuery(q: string, offset: number) {
	if (utf8Bytes(q) > 80 || /[\x00-\x1f\x7f]/.test(q) || (/^\d+$/.test(q) && Number(q) > 4294967295))
		throw new Error('Use a name up to 80 UTF-8 bytes or a list ID up to 4294967295.');
	if (!Number.isInteger(offset) || offset < 0 || offset > 4294967295) throw new Error('Invalid page offset.');
	return { q, offset, limit: 25 };
}

export function previewSpells(direct: ContentItem[], parent: ContentItem[]) {
	// AI_AddNPCSpells checks for a direct spell ID regardless of its level range.
	const overrides = new Set(direct.map(row => row.spellid).filter(Boolean));
	return [
		...direct.map(row => ({ row, source: 'Direct' })),
		...parent.map(row => ({ row, source: row.spellid && overrides.has(row.spellid) ? 'Overridden' : 'Inherited' })),
	];
}

// Advisory only. These are Hailstone spell effects, not NPC spell type codes.
export function suggestNpcSpellType(spell: RowValues) {
	const effectTypes: Record<string, string> = {
		22: '4096', 27: '512', 31: '2048', 33: '32', 71: '32', 99: '4', 106: '32', 209: '512',
	};
	for (let i = 1; i <= 12; i++) {
		const effect = spell['effectid' + i] ?? '';
		const base = Number(spell['effect_base_value' + i]);
		if (Object.hasOwn(effectTypes, effect)) return effectTypes[effect];
		if (effect === '3' && base < 0) return '128';
		if (effect === '11' && base < 100 && spell.goodEffect === '0') return '8192';
		if (effect === '0' && base > 0 && spell.goodEffect === '1') return '2';
		if (effect === '0' && base < 0 && spell.goodEffect === '0') return Number(spell.buffduration) > 0 ? '256' : '1';
	}
	return spell.goodEffect === '1' ? '8' : '';
}
