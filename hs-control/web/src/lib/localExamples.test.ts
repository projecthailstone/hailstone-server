import { describe, it, expect, vi } from 'vitest';
import { loadScripts, matchScripts } from './localExamples';

const file = (path: string, body: BlobPart = 'x'): File => {
	const f = new File([body], path.split('/').at(-1) ?? path);
	Object.defineProperty(f, 'webkitRelativePath', { value: path });
	return f;
};
const load = (files: File[], signal = new AbortController().signal) => loadScripts(files, signal);

describe('local examples', () => {
	it('filters, sorts and literally matches body or path', async () => {
		const out = await load([file('dir/z.LUA'), file('dir/a.lua', 'function event_say(e) end'), file('b.txt')]);
		expect(out.map(s => s.path)).toEqual(['dir/a.lua', 'dir/z.LUA']);
		expect(matchScripts(out, 'EVENT_SAY')).toEqual([out[0]]);
		expect(matchScripts(out, 'DIR/')).toEqual(out);
		expect(matchScripts(out, 'event.say')).toEqual([]);
	});
	it('rejects oversize input before any read', async () => {
		const small = file('a.lua'), big = file('b.lua');
		Object.defineProperty(big, 'size', { value: 2 * 1024 * 1024 + 1 });
		const reads = [small, big].map(f => vi.spyOn(f, 'arrayBuffer'));
		await expect(load([small, big])).rejects.toThrow();
		reads.forEach(read => expect(read).not.toHaveBeenCalled());
	});
	it('skips hidden directories, rejecting if no Lua remains', async () => {
		const hidden = file('p/.hidden/x.lua');
		const read = vi.spyOn(hidden, 'arrayBuffer');
		expect((await load([hidden, file('p/a.lua')])).map(s => s.path)).toEqual(['p/a.lua']);
		await expect(load([hidden])).rejects.toThrow();
		expect(read).not.toHaveBeenCalled();
	});
	it('rejects duplicates and invalid UTF-8', async () => {
		await expect(load([file('p/d.lua'), file('p/d.lua')])).rejects.toThrow(/duplicate/i);
		await expect(load([file('bad.lua', new Uint8Array([0xff]))])).rejects.toThrow();
	});
	it('stops when cancelled during a read', async () => {
		const ac = new AbortController(), first = file('a.lua'), next = file('b.lua');
		vi.spyOn(first, 'arrayBuffer').mockImplementation(async () => { ac.abort(); return new ArrayBuffer(0); });
		const read = vi.spyOn(next, 'arrayBuffer');
		await expect(load([first, next], ac.signal)).rejects.toMatchObject({ name: 'AbortError' });
		expect(read).not.toHaveBeenCalled();
	});
});
