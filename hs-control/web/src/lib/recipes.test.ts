import { expect, it } from 'vitest';
import type { ChangeSetRow, RowValues } from './api-types';
import { describeEntry, entryDefaults, recipeEntries, recipeProblems } from './recipes';

const table = 'tradeskill_recipe_entries';
const component = { ...entryDefaults('8', 'componentcount'), id: '2', item_id: '501' };

it('allows world container type zero and requires separate rows for components', () => {
	const container = { ...entryDefaults('8', 'iscontainer'), id: '1', item_id: '0' };
	expect(recipeProblems(table, container)).toEqual({});
	expect(recipeProblems(table, { ...container, failcount: '1' }).iscontainer).toBeTruthy();
	expect(recipeProblems(table, { ...component, item_id: '0' }).item_id).toBeTruthy();
});

it('bounds component slots and signed byte quantities', () => {
	expect(recipeProblems(table, { ...component, componentcount: '10', failcount: '127' })).toEqual({});
	expect(recipeProblems(table, { ...component, componentcount: '11' }).componentcount).toBeTruthy();
	expect(recipeProblems(table, { ...component, salvagecount: '128' }).salvagecount).toBeTruthy();
	expect(recipeProblems(table, { ...component, successcount: '-1' }).successcount).toBeTruthy();
	expect(recipeProblems(table, { ...component, componentcount: '0' }).componentcount).toBeTruthy();
});

it('keeps published data unchanged when previewing a moved entry and a deletion', () => {
	const published = [{ key: { id: '2' }, label: '501', componentcount: '1' }];
	const change = (after: RowValues | null): ChangeSetRow => ({
		table, key: { id: '2' }, op: after ? 'update' : 'delete', before: component, after, seq: 1, base_hash: 'b',
	});
	const move = change({ ...component, recipe_id: '009', salvagecount: '1' });
	expect(recipeEntries('8', published, [move])).toEqual([]);
	const updated = recipeEntries('9', [], [move]);
	expect(updated[0].draft).toBe(true);
	expect(describeEntry(updated[0])).toBe('Component × 1, Salvage × 1');
	expect(recipeEntries('8', published, [change(null)])).toEqual([]);
	expect(recipeEntries('8', published, [])).toEqual(published);
	expect(published).toHaveLength(1);
});

it('checks header flags and recipe names', () => {
	expect(recipeProblems('tradeskill_recipe', { id: '1', name: 'Bread', enabled: '1', quest: '0' })).toEqual({});
	expect(recipeProblems('tradeskill_recipe', { id: '0', name: ' ', quest: '2' })).toMatchObject({
		id: expect.any(String), name: expect.any(String), quest: expect.any(String),
	});
});
