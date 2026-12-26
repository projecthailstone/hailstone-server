import { describe, expect, it } from 'vitest';
import header from '../../../../../common/spdat.h?raw';
import { BLANK_SPELL_EFFECT, SPELL_EFFECT_COUNT, usedSpellSlots } from './spellSlots';

describe('spellSlots', () => {
	it('matches EFFECT_COUNT and SpellEffect::Blank in common/spdat.h', () => {
		expect(header).toMatch(new RegExp(`#define\\s+EFFECT_COUNT\\s+${SPELL_EFFECT_COUNT}\\b`));
		expect(header).toMatch(new RegExp(`constexpr int\\s+Blank\\s*=\\s*${BLANK_SPELL_EFFECT}\\s*;`));
	});

	it('returns used slots in order and hides blank (254) and empty slots', () => {
		const row = {
			effectid1: '0',
			effect_base_value1: '-100',
			effect_limit_value1: '0',
			max1: '0',
			formula1: '100',
			effectid2: '254',
			effect_base_value2: '0',
			effect_limit_value2: '0',
			max2: '0',
			formula2: '100',
			effectid3: '',
			effectid4: null,
			effectid5: '21',
			effect_base_value5: '4000',
			effect_limit_value5: '0',
			max5: '55',
			formula5: '100',
			effectid12: '9999',
			effect_base_value12: '1',
			effect_limit_value12: '2',
			max12: '3',
			formula12: '100',
		};
		expect(usedSpellSlots(row)).toEqual([
			{ slot: 1, effectId: '0', effectName: 'Current HP', base: '-100', limit: '0', max: '0', formula: '100' },
			{ slot: 5, effectId: '21', effectName: 'Stun', base: '4000', limit: '0', max: '55', formula: '100' },
			{ slot: 12, effectId: '9999', effectName: 'Unknown (9999)', base: '1', limit: '2', max: '3', formula: '100' },
		]);
	});

	it('returns an empty list when every slot is blank or missing', () => {
		const row: Record<string, string | null> = {};
		for (let i = 1; i <= 12; i++) row[`effectid${i}`] = '254';
		expect(usedSpellSlots(row)).toEqual([]);
		expect(usedSpellSlots({})).toEqual([]);
	});
});
