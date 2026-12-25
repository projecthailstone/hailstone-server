// Only user-selected File snapshots. No paths, storage, network or directory access.
export type LocalLog = { id: number; file: File; name: string; size: number; modified: number };
export type LogLine = { line: number; text: string };
export type LogHit = LogLine & { id: number; name: string };
export type LogCursor = { offset: number; modified: number; lines: LogLine[]; reset: boolean; truncated: boolean };

// hs-node rotates only after passing 64 MiB. Allow a single active or
// archived file to use the full existing batch budget, including on follow.
const byteLimit = 128 * 1024 * 1024;
const chunk = 256 * 1024;
const lineLimit = 8192;
const historyLimit = 1000;
const decoder = new TextDecoder();
const hidden = '[Sensitive line hidden]';
const oversized = '[Long line omitted]';

function validate(file: File) {
	if (!/^[^/\\\p{Cc}\p{Cf}]{1,220}\.log(?:\.(?:\d{1,20}|\d{8}-\d{6}))?$/iu.test(file.name) || file.size > byteLimit)
		throw new Error('Select a .log file or numbered or timestamped rotation up to 128 MiB.');
}

function checkBatch(files: File[]) {
	if (!files.length || files.length > 64 || files.reduce((n, f) => n + f.size, 0) > byteLimit)
		throw new Error('Select 1–64 logs up to 128 MiB in total.');
	for (const file of files) validate(file);
}

export function logInventory(files: File[]): LocalLog[] {
	checkBatch(files);
	return files.map((file, id) => ({ file, id, name: file.name, size: file.size, modified: file.lastModified }))
		.sort((a, b) => b.modified - a.modified || a.id - b.id);
}

function term(query: string) {
	if (query.length > 128 || /\p{Cc}/u.test(query)) throw new Error('Use up to 128 characters of plain search text.');
	return query.trim().toLowerCase();
}

