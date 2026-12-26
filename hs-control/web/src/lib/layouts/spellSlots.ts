import type { RowValues } from '../api-types';
import { spellEffects } from './spellEffects';

// From common/spdat.h: #define EFFECT_COUNT 12 and SpellEffect::Blank = 254.
export const SPELL_EFFECT_COUNT = 12;
export const BLANK_SPELL_EFFECT = 254;

export interface SpellSlot {
	slot: number;
	effectId: string;
	effectName: string;
	base: string;
	limit: string;
	max: string;
	formula: string;
}

/** Used effect slots from a spells_new row, hiding empty/blank (254) slots. */
export function usedSpellSlots(row: RowValues): SpellSlot[] {
	const blank = String(BLANK_SPELL_EFFECT);
	const out: SpellSlot[] = [];
	for (let slot = 1; slot <= SPELL_EFFECT_COUNT; slot++) {
		const raw = row[`effectid${slot}`];
		if (raw === null || raw === undefined) continue;
		const effectId = raw.trim();
		if (effectId === '' || effectId === blank) continue;
		out.push({
			slot,
			effectId,
			effectName: Object.hasOwn(spellEffects, effectId) ? spellEffects[effectId] : `Unknown (${effectId})`,
			base: row[`effect_base_value${slot}`] ?? '',
			limit: row[`effect_limit_value${slot}`] ?? '',
			max: row[`max${slot}`] ?? '',
			formula: row[`formula${slot}`] ?? '',
		});
	}
	return out;
}
