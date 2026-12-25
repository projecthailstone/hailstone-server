import { describe, expect, it } from 'vitest';
import { combatEstimate, npcRanges, npcSuggestions } from './npcCombat';

describe('NPC combat tools', () => {
	it('applies five combat fields or seven level stats with Hailstone AC spelling', () => {
		const s = npcSuggestions('60')!;
		expect(s.combat).toEqual({ mindmg: 72, maxdmg: 150, attack_speed: 0, attack_delay: 25, attack_count: 2 });
		expect(s.all).toEqual({ ...s.combat, hp: 3240, AC: 210 });
		expect(npcSuggestions('59')?.combat.attack_count).toBe(1);
		expect(npcSuggestions('255')?.combat.attack_delay).toBe(20);
		expect(npcSuggestions('0')?.all).toMatchObject({ hp: 1, AC: 4, attack_delay: 40 });
		for (const bad of ['-2', '60x', '256', '', null]) expect(npcSuggestions(bad)).toBeNull();
	});

	it('uses the unrounded mean for DPS and handles nonpositive delays', () => {
		const values = { mindmg: '1', maxdmg: '4', attack_delay: '20', attack_speed: '-50', attack_count: '2' };
		expect(combatEstimate(values)).toEqual({ average: 3, delay: '1.00s', hits: '2.00', dps: '5' });
		expect(combatEstimate({ ...values, attack_speed: '-100' })).toMatchObject({ hits: '∞', dps: '∞' });
		expect(combatEstimate({})).toMatchObject({ delay: '3.00s', hits: '0.33' });
	});

	it('shows runtime defaults and fits large radii without changing them', () => {
		expect(npcRanges({ aggroradius: '0', assistradius: '-1' })).toMatchObject({ aggro: 70, assist: 70 });
		expect(npcRanges({ aggroradius: '150' }).assist).toBe(150);
		const large = npcRanges({ aggroradius: '100', assistradius: '2000' });
		expect(large.assist * large.scale).toBe(92);
	});
});
