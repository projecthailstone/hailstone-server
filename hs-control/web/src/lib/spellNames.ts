// The beta static map stores [spell name, icon, animation ID] tuples.
export function spellNames(data: unknown): Map<number, string> {
	if (!Array.isArray(data) || !data.length || data.length > 100000) throw new Error('Invalid map size');
	const names = new Map<number, string[]>();
	for (const row of data) {
		if (!Array.isArray(row) || row.length !== 3 || typeof row[0] !== 'string' || row[0].length > 256 ||
			!Number.isSafeInteger(row[1]) || !Number.isSafeInteger(row[2])) throw new Error('Invalid spell mapping');
		const id = row[2];
		const list = names.get(id) ?? [];
		list.push(row[0].toLowerCase());
		names.set(id, list);
	}
	return new Map([...names].map(([id, list]) => [id, list.join('\n')]));
}
