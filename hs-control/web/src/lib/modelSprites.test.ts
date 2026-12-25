import { afterEach, expect, it, vi } from 'vitest';
import { loadSprites } from './modelSprites';
import { indexPreviews } from './assetViewer';

function image(stem = 'objects', width = 20, height = 16) {
	const header = new DataView(new ArrayBuffer(24));
	[0x89504e47, 0x0d0a1a0a, 13, 0x49484452, width, height].forEach((word, i) => header.setUint32(4 * i, word));
	return new File([header], stem + '.png');
}

function layout(text: string, stem = 'objects') {
	return new File([text], stem + '.css');
}

const first = ".object-ctn-4 { background: url('./objects.png') -0px -0px; height: 16px; width: 12px; display: inline-block; }";
const second = ".object-ctn-2 { background: url('./objects.png') -12px -9px; height: 7px; width: 8px; display: inline-block; }";
const race = ".race-models-ctn-21-2-3-1 { background: url('./race-models.png') -5px -4px; height: 7px; width: 6px; display: inline-block; }";

afterEach(() => vi.unstubAllGlobals());

it('converts adjacent item frames into indexable preview names and exact crop bounds', async () => {
	const bitmap = { width: 20, height: 16, close: vi.fn() };
	const decode = vi.fn().mockResolvedValue(bitmap);
	vi.stubGlobal('createImageBitmap', decode);
	const png = image();
	const sheet = await loadSprites('item', [png, layout(first + '\r\n' + second + '\n')]);
	expect(sheet.frames).toEqual([
		{ name: 'CTN_4.png', x: 0, y: 0, height: 16, width: 12 },
		{ name: 'CTN_2.png', x: 12, y: 9, height: 7, width: 8 },
	]);
	expect(indexPreviews('item', sheet.frames.map(frame => new File(['x'], frame.name))).rows.map(r => r.id)).toEqual([2, 4]);
	expect(decode).toHaveBeenCalledExactlyOnceWith(png);
	expect(sheet.bitmap).toBe(bitmap);
	expect(bitmap.close).not.toHaveBeenCalled();
});

it('converts both race scales to the same gender, texture and helm keys', async () => {
	vi.stubGlobal('createImageBitmap', vi.fn().mockResolvedValue({ width: 20, height: 16 }));
	for (const suffix of ['', '-sm']) {
		const stem = 'race-models' + suffix;
		const text = race.replace('-3-1 ', '-3-1' + suffix + ' ').replace('models.png', 'models' + suffix + '.png');
		const sheet = await loadSprites('race', [layout(text, stem), image(stem)]);
		expect(sheet.frames).toEqual([{ name: 'CTN_21_2_3_1.png', x: 5, y: 4, width: 6, height: 7 }]);
	}
});

it('rejects mixed sheets, bad sizes and invalid headers before decoding', async () => {
	const decode = vi.fn();
	vi.stubGlobal('createImageBitmap', decode);
	const huge = (file: File, mib: number) => Object.defineProperty(file, 'size', { value: mib * 1024 * 1024 + 1 });
	for (const files of [[], [image()], [layout(first), layout(first)], [image(), image(), layout(first)],
		[image('race-models'), layout(race, 'race-models')], [layout(first), image('other')],
		[image(), layout('')], [huge(image(), 32), layout(first)], [image(), huge(layout(first), 1)],
		[layout(first), new File([new Uint8Array(24)], 'objects.png')], [layout(first), image('objects', 0)],
		[layout(first), image('objects', 5001)], [layout(first), image('objects', 20, 5001)]]) {
		await expect(loadSprites('item', files)).rejects.toThrow();
	}
	await expect(loadSprites('race', [layout(race, 'race-models-sm'), image('race-models-sm')])).rejects.toThrow();
	expect(decode).not.toHaveBeenCalled();
});

it('rejects unrelated CSS, external sources, duplicate IDs, overlap and invalid rectangles', async () => {
	const decode = vi.fn();
	vi.stubGlobal('createImageBitmap', decode);
	for (const css of [first + '\n@import "extra.css";', first.replace('./', 'https://example.org/'), first.replace('./', '../'),
		first.replace('objects.png', 'race-models.png'), first.replace('ctn-4', 'ctn-4-0-0-0'), first.replace('-0px', '1px'),
		first.replace('16px', '0px'), first.replace('16px', '17px'), second.replace('-12px', '-13px'),
		first + '\n' + second.replace('ctn-2', 'ctn-04'), first + '\n' + second.replace('-12px', '-11px')]) {
		await expect(loadSprites('item', [layout(css), image()])).rejects.toThrow();
	}
	await expect(loadSprites('item', [layout(first.replace('16px', '513px')), image('objects', 1024, 1024)])).rejects.toThrow();
	expect(decode).not.toHaveBeenCalled();
});

it('closes inconsistent bitmaps and reports decoder failures', async () => {
	const bitmap = { width: 16, height: 20, close: vi.fn() };
	vi.stubGlobal('createImageBitmap', vi.fn().mockResolvedValueOnce(bitmap).mockRejectedValueOnce(new Error('corrupt')));
	await expect(loadSprites('item', [layout(first), image()])).rejects.toThrow('dimensions differ');
	expect(bitmap.close).toHaveBeenCalledOnce();
	await expect(loadSprites('item', [layout(first), image()])).rejects.toThrow('Unable to decode');
});
