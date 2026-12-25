import { afterEach, expect, it, vi } from 'vitest';
import { decodePreview, indexPreviews } from './assetViewer';

const MiB = 1024 * 1024;
function fixture(name: string, size = 1) {
	const file = new File(['x'], name);
	Object.defineProperty(file, 'size', { value: size });
	return file;
}

function pngHeader(width: number, height: number) {
	const header = new DataView(new ArrayBuffer(24));
	[0x89504e47, 0x0d0a1a0a, 13, 0x49484452, width, height].forEach((word, i) => header.setUint32(i * 4, word));
	return new File([header], 'CTN_1.png');
}

afterEach(() => vi.unstubAllGlobals());

it('indexes only matching item previews and keeps the first valid numeric ID', () => {
	const first = fixture('ctn_042.PNG', 8 * MiB);
	const result = indexPreviews('item', [
		fixture('CTN_42.png', 0), first, fixture('CTN_42.png'), fixture('CTN_2.png'), fixture('CTN_1.png', 8 * MiB + 1),
		fixture('CTN_2_1_0_0.png'), fixture('1.mp4'), fixture('CTN_9007199254740992.png'), fixture('CTN_3.png.txt'),
	]);
	expect(result.skipped).toBe(7);
	expect(result.rows.map(row => row.id)).toEqual([2, 42]);
	expect(result.rows[1].file).toBe(first);
	expect(result.rows[1].search).toContain('ctn_042.png');
});

it('sorts every race variant field numerically and keeps distinct genders, textures and helms', () => {
	const files = ['10_0_0_0', '2_1_1_1', '2_0_10_1', '2_0_2_10', '2_0_2_3', '02_0_2_03'].map(key => fixture('CTN_' + key + '.png'));
	const { rows, skipped } = indexPreviews('race', files);
	expect(skipped).toBe(1);
	expect(rows.map(row => row.file.name)).toEqual(files.slice(0, 5).reverse().map(file => file.name));
	expect(rows[0].label).toBe('Race 2 · Male · Texture 2 · Helm 3');
	expect(rows[3].search).toContain('female');
});

it('accepts decimal MP4 names in each video catalog and enforces batch and size limits', () => {
	const files = [fixture('9.MP4', 64 * MiB), fixture('0.mp4'), fixture('09.mp4'), fixture('CTN_9.png'),
		fixture('2.mp4', 64 * MiB + 1), fixture('3.mp4', 0), fixture('-1.mp4')];
	for (const kind of ['player', 'spell', 'emitter'] as const) {
		const { rows, skipped } = indexPreviews(kind, files);
		expect(rows.map(row => row.id)).toEqual([0, 9]);
		expect(rows[0].search).toContain(kind);
		expect(skipped).toBe(5);
	}
	expect(() => indexPreviews('item', Array(30001).fill(files[0]))).toThrow('30,000');
});

it('rejects malformed or excessive images before invoking the browser decoder', async () => {
	const decode = vi.fn();
	vi.stubGlobal('createImageBitmap', decode);
	for (const file of [new File(['x'], 'CTN_1.png'), new File([new Uint8Array(24)], 'CTN_1.png'),
		fixture('CTN_1.png', 8 * MiB + 1), pngHeader(2049, 2), pngHeader(2, 0), pngHeader(1, 2049)])
		await expect(decodePreview(file)).rejects.toThrow();
	expect(decode).not.toHaveBeenCalled();
});

it('returns the decoded bitmap and handles native decoder failures', async () => {
	const file = pngHeader(2048, 2048);
	const bitmap = { close: vi.fn() };
	const decode = vi.fn().mockResolvedValueOnce(bitmap).mockRejectedValueOnce(new Error('native error'));
	vi.stubGlobal('createImageBitmap', decode);
	expect(await decodePreview(file)).toBe(bitmap);
	expect(decode).toHaveBeenCalledWith(file);
	await expect(decodePreview(file)).rejects.toThrow('Unable to decode');
});
