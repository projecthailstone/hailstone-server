import { expect, it } from 'vitest';
import { reviewClientFile, maxFileSize } from './clientImport';
import { col, npcTypes } from './testing';
import type { TableDesc } from './api-types';

const db: TableDesc = {
	...npcTypes(), name: 'db_str', key: ['type', 'id'], columns: [col('id', 'int'), col('type', 'int'), col('value', 'text')],
};
const spells: TableDesc = {
	...npcTypes(), name: 'spells_new',
	columns: [col('id', 'int'), col('name', 'text'), col('buffduration', 'int'), col('note', 'text', { nullable: true }),
		col('extra', 'int'), col('kept', 'text', { writable: false })],
};
const format = { spells: ['id', 'name', 'buffduration', 'note', 'kept'], dbstring: ['id', 'type', 'value'] };
const string = { id: '5', type: '0', value: 'Before' };
const spell = { id: '5', name: 'Before', buffduration: '3', note: null, extra: '9' };
const review = (text: string) => reviewClientFile(new Blob([text]), db, string, format);

it('matches both keys in UTF-8 strings and supports CRLF, LF and no trailing newline', async () => {
	const result = await review('5^6^Other^0\r\n5^0^Été^0\n8^0^Last^0');
	expect(result).toEqual({ changed: ['value'], values: { ...string, value: 'Été' } });
	expect(string.value).toBe('Before');
	expect((await review('5^0^Before^0\r\n')).changed).toEqual([]);
	await expect(review('5^6^Other^0')).rejects.toThrow('No matching');
});

it('checks the whole file for malformed records and duplicates without revealing their contents', async () => {
	for (const bad of ['5^2^Extra^part^0', '5^2^Bad^7', '5^2^Bad\0^0', '5^2^Bad\rtext^0', '5^2^Bad^0\r',
		'5^2^A^0\n5^2^B^0', '5^0^Second^0', 'id^type^value^0', '5^3^ ^0', '0005^3^Bad^0']) {
		await expect(review('5^0^First^0\n' + bad)).rejects.toThrow();
	}
	await expect(reviewClientFile(new Blob([new Uint8Array([255])]), db, string, format)).rejects.toThrow('UTF-8');
	await expect(reviewClientFile({ size: maxFileSize + 1 } as Blob, db, string, format)).rejects.toThrow('64 MiB');
});

it('preserves null placeholders and unrelated columns and validates changed spell fields', async () => {
	const rows = new Blob(['5^After^4^^ignore\n']);
	expect(await reviewClientFile(rows, spells, spell, format)).toEqual({
		changed: ['name', 'buffduration'], values: { ...spell, name: 'After', buffduration: '4' },
	});
	await expect(reviewClientFile(new Blob(['5^After^bad^^ignore']), spells, spell, format)).rejects.toThrow('buffduration');
	await expect(reviewClientFile(rows, spells, spell, { ...format, spells: ['id', 'missing'] })).rejects.toThrow('schema');
	await expect(reviewClientFile(rows, spells, spell, { ...format, spells: ['id', 'name', 'name'] })).rejects.toThrow('schema');
	await expect(reviewClientFile(rows, spells, spell, format, () => true)).rejects.toThrow('canceled');
});

it('handles a multibyte field crossing the 256 KiB decode boundary', async () => {
	const prefix = Array.from({ length: 5 }, (_, i) => (i + 10) + '^0^' + 'a'.repeat(52000) + '^0\n').join('');
	const value = 'x'.repeat(256 * 1024 - prefix.length - 5) + '雪';
	expect((await review(prefix + '5^0^' + value + '^0')).values.value).toBe(value);
});

it('accepts unrelated custom spell IDs but rejects duplicates and oversized selected payloads', async () => {
	const rows = new Blob(['0^A^3^^x\n45001^B^1^^y\n5^After^4^^z']);
	expect((await reviewClientFile(rows, spells, spell, format)).values.name).toBe('After');
	for (const text of ['5^A^3^^x\n5^B^4^^y', '5^' + '雪'.repeat(20000) + '^1^^x', 'z'.repeat(300000)])
		await expect(reviewClientFile(new Blob([text]), spells, spell, format)).rejects.toThrow();
});
