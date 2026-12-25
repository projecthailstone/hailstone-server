export type ModelGroup = 'slot' | 'type';
export type ModelMap = Map<string, Set<number>>;

// ItemViewer combines the two ears, wrists and fingers into one choice per pair.
const slotMasks = new Set(['1', '4', '8', '18', '32', '64', '128', '256', '1536', '2048', '4096',
	'8192', '16384', '98304', '131072', '262144', '524288', '1048576', '2097152', '4194304']);

function validKey(kind: ModelGroup, key: string) {
	return kind === 'slot' ? slotMasks.has(key) : /^(0|[1-9]\d{0,2})$/.test(key) && Number(key) <= 255;
}

export function modelGroupQuery(query: Record<string, string>) {
	const type = query.itemModelType ?? '';
	const slot = query.itemModelSlot ?? '';
	if (validKey('type', type)) return { type, slot: '' };
	return { type: '', slot: validKey('slot', slot) ? slot : '' };
}

export function parseModelMap(kind: ModelGroup, data: unknown): ModelMap {
	if (!data || typeof data !== 'object' || Array.isArray(data)) throw new Error('Expected a model map.');
	const result: ModelMap = new Map();
	let entries = 0;
	for (const [key, values] of Object.entries(data)) {
		if (!validKey(kind, key) || !Array.isArray(values)) throw new Error('Invalid model group.');
		entries += values.length;
		if (entries > 100000) throw new Error('Too many model entries.');
		const ids = new Set<number>();
		for (const value of values) {
			// Both beta maps contain bare IT placeholders with no model number.
			if (value === 'IT') continue;
			if (typeof value !== 'string' || !/^IT\d{1,9}$/i.test(value)) throw new Error('Invalid model ID.');
			ids.add(Number(value.slice(2)));
		}
		result.set(key, ids);
	}
	if (!result.size) throw new Error('Empty model map.');
	return result;
}
