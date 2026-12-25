export type SpriteFrame = { name: string; x: number; y: number; width: number; height: number };
export type SpriteSheet = { bitmap: ImageBitmap; frames: SpriteFrame[] };

const MiB = 1024 * 1024;

// Treat each sprite declaration as a data record. Never apply the stylesheet,
// resolve a URL or use the browser's CSS parser on the selected files.
const declaration = /^\.(object|race-models)-ctn-(\d{1,10}(?:-\d{1,10}){0,3})(-sm)? \{ background: url\('\.\/(objects|race-models|race-models-sm)\.png'\) -(\d{1,4})px -(\d{1,4})px; height: (\d{1,3})px; width: (\d{1,3})px; display: inline-block; \}$/;

function spriteFrames(css: string, stem: string, width: number, height: number) {
	const frames: SpriteFrame[] = [];
	const names = new Set<string>();
	const item = stem === 'objects';
	// Mark each pixel once, using at most one byte per eight pixels.
	const occupied = new Uint8Array(Math.ceil(width * height / 8));
	for (const row of css.trim().split(/\r?\n/)) {
		const match = declaration.exec(row);
		if (!match || match[1] !== (item ? 'object' : 'race-models') || Boolean(match[3]) !== stem.endsWith('-sm') ||
			match[4] !== stem || frames.length >= 10000) throw new Error('Unexpected sprite layout.');
		const key = match[2].split('-').map(Number);
		if (key.length !== (item ? 1 : 4)) throw new Error('Invalid sprite ID.');
		const name = 'CTN_' + key.join('_') + '.png';
		if (names.has(name)) throw new Error('Duplicate sprite ID.');
		names.add(name);
		const [x, y, h, w] = match.slice(5).map(Number);
		if (!w || !h || w > 512 || h > 512 || x + w > width || y + h > height)
			throw new Error('Sprite dimensions exceed sheet bounds or 512 pixels per frame.');
		for (let line = y; line < y + h; line++) {
			const end = line * width + x + w;
			for (let i = end - w; i < end; i++) {
				const bit = 1 << (i & 7);
				if (occupied[i >> 3] & bit) throw new Error('Overlapping sprite frames.');
				occupied[i >> 3] |= bit;
			}
		}
		frames.push({ name, x, y, width: w, height: h });
	}
	return frames;
}

// The caller owns the returned bitmap and must close it when switching sheets.
export async function loadSprites(kind: 'item' | 'race', files: File[]): Promise<SpriteSheet> {
	const layout = files.find(file => file.name.endsWith('.css'));
	const stem = layout?.name.slice(0, -4);
	const png = files.find(file => file.name === stem + '.png');
	if (files.length !== 2 || !layout || !png || !stem ||
		!(kind === 'item' ? stem === 'objects' : stem === 'race-models' || stem === 'race-models-sm'))
		throw new Error('Select a matching sprite CSS and PNG pair for this viewer.');
	if (!layout.size || layout.size > MiB || !png.size || png.size > 32 * MiB)
		throw new Error('Choose nonempty sprite files up to 1 MiB for CSS and 32 MiB for PNG.');
	const header = new DataView(await png.slice(0, 24).arrayBuffer());
	if (header.byteLength !== 24 || header.getUint32(0) !== 0x89504e47 || header.getUint32(4) !== 0x0d0a1a0a ||
		header.getUint32(8) !== 13 || header.getUint32(12) !== 0x49484452) throw new Error('Invalid sprite PNG.');
	const width = header.getUint32(16);
	const height = header.getUint32(20);
	if (!width || !height || width > 5000 || height > 5000) throw new Error('Sprite PNG must be 1–5000 pixels per side.');
	const frames = spriteFrames(await layout.text(), stem, width, height);
	let bitmap: ImageBitmap;
	try {
		bitmap = await createImageBitmap(png);
	} catch {
		throw new Error('Unable to decode sprite PNG.');
	}
	if (bitmap.width !== width || bitmap.height !== height) {
		bitmap.close();
		throw new Error('Decoded sprite dimensions differ from the PNG header.');
	}
	return { bitmap, frames };
}
