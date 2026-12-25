import { afterEach, expect, it, vi } from 'vitest';
import { filterLog, logExcerpt, logInventory, searchLogs, tailLog } from './localLogs';

function log(body: BlobPart, name = 'zone.log', lastModified = 100) {
	return new File([body], name, { lastModified });
}

afterEach(() => vi.unstubAllGlobals());

it('orders selection by modification time while preserving duplicate basename identities', () => {
	const files = [log('one'), log('two', 'zone.log', 200), log('', 'WORLD.LOG.20261220')];
	const inventory = logInventory(files);
	expect(inventory.map(f => [f.id, f.name, f.modified, f.size])).toEqual([
		[1, 'zone.log', 200, 3], [0, 'zone.log', 100, 3], [2, 'WORLD.LOG.20261220', 100, 0],
	]);
	expect(inventory[0].file).toBe(files[1]);
	const big = (mib: number) => Object.defineProperty(log(''), 'size', { value: mib * 1024 * 1024 });
	for (const group of [[], Array(65).fill(files[0]), [big(129)], [big(64), big(64), big(1)],
		[log('x', '../x.log')], [log('x', 'file.log.html')], [log('x', 'file.log.bak')]]) {
		expect(() => logInventory(group)).toThrow();
	}
});

it('accepts hs-node UTC rotations after the 64 MiB threshold and keeps the combined budget', async () => {
	const name = 'zonehost-2.log.20261220-235959';
	const archive = log('First\nRestarted\n', name);
	expect((await searchLogs(logInventory([archive]), 'restart')).hits).toEqual([
		{ id: 0, name, line: 2, text: 'Restarted' },
	]);
	expect((await tailLog(archive)).lines.at(-1)?.text).toBe('Restarted');
	for (const suffix of ['2026122-235959', '20261220-23595', '20261220-235959.gz', '20261220/235959']) {
		expect(() => logInventory([log('', 'zone.log.' + suffix)])).toThrow();
	}
	const sized = (name: string, bytes: number) => Object.defineProperty(log('', name), 'size', { value: bytes });
	const threshold = 64 * 1024 * 1024;
	const rotated = sized(name, threshold + 1);
	expect(logInventory([rotated, sized('world.log', threshold - 1)])).toHaveLength(2);
	expect(() => logInventory([rotated, sized('world.log', threshold)])).toThrow();
	await expect(tailLog(sized('world.log', 2 * threshold + 1))).rejects.toThrow(/128 MiB/);
});

it('searches literal text in selected files only and returns numbered lines with bounded results', async () => {
	const fetch = vi.fn();
	vi.stubGlobal('fetch', fetch);
	const inventory = logInventory([log('none\r\n[A.] Error\r\n'), log('[a.] second', 'world.log', 200)]);
	expect(await searchLogs(inventory, ' [A.] ')).toEqual({ hits: [
		{ id: 1, name: 'world.log', line: 1, text: '[a.] second' },
		{ id: 0, name: 'zone.log', line: 2, text: '[A.] Error' },
	], truncated: false });
	for (const query of ['', ' ', 'a\nb', 'a'.repeat(129)]) await expect(searchLogs(inventory, query)).rejects.toThrow();
	const many = logInventory(Array.from({ length: 6 }, (_, i) => log('hit\n'.repeat(101), i + '.log')));
	const result = await searchLogs(many, 'HIT');
	expect(result.truncated).toBe(true);
	expect(result.hits).toHaveLength(500);
	expect(result.hits[99].line).toBe(100);
	expect(result.hits[100].line).toBe(1);
	expect(fetch).not.toHaveBeenCalled();
});

it('retains absolute line numbers and reassembles partial UTF-8 across refreshes', async () => {
	const bytes = new TextEncoder().encode('one\nÉclair\r\nlast');
	const first = await tailLog(log(bytes.slice(0, 5)));
	expect(first.offset).toBe(5);
	const second = await tailLog(log(bytes, 'zone.log', 200), first);
	expect(second.reset).toBe(false);
	expect(second.offset).toBe(bytes.length);
	expect(second.lines.map(row => row.text)).toEqual(['one', 'Éclair', 'last']);
	expect(filterLog(second, 'ÉCL')).toEqual([{ line: 2, text: 'Éclair' }]);
	const third = await tailLog(log(bytes, 'zone.log', 200), second);
	expect(third.lines).toEqual(second.lines);
	const fourth = await tailLog(log('one\nÉclair\r\nlast line\n\n', 'zone.log', 300), third);
	expect(fourth.lines.slice(-2)).toEqual([{ line: 3, text: 'last line' }, { line: 4, text: '' }]);
	expect(second.lines[2].text).toBe('last');
});

it('resets on truncation, replacement, changed old boundary after regrowth and name changes', async () => {
	const body = 'same prefix\n'.repeat(80) + 'old line\n';
	const original = await tailLog(log(body));
	for (const file of [log(''), log('new'), log(body, 'world.log'), log(body, 'zone.log', 101),
		log(body.replace('old line', 'new line') + 'another line\n')]) {
		const next = await tailLog(file, original);
		expect(next.reset).toBe(true);
		expect(next.lines).toEqual((await tailLog(file)).lines);
	}
});

it('omits long lines across chunk boundaries and caps the tail buffer and copied UTF-8 bytes', async () => {
	const body = 'x'.repeat(256 * 1024 + 2) + '\nvisible\n';
	const file = log(body);
	const cursor = await tailLog(file);
	expect(cursor.truncated).toBe(true);
	expect(cursor.lines[1]).toEqual({ line: 2, text: 'visible' });
	const result = await searchLogs(logInventory([file]), 'visible');
	expect(result.truncated).toBe(true);
	expect(result.hits[0].line).toBe(2);
	const many = await tailLog(log('é'.repeat(50).concat('\n').repeat(2002)));
	expect(many.lines).toHaveLength(1000);
	expect(many.lines[0].line).toBe(1003);
	expect(many.truncated).toBe(true);
	const copied = logExcerpt(many.lines);
	expect(copied.endsWith('\n…')).toBe(true);
	expect(new TextEncoder().encode(copied).length).toBeLessThanOrEqual(65536);
});

it('applies common credential masking before search, display and excerpt copy', async () => {
	const file = log(['Bearer filtered', 'https://example.invalid/filtered', 'password=filtered', 'api_key=filtered',
		'{"session_token":"filtered"}', '\x1b[31mordinary\x1b[0m', 'status'].join('\n'));
	const cursor = await tailLog(file);
	expect(JSON.stringify(cursor)).not.toContain('filtered');
	expect(filterLog(cursor, 'filtered')).toHaveLength(0);
	expect((await searchLogs(logInventory([file]), 'filtered')).hits).toHaveLength(0);
	expect(logExcerpt(filterLog(cursor, 'ORDINARY'))).toBe('6: ordinary');
	expect(logExcerpt(cursor.lines)).not.toContain('filtered');
});

it('honors cancellation and avoids surfacing native error details', async () => {
	const file = log('local');
	const cancelled = AbortSignal.abort();
	await expect(searchLogs(logInventory([file]), 'local', cancelled)).rejects.toMatchObject({ name: 'AbortError' });
	await expect(tailLog(file, undefined, cancelled)).rejects.toMatchObject({ name: 'AbortError' });
	vi.spyOn(file, 'slice').mockImplementation(() => { throw new Error('private'); });
	await expect(tailLog(file)).rejects.toThrow('Could not read this snapshot. Select the log again.');
});
