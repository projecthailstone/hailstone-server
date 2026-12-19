// Small display helpers.

/** A unix time (seconds) as local "YYYY-MM-DD HH:MM:SS"; "" for null. */
export function when(t: number | string | null | undefined): string {
	if (t === null || t === undefined || t === '') return '';
	if (typeof t === 'string') return t;
	const d = new Date(t * 1000);
	const p = (n: number) => String(n).padStart(2, '0');
	return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`;
}

export function bytes(n: number): string {
	if (n < 1024) return `${n} B`;
	if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KiB`;
	return `${(n / 1024 / 1024).toFixed(1)} MiB`;
}

/** {"id":"7"} -> "id=7" */
export function keyText(key: Record<string, string | null> | null | undefined): string {
	if (!key) return '';
	return Object.entries(key)
		.map(([k, v]) => `${k}=${v ?? 'NULL'}`)
		.join(', ');
}

/** A thrown value as one line for the page. */
export function errorText(e: unknown): string {
	if (e && typeof e === 'object' && 'message' in e) {
		const code = (e as { code?: string }).code;
		return code ? `${(e as Error).message} (${code})` : String((e as Error).message);
	}
	return String(e);
}
