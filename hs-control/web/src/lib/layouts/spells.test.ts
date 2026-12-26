import { describe, expect, it } from 'vitest';
import repoHeader from '../../../../../common/repositories/base/base_spells_new_repository.h?raw';
import { layouts } from './index';
import { spellEffects } from './spellEffects';
import { spellsLayout } from './spells';

function baseColumns(header: string): Set<string> {
	const start = header.indexOf('static std::vector<std::string> Columns()');
	const body = header.slice(start, header.indexOf('};', start));
	return new Set([...body.matchAll(/"`?([^"`]+)`?"/g)].map((m) => m[1]));
}

describe('spells_new layout', () => {
	const validColumns = baseColumns(repoHeader);

	it('is registered for spells_new', () => {
		expect(layouts.spells_new).toBe(spellsLayout);
	});

	it('only names columns that exist in base_spells_new_repository.h', () => {
		expect(validColumns.size).toBeGreaterThan(200);
		for (const section of spellsLayout.sections) {
			for (const col of section.columns) {
				expect(validColumns.has(col), `unknown column in section "${section.title}": ${col}`).toBe(true);
			}
		}
		for (const col of Object.keys(spellsLayout.fields)) {
			expect(validColumns.has(col), `unknown column in fields: ${col}`).toBe(true);
		}
	});

	it('never places a column in two sections', () => {
		const seen = new Map<string, string>();
		for (const section of spellsLayout.sections) {
			for (const col of section.columns) {
				expect(seen.has(col), `column "${col}" appears in both "${seen.get(col)}" and "${section.title}"`).toBe(false);
				seen.set(col, section.title);
			}
		}
	});

	it('uses spellEffects for effectid1..12 and labels classes1..16 with a 255 hint', () => {
		for (let i = 1; i <= 12; i++) {
			const field = spellsLayout.fields[`effectid${i}`];
			expect(field?.widget).toEqual({ kind: 'select', options: spellEffects });
		}
		for (let i = 1; i <= 16; i++) {
			const field = spellsLayout.fields[`classes${i}`];
			expect(field?.label).toBeTruthy();
			expect(field?.hint).toContain('255');
		}
	});
});
