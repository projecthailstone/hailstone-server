import { expect, it } from 'vitest';
import { newDefinition } from './definitions';
import { copyTitle, requirements, setSize, skills } from './titles';

const title = { ...newDefinition('titles'), id: '11', prefix: 'Test', title_set: '7' };

it('uses server skills and ranks and inclusive title boundaries', () => {
	expect(skills).toHaveLength(78);
	expect(skills[60]).toBe('Baking');
	expect(skills[77]).toBe('2H Piercing');
	expect(requirements({ ...newDefinition('titles'), item_id: '0' })).toBe('No restrictions');
	expect(requirements({ ...title, class: '16', gender: '0', status: '100', skill_id: '0', min_skill_value: '0',
		max_skill_value: '99', max_aa_points: '0', char_id: '1', item_id: '2' })).toBe(
		'Character #1 · Item #2 · Set #7 · Berserker · Male · Status ≥ 100 (GM Admin) · Spent AA ≤ 0 · 1H Blunt 0–99');
	expect(requirements({ ...title, skill_id: '77', status: '24' })).toContain('Status ≥ 24 · 2H Piercing (no skill bounds)');
});

it('counts siblings across pages and projects new, copied and reassigned titles', () => {
	const sets = [{ id: '7', count: '70', sample: 'One' }];
	expect(setSize(sets, '7', title)).toBe(70);
	expect(setSize(sets, '7', null)).toBe(71);
	expect(setSize(sets, '8', title)).toBe(1);
	expect(setSize(sets, '0', title)).toBeNull();
	expect(setSize(undefined, '7', title)).toBeNull();
	const copy = copyTitle(title);
	expect(copy).toEqual({ ...title, id: '0' });
	copy.prefix = 'Other';
	expect(title.prefix).toBe('Test');
});
