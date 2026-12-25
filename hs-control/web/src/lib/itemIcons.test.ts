import { afterEach, expect, it, vi } from 'vitest';
import { addIcons, closeIcons, iconSearchProblem, itemType, slots, slotNames } from './itemIcons';

afterEach(() => vi.unstubAllGlobals());

// Header fixture only. Browser checks exercise a real PNG decoder.
function png(id: string, width = 40) {
	const header = new DataView(new ArrayBuffer(24));
	for (const [index, number] of [0x89504e47, 0x0d0a1a0a, 13, 0x49484452, width, 40].entries()) header.setUint32(index * 4, number);
	return new File([header], 'item_' + id + '.png');
}

it('sorts icon IDs numerically, rejects duplicate aliases and closes each decoded bitmap', async () => {
	const close = vi.fn();
	vi.stubGlobal('createImageBitmap', vi.fn(async () => ({ width: 40, height: 40, close })));
	const icons = await addIcons([png('10'), png('2'), png('0')], new Map(), () => false);
	expect([...icons.keys()]).toEqual(['0', '2', '10']);
	await expect(addIcons([png('42'), png('02')], icons, () => false)).rejects.toThrow('Duplicate');
	expect(icons.has('42')).toBe(false);
	closeIcons(icons);
	expect(close).toHaveBeenCalledTimes(3);
});

it('rejects bad names, invalid bytes and excessive dimensions before decode', async () => {
	const decode = vi.fn();
	vi.stubGlobal('createImageBitmap', decode);
	for (const file of [png('abc'), png('2147483648'), png('4', 513), new File(['text'], 'item_42.png')]) {
		await expect(addIcons([file], new Map(), () => false)).rejects.toThrow();
	}
	expect(decode).not.toHaveBeenCalled();
});

it('closes partial imports after failure or navigation without touching earlier icons', async () => {
	const previous = vi.fn(), close = vi.fn();
	const existing = new Map([['3', { width: 40, height: 40, close: previous } as ImageBitmap]]);
	vi.stubGlobal('createImageBitmap', vi.fn(async () => ({ width: 40, height: 40, close })));
	await expect(addIcons([png('1'), png('2', 600)], existing, () => false)).rejects.toThrow();
	let checks = 0;
	await expect(addIcons([png('1')], existing, () => ++checks === 2)).rejects.toThrow('canceled');
	expect(close).toHaveBeenCalledTimes(2);
	expect(previous).not.toHaveBeenCalled();
});

it('honors search boundaries, equipment bits and type zero', () => {
	expect(iconSearchProblem('é'.repeat(40), '0')).toBe('');
	expect(iconSearchProblem('é'.repeat(41), '')).toBeTruthy();
	expect(iconSearchProblem('name', '2147483648')).toBeTruthy();
	expect(slots).toHaveLength(23);
	expect(slotNames('4194305')).toBe('Charm, Ammo');
	expect(itemType('0')).toBe('1H slash (0)');
	expect(itemType('54')).toBe('Augmentation (54)');
});
