import { describe, expect, it } from 'vitest';
import { ApiError } from './api';
import type { Job } from './api-types';
import { followJob, utf8Length, type JobProgress } from './jobs';
import type { EventHandler, LostHandler } from './ws';

function fakeSocket(state: 'open' | 'closed') {
	const subs = new Map<string, { h: EventHandler; from?: () => number; onLost?: LostHandler }>();
	return {
		state,
		subs,
		subscribe(topic: string, h: EventHandler, o: { from?: () => number; onLost?: LostHandler } = {}) {
			subs.set(topic, { h, from: o.from, onLost: o.onLost });
			return () => subs.delete(topic);
		},
	};
}

const noTimer = { setTimer: (() => 0) as unknown as typeof setTimeout, clearTimer: (() => {}) as typeof clearTimeout };

describe('jobs.ts', () => {
	it('streams a job over the socket from where it is, and stops at the end', async () => {
		const s = fakeSocket('open');
		const seen: JobProgress[] = [];
		const api = { job: async () => { throw new Error('no polling while the socket is open'); } };
		followJob(api as never, s as never, 9, (p) => seen.push(p), noTimer);
		const sub = s.subs.get('jobs/9')!;
		expect(sub.from!()).toBe(0);
		sub.h({ state: 'running', finished: false, offset: 0, output: 'abc', next: 3, truncated: false }, 'jobs/9');
		expect(sub.from!()).toBe(3);
		// a piece that overlaps (a resubscribe raced the old socket) is not doubled
		sub.h({ state: 'running', finished: false, offset: 1, output: 'bcde', next: 5, truncated: false }, 'jobs/9');
		sub.h({ state: 'passed', finished: true, offset: 5, output: '', next: 5, truncated: false, result: { passed: true } }, 'jobs/9');
		expect(seen.at(-1)).toEqual({ state: 'passed', output: 'abcde', finished: true, truncated: false, result: { passed: true } });
		expect(s.subs.size).toBe(0);
	});

	it('polls GET jobs/{id}?after=N while the socket is down', async () => {
		const s = fakeSocket('closed');
		const asked: number[] = [];
		const answers: Partial<Job>[] = [
			{ state: 'running', finished: false, output: 'one ', next: 4, truncated: false, result: null },
			{ state: 'failed', finished: true, output: 'two', next: 7, truncated: false, result: { passed: false } },
		];
		const api = {
			job: async (_id: number, after: number) => {
				asked.push(after);
				return answers.shift() as Job;
			},
		};
		let tick: (() => void) | null = null;
		const seen: JobProgress[] = [];
		followJob(api as never, s as never, 4, (p) => seen.push(p), {
			setTimer: ((fn: () => void) => {
				tick = fn;
				return 1;
			}) as unknown as typeof setTimeout,
			clearTimer: (() => {}) as typeof clearTimeout,
		});
		await new Promise((r) => setTimeout(r, 0));
		tick!();
		await new Promise((r) => setTimeout(r, 0));
		expect(asked).toEqual([0, 4]);
		expect(seen.at(-1)?.output).toBe('one two');
		expect(seen.at(-1)?.finished).toBe(true);
	});

	it('counts offsets in UTF-8 bytes, as the server does', async () => {
		const s = fakeSocket('open');
		const seen: JobProgress[] = [];
		const api = { job: async () => { throw new Error('no polling while the socket is open'); } };
		followJob(api as never, s as never, 3, (p) => seen.push(p), noTimer);
		const sub = s.subs.get('jobs/3')!;
		expect(utf8Length('Café\n')).toBe(6);
		sub.h({ state: 'running', finished: false, offset: 0, output: 'Café\n', next: 6, truncated: false }, 'jobs/3');
		expect(sub.from!()).toBe(6);
		// a piece cut on a character boundary by the server (the euro sign is 3 bytes)
		sub.h({ state: 'running', finished: false, offset: 6, output: '€', next: 9, truncated: false }, 'jobs/3');
		// an overlapping piece starting inside what we have: only the new bytes are kept
		sub.h({ state: 'running', finished: false, offset: 6, output: '€ü', next: 11, truncated: false }, 'jobs/3');
		expect(sub.from!()).toBe(11);
		sub.h({ state: 'passed', finished: true, offset: 11, output: '', next: 11, truncated: false, result: { passed: true } }, 'jobs/3');
		expect(seen.at(-1)).toEqual({ state: 'passed', output: 'Café\n€ü', finished: true, truncated: false, result: { passed: true } });
		expect(s.subs.size).toBe(0);
	});

	it('polls from a byte offset after non-ASCII output', async () => {
		const s = fakeSocket('closed');
		const asked: number[] = [];
		const answers: Partial<Job>[] = [
			{ state: 'running', finished: false, output: '¡olé! ', next: 9, truncated: false, result: null },
			{ state: 'passed', finished: true, output: 'ok', next: 11, truncated: false, result: { passed: true } },
		];
		const api = {
			job: async (_id: number, after: number) => {
				asked.push(after);
				return answers.shift() as Job;
			},
		};
		let tick: (() => void) | null = null;
		const seen: JobProgress[] = [];
		followJob(api as never, s as never, 5, (p) => seen.push(p), {
			setTimer: ((fn: () => void) => {
				tick = fn;
				return 1;
			}) as unknown as typeof setTimeout,
			clearTimer: (() => {}) as typeof clearTimeout,
		});
		await new Promise((r) => setTimeout(r, 0));
		tick!();
		await new Promise((r) => setTimeout(r, 0));
		expect(asked).toEqual([0, 9]);
		expect(seen.at(-1)?.output).toBe('¡olé! ok');
		expect(seen.at(-1)?.finished).toBe(true);
	});

	it('falls back to polling when the socket refuses or drops the job topic, and says when the job is gone', async () => {
		const s = fakeSocket('open');
		const asked: number[] = [];
		const answers: (Partial<Job> | Error)[] = [
			{ state: 'running', finished: false, output: 'abc', next: 3, truncated: false, result: null },
			new ApiError(404, 'not_found', 'no such job'),
		];
		const api = {
			job: async (_id: number, after: number) => {
				asked.push(after);
				const a = answers.shift()!;
				if (a instanceof Error) throw a;
				return a as Job;
			},
		};
		let tick: (() => void) | null = null;
		const seen: JobProgress[] = [];
		followJob(api as never, s as never, 8, (p) => seen.push(p), {
			setTimer: ((fn: () => void) => {
				tick = fn;
				return 1;
			}) as unknown as typeof setTimeout,
			clearTimer: (() => {}) as typeof clearTimeout,
		});
		await new Promise((r) => setTimeout(r, 0));
		expect(asked).toEqual([]); // the socket is open: no polling yet
		s.subs.get('jobs/8')!.onLost!('permissions changed', 'jobs/8');
		await new Promise((r) => setTimeout(r, 0));
		expect(asked).toEqual([0]);
		expect(seen.at(-1)?.output).toBe('abc');
		tick!();
		await new Promise((r) => setTimeout(r, 0));
		expect(asked).toEqual([0, 3]);
		expect(seen.at(-1)?.finished).toBe(true);
		expect(seen.at(-1)?.state).toBe('gone');
		expect(seen.at(-1)?.error).toMatch(/gone/);
	});
});
