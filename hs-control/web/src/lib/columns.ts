// The column checks the row form runs as you type (slice M8). They mirror hs-control's own (CheckValue in
// common/content_tables.cpp), which runs again at the put and in the publish: the GUI's check only saves a round
// trip, the server's decides. "" means the value is fine.
import type { ColumnDesc } from './api-types';

const INT_BITS: Record<string, number> = { tinyint: 8, smallint: 16, mediumint: 24, int: 32, integer: 32, bigint: 64 };
const TEXT = ['tinytext', 'text', 'mediumtext', 'longtext'];
const BLOB = ['tinyblob', 'blob', 'mediumblob', 'longblob', 'binary', 'varbinary'];

/** The lower-case data type, from data_type or else the column type's first word. */
export function dataType(c: ColumnDesc): string {
	if (c.data_type) return c.data_type.toLowerCase();
	return (c.type ?? '').toLowerCase().replace(/[^a-z].*$/, '');
}

export function isUnsigned(c: ColumnDesc): boolean {
	return c.unsigned ?? /unsigned/i.test(c.type ?? '');
}

export function intBits(c: ColumnDesc): number {
	return INT_BITS[dataType(c)] ?? 0;
}

/** [min, max] of an integer column, as bigints. */
export function intRange(c: ColumnDesc): [bigint, bigint] | null {
	const bits = intBits(c);
	if (!bits) return null;
	if (isUnsigned(c)) return [0n, (1n << BigInt(bits)) - 1n];
	return [-(1n << BigInt(bits - 1)), (1n << BigInt(bits - 1)) - 1n];
}

/** DECIMAL(p, s) from the descriptor, or from "decimal(10,2)". */
export function decimalShape(c: ColumnDesc): { precision: number; scale: number } {
	if (c.precision) return { precision: c.precision, scale: c.scale ?? 0 };
	const m = /\((\d+)(?:\s*,\s*(\d+))?\)/.exec(c.type ?? '');
	return { precision: m ? Number(m[1]) : 0, scale: m && m[2] ? Number(m[2]) : 0 };
}

export function isTextual(c: ColumnDesc): boolean {
	const t = dataType(c);
	return t === 'char' || t === 'varchar' || TEXT.includes(t) || t === 'enum' || t === 'set';
}

/** A long text the form shows as a text area and the diff view as a line diff. */
export function isLongText(c: ColumnDesc): boolean {
	const t = dataType(c);
	return TEXT.includes(t) || ((t === 'varchar' || t === 'char') && (c.max_length ?? 0) > 255);
}

export function utf8Bytes(s: string): number {
	return new TextEncoder().encode(s).length;
}

function chars(s: string): number {
	let n = 0;
	for (const _ of s) n++;
	return n;
}

function dateShape(s: string): boolean {
	return /^\d{4}-\d{2}-\d{2}$/.test(s);
}

/** Why `v` cannot be written to the column, or "". null is SQL NULL. */
export function checkValue(c: ColumnDesc, v: string | null): string {
	if (v === null) return c.nullable ? '' : 'must not be NULL';
	const t = dataType(c);
	const range = intRange(c);
	if (range) {
		if (!/^-?\d+$/.test(v)) return `'${v}' is not a whole number`;
		const digits = v.replace(/^-/, '').replace(/^0+(?=\d)/, '');
		if (digits.length > 20) return `${v} is out of range`;
		const n = BigInt(v);
		if (n < range[0]) return range[0] === 0n ? `${v} is below 0` : `${v} is below ${range[0]}`;
		if (n > range[1]) return `${v} is above ${range[1]}`;
		return '';
	}
	if (t === 'decimal' || t === 'numeric') {
		const m = /^-?(\d+)(?:\.(\d*))?$/.exec(v);
		if (!m) return `'${v}' is not a decimal number`;
		const { precision, scale } = decimalShape(c);
		const whole = m[1].replace(/^0+(?=\d)/, '');
		const intDigits = whole === '0' ? 0 : whole.length;
		if (precision && intDigits > precision - scale) return `${v} has more than ${precision - scale} digits before the point`;
		if ((m[2] ?? '').length > scale) return `${v} has more than ${scale} digits after the point`;
		return '';
	}
	if (t === 'float' || t === 'double' || t === 'real') {
		if (!/^[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?$/.test(v)) return `'${v}' is not a number`;
		const d = Number(v);
		if (!Number.isFinite(d)) return `'${v}' is not a number`;
		if (t === 'float' && Math.abs(d) > 3.402823466e38) return `${v} is out of a FLOAT's range`;
		return '';
	}
	if (t === 'char' || t === 'varchar') {
		if (c.utf8 !== false) {
			const n = chars(v);
			if (c.max_length && n > c.max_length) return `is ${n} characters, longer than ${c.max_length}`;
			return '';
		}
		const n = utf8Bytes(v);
		if (c.max_length && n > c.max_length) return `is ${n} bytes, longer than ${c.max_length}`;
		return '';
	}
	if (TEXT.includes(t) || BLOB.includes(t)) {
		const limit = c.octet_length ?? c.max_length;
		const n = utf8Bytes(v);
		if (limit && n > limit) return `is ${n} bytes, longer than ${limit}`;
		return '';
	}
	if (t === 'enum') {
		const values = c.values ?? [];
		if (!values.includes(v)) return `'${v}' is not one of ${values.map((x) => `'${x}'`).join(', ')}`;
		return '';
	}
	if (t === 'set') {
		if (v === '') return '';
		for (const part of v.split(',')) if (!(c.values ?? []).includes(part)) return `'${part}' is not a member of the set`;
		return '';
	}
	if (t === 'date') return dateShape(v) ? '' : `'${v}' is not a date (YYYY-MM-DD)`;
	if (t === 'datetime' || t === 'timestamp') {
		return /^\d{4}-\d{2}-\d{2}( \d{2}:\d{2}:\d{2}(\.\d{1,6})?)?$/.test(v) ? '' : `'${v}' is not a date and time (YYYY-MM-DD HH:MM:SS)`;
	}
	if (t === 'time') return /^-?\d{1,3}:\d{2}:\d{2}(\.\d{1,6})?$/.test(v) ? '' : `'${v}' is not a time (HH:MM:SS)`;
	if (t === 'year') return /^(\d{2}|\d{4})$/.test(v) ? '' : `'${v}' is not a year`;
	return c.writable ? '' : 'the column is maintained by the server';
}

/** A short description of the column's type and limits, for the form's hints. */
export function describe(c: ColumnDesc): string {
	const t = dataType(c);
	const range = intRange(c);
	const parts: string[] = [c.type ?? t];
	if (range) parts.push(`${range[0]} to ${range[1]}`);
	else if ((t === 'char' || t === 'varchar') && c.max_length) parts.push(`up to ${c.max_length} characters`);
	else if ((TEXT.includes(t) || BLOB.includes(t)) && (c.octet_length ?? c.max_length)) parts.push(`up to ${c.octet_length ?? c.max_length} bytes`);
	if (c.nullable) parts.push('NULL allowed');
	if (c.auto_increment) parts.push('auto increment');
	return parts.join(', ');
}
