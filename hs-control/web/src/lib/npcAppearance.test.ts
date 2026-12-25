import { afterEach, expect, it, vi } from 'vitest';
import { tint, faceLayers, loadFaces } from './npcAppearance';

const layout = ".faces-race-1-gender-0-face-2 { background: url('./faces.png') -0px -0px; height: 128px; width: 128px; display: inline-block; }";
function files(css: string) {
	const header = new DataView(new ArrayBuffer(24));
	[0x89504e47, 0x0d0a1a0a, 13, 0x49484452, 256, 128].forEach((value, i) => header.setUint32(4*i, value));
	return [new File([header], 'faces.png'), new File([css], 'faces.css')];
}
afterEach(() => vi.unstubAllGlobals());
it('accepts the colorless style sentinel regardless of the stored hair color', async () => {
	vi.stubGlobal('createImageBitmap', async () => ({ width: 256, height: 128 }));
	const sheet = await loadFaces(files(layout.replace('face-2 ', 'hair-255 ')));
	const row = { race: '1', gender: '0', luclin_hairstyle: '255', luclin_haircolor: '7' };
	expect(faceLayers(sheet.frames, row)[2].current?.x).toBe(0);
});
it('selects layers in compositing order without changing unknown face values', async () => {
	vi.stubGlobal('createImageBitmap', async () => ({ width: 256, height: 128 }));
	const hair = layout.replace('face-2 ', 'hair-2-color-0 ').replace('-0px', '-128px');
	const sheet = await loadFaces(files(layout + '\n' + hair));
	const values = { race: '1', gender: '0', face: '2', luclin_hairstyle: '2', luclin_haircolor: '0' };
	expect(faceLayers(sheet.frames, values).map(l => l.current?.x)).toEqual([0, undefined, 128, undefined]);
	expect(faceLayers(sheet.frames, { ...values, gender: '1' }).every(l => !l.current)).toBe(true);
});
it('rejects nonlocal declarations, duplicated frames and bad coordinates before decoding', async () => {
	const decode = vi.fn();
	vi.stubGlobal('createImageBitmap', decode);
	for (const bad of [layout.replace('./faces', 'https://example.invalid/faces'), layout + '\n' + layout,
		layout.replace('-0px', '-256px'), layout.replace('-0px', '-4px'), layout.replace('face-2 ', 'hair-2 ')])
		await expect(loadFaces(files(bad))).rejects.toThrow();
	expect(decode).not.toHaveBeenCalled();
});
it('converts armor RGB bytes without wrapping invalid values', () => {
	expect(tint({armortint_red:'0',armortint_green:'64',armortint_blue:'255'})).toBe('#0040ff');
	expect(tint({armortint_red:'0',armortint_green:'64',armortint_blue:'256'})).toBe('');
});
