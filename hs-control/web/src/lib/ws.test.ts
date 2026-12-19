import { describe, expect, it } from 'vitest';
import { CLOSE_SESSION_ENDED, LiveSocket, defaultUrl, type MinimalSocket } from './ws';

class FakeSocket implements MinimalSocket {
	readyState = 0;
	sent: unknown[] = [];
	closedWith: number | null = null;
	onopen: ((ev: unknown) => void) | null = null;
	onmessage: ((ev: { data: unknown }) => void) | null = null;
	onclose: ((ev: { code: number; reason?: string }) => void) | null = null;
	onerror: ((ev: unknown) => void) | null = null;
	constructor(public url: string) {}
	send(d: string) {
		this.sent.push(JSON.parse(d));
	}
	close(code?: number) {
		this.closedWith = code ?? 1000;
		this.readyState = 3;
	}
	// the server's side
	open() {
		this.readyState = 1;
		this.onopen?.({});
	}
	event(topic: string, data: unknown) {
		this.onmessage?.({ data: JSON.stringify({ type: 'event', topic, data }) });
	}
	message(m: unknown) {
		this.onmessage?.({ data: JSON.stringify(m) });
	}
	drop(code = 1006) {
		this.readyState = 3;
		this.onclose?.({ code });
	}
}

function harness(tickets: (() => Promise<string>) | string[] = ['t1', 't2', 't3', 't4']) {
	const sockets: FakeSocket[] = [];
	const timers: { fn: () => void; ms: number }[] = [];
	let ended = 0;
	const list = Array.isArray(tickets) ? [...tickets] : null;
	const live = new LiveSocket({
		ticket: Array.isArray(tickets) ? async () => list!.shift() ?? 'none' : tickets,
		url: (t) => `ws://localhost:3005/api/v1/ws?ticket=${t}`,
		makeSocket: (u) => {
			const s = new FakeSocket(u);
			sockets.push(s);
			return s;
		},
		delays: [10, 20],
		setTimer: (fn, ms) => {
			timers.push({ fn, ms });
			return timers.length;
		},
		clearTimer: () => {},
		onSessionEnded: () => ended++,
	});
	const flush = () => new Promise((r) => setTimeout(r, 0));
	return { live, sockets, timers, flush, ended: () => ended };
}

