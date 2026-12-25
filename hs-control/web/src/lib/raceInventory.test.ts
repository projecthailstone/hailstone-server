import { expect, it } from 'vitest';
import { raceAliases, raceInventory, scopeInventory, raceZones, matchingRaces, modelLocation, withAliases } from './raceInventory';

const local = { id: 7, short_name: 'hill', long_name: 'Green Ridge', import_type: 'Local' };
const source = {
	source_file: 'bird.s3d', is_global: false, models: [{ code: 'BIR' }, { code: 'BIR' }],
	zones: [local, { id: 8, short_name: 'lake', long_name: 'Blue Water', import_type: 'Imported' }],
};
const race = {
	race_id: 1, description: 'Snow Bird', male_gender_model_code: 'SNO',
	sources: [source, { source_file: 'sky.s3d', is_global: true, models: null, zones: null }],
};
const inventory = raceInventory({ races: [race, { race_id: 2, description: 'Fox', sources: [] }] });

it('adds local name aliases without changing the original inventory or adding absent races', () => {
	const base = raceInventory({ races: [race, { race_id: 2, description: 'Fox' },
		{ race_id: 3, description: 'N/A' }, { race_id: 4, description: 'N/A' }] });
	const aliases = raceAliases("export const RACES = {\r\n  '1': 'Frost Owl',\r\n  '2': 'fox',\r\n  '3': 'Bat',\r\n  '5': 'Ox'\r\n};\r\n");
	const index = withAliases(base, aliases);
	expect([...index.values()].map(r => r.name)).toEqual(['Snow Bird · Frost Owl', 'Fox', 'Bat', 'Unknown race']);
	expect(matchingRaces(index, 'Owl  SNO', 7, false)).toEqual([1]);
	expect(matchingRaces(index, 'Owl', 8, false)).toEqual([1]);
	expect(matchingRaces(index, 'Owl', 9, false)).toEqual([]);
	expect(matchingRaces(index, '7', 0, false)).toEqual([]);
	expect(scopeInventory(index, 'Local').get(1)?.search).toContain('frost owl');
	expect(withAliases(base, new Map()).get(1)?.name).toBe('Snow Bird');
	expect(base.get(3)?.name).toBe('Unknown race');
});

it('accepts only a bounded static alias table', () => {
	for (const row of ["'0': 'A',\n'0': 'B'", "'00': 'A'", "'1': ' '", "'2': 'a\tb'", "'2': getName()",
		"'3': 'A' + 'B'", "'1': 'A'\n'2': 'B'", "'0': '" + 'x'.repeat(129) + "'", "'9007199254740992': 'A'"]) {
		expect(() => raceAliases('export const RACES = {\n' + row + '\n};')).toThrow('Invalid race inventory');
	}
	const valid = "export const RACES = {\n  '0': 'Zero',\n};";
	expect(raceAliases(valid).get(0)).toBe('Zero');
	for (const file of ['', valid + '\nrun()', ' '.repeat(256 * 1024) + valid]) {
		expect(() => raceAliases(file)).toThrow('Invalid race inventory');
	}
});

it('indexes only known display fields and supports missing model and zone lists', () => {
	const all = scopeInventory(inventory, '');
	expect(all.size).toBe(2);
	expect(all.get(1)?.search).toBe('snow bird sno bird.s3d bir green ridge (hill, 7) blue water (lake, 8) sky.s3d');
	expect(all.get(2)?.search).toBe('fox');
});

it('filters mixed archives by individual zone without mutating other scopes', () => {
	const global = scopeInventory(inventory, 'Global');
	expect(global.size).toBe(1);
	expect(global.get(1)?.search).toBe('snow bird sno sky.s3d');
	expect(scopeInventory(inventory, 'Local').get(1)?.search).toBe('snow bird sno bird.s3d bir green ridge (hill, 7)');
	expect(scopeInventory(inventory, 'Imported').get(1)?.search).toBe('snow bird sno bird.s3d bir blue water (lake, 8)');
	expect(inventory.get(1)?.sources[0].zones).toHaveLength(2);
});

it('refuses duplicates, invalid identifiers, unknown zone types and oversized fields', () => {
	for (const races of [[], [race, race], [{ ...race, race_id: -1 }], [{ ...race, description: 'x'.repeat(129) }],
		[{ ...race, sources: [{ ...source, zones: [{ ...local, import_type: 'Unknown' }] }] }],
		[{ ...race, sources: Array(129).fill(source) }]]) {
		expect(() => raceInventory({ races })).toThrow('Invalid race inventory');
	}
});

it('includes imageless races and counts each race only once for a zone', () => {
	const index = raceInventory({ races: [
		{ ...race, sources: [source, source] },
		{ race_id: 2, description: 'Global', sources: [race.sources[1]] },
		{ race_id: 3, description: 'No preview' },
	] });
	expect(raceZones(index).map(z => [z.id, z.count])).toEqual([[8,1],[7,1]]);
	expect(matchingRaces(index, '', 7, true)).toEqual([1,2]);
	expect(matchingRaces(index, '', 7, false)).toEqual([1]);
	expect(matchingRaces(index, 'SNO lake', 7, false)).toEqual([1]);
	expect(matchingRaces(index, 'preview', 0, true)).toEqual([3]);
	expect(modelLocation('SNO', 'Bird.EQG')).toBe('SNO,Bird');
	expect(modelLocation('BIR', 'bird.s3d')).toBe('BIR,bird');
});