// Heuristics for common log formats. Other private text can remain. Apply
// before filtering, so a query cannot infer the contents of a hidden line.
function display(bytes: Uint8Array) {
	if (!bytes.length) return '';
	if (bytes.length > lineLimit) return oversized;
	const line = decoder.decode(bytes).replace(/\r$/, '').replace(/\x1b\[[\d;]*m/g, '');
	if (/[\p{Cc}\p{Cf}]/u.test(line.replaceAll('\t', '')) ||
		/:\/\/|www\.|\b(?:pass(?:word|wd|phrase)|pwd|secret|credential|webhook|bearer|authorization|cookie|token|(?:api|private|access|shared)[ _-]*key)\b|[\w+/=-]{40,}/i.test(line) ||
		/(?:password|secret|token|api[_-]?key|auth)["']?\s*[:=]/i.test(line)) return hidden;
	return line;
}

function matches(text: string, needle: string) {
	return !needle || (text !== hidden && text !== oversized && text.toLowerCase().includes(needle));
}

function check(signal?: AbortSignal) {
	if (signal?.aborted) throw new DOMException('Log read cancelled.', 'AbortError');
}

async function read(file: File, start: number, end: number, signal?: AbortSignal) {
	check(signal);
	let bytes: Uint8Array;
	try {
		bytes = new Uint8Array(await file.slice(start, end).arrayBuffer());
	} catch {
		throw new Error('Could not read this snapshot. Select the log again.');
	}
	check(signal);
	if (bytes.length !== end - start) throw new Error('Log changed during the read. Refresh the snapshot.');
	return bytes;
}

type Continuation = { next: number; partial: Uint8Array };
type State = Continuation & { name: string; head: Uint8Array; tail: Uint8Array };
// Keep unfinished UTF-8 and file boundaries private to this in-memory session.
const states = new WeakMap<LogCursor, State>();

async function scan(file: File, offset: number, state: Continuation | undefined,
	visit: (line: LogLine) => boolean, signal?: AbortSignal): Promise<Continuation> {
	let next = state?.next ?? 1;
	const pending = new Uint8Array(lineLimit + 1);
	if (state) pending.set(state.partial);
	let length = state?.partial.length ?? 0;
	function emit() {
		if (next > 1000000) throw new Error('Select a log with at most 1,000,000 lines.');
		return visit({ line: next, text: display(pending.subarray(0, length)) });
	}
	while (offset < file.size) {
		const bytes = await read(file, offset, Math.min(file.size, offset + chunk), signal);
		let start = 0;
		while (start < bytes.length) {
			const newline = bytes.indexOf(10, start);
			const end = newline < 0 ? bytes.length : newline;
			const take = Math.min(pending.length - length, end - start);
			pending.set(bytes.subarray(start, start + take), length);
			length += take;
			if (newline < 0) break;
			if (!emit()) return { next, partial: new Uint8Array() };
			next++;
			length = 0;
			start = end + 1;
		}
		offset += bytes.length;
	}
	if (length) emit();
	return { next, partial: pending.slice(0, length) };
}

export async function searchLogs(logs: LocalLog[], query: string, signal?: AbortSignal) {
	check(signal);
	checkBatch(logs.map(log => log.file));
	const needle = term(query);
	if (!needle) throw new Error('Enter search text.');
	const hits: LogHit[] = [];
	let truncated = false;
	for (const { id, file } of logs) {
		if (hits.length === 500) {
			truncated = true;
			break;
		}
		let count = 0;
		await scan(file, 0, undefined, ({ line, text }) => {
			if (text === oversized) truncated = true;
			if (!matches(text, needle)) return true;
			if (count >= 100 || hits.length >= 500) {
				truncated = true;
				return false;
			}
			hits.push({ id, name: file.name, line, text });
			count++;
			return true;
		}, signal);
	}
	return { hits, truncated };
}

function equal(a: Uint8Array, b: Uint8Array) {
	return a.length === b.length && a.every((value, i) => value === b[i]);
}

// hs-node rotates by copying then truncating in place. Check both old
// boundaries even when a replacement has already grown past the cursor.
export async function tailLog(file: File, previous?: LogCursor, signal?: AbortSignal): Promise<LogCursor> {
	check(signal);
	validate(file);
	let state = previous && states.get(previous);
	if (previous && state) {
		const end = previous.offset;
		if (state.name !== file.name || file.size < end || file.lastModified < previous.modified ||
			(file.size === end && file.lastModified !== previous.modified) ||
			!equal(state.head, await read(file, 0, state.head.length, signal)) ||
			!equal(state.tail, await read(file, end - state.tail.length, end, signal))) state = undefined;
	}
	const lines = previous && state ? previous.lines.slice() : [];
	if (state?.partial.length) lines.pop();
	let truncated = !!state && !!previous?.truncated;
	const continuation = await scan(file, state && previous ? previous.offset : 0, state, line => {
		if (line.text === oversized || lines.length >= historyLimit) truncated = true;
		lines.push(line);
		if (lines.length >= 2 * historyLimit) lines.splice(0, historyLimit);
		return true;
	}, signal);
	const cursor = { offset: file.size, modified: file.lastModified, lines: lines.slice(-historyLimit),
		reset: !!previous && !state, truncated };
	states.set(cursor, { ...continuation, name: file.name,
		head: await read(file, 0, Math.min(256, file.size), signal),
		tail: await read(file, Math.max(0, file.size - 256), file.size, signal) });
	return cursor;
}

export function filterLog(cursor: LogCursor, query: string) {
	const needle = term(query);
	return cursor.lines.filter(row => matches(row.text, needle));
}

export function logExcerpt(lines: LogLine[]) {
	const encoder = new TextEncoder();
	const output: string[] = [];
	let remaining = 64 * 1024;
	for (const { line, text } of lines) {
		const row = String(line) + ': ' + text;
		remaining -= encoder.encode(row).length + (output.length ? 1 : 0);
		if (remaining < 4) {
			output.push('…');
			break;
		}
		output.push(row);
	}
	return output.join('\n');
}