describe('ws.ts', () => {
	it('takes a ticket before connecting and puts it in the URL', async () => {
		const h = harness();
		h.live.start();
		await h.flush();
		expect(h.sockets).toHaveLength(1);
		expect(h.sockets[0].url).toBe('ws://localhost:3005/api/v1/ws?ticket=t1');
		expect(h.live.state).toBe('connecting');
		h.sockets[0].open();
		expect(h.live.state).toBe('open');
	});

	it('subscribes on open, sends events to their handlers, and unsubscribes the last one', async () => {
		const h = harness();
		const got: unknown[] = [];
		const off = h.live.subscribe('world', (d) => got.push(d));
		h.live.subscribe('changesets', () => {});
		h.live.start();
		await h.flush();
		h.sockets[0].open();
		expect(h.sockets[0].sent).toEqual([{ type: 'subscribe', topics: ['world', 'changesets'] }]);
		h.sockets[0].event('world', { connected: true });
		h.sockets[0].event('audit', { latest: 4 }); // not subscribed: ignored
		expect(got).toEqual([{ connected: true }]);
		// a topic added while open is subscribed at once
		h.live.subscribe('content.version', () => {});
		expect(h.sockets[0].sent[1]).toEqual({ type: 'subscribe', topics: ['content.version'] });
		off();
		expect(h.sockets[0].sent[2]).toEqual({ type: 'unsubscribe', topics: ['world'] });
	});

	it('reconnects with a new ticket and subscribes to everything again, jobs from their offset', async () => {
		const h = harness();
		let have = 0;
		const out: string[] = [];
		h.live.subscribe('world', () => {});
		h.live.subscribe('jobs/7', (d) => {
			const e = d as { output: string };
			out.push(e.output);
			have += e.output.length;
		}, { from: () => have });
		h.live.start();
		await h.flush();
		h.sockets[0].open();
		expect(h.sockets[0].sent[0]).toEqual({ type: 'subscribe', topics: ['world', 'jobs/7'], from: { 'jobs/7': 0 } });
		h.sockets[0].event('jobs/7', { output: 'hello ', offset: 0, finished: false });
		h.sockets[0].drop();
		expect(h.live.state).toBe('closed');
		expect(h.timers).toHaveLength(1);
		expect(h.timers[0].ms).toBe(10);
		h.timers[0].fn();
		await h.flush();
		expect(h.sockets).toHaveLength(2);
		expect(h.sockets[1].url).toContain('ticket=t2'); // a ticket is used once: a new one each time
		h.sockets[1].open();
		expect(h.sockets[1].sent[0]).toEqual({ type: 'subscribe', topics: ['world', 'jobs/7'], from: { 'jobs/7': 6 } });
		// a finished job is not subscribed to again
		h.sockets[1].event('jobs/7', { output: 'world', offset: 6, finished: true });
		expect(out).toEqual(['hello ', 'world']);
		expect(h.live.topicNames()).toEqual(['world']);
	});

	it('backs off while the server is away, and resets after a good connect', async () => {
		const h = harness(['a', 'b', 'c', 'd', 'e']);
		h.live.start();
		await h.flush();
		h.sockets[0].drop();
		h.timers[0].fn();
		await h.flush();
		h.sockets[1].drop();
		h.timers[1].fn();
		await h.flush();
		h.sockets[2].drop();
		expect(h.timers.map((t) => t.ms)).toEqual([10, 20, 20]);
		h.timers[2].fn();
		await h.flush();
		h.sockets[3].open();
		h.sockets[3].drop();
		expect(h.timers[3].ms).toBe(10);
	});

	it('retries when no ticket can be had (hs-control restarting)', async () => {
		let n = 0;
		const h = harness(async () => {
			if (n++ === 0) throw new Error('unreachable');
			return 'late';
		});
		h.live.start();
		await h.flush();
		expect(h.sockets).toHaveLength(0);
		expect(h.timers).toHaveLength(1);
		h.timers[0].fn();
		await h.flush();
		expect(h.sockets[0].url).toContain('ticket=late');
	});

	it('stops for good when the session ended (4401)', async () => {
		const h = harness();
		h.live.start();
		await h.flush();
		h.sockets[0].open();
		h.sockets[0].drop(CLOSE_SESSION_ENDED);
		expect(h.ended()).toBe(1);
		expect(h.timers).toHaveLength(0);
	});

	it('stop closes the socket and drops a connect still waiting for its ticket', async () => {
		const h = harness();
		h.live.start();
		await h.flush();
		h.sockets[0].open();
		h.live.stop();
		expect(h.sockets[0].closedWith).toBe(1000);
		expect(h.live.state).toBe('closed');
		h.live.start();
		h.live.stop(); // before the ticket arrives
		await h.flush();
		expect(h.sockets).toHaveLength(1);
	});

	it('builds the default URL from the page', () => {
		const g = globalThis as Record<string, unknown>;
		g.location = { protocol: 'http:', host: 'localhost:3005' };
		expect(defaultUrl('a+b')).toBe('ws://localhost:3005/api/v1/ws?ticket=a%2Bb');
		delete g.location;
	});

	it('tells a topic\'s subscribers when the server refuses or drops it, and does not ask for it again', async () => {
		const h = harness();
		const lost: string[] = [];
		h.live.subscribe('jobs/7', () => {}, { from: () => 0, onLost: (why, t) => lost.push(`${t}: ${why}`) });
		h.live.subscribe('audit', () => {}, { onLost: (why, t) => lost.push(`${t}: ${why}`) });
		h.live.subscribe('world', () => {});
		h.live.start();
		await h.flush();
		h.sockets[0].open();
		h.sockets[0].message({ type: 'subscribed', topics: ['audit', 'world'], refused: [{ topic: 'jobs/7', why: 'no such job' }] });
		expect(lost).toEqual(['jobs/7: no such job']);
		expect(h.live.topicNames()).toEqual(['audit', 'world']);
		// the answer to our own unsubscribe has no why: nothing is lost
		h.sockets[0].message({ type: 'unsubscribed', topics: ['audit'] });
		expect(lost).toHaveLength(1);
		h.sockets[0].message({ type: 'unsubscribed', topics: ['audit'], why: 'permissions changed' });
		expect(lost).toEqual(['jobs/7: no such job', 'audit: permissions changed']);
		expect(h.live.topicNames()).toEqual(['world']);
		// a reconnect asks only for what is left
		h.sockets[0].drop();
		h.timers[0].fn();
		await h.flush();
		h.sockets[1].open();
		expect(h.sockets[1].sent).toEqual([{ type: 'subscribe', topics: ['world'] }]);
	});
});
