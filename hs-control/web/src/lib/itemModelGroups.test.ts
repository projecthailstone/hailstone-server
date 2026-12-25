import { expect, it } from 'vitest';
import { gallerySlots } from './iconGallery';
import { modelGroupQuery, parseModelMap } from './itemModelGroups';

it('accepts paired slot masks and deduplicates numeric model IDs, skipping bare IT placeholders', () => {
	const data = Object.fromEntries(gallerySlots.map(slot => [slot.mask, ['IT42', 'it042', 'IT1', 'IT']]));
	const result = parseModelMap('slot', data);
	expect(result.size).toBe(20);
	for (const key of ['18', '1536', '98304']) expect([...result.get(key)!]).toEqual([42, 1]);
});

it('supports empty groups, type zero and model zero', () => {
	const types = parseModelMap('type', { 0: ['IT0'], 255: [] });
	expect(types.get('0')?.has(0)).toBe(true);
	expect(types.get('255')?.size).toBe(0);
});

it('rejects unexpected keys, incorrect shapes, invalid IDs and oversized lists', () => {
	for (const data of [null, [], {}, { 256: [] }, { '01': [] }, { 1: 'IT2' }, { 1: [2] },
		{ 1: ['IT-1'] }, { 1: ['IT1.png'] }, { 1: ['IT1234567890'] }, { 1: Array(100001).fill('IT2') }])
		expect(() => parseModelMap('type', data)).toThrow();
	expect(() => parseModelMap('slot', { 2: ['IT42'] })).toThrow();
});

it('restores one valid group from the URL, giving type priority', () => {
	expect(modelGroupQuery({ itemModelSlot: '18', itemModelType: '0' })).toEqual({ slot: '', type: '0' });
	expect(modelGroupQuery({ itemModelSlot: '18', itemModelType: '300' })).toEqual({ slot: '18', type: '' });
	expect(modelGroupQuery({ itemModelSlot: '02' })).toEqual({ slot: '', type: '' });
});
