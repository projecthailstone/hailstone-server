import { slots } from './itemIcons';

export type IndexRow = { icon: string; slots: string; type: string };
export type IconGroups = Map<string, Set<string>>;
export type GroupKind = 'slot' | 'type';
export type GalleryFilter = { search: string; iconSlot: string; iconItemType: string };

// In the gallery either side of a pair qualifies. Item uses can still search individual slots.
export const gallerySlots = slots.flatMap(({ value, label }) => {
	if ([16, 1024, 65536].includes(value)) return [];
	if (value === 2) return [{ mask: 18, label: 'Earring' }];
	if (value === 512) return [{ mask: 1536, label: 'Bracers' }];
	if (value === 32768) return [{ mask: 98304, label: 'Rings' }];
	return [{ mask: value, label }];
});

function validGroup(kind: GroupKind, value: string) {
	return kind === 'slot' ? gallerySlots.some(slot => String(slot.mask) === value)
		: /^(0|[1-9]\d{0,2})$/.test(value) && Number(value) <= 255;
}

export function galleryFilter(query: Partial<GalleryFilter>): GalleryFilter {
	const search = query.search ?? '';
	const iconSlot = !search && query.iconSlot && validGroup('slot', query.iconSlot) ? query.iconSlot : '';
	const iconItemType = !search && !iconSlot && query.iconItemType && validGroup('type', query.iconItemType) ? query.iconItemType : '';
	return { search, iconSlot, iconItemType };
}

export function groupIcons(rows: IndexRow[]) {
	const slot: IconGroups = new Map();
	const type: IconGroups = new Map();
	function add(groups: IconGroups, key: string, id: string) {
		let ids = groups.get(key);
		if (!ids) groups.set(key, ids = new Set());
		ids.add(id);
	}
	for (const row of rows) {
		add(type, row.type, row.icon);
		const mask = Number(row.slots);
		for (const entry of gallerySlots) {
			if (entry.mask & mask) add(slot, String(entry.mask), row.icon);
		}
	}
	return { slot, type };
}

export function parseIconMap(kind: GroupKind, data: unknown): IconGroups {
	if (!data || typeof data !== 'object' || Array.isArray(data)) throw new Error();
	const groups: IconGroups = new Map();
	for (const [key, values] of Object.entries(data)) {
		if (!validGroup(kind, key) || !Array.isArray(values)) throw new Error();
		const ids = new Set<string>();
		for (const value of values) {
			if (!Number.isInteger(value) || value < 0 || value > 2147483647) throw new Error();
			ids.add(String(value));
		}
		groups.set(key, ids);
	}
	if (!groups.size) throw new Error();
	return groups;
}

// Match the beta viewer's numeric range. The manifest supplies identifiers
// only, never a URL to fetch or a filename to open.
export function iconCatalog(data: unknown) {
	if (!Array.isArray(data) || !Array.isArray(data[0]?.contents) || data[0].contents.length > 30000) throw new Error();
	const ids = new Set<number>();
	for (const entry of data[0].contents) {
		if (typeof entry?.name !== 'string') throw new Error();
		const match = /(?:^|\/)item_(0|[1-9]\d{0,4})\.png$/.exec(entry.name);
		if (match && Number(match[1]) <= 10000) ids.add(Number(match[1]));
	}
	if (!ids.size) throw new Error();
	return [...ids].sort((a, b) => a - b).map(String);
}
