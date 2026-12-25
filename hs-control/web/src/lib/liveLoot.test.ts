import { describe, expect, it } from 'vitest';
import { liveLootChargeEdit } from './liveLoot';

describe('live loot charge edits', () => {
	it('leaves existing charges unchanged when the operator does not edit them', () => {
		expect(liveLootChargeEdit('-1', -1)).toEqual({ valid: true });
		expect(liveLootChargeEdit('5', 5)).toEqual({ valid: true });
	});

	it('returns only explicitly edited bounded charges', () => {
		expect(liveLootChargeEdit('0', -1)).toEqual({ valid: true, charges: 0 });
		expect(liveLootChargeEdit('12', 5)).toEqual({ valid: true, charges: 12 });
		expect(liveLootChargeEdit('', 5)).toEqual({ valid: false });
		expect(liveLootChargeEdit('-1', 5)).toEqual({ valid: false });
		expect(liveLootChargeEdit('32767', 5)).toEqual({ valid: false });
	});
});
