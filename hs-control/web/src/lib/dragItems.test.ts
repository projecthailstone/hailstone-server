import { afterEach, expect, it, vi } from 'vitest';
import { cellOrigin, decodeSheet, firstIcon } from './dragItems';
import { addIcons, closeIcons } from './itemIcons';

function sheet() {
	const buf = new ArrayBuffer(128 + 65536);
	const header = new DataView(buf);
	for (const [pos, value] of [[0,0x20534444],[4,124],[12,256],[16,256],[76,32],[80,4],[84,0x35545844]])
		header.setUint32(pos, value, true);
	return buf;
}

afterEach(() => vi.unstubAllGlobals());

it('decodes both BC3 alpha modes, both index groups and the last block', () => {
	const buf = sheet();
	const block = new Uint8Array(buf, 128);
	block.set([255, 0, 2, 0, 0, 7, 0, 0, 0, 248, 31, 0, 0xe4]);
	block.set([0, 255, 6 | (7 << 3), 0, 0, 0, 0, 0, 224, 7], block.length - 16);
	const data = decodeSheet(buf);
	expect([...data.slice(0, 16)]).toEqual([255,0,0,218, 0,0,255,255, 170,0,85,255, 85,0,170,255]);
	expect(data[256 * 8 + 3]).toBe(36);
	const end = (252 * 256 + 252) * 4;
	expect([...data.slice(end, end + 8)]).toEqual([0,255,0,0, 0,255,0,255]);
});

it('rejects truncated, oversized-dimension, non-DXT5 and non-flat files', () => {
	expect(() => decodeSheet(sheet().slice(0,-1))).toThrow();
	for (const pos of [0, 4, 12, 16, 24, 28, 76, 80, 84, 112]) {
		const buf = sheet();
		new DataView(buf).setUint32(pos, 1024, true);
		expect(() => decodeSheet(buf)).toThrow();
	}
});

it('uses the same vertical cell order and sheet offsets as the game', () => {
	expect(firstIcon(1)).toBe(500);
	expect(firstIcon(2)).toBe(536);
	expect(cellOrigin(1)).toEqual({x:0, y:40});
	expect(cellOrigin(6)).toEqual({x:40, y:0});
	expect(cellOrigin(35)).toEqual({x:200, y:200});
});

it('reserves the full numeric range of each sheet and closes canceled crops', async () => {
	const dds = new File([sheet()], 'DRAGITEM2.DDS');
	const close = vi.fn();
	vi.stubGlobal('ImageData', class {});
	vi.stubGlobal('createImageBitmap', vi.fn(async () => ({ width: 40, height: 40, close })));
	await expect(addIcons([dds,new File([], 'item_571.png')], new Map(), () => false)).rejects.toThrow('Duplicate');
	await expect(addIcons(Array.from({length:456}, (_, i) => new File([], 'dragitem' + (i+1) + '.dds')), new Map(), () => false)).rejects.toThrow('count');
	const icons = await addIcons([dds], new Map(), () => false);
	expect(icons.size).toBe(36);
	expect(icons.has('536') && icons.has('571')).toBe(true);
	closeIcons(icons);
	let calls = 0;
	await expect(addIcons([dds], new Map(), () => ++calls > 3)).rejects.toThrow('canceled');
	expect(close).toHaveBeenCalledTimes(38);
});
