import { expect, test } from 'vitest';
import { spellNames } from './spellNames';

test('search includes all spell names sharing an animation, indexed independently of icons', () => {
	const names = spellNames([['Blue', 4, 0], ['Red', 4, 12], ['Green', 5, 0]]);
	expect(names.get(0)).toBe('blue\ngreen');
	expect(names.has(4)).toBe(false);
	expect(names.get(12)).toBe('red');
});

test('malformed mappings reject the entire selection', () => {
	for (const value of [null, {}, [], [[2, 1, 1]], [['Valid', 1, 2], ['Missing', 4]], [['Test', 3, '1']]])
		expect(() => spellNames(value)).toThrow();
});
