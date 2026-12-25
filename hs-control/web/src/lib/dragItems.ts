// RoF2 A_DragItem frames follow the client icon_cell mapping. Only read
// the top level of a single 256x256 DXT5 texture, never arbitrary DDS sizes.
export const cellsPerSheet = 36;
export const cellSize = 40;

export function firstIcon(sheet: number) {
	return 500 + (sheet - 1) * cellsPerSheet;
}

export function cellOrigin(cell: number) {
	return { x: Math.floor(cell / 6) * cellSize, y: (cell % 6) * cellSize };
}

function rgb565(word: number, palette: Uint8Array, offset: number) {
	const r = word >>> 11, g = (word >>> 5) & 63, b = word & 31;
	palette[offset] = (r << 3) | (r >>> 2);
	palette[offset + 1] = (g << 2) | (g >>> 4);
	palette[offset + 2] = (b << 3) | (b >>> 2);
}

export function decodeSheet(buffer: ArrayBuffer) {
	const data = new DataView(buffer);
	const word = (pos: number) => data.getUint32(pos, true);
	if (buffer.byteLength < 128 + 65536 || word(0) !== 0x20534444 || word(4) !== 124 ||
		word(12) !== 256 || word(16) !== 256 || word(24) > 1 || word(28) > 9 ||
		word(76) !== 32 || !(word(80) & 4) || word(84) !== 0x35545844 || word(112) !== 0) {
		throw new Error('Expected a 256 × 256 DXT5 DDS sheet.');
	}
	const pixels = new Uint8ClampedArray(256 * 256 * 4);
	const alpha = new Uint8Array(8);
	const rgb = new Uint8Array(12);
	for (let block = 0; block < 4096; block++) {
		const pos = 128 + block * 16;
		alpha[0] = data.getUint8(pos);
		alpha[1] = data.getUint8(pos + 1);
		const steps = alpha[0] > alpha[1] ? 7 : 5;
		for (let i = 1; i < steps; i++) alpha[i + 1] = ((steps - i) * alpha[0] + i * alpha[1]) / steps;
		if (steps === 5) { alpha[6] = 0; alpha[7] = 255; }
		rgb565(data.getUint16(pos + 8, true), rgb, 0);
		rgb565(data.getUint16(pos + 10, true), rgb, 3);
		for (let c = 0; c < 3; c++) {
			rgb[c + 6] = (2 * rgb[c] + rgb[c + 3]) / 3;
			rgb[c + 9] = (rgb[c] + 2 * rgb[c + 3]) / 3;
		}
		let colors = word(pos + 12);
		// Two little-endian groups of eight 3-bit indices fit JS bitwise operations.
		let alphas = 0;
		const start = ((block >>> 6) * 4 * 256 + (block % 64) * 4) * 4;
		for (let i = 0; i < 16; i++) {
			if (i % 8 === 0) alphas = word(pos + 2 + (i === 0 ? 0 : 3)) & 0xffffff;
			const dest = start + ((i >>> 2) * 256 + (i & 3)) * 4;
			const color = (colors & 3) * 3;
			pixels[dest] = rgb[color];
			pixels[dest + 1] = rgb[color + 1];
			pixels[dest + 2] = rgb[color + 2];
			pixels[dest + 3] = alpha[alphas & 7];
			colors >>>= 2;
			alphas >>>= 3;
		}
	}
	return pixels;
}
