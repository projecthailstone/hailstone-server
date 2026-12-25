import { expect, it, vi } from 'vitest';
import { dbStringProblems, stringKeyValid, stringTypes, stringPreview, stringQuery, stringSummary, inspectStringKey } from './dbStrings';
import { buildPut, deletePut, fieldProblems, keyOf } from './rowform';
import { col, npcTypes } from './testing';
import type { TableDesc } from './api-types';

const strings: TableDesc = {
	...npcTypes(), name: 'db_str', section: 'strings', key: ['id', 'type'], label: 'value',
	search: ['id', 'value'], refs: [], live: 'feed',
	columns: [col('id', 'int'), col('type', 'int'), col('value', 'text')],
};
const row = { type: '0', id: '0', value: 'Snow\n雪' };

it('names known types and accepts canonical custom type and ID values', () => {
	expect(stringTypes[0]).toBe('Banner Description');
	expect(stringTypes[6]).toBe('Spell Description');
	expect(stringTypes[71]).toBe('Token');
	for (const id of ['0', '71', '2147483647']) expect(stringKeyValid(id)).toBe(true);
	for (const id of ['-1', '00', '', '1.5', '2147483648']) expect(stringKeyValid(id)).toBe(false);
	expect(dbStringProblems({ ...row, type: '12345' })).toEqual({});
});

it('allows multiline UTF-8 but rejects invalid export delimiters, blank text and oversized data', () => {
	for (const value of [row.value, '雪'.repeat(20000), '🌨']) expect(dbStringProblems({ ...row, value })).toEqual({});
	for (const value of [null, '  \n', 'a^b', 'a\rb', 'a\0b', 'a\uD800b', '雪'.repeat(20001)])
		expect(dbStringProblems({ ...row, value }).value).toBeTruthy();
	const short = { ...strings, columns: [...strings.columns.slice(0, 2), col('value', 'text', { octet_length: 7 })] };
	expect(fieldProblems(short, row, 'insert').value).toBeTruthy();
});

it('keeps both keys for inserts, updates and deletes regardless of descriptor order', () => {
	for (const key of [['id', 'type'], ['type', 'id']]) {
		const table = { ...strings, key };
		const address = { type: '0', id: '0' };
		expect(buildPut(table, 'insert', row)).toMatchObject({ ok: true, put: { key: address, row } });
		const base = { original: row, baseHash: 'h' };
		expect(buildPut(table, 'update', { ...row, type: '1' }, base).ok).toBe(false);
		expect(buildPut(table, 'update', { ...row, value: 'New' }, base)).toMatchObject({
			ok: true, put: { key: address, row: { value: 'New' }, base_hash: 'h' },
		});
		expect(deletePut(table, keyOf(table, row), 'h')).toMatchObject({ key: address, op: 'delete', base_hash: 'h' });
	}
});

it('uses exact composite filters for numeric searches and literal text otherwise', () => {
	expect(stringQuery('0',' 00701 ',2)).toEqual({ filters:{type:'0',id:'701'},q:undefined,after:'50',limit:50 });
	expect(stringQuery('','0',1)).toMatchObject({ filters:{id:'0'},after:undefined });
	expect(stringQuery('13',' Class 100% ',1)).toMatchObject({filters:{type:'13'},q:'Class 100%'});
	expect(() => stringQuery('01','',1)).toThrow(/type/);
	expect(() => stringQuery('','2147483648',1)).toThrow(/ID/);
	expect(() => stringQuery('','',0)).toThrow(/page/);
	expect(() => stringQuery('','',1.2)).toThrow(/page/);
	expect(stringSummary(2,1,51)).toBe('Showing 51–51 of 51 strings');
	expect(stringSummary(1,1)).toBe('Showing 1–1 string');
	expect(stringSummary(1,0,0)).toBe('No matching strings.');
});

it('previews legacy breaks without changing other markup or the stored bytes', () => {
	const text = 'A<br>雪<BR/>β<br />C\n<b>bold</b><br data-x="foo">';
	expect(stringPreview(text)).toBe('A\n雪\nβ\nC\n<b>bold</b><br data-x="foo">');
	expect(stringPreview(null)).toBe('');
	expect(buildPut(strings,'insert',{...row,value:text})).toMatchObject({ ok:true, put:{row:{value:text}} });
});

it('preflights string IDs against the published compound key and active draft', async () => {
	const key = {type:'0',id:'701'};
	const api = {
		contentSearch:vi.fn().mockResolvedValueOnce({ table:'db_str',items:[{key}] })
			.mockResolvedValueOnce({ table:'db_str',items:[{key:{ ...key,type:'6' }}] })
			.mockResolvedValue({table:'db_str',items:[]}),
		changeset:vi.fn().mockResolvedValue({id:17,rows:[{table:'db_str',key}]}),
	};
	expect(await inspectStringKey(api,'0','701',17)).toBe('published');
	expect(api.changeset).not.toHaveBeenCalled();
	await expect(inspectStringKey(api,'0','701',null)).rejects.toThrow(/Unexpected/);
	expect(await inspectStringKey(api,'0','701',17)).toBe('draft');
	expect(await inspectStringKey(api,'6','701',17)).toBe('available');
	await expect(inspectStringKey(api,'6','701',18)).rejects.toThrow(/draft changed/);
});
