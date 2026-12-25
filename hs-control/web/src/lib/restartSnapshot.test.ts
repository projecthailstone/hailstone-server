import { expect, it } from 'vitest';
import { restartSnapshot } from './restartSnapshot';

const due = '2027-11-07T01:30:00-05:00';
const entry = { id: 'a', revision: 1, name: 'Weekend', enabled: true, days: [0, 6], time: '01:30',
	timezone: 'America/New_York', next_run: due, warning_minutes: 5 };
const run = { id: 'r', schedule_id: 'a', name: 'Weekend', restart_at: due, status: 'countdown' };
const state = { version: 1, schedules: [entry], history: [] };
const read = (value: unknown) => restartSnapshot(JSON.stringify(value));

it('reports saved instants without substituting the browser time zone', () => {
	const result = read({ ...state, history: [{ ...run, status: 'interrupted', message: 'omit this detail' }] });
	expect(result.schedules[0]).toMatchObject({ timing: 'Sun, Sat · 01:30', next: Date.parse('2027-11-07T06:30:00Z') });
	expect(result.history[0].status).toBe('interrupted');
	expect(JSON.stringify(result)).not.toContain('omit this detail');
});

it('retains a pending cancellation even when its one-time schedule is already disabled', () => {
	const result = read({ ...state, schedules: [{ ...entry, enabled: false, once_at: due, days: null, time: '', next_run: undefined }],
		active: { ...run, cancel_requested: true } });
	expect(result.enabled).toBe(0);
	expect(result.active).toMatchObject({ status: 'countdown', cancelling: true });
});

it('rejects bad versions, partial snapshots, duplicates, broken links and exceeded limits', () => {
	for (const invalid of [{ version: 2 }, { history: null }, { schedules: [entry, entry] },
		{ active: { ...run, schedule_id: 'b' } }, { active: { ...run, status: 'cancelled' } },
		{ history: Array(101).fill(run) }, { schedules: Array(33).fill(entry) }])
		expect(() => read({ ...state, ...invalid })).toThrow();
	expect(() => restartSnapshot('private source text')).toThrow('Cannot read the schedule file as JSON.');
});

it('rejects inconsistent occurrences and invalid local timing', () => {
	for (const invalid of [{ enabled: false }, { revision: 0 }, { timezone: 'Local' }, { timezone: 'Invalid/Zone' },
		{ days: [0, 0] }, { days: [7] }, { time: '24:01' }, { warning_minutes: 61 }, { next_run: null },
		{ next_run: '2027-02-30T01:00:00Z' }, { once_at: '2027-01-01T02:00:00Z' }])
		expect(() => read({ ...state, schedules: [{ ...entry, ...invalid }] })).toThrow();
});

it('alerts on an active record even when another part of the snapshot is invalid', () => {
	expect(() => read({ ...state, active: run, history: [{}] })).toThrow('active restart record');
	const precise = { ...run, restart_at: '2027-05-01T14:00:00.123456789Z' };
	expect(read({ ...state, active: precise }).active?.at).toBe(Date.parse('2027-05-01T14:00:00.123Z'));
});

it('copies only timing and name into a paused draft without an assigned target', () => {
	const { draft } = read(state).schedules[0];
	expect(draft).toEqual({ id: 0, name: 'Weekend', node: '', process: '', enabled: false, once: false,
		deadline: '', timezone: entry.timezone, time: entry.time, days: [0, 6], warning_minutes: 5,
		sourceOnceAt: null, sourceTimezone: 'UTC' });
	const once = read({ ...state, schedules: [{ ...entry, once_at: due }] }).schedules[0].draft;
	const precise = '2027-05-01T14:00:00.000000001Z';
	const rounded = read({ ...state, schedules: [{ ...entry, once_at: precise, next_run: precise }] }).schedules[0].draft;
	expect(rounded.deadline).toBe('2027-05-01T10:00:01');
	expect(rounded).toMatchObject({ id: 0, enabled: false, once: true, deadline: '2027-05-01T10:00:01', days: [], timezone: entry.timezone });
	expect(once).toMatchObject({ id: 0, enabled: false, once: true, deadline: '2027-11-07T01:30:00', days: [], timezone: entry.timezone });
	expect(once.sourceOnceAt).toBe(Date.parse(due) / 1000);
});
