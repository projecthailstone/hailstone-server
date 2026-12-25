export interface LocalScript { path: string; body: string }

const MAX_FILES = 20_000, MAX_SIZE = 2 * 1024 * 1024, MAX_TOTAL = 64 * 1024 * 1024;
const BAD_CHARS = /[\x00-\x1f\x7f-\x9f\\]/;

function isHidden(path: string, hasRoot: boolean): boolean {
	const segs = path.split('/');
	if (BAD_CHARS.test(path) || segs.some(s => s === '' || s === '.' || s === '..'))
		throw new Error(`Invalid path: ${JSON.stringify(path)}`);
	return segs.slice(hasRoot ? 1 : 0).some(s => s.startsWith('.'));
}

export async function loadScripts(files: readonly File[], signal: AbortSignal): Promise<LocalScript[]> {
	const entries = new Map<string, File>();
	let total = 0;
	for (const file of files) {
		const path = file.webkitRelativePath || file.name;
		if (!path.toLowerCase().endsWith('.lua') || isHidden(path, !!file.webkitRelativePath)) continue;
		if (entries.has(path)) throw new Error(`Duplicate path: ${path}`);
		if (file.size > MAX_SIZE) throw new Error(`File exceeds 2 MiB: ${path}`);
		total += file.size;
		entries.set(path, file);
	}
	if (entries.size === 0) throw new Error('No Lua scripts found');
	if (entries.size > MAX_FILES) throw new Error('Too many Lua files (>20000)');
	if (total > MAX_TOTAL) throw new Error('Total size exceeds 64 MiB');
	const decoder = new TextDecoder('utf-8', { fatal: true });
	const result: LocalScript[] = [];
	for (const [path, file] of entries) {
		signal.throwIfAborted();
		const buffer = await file.arrayBuffer();
		signal.throwIfAborted();
		result.push({ path, body: decoder.decode(buffer) });
	}
	return result.sort((a, b) => a.path.localeCompare(b.path));
}

export function matchScripts(scripts: readonly LocalScript[], term: string): LocalScript[] {
	const t = term.toLowerCase();
	return scripts.filter(s => s.body.toLowerCase().includes(t) || s.path.toLowerCase().includes(t));
}
