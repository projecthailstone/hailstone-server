import { expect, it } from 'vitest';
import { effectiveIcon, matchesAura, persistent, spellIcons } from './auraDirectory';

const support = { type: '200', name: 'Shield', aura_type: '0', spell_id: '27', spell_name: 'Ward', npc_type: '18', npc_name: 'Beacon' };
const trap = { ...support, type: '201', aura_type: '4' };

it('combines group, exact behavior and literal search across linked records', () => {
	for (const q of ['200', 'shield', '27', 'WARD', '18', 'Beacon', 'all friendlies'])
		expect(matchesAura(support, q, 'support', '0')).toBe(true);
	expect(matchesAura(trap, '', 'all', '0')).toBe(false);
	expect(matchesAura(trap, '', 'support', '')).toBe(false);
	for (const q of ['enter trap', 'entry trap']) expect(matchesAura(trap, q, 'world', '4')).toBe(true);
	expect(matchesAura({ ...support, aura_type: '6' }, 'scripted', 'scripted', '')).toBe(true);
	expect(matchesAura(support, '%', 'all', '')).toBe(false);
});

it('retains icon zero and distinguishes incomplete spell data from a missing aura effect', () => {
	expect(effectiveIcon({ icon: '0' }, '161')).toBe('0');
	expect(effectiveIcon({ icon: '-1' }, '161')).toBe('161');
	expect(effectiveIcon({ icon: '-1' }, null)).toBe('');
	expect(persistent({ effectid1: '0' })).toBeNull();
	const spell = Object.fromEntries(Array.from({ length: 12 }, (_, i) => ['effectid' + (i + 1), '0']));
	expect(persistent(spell)).toBe('0');
	expect(persistent({ ...spell, effectid12: '351' })).toBe('1');
});

it('rejects duplicate IDs and invalid images before decoding', async () => {
	const png = (name: string) => new File(['invalid'], name);
	await expect(spellIcons([png('01.png'), png('1.png')], () => false)).rejects.toThrow('Duplicate');
	await expect(spellIcons([png('1.png')], () => false)).rejects.toThrow('Invalid PNG');
	expect(() => spellIcons([png('1.jpg')], () => false)).toThrow('numbered');
});
