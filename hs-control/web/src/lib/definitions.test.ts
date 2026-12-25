import { expect, it } from 'vitest';
import { copyFlag, lastOffset, definitionProblem, newDefinition, titlePreview, validReason } from './definitions';
import { parseHash } from './router';

it('links titles and flags outside change sets and starts with server defaults', () => {
	expect(parseHash('#/titles').name).toBe('titles');
	expect(parseHash('#/flags').name).toBe('flags');
	const row = newDefinition('titles');
	expect(Object.keys(row)).toHaveLength(14);
	expect(row).toMatchObject({ id: '0', class: '-1', char_id: '-1', title_set: '0' });
	expect(definitionProblem('titles', row)).toBeTruthy();
	row.prefix = 'Scout';
	expect(definitionProblem('titles', row)).toBe('');
	expect(titlePreview(row)).toBe('Scout Player');
	expect(titlePreview({ ...row, suffix: 'of Winter' })).toBe('Scout Player of Winter');
});

it('checks title eligibility fields and counts UTF-8 bytes', () => {
	const row = { ...newDefinition('titles'), suffix: '界'.repeat(10) + 'a', skill_id: '77', class: '16', status: '255', gender: '2' };
	expect(definitionProblem('titles', row)).toBe('');
	for (const [key, value] of Object.entries({ char_id: '0', skill_id: '78', class: '0', status: '256', gender: '3',
		suffix: row.suffix + 'a', title_set: '-1', item_id: '-2' })) {
		expect(definitionProblem('titles', { ...row, [key]: value })).toBeTruthy();
	}
	expect(definitionProblem('titles', { ...row, skill_id: '-1', min_skill_value: '0' })).toBeTruthy();
	expect(definitionProblem('titles', { ...row, min_skill_value: '2', max_skill_value: '1' })).toBeTruthy();
	expect(definitionProblem('titles', { ...row, min_aa_points: '2', max_aa_points: '0' })).toBeTruthy();
});

it('validates flag syntax, notes and separate reasons', () => {
	const row = { ...newDefinition('flags'), flag_name: 'a-b_0', notes: '界'.repeat(85) };
	expect(definitionProblem('flags', row)).toBe('');
	expect(definitionProblem('flags', { ...row, notes: row.notes + 'a' })).toBeTruthy();
	for (const flag_name of ['', 'bad flag', 'gate,other', 'a'.repeat(65)])
		expect(definitionProblem('flags', { ...row, flag_name })).toBeTruthy();
	expect(validReason(' ')).toBe(false);
	expect(validReason('a'.repeat(200))).toBe(true);
	expect(validReason('界'.repeat(67))).toBe(false);
});

it('copies only the flag state and notes and requires a fresh token', () => {
	const copy = copyFlag({ id: '22', flag_name: 'winter_event', notes: 'Seasonal', enabled: '1' });
	expect(copy).toEqual({ id: '0', flag_name: '', enabled: '1', notes: 'Seasonal' });
	expect(definitionProblem('flags', copy)).toBeTruthy();
});

it('starts the last page at the final nonempty block', () => {
	expect([0, 1, 50, 51, 100, 101].map(n => lastOffset(n))).toEqual([0, 0, 0, 50, 50, 100]);
});
