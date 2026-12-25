import { expect, it } from 'vitest';
import { iconCatalog, galleryFilter, gallerySlots, groupIcons, parseIconMap } from './iconGallery';

it('counts each icon once and accepts either side of an equipment pair', () => {
	const rows = ['2', '16', '18', '512', '1024', '32768', '65536', '4194305'].map((slots, i) =>
		({ slots, icon: String(i), type: '0' }));
	const groups = groupIcons([...rows, ...rows, { ...rows[0], type: '255' }]);
	expect(gallerySlots).toHaveLength(20);
	expect([...groups.slot.get('18')!]).toEqual(['0', '1', '2']);
	expect(groups.slot.get('1536')?.size).toBe(2);
	expect(groups.slot.get('98304')?.size).toBe(2);
	expect(groups.slot.get('1')?.has('7')).toBe(true);
	expect(groups.slot.get('4194304')?.has('7')).toBe(true);
	expect(groups.type.get('0')?.size).toBe(8);
	expect(groups.type.get('255')?.size).toBe(1);
});

it('restores one gallery filter, preferring names, then slots, then type including zero', () => {
	expect(galleryFilter({ search: 'red', iconSlot: '18', iconItemType: '0' }))
		.toEqual({ search: 'red', iconSlot: '', iconItemType: '' });
	expect(galleryFilter({ iconSlot: '18', iconItemType: '0' }))
		.toEqual({ search: '', iconSlot: '18', iconItemType: '' });
	expect(galleryFilter({ iconSlot: '19', iconItemType: '0' }).iconItemType).toBe('0');
	expect(galleryFilter({ iconItemType: '256' }).iconItemType).toBe('');
});

it('accepts numeric JSON maps and rejects malformed values and keys', () => {
	expect([...parseIconMap('slot', { 18: [0, 42, 42] }).get('18')!]).toEqual(['0', '42']);
	expect(parseIconMap('type', { 0: [2147483647] }).get('0')?.size).toBe(1);
	for (const data of [{}, [], null, { 256: [] }, { 0: 1 }, { 0: ['1'] }, { 0: [-1] }, { 0: [3.5] }, { 0: [2147483648] }]) {
		expect(() => parseIconMap('type', data)).toThrow();
	}
	expect(() => parseIconMap('slot', { 2: [] })).toThrow();
});

it('limits a beta catalog to its supported numeric range regardless of supplied path', () => {
	const contents = ['item_10001.png', 'item_9.png', 'item_0.png', './images/item_10000.png', 'item_9.png', 'other.png']
		.map(name => ({ name }));
	expect(iconCatalog([{ contents }])).toEqual(['0', '9', '10000']);
	for (const data of [null, [], [{contents:[]}], [{ contents:[{name:42}] }], [{contents:[{name:'item_012.png'}]}]])
		expect(() => iconCatalog(data)).toThrow();
});
