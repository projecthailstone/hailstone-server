import { expect, it } from 'vitest';
import { castLabels, listQuery, npcSpellProblems, previewSpells, sortSpellLists, suggestNpcSpellType } from './npcSpells';
import { parseHash } from './router';

it('sorts only the supplied page with stable ties, numeric IDs and counts, and case-insensitive names', () => {
	const page = [
		{ id: '2', name: 'Zed', parent_list: '10', spell_count: '2', npc_count: '100' },
		{ id: '10', name: ' alpha ', parent_list: '2', spell_count: '10', npc_count: '9' },
		{ id: '12', name: 'Alpha', parent_list: '0', spell_count: '2', npc_count: '10' },
	];
	const ids = (field: keyof typeof page[number], descending = false) =>
		sortSpellLists(page, { field, descending }).map(row => row.id);
	expect(ids('id', true)).toEqual(['12', '10', '2']);
	expect(ids('name')).toEqual(['10', '12', '2']);
	expect(ids('parent_list')).toEqual(['12', '10', '2']);
	expect(ids('spell_count', true)).toEqual(['10', '2', '12']);
	expect(ids('npc_count')).toEqual(['10', '12', '2']);
	expect(page.map(row => row.id)).toEqual(['2', '10', '12']);
});

it('reflects NPC casting defaults and the recast override cutoff', () => {
	const key = { id: '1' };
	expect(castLabels({ key, manacost: '-2', recast_delay: '-99', resist_adjust: '0' }))
		.toEqual({ mana: 'Free and instant', recast: 'Spell', resist: 'Spell' });
	expect(castLabels({ key, manacost: '-1', recast_delay: '0', resist_adjust: '-5' }))
		.toEqual({ mana: 'Spell', recast: '0 s', resist: '-5' });
	expect(castLabels({ key, recast_delay: '9999' }).recast).toBe('9999 s');
	expect(castLabels({ key, recast_delay: '10000' }).recast).toBe('Ignored by zone');
});

it('supports an exact list bookmark, bounded name search and paging', () => {
	expect(parseHash('#/npc-spell-lists?id=3002')).toMatchObject({ name: 'npc-spell-lists', query: { id: '3002' } });
	expect(listQuery('Cleric', 25)).toEqual({ q: 'Cleric', limit: 25, offset: 25 });
	expect(() => listQuery('é'.repeat(41), 0)).toThrow();
	expect(() => listQuery('4294967296', 0)).toThrow();
	expect(() => listQuery('', -1)).toThrow();
});

it('suppresses the parent spell even when direct and parent levels do not intersect', () => {
	const entry = { key: { id: '1' }, spellid: '3', minlevel: '1', maxlevel: '5' };
	const other = { key: { id: '2' }, spellid: '4' };
	const shadow = { ...entry, key: { id: '3' }, minlevel: '10', maxlevel: '20' };
	expect(previewSpells([entry], [other, shadow]).map(r => r.source)).toEqual(['Direct', 'Inherited', 'Overridden']);
	expect(previewSpells([], [])).toEqual([]);
});

it('validates single AI types, nullable overrides, level and HP bounds', () => {
	const row = { type: '2097152', spellid: '2', minlevel: '0', maxlevel: '255', min_hp: '75', max_hp: '0', resist_adjust: null };
	expect(npcSpellProblems(row)).toEqual({});
	expect(npcSpellProblems({ ...row, min_hp: null, max_hp: null })).toEqual({});
	expect(Object.keys(npcSpellProblems({ ...row, type: '3', spellid: '1', max_hp: '65', minlevel: '30', maxlevel: '25', resist_adjust: '32768' })))
		.toEqual(expect.arrayContaining(['type', 'spellid', 'max_hp', 'maxlevel', 'resist_adjust']));
});

it('suggests types from Hailstone effect codes and leaves uncertain cases for review', () => {
	expect(suggestNpcSpellType({ effectid1: '99' })).toBe('4');
	expect(suggestNpcSpellType({ effectid1: '128', effectid12: '3', effect_base_value12: '-30' })).toBe('128');
	expect(suggestNpcSpellType({ effectid1: '128' })).toBe('');
	expect(suggestNpcSpellType({ effectid1: '0', effect_base_value1: '70', goodEffect: '1' })).toBe('2');
	expect(suggestNpcSpellType({ effectid1: '0', effect_base_value1: '-70', goodEffect: '0', buffduration: '10' })).toBe('256');
	expect(suggestNpcSpellType({ effectid2: '71' })).toBe('32');
});
