import { describe, expect, it } from 'vitest';
import { hasFlag, toggleFlag } from './widgets';

describe('flag columns', () => {
	it('sets and clears one bit and keeps the rest', () => {
		expect(toggleFlag('5', 2, true)).toBe('7');
		expect(toggleFlag('7', 2, false)).toBe('5');
		expect(toggleFlag('2147483648', 1, true)).toBe('2147483649');
		expect(toggleFlag('4294967295', 2147483648, false)).toBe('2147483647');
	});
	it('leaves a value it cannot read alone', () => {
		for (const bad of ['', '-1', 'x', '4294967296']) expect(toggleFlag(bad, 1, true)).toBeNull();
		expect(hasFlag('-1', 1)).toBe(false);
		expect(hasFlag('6', 2)).toBe(true);
		expect(hasFlag('6', 1)).toBe(false);
	});
});
