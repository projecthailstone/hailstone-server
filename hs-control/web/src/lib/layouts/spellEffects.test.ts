import { describe, expect, it } from 'vitest';
import header from '../../../../../common/spdat.h?raw';
import { spellEffects } from './spellEffects';

describe('spell effect names', () => {
	it('lists every id in namespace SpellEffect', () => {
		const block = header.slice(header.indexOf('namespace SpellEffect {'));
		const ids = [...block.slice(0, block.indexOf('\n}')).matchAll(/^\s*constexpr int\s+\w+\s*=\s*(\d+)\s*;/gm)].map(m => m[1]);
		expect(ids.length).toBeGreaterThan(400);
		expect(Object.keys(spellEffects).sort()).toEqual([...new Set(ids)].sort());
	});
});
