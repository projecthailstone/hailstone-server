import type { RowValues } from './api-types';
import type { SpriteSheet, SpriteFrame } from './modelSprites';

const pattern = /^\.faces-race-(\d{1,5})-gender-([012])-(face|eyes|hair|beard)-(\d{1,3})(?:-color-(\d{1,3}))? \{ background: url\('\.\/faces\.png'\) -(\d{1,4})px -(\d{1,4})px; height: 128px; width: 128px; display: inline-block; \}$/;
export const tintFields = ['armortint_red', 'armortint_green', 'armortint_blue'];

export function tint(row: RowValues) {
	const bytes = tintFields.map(field => row[field]);
	if (bytes.some(v => !v || !/^\d+$/.test(v) || Number(v) > 255)) return '';
	return '#' + bytes.map(v => Number(v).toString(16).padStart(2, '0')).join('');
}

// Read only the fixed grid records. Never mount CSS or follow URLs in the file.
export async function loadFaces(files: File[]): Promise<SpriteSheet> {
	const css = files.find(f => f.name === 'faces.css');
	const png = files.find(f => f.name === 'faces.png');
	if (files.length !== 2 || !css || !png || css.size > 1048576 || png.size > 32 * 1048576)
		throw new Error('Choose faces.css and faces.png together (up to 1 and 32 MiB).');
	const header = new DataView(await png.slice(0, 24).arrayBuffer());
	if (header.byteLength !== 24 || header.getUint32(0) !== 0x89504e47 || header.getUint32(4) !== 0x0d0a1a0a ||
		header.getUint32(8) !== 13 || header.getUint32(12) !== 0x49484452) throw new Error('Invalid PNG header.');
	const w = header.getUint32(16), h = header.getUint32(20);
	if (!w || !h || w > 6656 || h > 6656) throw new Error('Face sheet exceeds 6656 pixels per side.');
	const frames: SpriteFrame[] = [];
	const names = new Set<string>(), slots = new Set<number>();
	for (const line of (await css.text()).trim().split(/\r?\n/)) {
		const match = pattern.exec(line);
		if (!match) throw new Error('Invalid face layout.');
		// The preview archive uses style 255 for a colorless hair or beard layer.
		const colored = (match[3] === 'hair' || match[3] === 'beard') && match[4] !== '255';
		if (colored !== !!match[5]) throw new Error('Invalid face color.');
		const name = match.slice(1, 6).join('_');
		const x = Number(match[6]), y = Number(match[7]), slot = y * w + x;
		if (names.has(name) || slots.has(slot) || x % 128 || y % 128 || x + 128 > w || y + 128 > h)
			throw new Error('Duplicate or invalid face frame.');
		names.add(name);
		slots.add(slot);
		frames.push({ name, x, y, width: 128, height: 128 });
	}
	const bitmap = await createImageBitmap(png);
	if (bitmap.width !== w || bitmap.height !== h) {
		bitmap.close();
		throw new Error('Face sheet dimensions changed.');
	}
	return { bitmap, frames };
}

export const layers = [
	['face', 'face', ''], ['beard','luclin_beard','luclin_beardcolor'],
	['hair','luclin_hairstyle','luclin_haircolor'], ['eyes','luclin_eyecolor',''],
];
export function faceLayers(frames: SpriteFrame[], values: RowValues) {
	const prefix = values.race + '_' + values.gender + '_';
	return layers.map(([kind, field, color]) => {
		const available = frames.filter(f => f.name.startsWith(prefix + kind + '_'));
		const shade = color && values[field] !== '255' ? values[color] : '';
		const current = available.find(f => f.name === prefix + kind + '_' + values[field] + '_' + shade);
		return { kind, field, color, available, current };
	});
}
