import { expect, it } from 'vitest';
import { npcFromHash, npcParams, playableIds, selectedNpcs, zoneNpcs } from './npcSearch';
import { href, parseHash } from './router';

it('restores zone-map searches with exact zero, shared and positive versions', () => {
	for (const version of ['0', '-1', '32767']) {
		const link = parseHash(zoneNpcs('East_Woods', version));
		expect(link.name).toBe('npc-search');
		expect(npcParams(npcFromHash(link.query))).toMatchObject({ zone: 'east_woods', version, sort: 'zone_name', direction: 'asc' });
	}
	for (const version of ['', '-2', '01', '32768', '0.0']) expect(() => npcFromHash({ zone: 'east', version })).toThrow();
	for (const zone of ['', 'bad zone', 'z'.repeat(33)]) expect(() => npcFromHash({ zone, version: '0' })).toThrow();
});

it('only stages selected IDs on the displayed page in result order', () => {
	const page = [{ id: '23' }, { id: '15' }, { id: '9' }];
	expect(selectedNpcs(page, ['101', '9', '9', '23'])).toEqual(['23', '9']);
	expect(selectedNpcs([], ['9'])).toEqual([]);
});

it('restores a shareable NPC search with numeric zero filters, sorted page and column filters', () => {
	const draft = npcFromHash({ level: '0', bodytype: '0', levelOp: 'ge', classes: '0, 5,5', races: '330,522',
		offset: '50', direction: 'desc', sort: 'hp', filters: '[{"field":"hp","op":"ge","value":"-1.5"}]' });
	const params = npcParams(draft, { hp: 'number' });
	expect(params).toMatchObject({ classes: '0,5', level: '0', bodytype: '0', races: '330,522', offset: '50', sort: 'hp' });
	const route = parseHash(href('/npc-search', params));
	expect(route.name).toBe('npc-search');
	expect(npcParams(npcFromHash(route.query))).toEqual(params);
	expect(playableIds.races.slice(-4)).toEqual(['128', '130', '330', '522']);
});

it('rejects invalid filters, sort names and pagination without accepting extra URL parameters', () => {
	const invalid: Record<string, string>[] = [{ q: 'é'.repeat(41) }, { q: '2147483648' }, { level: '256' }, { classes: '1,,2' },
		{ races: '65536' }, { classes: '256' }, { bodytype: '-1' }, { sort: 'constructor' }, { direction: 'random' },
		{ offset: '4294967296' }, { limit: '501' }, { limit: '0' }, { levelOp: 'in' }, { filters: '{}' }];
	for (const bad of invalid)
		expect(() => npcFromHash(bad)).toThrow();
	const params = npcParams(npcFromHash({ unexpected: 'ignored' }));
	expect(params).not.toHaveProperty('unexpected');
	expect(params).not.toHaveProperty('filters');
});

it('limits column predicates to supported names, operators, decimal syntax and UTF-8 byte lengths', () => {
	const validate = (field: string, op: string, value: string, count = 1) =>
		npcParams({ ...npcFromHash({}), filters: Array(count).fill({ field, op, value }) }, { hp: 'number', name: 'text' });
	expect(validate('name', 'lacks', 'é'.repeat(50), 8).filters).toBeTruthy();
	expect(validate('name', 'eq', '').filters).toBeTruthy();
	expect(() => validate('name', 'contains', '')).toThrow();
	for (const invalid of ['1e3', '1.', '.2', ' 2', ''])
		expect(() => validate('hp', 'eq', invalid)).toThrow();
	expect(() => validate('hp', 'contains', '3')).toThrow();
	expect(() => validate('name', 'ge', 'guard')).toThrow();
	expect(() => validate('name', 'eq', 'é'.repeat(51))).toThrow();
	expect(() => validate('other', 'eq', '2')).toThrow();
	expect(() => validate('hp', 'eq', '1', 9)).toThrow();
});
