import { expect, it } from 'vitest';
import { auraChoices, auraProblems, auraTypes } from './auras';

const row = { type: '2', name: 'Smoke', npc_type: '1', spell_id: '3', distance: '60', duration: '5400',
	cast_time: '0', icon: '-1', aura_type: '0', spawn_type: '0', movement: '0' };

it('follows the zone behavior, visibility and movement enums', () => {
	expect(auraTypes[3]).toBe('Totem');
	expect(auraChoices.spawn_type[2]).toBe('No one');
	expect(auraChoices.movement[0]).toBe('Follow caster');
	expect(auraProblems(row)).toEqual({});
	expect(auraProblems({ ...row, aura_type: '6', spawn_type: '2', movement: '2', cast_time: '-1' })).toEqual({});
	for (const [key, value] of Object.entries({ aura_type: '7', spawn_type: '3', movement: '3', cast_time: '-2', icon: '-2',
		type: '1', npc_type: '0', spell_id: '1', duration: '-1', distance: '-1', name: ' ' }))
		expect(auraProblems({ ...row, [key]: value })[key]).toBeTruthy();
});

it('keeps timers, squared radius and UTF-8 name within the runtime record', () => {
	expect(auraProblems({ ...row, duration: '2147483', cast_time: '2147483', distance: '46340', name: '界'.repeat(21) })).toEqual({});
	expect(Object.keys(auraProblems({ ...row, duration: '2147484', cast_time: '2147484', distance: '46341', name: '界'.repeat(21) + 'a' })).sort())
		.toEqual(['cast_time', 'distance', 'duration', 'name']);
});
