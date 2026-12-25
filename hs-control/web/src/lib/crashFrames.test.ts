import { expect, it, vi } from 'vitest';
import { extractTrace, compareTraces, readTraces, readBatchTraces } from './crashFrames';

it('keeps only C/C++ source basenames and lines, including repeated calls', () => {
	const trace = extractTrace([
		'#0 do_work(arg="hidden.cpp:3") at /private/work.cpp:015',
		'C:\\path with spaces\\game.cxx (123): private.exe!function(secret)',
		'Source "/private/file.hh", line 9, in function',
		'#3 in call /dir/work.cpp:15:7',
		'  process.exe!call() Line 15 C++',
		'other.exe!file.c Line 7 C++',
		'noise.log:9', 'skip.cpp:0', 'noise(argument="secret.cpp:5")',
	].join('\r\n'));
	expect(trace).toEqual({ frames: ['work.cpp:15', 'game.cxx:123', 'file.hh:9', 'work.cpp:15', 'file.c:7'], truncated: false });
});

it('compares in order, ignores paths and refuses empty and truncated comparisons', () => {
	const a = extractTrace('a.cc:1\nb.h:2');
	expect(compareTraces(a, extractTrace('/src/a.cc:1\nb.h(2)'))).toBe('Stacks match.');
	for (const text of ['a.cc:1', 'b.h:2\na.cc:1', 'a.cc:1\nb.h:3']) {
		expect(compareTraces(a, extractTrace(text))).toBe('Stacks differ.');
	}
	for (const text of ['', 'noise', 'a.cc:1\n'.repeat(257), '\n'.repeat(10000) + 'a.cc:1', 'a.cc:1\n' + 'x'.repeat(8193)]) {
		const trace = extractTrace(text);
		expect(compareTraces(trace, trace)).toBe('Comparison unavailable');
		expect(trace.frames.length).toBeLessThanOrEqual(256);
	}
});

it('limits selection before reading and drops trace filenames', async () => {
	const file = new File(['src.c:1'], 'private.LOG');
	const big = new File([''], 'large.txt');
	Object.defineProperty(big, 'size', { value: 2 * 1024 * 1024 });
	for (const files of [[], [big], Array(17).fill(file), [new File([''], 'data.txt.bin')]]) {
		await expect(readTraces(files)).rejects.toThrow('Invalid trace selection');
	}
	expect(await readTraces([file])).toEqual([{ frames: ['src.c:1'], truncated: false }]);
});

it('readBatchTraces rejects more than 16 files', async () => {
	const files = Array.from({ length: 17 }, (_, i) => {
		const f = new File(['a.cc:1'], `f${i}.log`);
		return f;
	});
	await expect(readBatchTraces(files)).rejects.toThrow('Invalid trace selection');
});

it('readBatchTraces rejects empty selection', async () => {
	await expect(readBatchTraces([])).rejects.toThrow('Invalid trace selection');
});

it('readBatchTraces rejects files >= 2 MiB', async () => {
	const big = new File([''], 'big.log');
	Object.defineProperty(big, 'size', { value: 2 * 1024 * 1024 });
	await expect(readBatchTraces([big])).rejects.toThrow('Invalid trace selection');
});

it('readBatchTraces rejects total > 8 MiB', async () => {
	const files = Array.from({ length: 5 }, (_, i) => {
		const f = new File(['a.cc:1'], `f${i}.log`);
		Object.defineProperty(f, 'size', { value: 2 * 1024 * 1024 - 1 });
		return f;
	});
	await expect(readBatchTraces(files)).rejects.toThrow('Invalid trace selection');
});

it('readBatchTraces rejects invalid extensions', async () => {
	const bad = new File([''], 'data.bin');
	await expect(readBatchTraces([bad])).rejects.toThrow('Invalid trace selection');
});

it('readBatchTraces groups identical traces by frequency descending, stable ties', async () => {
	const a = new File(['worker.cpp:42\nloop.cpp:9'], 'a.log');
	const b = new File(['worker.cpp:42\nloop.cpp:9'], 'b.txt');
	const c = new File(['other.cc:1'], 'c.log');
	const d = new File(['other.cc:1'], 'd.log');
	const e = new File(['noise only'], 'e.log');

	const result = await readBatchTraces([a, b, c, d, e]);

	expect(result.unavailable).toEqual([5]);
	expect(result.groups.length).toBe(2);

	expect(result.groups[0].count).toBe(2);
	expect(result.groups[0].traces).toEqual([1, 2]);
	expect(result.groups[0].frames).toEqual(['worker.cpp:42', 'loop.cpp:9']);


	expect(result.groups[1].count).toBe(2);
	expect(result.groups[1].traces).toEqual([3, 4]);
});

it('readBatchTraces sorts by descending frequency with stable tie-breaking', async () => {




	const a = new File(['aaa.cc:1'], 'a.log');
	const b = new File(['bbb.cc:2'], 'b.log');
	const c = new File(['bbb.cc:2'], 'c.log');
	const d = new File(['bbb.cc:2'], 'd.log');

	const result = await readBatchTraces([a, b, c, d]);

	expect(result.groups.length).toBe(2);

	expect(result.groups[0].count).toBe(3);
	expect(result.groups[0].traces).toEqual([2, 3, 4]);
	expect(result.groups[0].frames).toEqual(['bbb.cc:2']);

	expect(result.groups[1].count).toBe(1);
	expect(result.groups[1].traces).toEqual([1]);
});

it('readBatchTraces separates truncated and empty into unavailable', async () => {
	const good = new File(['x.cc:1'], 'good.log');
	const empty = new File(['nothing here'], 'empty.log');
	const trunc = new File(['x.cc:1\n' + 'y'.repeat(8193)], 'trunc.log');

	const result = await readBatchTraces([good, empty, trunc]);

	expect(result.unavailable).toEqual([2, 3]);
	expect(result.groups.length).toBe(1);
	expect(result.groups[0].frames).toEqual(['x.cc:1']);
	expect(result.groups[0].traces).toEqual([1]);
});

it('readBatchTraces accepts exactly 16 files', async () => {
	const files = Array.from({ length: 16 }, (_, i) => new File([`file${i}.cc:${i + 1}`], `f${i}.log`));
	const result = await readBatchTraces(files);
	expect(result.groups.length).toBe(16);
	expect(result.unavailable).toEqual([]);
});

it('accepts exactly 8 MiB and rejects one byte more before any read', async () => {
	const sized = (size: number) => {
		const file = new File(['x.cc:1'], 'a.log');
		Object.defineProperty(file, 'size', { value: size });
		return file;
	};
	const max = 2 * 1024 * 1024 - 1;
	await expect(readTraces([max, max, max, max, 4].map(sized))).resolves.toHaveLength(5);
	const over = [max, max, max, max, 5].map(sized);
	const reads = over.map(file => vi.spyOn(file, 'text'));
	await expect(readTraces(over)).rejects.toThrow('Invalid trace selection');
	for (const read of reads) expect(read).not.toHaveBeenCalled();
});
