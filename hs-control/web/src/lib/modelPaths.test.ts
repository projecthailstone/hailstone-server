import { expect, it } from 'vitest';
import { modelLinks, modelRoots } from './modelLinks';
import { modelPaths } from './modelPaths';

it('offers the registered beta models with paths and excludes models reachable only by following a link', () => {
	expect(new Set(modelRoots).size).toBe(41);
	expect(modelRoots).not.toContain('BotSpellsEntry');
	expect(modelRoots.reduce((sum, name) => sum + modelPaths(name).length, 0)).toBe(5899);
	expect(modelLinks.Item.table).toBe('items');
	expect(modelPaths('Item')).toHaveLength(186);
	expect(modelPaths('NpcType')).toHaveLength(227);
	expect(modelPaths('Merchantlist')).toHaveLength(313);
	expect(modelPaths('SpellsNew')).toHaveLength(139);
});

it('includes closing edges once per branch and keeps the longest relationships', () => {
	const paths = modelPaths('Item');
	expect(paths).toContain('AlternateCurrencies.Item');
	expect(paths.some(path => path.startsWith('AlternateCurrencies.Item.'))).toBe(false);
	expect(paths).toContain('Merchantlists.Items');
	expect(Math.max(...modelPaths('PlayerEventLog').map(path => path.split('.').length))).toBe(13);
});

it('returns distinct paths sorted by label and handles absent models', () => {
	for (const name of modelRoots) {
		const paths = modelPaths(name);
		expect(paths.length).toBeGreaterThan(0);
		expect(paths).toEqual([...new Set(paths)].sort());
	}
	expect(modelPaths('NoSuchModel')).toEqual([]);
	expect(modelPaths('constructor')).toEqual([]);
});
