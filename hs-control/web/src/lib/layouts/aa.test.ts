import { describe, expect, it } from 'vitest';
import abilityHeader from '../../../../../common/repositories/base/base_aa_ability_repository.h?raw';
import ranksHeader from '../../../../../common/repositories/base/base_aa_ranks_repository.h?raw';
import effectsHeader from '../../../../../common/repositories/base/base_aa_rank_effects_repository.h?raw';
import prereqsHeader from '../../../../../common/repositories/base/base_aa_rank_prereqs_repository.h?raw';
import aaHeader from '../../../../../zone/aa.h?raw';
import { aaAbilityLayout, aaCategories, aaLayouts } from './aa';
import { layouts } from './index';
import type { Layout } from './types';

function repositoryColumns(header: string): Set<string> {
	const start = header.indexOf('static std::vector<std::string> Columns()');
	expect(start).toBeGreaterThan(-1);
	const body = header.slice(start, header.indexOf('};', start));
	const cols = [...body.matchAll(/"([a-z0-9_]+)"/g)].map((m) => m[1]);
	expect(cols.length).toBeGreaterThan(0);
	return new Set(cols);
}

const tableHeaders: [string, Layout, string][] = [
	['aa_ability', aaLayouts.aa_ability, abilityHeader],
	['aa_ranks', aaLayouts.aa_ranks, ranksHeader],
	['aa_rank_effects', aaLayouts.aa_rank_effects, effectsHeader],
	['aa_rank_prereqs', aaLayouts.aa_rank_prereqs, prereqsHeader],
];

describe('AA layouts', () => {
	it('registers all four AA tables in layouts', () => {
		for (const [table, layout] of tableHeaders) {
			expect(layouts[table]).toBe(layout);
		}
	});

	it.each(tableHeaders)('%s names only columns from its base repository header and repeats none across sections', (_table, layout, header) => {
		const valid = repositoryColumns(header);
		const seen = new Set<string>();
		for (const section of layout.sections) {
			for (const column of section.columns) {
				expect(valid.has(column)).toBe(true);
				expect(seen.has(column)).toBe(false);
				seen.add(column);
			}
		}
		for (const column of Object.keys(layout.fields)) {
			expect(valid.has(column)).toBe(true);
		}
	});

	it('keeps aaCategories in step with namespace AACategory in zone/aa.h', () => {
		const start = aaHeader.indexOf('namespace AACategory {');
		expect(start).toBeGreaterThan(-1);
		const block = aaHeader.slice(start, aaHeader.indexOf('\n}', start));
		const ids = [...block.matchAll(/constexpr int\s+\w+\s*=\s*(-?\d+)\s*;/g)].map((m) => m[1]);
		expect(Object.keys(aaCategories).sort()).toEqual([...new Set(ids)].sort());
	});

	it('uses unshifted database class bits (bit 0 = Warrior, max 0xffff) for aa_ability.classes', () => {
		const widget = aaAbilityLayout.fields.classes?.widget;
		expect(widget?.kind).toBe('flags');
		if (widget?.kind !== 'flags') return;
		expect(widget.bits[0]).toEqual({ label: 'Warrior', value: 1 });
		expect(widget.bits[15]).toEqual({ label: 'Berserker', value: 32768 });
		expect(widget.bits.reduce((sum, b) => sum + b.value, 0)).toBe(0xffff);
	});
});
