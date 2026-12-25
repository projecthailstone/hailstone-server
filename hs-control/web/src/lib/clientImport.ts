import type { RowValues, TableDesc } from './api-types';
import { utf8Bytes } from './columns';
import { stringKeyValid, dbStringProblems } from './dbStrings';
import { changedColumns, editableColumns, fieldProblems } from './rowform';

export type ClientColumns = { spells: string[]; dbstring: string[] };
export class ReviewError extends Error {}
export const maxFileSize = 64 * 1024 * 1024;
const chunkSize = 256 * 1024;
// common/hailstone_protocol.h and content_feed.cpp Validate.
const maxPayload = 60000;

function schema(table: TableDesc, format: ClientColumns) {
	const strings = table.name === 'db_str';
	const names = strings ? format.dbstring : format.spells;
	const expected = strings ? ['id', 'type'] : ['id'];
	const available = new Set(table.columns.map(column => column.name));
	if ((!strings && table.name !== 'spells_new') || !Array.isArray(names) || names.length < 2 ||
		names[0] !== 'id' || new Set(names).size !== names.length || names.some(name => !available.has(name)) ||
		table.key.length !== expected.length || expected.some(name => !table.key.includes(name)) ||
		(strings && names.join('^') !== 'id^type^value'))
		throw new ReviewError('The client file columns do not match the table schema.');
	return names;
}

// Decode incrementally, retaining only the current line. A CR is valid only immediately before an LF.
async function readLines(file: Blob, consume: (text: string, line: number) => void, canceled: () => boolean) {
	const decoder = new TextDecoder('utf-8', { fatal: true });
	let line = 0;
	let parts: string[] = [];
	for (let start = 0; start < file.size; start += chunkSize) {
		const bytes = await file.slice(start, start + chunkSize).arrayBuffer();
		if (canceled()) throw new ReviewError('Review canceled.');
		let text: string;
		try {
			text = decoder.decode(bytes, { stream: start + chunkSize < file.size });
		} catch {
			throw new ReviewError('The file must use valid UTF-8.');
		}
		if (text.includes('\0')) throw new ReviewError('NUL characters are not allowed.');
		let pos = 0;
		for (let end = text.indexOf('\n'); end !== -1; end = text.indexOf('\n', pos)) {
			const fragment = text.slice(pos, end);
			const row = parts.length ? parts.join('') + fragment : fragment;
			consume(row.endsWith('\r') ? row.slice(0, -1) : row, ++line);
			parts = [];
			pos = end + 1;
		}
		if (pos < text.length) parts.push(text.slice(pos));
	}
	if (parts.length) consume(parts.join(''), ++line);
}

export async function reviewClientFile(file: Blob, table: TableDesc, current: RowValues, format: ClientColumns,
	canceled = () => false) {
	if (!file.size || file.size > maxFileSize) throw new ReviewError('Select a nonempty file up to 64 MiB.');
	const names = schema(table, format);
	const strings = table.name === 'db_str';
	const width = names.length + Number(strings);
	// Shortest db_str record is "0^0^x^0" with LF. Pack both integer keys into eight bytes.
	// A spell record needs its ID, width - 1 delimiters and an LF.
	const keys = strings ? new BigUint64Array(Math.ceil(file.size / 8)) : new Uint32Array(Math.ceil(file.size / (width + 1)));
	let count = 0;
	let match: string[] | undefined;
	await readLines(file, (text, line) => {
		// Limit the split even for a malformed line made entirely of separators.
		const fields = text.split('^', width + 1);
		const [id, type] = fields;
		if (text.includes('\r') || fields.length !== width || !stringKeyValid(id) || (strings && !stringKeyValid(type)))
			throw new ReviewError('Malformed line ' + line + '. Check the column count and keys. Headers are not supported.');
		if (strings) {
			if (fields[3] !== '0') throw new ReviewError('Invalid trailer on line ' + line + '. Expected ^0.');
			const problem = dbStringProblems({ id, type, value: fields[2] }).value;
			if (problem) throw new ReviewError('Malformed line ' + line + '. ' + problem);
			keys[count++] = (BigInt(id) << 32n) | BigInt(type);
		} else {
			if (id === current.id && utf8Bytes(text) > maxPayload) throw new ReviewError('The matching spell exceeds 60000 UTF-8 bytes.');
			keys[count++] = Number(id);
		}
		if (id === current.id && (!strings || type === current.type)) match = fields;
	}, canceled);
	keys.subarray(0, count).sort();
	for (let i = 1; i < count; i++) {
		if (keys[i] === keys[i - 1]) throw new ReviewError('Duplicate row key in the selected file.');
	}
	if (!match) throw new ReviewError('No matching row in this file.');
	const values = { ...current };
	const writable = new Set(editableColumns(table).map(c => c.name));
	for (const [index, name] of names.entries()) {
		if (table.key.includes(name) || !writable.has(name)) continue;
		// The legacy spell exporter represents a NULL column with an empty placeholder.
		values[name] = match[index] === '' && current[name] === null ? null : match[index];
	}
	const invalid = Object.keys(fieldProblems(table, values, 'update'));
	if (invalid.length) throw new ReviewError('Invalid value in the matching row. Check ' + invalid.join(', ') + '.');
	return { values, changed: changedColumns(table, current, values) };
}
