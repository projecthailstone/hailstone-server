// Numeric ranges from the beta's SPELL_NIMBUSES animation ID list.
const nimbuses = new Set<number>();
for (const [first, last] of [
	[368, 369], [386, 387], [389, 397], [400, 401], [403, 403], [405, 406], [408, 408], [411, 415],
	[445, 448], [450, 478], [502, 503], [509, 548], [550, 550], [566, 572], [574, 576], [578, 582],
	[585, 586], [607, 615], [634, 634], [638, 645], [661, 663], [665, 667], [669, 673],
]) {
	for (let id = first; id <= last; id++) nimbuses.add(id);
}

export function isNimbus(id: number) {
	return nimbuses.has(id);
}

export function previewStart(start: number, duration: number) {
	return start === 3 && Number.isFinite(duration) && duration > start ? start : 0;
}

export function clipSettings(params: Record<string, string>) {
	const { kind } = params;
	const clip = kind === 'spell' || kind === 'player' || kind === 'emitter';
	return {
		kind: clip || kind === 'race' ? kind : 'item',
		query: clip || kind === 'race' ? (params.q ?? '').slice(0, 100) : '',
		nimbus: kind === 'spell' && params.nimbus === 'true',
		start: kind === 'spell' && params.startVideoTime !== '0' ? 3 : 0,
	} as const;
}

// Names are indexed in lowercase, one per line. A phrase must match within one name.
export function matchesClip(search: string, names: string, query: string) {
	const term = query.trim().toLowerCase();
	return !term || names.includes(term) || term.split(/\s+/).every(part => search.includes(part));
}

export async function clipBlob(file: File) {
	if (await file.slice(4, 8).text() !== 'ftyp') throw new Error('Cannot read this MP4 file.');
	return file.slice(0, file.size, 'video/mp4');
}
