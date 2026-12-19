// The GUI's one WebSocket (management.md, "WebSocket"). Browsers cannot set headers on an upgrade, so each connect
// first takes a ticket (POST auth/ws-ticket: 30 s, used once) and opens /api/v1/ws?ticket=... . After a drop it
// reconnects with a new ticket and subscribes to every topic again; a job topic resumes from the byte offset its
// subscriber already has. Close code 4401 means the session ended (logout, expiry, a disabled account): no
// reconnect.

export type SocketState = 'idle' | 'connecting' | 'open' | 'closed';
export type EventHandler = (data: unknown, topic: string) => void;
/** The server refused a topic, or dropped it (permissions changed): no more events will come for it. */
export type LostHandler = (why: string, topic: string) => void;

export const CLOSE_SESSION_ENDED = 4401;

export interface MinimalSocket {
	readyState: number;
	send(data: string): void;
	close(code?: number, reason?: string): void;
	onopen: ((ev: unknown) => void) | null;
	onmessage: ((ev: { data: unknown }) => void) | null;
	onclose: ((ev: { code: number; reason?: string }) => void) | null;
	onerror: ((ev: unknown) => void) | null;
}

export interface SocketOptions {
	/** A fresh ticket for every connect. */
	ticket: () => Promise<string>;
	/** The URL for a ticket; defaults to ws(s)://<this page's host>/api/v1/ws?ticket=... */
	url?: (ticket: string) => string;
	makeSocket?: (url: string) => MinimalSocket;
	/** Waits before reconnect attempts, in ms; the last repeats. */
	delays?: number[];
	setTimer?: (fn: () => void, ms: number) => unknown;
	clearTimer?: (t: unknown) => void;
	onSessionEnded?: () => void;
	onState?: (s: SocketState) => void;
}

interface Topic {
	handlers: Set<EventHandler>;
	lost: Map<EventHandler, LostHandler>;
	from?: () => number; // a job topic: the bytes its subscriber already has
}

export function defaultUrl(ticket: string): string {
	const loc = globalThis.location;
	const scheme = loc?.protocol === 'https:' ? 'wss' : 'ws';
	return `${scheme}://${loc?.host ?? 'localhost'}/api/v1/ws?ticket=${encodeURIComponent(ticket)}`;
}

export function isJobTopic(topic: string): boolean {
	return /^jobs\/[1-9][0-9]*$/.test(topic);
}

export class LiveSocket {
	private opts: SocketOptions;
	private topics = new Map<string, Topic>();
	private sock: MinimalSocket | null = null;
	private timer: unknown = null;
	private attempt = 0;
	private stopped = true;
	private generation = 0; // a connect that finishes after stop() or a newer connect is dropped
	state: SocketState = 'idle';

	constructor(opts: SocketOptions) {
		this.opts = opts;
	}

	start(): void {
		if (!this.stopped) return;
		this.stopped = false;
		this.attempt = 0;
		void this.connect();
	}

	stop(): void {
		this.stopped = true;
		this.generation++;
		if (this.timer !== null) {
			(this.opts.clearTimer ?? clearTimeout)(this.timer as ReturnType<typeof setTimeout>);
			this.timer = null;
		}
		const s = this.sock;
		this.sock = null;
		if (s) {
			s.onclose = null;
			s.onmessage = null;
			s.close(1000, 'bye');
		}
		this.setState('closed');
	}

	/** Listens to a topic; returns the function that stops listening. */
	subscribe(
		topic: string,
		handler: EventHandler,
		opts: { from?: () => number; onLost?: LostHandler } = {},
	): () => void {
		let t = this.topics.get(topic);
		const first = !t;
		if (!t) {
			t = { handlers: new Set(), lost: new Map() };
			this.topics.set(topic, t);
		}
		if (opts.from) t.from = opts.from;
		t.handlers.add(handler);
		if (opts.onLost) t.lost.set(handler, opts.onLost);
		if (first) this.sendSubscribe([topic]);
		return () => {
			const cur = this.topics.get(topic);
			if (!cur) return;
			cur.handlers.delete(handler);
			cur.lost.delete(handler);
			if (cur.handlers.size === 0) {
				this.topics.delete(topic);
				this.send({ type: 'unsubscribe', topics: [topic] });
			}
		};
	}

