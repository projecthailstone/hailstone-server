import { cellsPerSheet, cellSize, cellOrigin, firstIcon, decodeSheet } from './dragItems';
import { calculators } from './bitmasks';
import { utf8Bytes } from './columns';

export const slots = calculators.find(calc => calc.name === 'Inventory slot bitmask')!.bits;

// ItemType in common/item_data.h. Undefined types still have a numeric filter.
const typeNames = [
	'1H slash', '2H slash', '1H piercing', '1H blunt', '2H blunt', 'Bow', '', 'Large throwing', 'Shield', 'Scroll',
	'Armor', 'Miscellaneous', 'Lock pick', '', 'Food', 'Drink', 'Light', 'Combinable', 'Bandage', 'Small throwing',
	'Spell', 'Potion', '', 'Wind instrument', 'Stringed instrument', 'Brass instrument', 'Percussion instrument',
	'Arrow', '', 'Jewelry', 'Skull', 'Book', 'Note', 'Key', 'Coin', '2H piercing', 'Fishing pole', 'Fishing bait',
	'Alcohol', 'Key 2', 'Compass', '', 'Poison', '', '', 'Martial', 'All effects', '', '', 'Focus effect',
	'Singing', 'All instruments', 'Charm', 'Dye', 'Augmentation', 'Augmentation solvent', 'Augmentation distiller',
	'Alternate ability', 'Fellowship kit', '', 'Recipe', 'Advanced recipe', 'Journal', 'Alternate currency',
	'Perfected augmentation distiller', '', 'Collectible', 'Container',
];

export function itemType(id: string) {
	const name = typeNames[Number(id)];
	return name ? name + ' (' + id + ')' : 'Type ' + id;
}

export function slotNames(mask: string) {
	return slots.filter(bit => (Number(mask) & bit.value) !== 0).map(bit => bit.label).join(', ') || '—';
}

export function iconSearchProblem(q: string, icon: string) {
	if (utf8Bytes(q) > 80 || /[\x00-\x1f\x7f]/.test(q)) return 'Use up to 80 UTF-8 bytes without control characters.';
	if (icon && (!/^(0|[1-9]\d{0,9})$/.test(icon) || Number(icon) > 2147483647))
		return 'Enter an icon ID from 0 to 2147483647 without leading zeros.';
	return '';
}

export type IconMap = Map<string, ImageBitmap>;
export const maxIcons = 16384;
const maxPixels = 32 * 1024 * 1024;

export function closeIcons(icons: IconMap) {
	for (const bitmap of icons.values()) bitmap.close();
}

export class IconError extends Error {}

function iconId(name: string) {
	const match = /^item_(\d+)\.png$/i.exec(name);
	if (!match || Number(match[1]) > 2147483647) throw new IconError('Choose item_N.png or dragitemN.dds files.');
	return String(Number(match[1]));
}

// Reject oversized images before decoding. The browser validates the image data itself.
async function dimensions(file: File) {
	if (file.size > 1024 * 1024) throw new IconError('Each PNG must be 1 MiB or smaller.');
	const header = new DataView(await file.slice(0, 24).arrayBuffer());
	if (header.byteLength !== 24 || header.getUint32(0) !== 0x89504e47 || header.getUint32(4) !== 0x0d0a1a0a ||
		header.getUint32(8) !== 13 || header.getUint32(12) !== 0x49484452)
		throw new IconError('Invalid PNG file.');
	const width = header.getUint32(16);
	const height = header.getUint32(20);
	if (!width || !height || width > 512 || height > 512) throw new IconError('PNG dimensions must be 1–512 pixels per side.');
	return width * height;
}

export async function addIcons(files: File[], existing: IconMap, canceled: () => boolean): Promise<IconMap> {
	if (existing.size + files.length > maxIcons) throw new IconError('Choose up to ' + maxIcons + ' icons in total.');
	if (files.reduce((total, file) => total + file.size, 0) > 128 * 1024 * 1024) throw new IconError("Select up to 128 MiB per batch.");
	const pending = new Map<string, File>();
	const ids = new Set(existing.keys());
	for (const file of files) {
		const sheet = /^dragitem([1-9]\d{0,7})\.dds$/i.exec(file.name);
		const first = sheet ? firstIcon(Number(sheet[1])) : Number(iconId(file.name));
		const count = sheet ? cellsPerSheet : 1;
		if (first + count - 1 > 2147483647 || ids.size + count > maxIcons) throw new IconError('Icon ID or icon count exceeds limits.');
		for (let i = 0; i < count; i++) {
			const id = String(first + i);
			if (ids.has(id)) throw new IconError('Duplicate icon ID #' + id + '. The selection was not added.');
			ids.add(id);
		}
		pending.set(String(first), file);
	}
	let pixels = 0;
	for (const bitmap of existing.values()) pixels += bitmap.width * bitmap.height;
	const added: IconMap = new Map();
	const check = () => { if (canceled()) throw new IconError('Selection canceled.'); };
	try {
		for (const [id, file] of pending) {
			const sheet = /\.dds$/i.test(file.name);
			pixels += sheet ? cellsPerSheet * cellSize * cellSize : await dimensions(file);
			if (pixels > maxPixels) throw new IconError('The selection exceeds 32 megapixels in total.');
			check();
			if (sheet) {
				if (file.size > 1024 * 1024) throw new IconError('Each DDS must be 1 MiB or smaller.');
				const data = new ImageData(decodeSheet(await file.arrayBuffer()), 256, 256);
				for (let i = 0; i < cellsPerSheet; i++) {
					check();
					const { x, y } = cellOrigin(i);
					added.set(String(Number(id) + i), await createImageBitmap(data, x, y, cellSize, cellSize));
				}
			} else added.set(id, await createImageBitmap(file));
			check();
		}
		return new Map([...existing, ...added].sort(([a], [b]) => Number(a) - Number(b)));
	} catch (error) {
		closeIcons(added);
		if (error instanceof IconError) throw error;
		throw new IconError('Invalid PNG, unsupported DDS or unreadable file.');
	}
}
