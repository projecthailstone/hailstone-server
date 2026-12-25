export type Kind = 'item' | 'race' | 'player' | 'spell' | 'emitter';
import type { SpriteFrame } from './modelSprites';
export type Preview<T = File> = { file: T; frame?: SpriteFrame; id: number; label: string; search: string };

const patterns = {
	item: /^CTN_(\d+)\.png$/i,
	race: /^CTN_(\d+)_(\d+)_(\d+)_(\d+)\.png$/i,
	video: /^(\d+)\.mp4$/i,
};
const names = { item: 'Item model', player: 'Player animation', spell: 'Spell animation', emitter: 'Emitter' };
const pngLimit = 8 * 1024 * 1024;
const videoLimit = 64 * 1024 * 1024;

function title(kind: Kind, [id, gender, texture, helm]: number[]) {
	if (kind !== 'race') return names[kind] + ' ' + id;
	const genderName = ['Male', 'Female', 'Neutral'][gender] ?? 'Gender ' + gender;
	return 'Race ' + id + ' · ' + genderName + ' · Texture ' + texture + ' · Helm ' + helm;
}

export function indexPreviews<T extends Pick<File, 'name' | 'size'>>(kind: Kind, files: T[]): { rows: Preview<T>[]; skipped: number } {
	if (files.length > 30000) throw new Error('Select no more than 30,000 files at once.');
	const image = kind === 'item' || kind === 'race';
	const pattern = image ? patterns[kind] : patterns.video;
	const limit = image ? pngLimit : videoLimit;
	const seen = new Set<string>();
	const entries: { key: number[]; row: Preview<T> }[] = [];
	for (const file of files) {
		if (!file.size || file.size > limit) continue;
		const match = pattern.exec(file.name);
		if (!match) continue;
		const key = match.slice(1).map(Number);
		if (!key.every(Number.isSafeInteger)) continue;
		// Leading zeros and extension case do not make a new model variant.
		const canonical = key.join('_');
		if (seen.has(canonical)) continue;
		seen.add(canonical);
		const label = title(kind, key);
		const search = (label + ' ' + canonical + ' ' + file.name).toLowerCase();
		entries.push({ key, row: { file, id: key[0], label, search } });
	}
	entries.sort((a, b) => {
		for (let i = 0; i < a.key.length; i++) {
			const delta = a.key[i] - b.key[i];
			if (delta) return delta;
		}
		return 0;
	});
	return { rows: entries.map(entry => entry.row), skipped: files.length - entries.length };
}

// Decode only visible images. The caller owns the bitmap and closes it when the preview leaves the page.
export async function decodePreview(file: File): Promise<ImageBitmap> {
	if (!file.size || file.size > pngLimit) throw new Error('Choose a nonempty PNG up to 8 MiB.');
	const header = new DataView(await file.slice(0, 24).arrayBuffer());
	// PNG signature followed by a 13-byte IHDR chunk. Dimensions are unsigned big-endian.
	if (header.byteLength !== 24 || header.getUint32(0) !== 0x89504e47 || header.getUint32(4) !== 0x0d0a1a0a ||
		header.getUint32(8) !== 13 || header.getUint32(12) !== 0x49484452)
		throw new Error('Invalid PNG header.');
	const width = header.getUint32(16);
	const height = header.getUint32(20);
	if (!width || !height || width > 2048 || height > 2048)
		throw new Error('PNG dimensions must be 1–2048 pixels per side.');
	try {
		return await createImageBitmap(file);
	} catch {
		throw new Error('Unable to decode the PNG preview.');
	}
}
