import { expect, it } from 'vitest';
import { assignments, choiceQuery } from './npcAssignments';

it('pages the six NPC assignment lists and accepts blank searches', () => {
	expect(assignments).toHaveLength(6);
	for (const { field } of assignments) {
		expect(choiceQuery(field, ' ', 25)).toEqual({ field, q: '', offset: '25', limit: '25' });
	}
});

it('limits search by UTF-8 bytes and unsigned identifier range', () => {
	expect(choiceQuery('merchant_id', 'é'.repeat(40), 0)).toBeTruthy();
	expect(choiceQuery('merchant_id', 'é'.repeat(41), 0)).toBeNull();
	expect(choiceQuery('merchant_id', ' 4294967295 ', 0)?.q).toBe('4294967295');
	expect(choiceQuery('merchant_id', '4294967296', 0)).toBeNull();
});
