import { expect, it, vi } from 'vitest';
import { npcEdit, previewNpcs } from './npcBatch';

const column = { name: 'level', type: 'tinyint unsigned', writable: true, hashed: true };
const row = { table: 'npc_types', key: { id: '9' }, row: { id: '9', name: 'Wisp', level: '15' }, base_hash: 'snapshot', editable: true };

it('stages the exact preview with only the edited column and original hash', () => {
	const random = vi.fn(() => 0.4);
	const edit = npcEdit(column, 'range', '0', '10', row, random);
	expect(edit.after).toBe('4');
	expect(edit.put).toEqual({ table: 'npc_types', key: { id: '9' }, op: 'update', base_hash: 'snapshot', partial: true, row: { level: '4' } });
	expect(random).toHaveBeenCalledTimes(1);
	expect(row.row.level).toBe('15');
});

it('rounds scaled values and accepts explicit zero', () => {
	expect(npcEdit(column, 'percent', '150', '', row).after).toBe('23');
	expect(npcEdit(column, 'percent', '0', '', row).after).toBe('0');
	expect(npcEdit(column, 'range', '0', '0', row).after).toBe('0');
});

it('refuses bad ranges, null scaling, numeric overflow and key edits', () => {
	expect(() => npcEdit(column, 'range', '25', '10', row)).toThrow();
	expect(() => npcEdit(column, 'percent', '100', '', { ...row, row: { ...row.row, level: null } })).toThrow();
	expect(() => npcEdit(column, 'percent', '2000', '', row)).toThrow();
	expect(() => npcEdit(column, 'set', '256', '', row)).toThrow();
	expect(() => npcEdit({ ...column, name: 'id' }, 'set', '8', '', row)).toThrow();
});

it('preserves textual values including an empty string without coercion', () => {
	const text = { ...column, name: 'name', type: 'varchar(30)' };
	expect(npcEdit(text, 'set', '007', '', row).after).toBe('007');
	expect(npcEdit(text, 'set', '', '', row).after).toBe('');
	expect(() => npcEdit(text, 'range', '0', '10', row)).toThrow();
});

it('stops reads when cancelled and rejects duplicate and stale selections', async () => {
	const api = { contentRow: vi.fn().mockResolvedValue(row) };
	await expect(previewNpcs(api, ['9','9'], column, 'set', '2', '', () => false)).rejects.toThrow();
	await expect(previewNpcs(api, ['9'], column, 'set', '2', '', () => true)).resolves.toEqual([]);
	expect(api.contentRow).not.toHaveBeenCalled();
	await expect(previewNpcs(api, ['8'], column, 'set', '2', '', () => false)).rejects.toThrow();
});