	topicNames(): string[] {
		return [...this.topics.keys()];
	}

	private setState(s: SocketState) {
		this.state = s;
		this.opts.onState?.(s);
	}

	private async connect() {
		const gen = ++this.generation;
		this.setState('connecting');
		let ticket: string;
		try {
			ticket = await this.opts.ticket();
		} catch {
			if (gen === this.generation && !this.stopped) this.retry();
			return;
		}
		if (gen !== this.generation || this.stopped) return;
		const url = (this.opts.url ?? defaultUrl)(ticket);
		const make = this.opts.makeSocket ?? ((u: string) => new WebSocket(u) as unknown as MinimalSocket);
		const s = make(url);
		this.sock = s;
		s.onopen = () => {
			if (this.sock !== s) return;
			this.attempt = 0;
			this.setState('open');
			this.sendSubscribe(this.topicNames());
		};
		s.onmessage = (ev) => this.onMessage(ev.data);
		s.onerror = () => {};
		s.onclose = (ev) => {
			if (this.sock !== s) return;
			this.sock = null;
			this.setState('closed');
			if (ev.code === CLOSE_SESSION_ENDED) {
				this.stopped = true;
				this.opts.onSessionEnded?.();
				return;
			}
			if (!this.stopped) this.retry();
		};
	}

	private retry() {
		const delays = this.opts.delays ?? [1000, 2000, 5000, 10000];
		const wait = delays[Math.min(this.attempt, delays.length - 1)];
		this.attempt++;
		this.timer = (this.opts.setTimer ?? setTimeout)(() => {
			this.timer = null;
			if (!this.stopped) void this.connect();
		}, wait);
	}

	private send(msg: unknown) {
		if (this.sock && this.sock.readyState === 1) this.sock.send(JSON.stringify(msg));
	}

	private sendSubscribe(names: string[]) {
		if (!names.length) return;
		const from: Record<string, number> = {};
		for (const n of names) {
			const f = this.topics.get(n)?.from;
			if (f && isJobTopic(n)) from[n] = f();
		}
		const msg: Record<string, unknown> = { type: 'subscribe', topics: names };
		if (Object.keys(from).length) msg.from = from;
		this.send(msg);
	}

	/** A topic the server will send nothing more for: forgotten (not subscribed again on reconnect), and its
	 * subscribers told. */
	private lose(topic: string, why: string) {
		const t = this.topics.get(topic);
		if (!t) return;
		this.topics.delete(topic);
		for (const h of [...t.lost.values()]) h(why, topic);
	}

	private onMessage(raw: unknown) {
		if (typeof raw !== 'string') return;
		let m: {
			type?: string;
			topic?: string;
			data?: unknown;
			topics?: unknown;
			refused?: unknown;
			why?: unknown;
		};
		try {
			m = JSON.parse(raw);
		} catch {
			return;
		}
		if (m.type === 'subscribed' && Array.isArray(m.refused)) {
			for (const r of m.refused as { topic?: unknown; why?: unknown }[]) {
				if (typeof r?.topic === 'string') this.lose(r.topic, typeof r.why === 'string' ? r.why : 'refused');
			}
			return;
		}
		// the server's own unsubscribe (permissions changed) carries a why; the answer to ours does not
		if (m.type === 'unsubscribed' && typeof m.why === 'string' && Array.isArray(m.topics)) {
			for (const t of m.topics) if (typeof t === 'string') this.lose(t, m.why);
			return;
		}
		if (m.type !== 'event' || typeof m.topic !== 'string') return;
		const t = this.topics.get(m.topic);
		if (!t) return;
		for (const h of [...t.handlers]) h(m.data, m.topic);
		// a finished job's stream is over on the server too: never subscribe to it again
		if (isJobTopic(m.topic) && (m.data as { finished?: boolean } | null)?.finished) this.topics.delete(m.topic);
	}
}
