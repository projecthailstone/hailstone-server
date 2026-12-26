import { describe, expect, it } from 'vitest';
import repoHeader from '../../../../../common/repositories/base/base_items_repository.h?raw';
import itemDataHeader from '../../../../../common/item_data.h?raw';
import {
	augRestrictions,
	augSlotTypes,
	bagTypes,
	itemClasses,
	itemEffectTypes,
	itemSizes,
	itemsLayout,
	itemTypes,
} from './items';
import { layouts } from './index';

function parseRepoColumns(source: string): Set<string> {
	const start = source.indexOf('static std::vector<std::string> Columns()');
	expect(start).toBeGreaterThan(-1);
	const block = source.slice(start, source.indexOf('};', start));
	return new Set([...block.matchAll(/"`?([^"`]+)`?"/g)].map((m) => m[1]));
}

describe('items layout', () => {
	const repoColumns = parseRepoColumns(repoHeader);

	it('is registered under items', () => {
		expect(layouts.items).toBe(itemsLayout);
	});

	it('names only columns present in BaseItemsRepository', () => {
		expect(repoColumns.size).toBeGreaterThan(250);
		for (const section of itemsLayout.sections) {
			for (const col of section.columns) {
				expect(repoColumns.has(col), `unknown section column ${col}`).toBe(true);
			}
		}
		for (const col of Object.keys(itemsLayout.fields)) {
			expect(repoColumns.has(col), `unknown field column ${col}`).toBe(true);
		}
	});

	it('places no column in more than one section', () => {
		const seen = new Map<string, string>();
		for (const section of itemsLayout.sections) {
			for (const col of section.columns) {
				expect(seen.has(col), `${col} appears in both "${seen.get(col)}" and "${section.title}"`).toBe(false);
				seen.set(col, section.title);
			}
		}
	});

	it('uses select widgets for inverted nodrop and norent columns', () => {
		for (const col of ['nodrop', 'norent']) {
			const field = itemsLayout.fields[col];
			expect(field?.widget?.kind).toBe('select');
			expect(field?.hint).toContain('0 =');
		}
	});

	it('uses only unsigned 32-bit values in flags widgets', () => {
		const flagCols = Object.entries(itemsLayout.fields).filter(([, f]) => f.widget?.kind === 'flags');
		expect(flagCols.map(([k]) => k).sort()).toEqual(['augtype', 'classes', 'deity', 'races', 'slots']);
		for (const [col, field] of flagCols) {
			if (field.widget?.kind !== 'flags') continue;
			for (const bit of field.widget.bits) {
				expect(Number.isInteger(bit.value) && bit.value > 0 && bit.value <= 0xffffffff, `${col}:${bit.label}`).toBe(true);
			}
		}
	});

	it('matches the enums in common/item_data.h', () => {
		expect(itemDataHeader).toContain('enum ItemClass');
		expect(Object.keys(itemClasses)).toEqual(['0', '1', '2']);
		expect(Object.keys(itemSizes)).toEqual(['0', '1', '2', '3', '4']);
		expect(Object.keys(itemEffectTypes)).toEqual(['0', '1', '2', '3', '4', '5', '6', '7']);
		expect(Object.keys(augRestrictions)).toHaveLength(19);
		expect(Object.keys(bagTypes)).toHaveLength(60);
		expect(augSlotTypes['0']).toBe('None');
		expect(augSlotTypes['31']).toContain('Test');
		expect(augSlotTypes['255']).toBe('All');
		expect(itemTypes['0']).toBe('1H Slash');
		expect(itemTypes['54']).toBe('Augmentation');
		expect(itemTypes['66']).toBe('Collectible');
		expect(itemTypes['67']).toBe('Container');
		expect(itemTypes['255']).toBe('All');
	});
});
