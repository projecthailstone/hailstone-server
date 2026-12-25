import { expect, it } from 'vitest';
import { applyPreset, calculators, hexMask, parseMask, rainOfFearClients, setBits, toggleMask } from './bitmasks';

it('accepts the full unsigned range and rejects partial or signed input', () => {
	for (const text of ['', '-1', '1.5', '+1', '1e3', '0x80', '2x', ' 1', '4294967296']) expect(parseMask(text)).toBeNull();
	expect(parseMask('00042')).toBe(42);
	expect(parseMask('0')).toBe(0);
	expect(parseMask('4294967295')).toBe(4294967295);
	expect(hexMask(4294967295)).toBe('0xFFFFFFFF');
	expect(hexMask(64)).toBe('0x00000040');
});

it('matches server constants including split client masks, reserved augment positions, and paired equipment slots', () => {
	const expected: Record<string, Record<string, number>> = {
		Race: { Human: 1, Iksar: 4096, Drakkin: 32768 },
		Class: { Warrior: 1, 'Shadow Knight': 16, Berserker: 32768 },
		Deity: { Agnostic: 1, Bristlebane: 32, Veeshan: 65536 },
		'Client version': { RoF: 32, RoF2: 64, TOB: 128 },
		Expansion: { 'The Ruins of Kunark': 1, 'Rain of Fear': 262144, 'The Outer Brood': 1073741824 },
		'Augment type': {
			'Type 18 · Special group': 131072, 'Type 19 · Special raid': 262144,
			'Type 20 · Ornamentation': 524288, 'Type 22 · Luck': 2097152,
			'Type 30 · Epic 2.5': 536870912, 'Type 31 · Test': 1073741824,
		},
		'Inventory slot': { 'Ear 1': 2, 'Ear 2': 16, Primary: 8192, 'Power source': 2097152, Ammo: 4194304 },
	};
	expect(calculators).toHaveLength(7);
	for (const [name, constants] of Object.entries(expected)) {
		const calc = calculators.find(calc => calc.name === name + ' bitmask')!;
		expect(Object.fromEntries(calc.bits.map(bit => [bit.label, bit.value]))).toMatchObject(constants);
		expect(new Set(calc.bits.map(bit => bit.label)).size).toBe(calc.bits.length);
	}
});

it('preserves every unlisted bit through individual and bulk changes', () => {
	for (const { bits, known } of calculators) {
		const other = 0xffffffff - known;
		expect(setBits(0xffffffff, known, false)).toBe(other);
		expect(setBits(other, known, true)).toBe(0xffffffff);
		for (const { value } of bits) {
			const added = setBits(other, value, true);
			expect(added).toBe(other + value);
			expect(setBits(added, value, false)).toBe(other);
		}
	}
});

it('links both directions of each equipment pair and leaves unrelated toggles alone', () => {
	const { linked, known } = calculators.find(c => c.name === 'Inventory slot bitmask')!;
	for (const [left, right] of [[2, 16], [512, 1024], [32768, 65536]]) {
		expect(toggleMask(left, linked)).toBe(left + right);
		expect(toggleMask(right, linked)).toBe(left + right);
		expect(setBits(left, toggleMask(left, linked), true)).toBe(left + right);
		expect(setBits(left + right, toggleMask(right, linked), false)).toBe(0);
		expect(toggleMask(left, [])).toBe(left);
	}
	expect(toggleMask(8192, linked)).toBe(8192);
	expect(toggleMask(known, linked)).toBe(known);
});

it('selects Rain of Fear clients together and reproduces the beta ranges without discarding high bits', () => {
	expect(setBits(32, rainOfFearClients, true)).toBe(96);
	expect(setBits(255, rainOfFearClients, false)).toBe(159);
	const presets = calculators.filter(c => c.preset);
	expect(presets.map(c => c.preset?.mask)).toEqual([127, 67108863, 1073741823]);
	const augments = calculators.find(c => c.name === 'Augment type bitmask')!;
	expect(augments.preset?.mask).toBe(2 ** 30 - 1); // beta Types 1–30, excluding server-specific Type 31
	expect(augments.bits).toHaveLength(31);
	for (const { known, preset } of presets) {
		expect(applyPreset(0, known, preset!.mask)).toBe(preset!.mask);
		expect(applyPreset(0xffffffff, known, preset!.mask)).toBe(0xffffffff - known + preset!.mask);
	}
});
