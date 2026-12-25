import { describe, expect, it } from 'vitest';
import { activationPrompt, localDateTime, resolveLocalDateTime, scheduleBody, scheduleDraft, timing } from './restartSchedules';

const target = { name: 'Weekly', node: 'n1', process: 'zonehost-1' };

describe('restart schedule editor', () => {
	it('starts paused without selecting a target or weekdays', () => {
		const blank = scheduleDraft();
		expect(blank.enabled).toBe(false);
		expect(() => scheduleBody(blank, 0)).toThrow('Choose a restart target');
		expect(() => scheduleBody({ ...blank, ...target, time: '12:30' }, 0)).toThrow('at least one day');
	});

	it('resolves a one-time wall clock in its IANA zone, independent of the browser zone', () => {
		const draft = { ...scheduleDraft(), ...target, once: true, enabled: true, deadline: '2031-06-02T12:30',
			days: [1], time: '03:00', timezone: 'America/Chicago' };
		const result = scheduleBody(draft, 0);
		expect(result).toMatchObject({ days: [], time: '', timezone: 'America/Chicago', once_at: Date.UTC(2031, 5, 2, 17, 30) / 1000 });
		expect(() => scheduleBody(draft, result.once_at!)).toThrow('future');
		expect(() => scheduleBody({ ...draft, deadline: '2031-02-29T02:30' }, 0)).toThrow('does not exist');
	});

	it('rejects spring-forward gaps and chooses the first fall-back occurrence', () => {
		expect(() => resolveLocalDateTime('2031-03-09T02:30', 'America/Chicago')).toThrow('does not exist');
		expect(resolveLocalDateTime('2031-11-02T01:30', 'America/Chicago')).toBe(Date.UTC(2031, 10, 2, 6, 30) / 1000);
	});

	it('round trips an existing absolute instant in its schedule zone without changing an ambiguous instant', () => {
		const instant = Date.UTC(2031, 10, 2, 7, 30) / 1000;
		const schedule = { ...target, id: 1, enabled: true, timezone: 'America/Chicago', time: '', days: [],
			warning_minutes: 5, once_at: instant, next_run: instant };
		const draft = scheduleDraft(schedule);
		expect(draft.deadline).toBe('2031-11-02T01:30:00');
		expect(scheduleBody(draft, 0).once_at).toBe(instant);
		expect(localDateTime(instant, draft.timezone)).toBe(draft.deadline);
		expect(timing(schedule)).toBe('Once · 2031-11-02 01:30:00 America/Chicago');
	});

	it('round trips recurring edits without changing the source or copying next_run into the request', () => {
		const schedule = { ...target, id: 1, enabled: true, time: '08:30', timezone: 'America/Chicago',
			days: [5], warning_minutes: 10, once_at: null, next_run: 123 };
		const draft = scheduleDraft(schedule);
		draft.days.push(0);
		const result = scheduleBody(draft, 0);
		expect(schedule.days).toEqual([5]);
		expect(result.days).toEqual([0, 5]);
		expect(result).not.toHaveProperty('next_run');
		expect(timing({ ...result, next_run: 123 })).toBe('Sun, Fri · 08:30 America/Chicago');
	});
});

it('confirms whole-server scope against the current process list and preserves the API target', () => {
	const body = scheduleBody({ ...scheduleDraft(), ...target, process: '@installation', enabled: true, time: '02:00', days: [2] }, 0);
	expect(body.process).toBe('@installation');
	expect(activationPrompt(body, ['world', 'zonehost-1'])).toMatch(/Whole game server.*world, zonehost-1/);
	expect(() => activationPrompt(body, [])).toThrow('No running');
	expect(activationPrompt({ ...body, process: 'zonehost-1' })).not.toContain('Whole game server');
});
