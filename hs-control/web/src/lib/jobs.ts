// Following a job's output (a quest test run): over the WebSocket's jobs/<id> topic while the socket is open, and by
// GET jobs/{id}?after=N while it is not (the same output from the same offset either way: M5's polling stays the
// fallback). `onUpdate` gets the whole output so far.
//
// Offsets are UTF-8 bytes (the server's unit), not string lengths: `bytes` counts what we have, and moves to the
// server's own `next` after each piece (so output that is not valid UTF-8 cannot make the two drift apart). The
// server never cuts a piece inside a character. When the socket refuses or drops the job's topic (the job was pruned,
// or the caller lost access) this falls back to polling, which says what is wrong if the job is gone for good.
import { ApiError, type Api } from './api';
import type { JobEvent } from './api-types';
import type { LiveSocket } from './ws';

export interface JobProgress {
	state: string;
	output: string;
	finished: boolean;
	truncated: boolean;
	result: unknown;
	/** Set when the job cannot be followed any more (gone, or no longer ours to read). */
	error?: string;
}

const encoder = new TextEncoder();
const decoder = new TextDecoder();

/** The length of a string in UTF-8 bytes. */
export function utf8Length(s: string): number {
	return encoder.encode(s).length;
}

export function followJob(
	api: Pick<Api, 'job'>,
	socket: Pick<LiveSocket, 'subscribe' | 'state'> | null,
	id: number,
	onUpdate: (p: JobProgress) => void,
	opts: { pollMs?: number; setTimer?: typeof setTimeout; clearTimer?: typeof clearTimeout } = {},
): () => void {
	const p: JobProgress = { state: 'queued', output: '', finished: false, truncated: false, result: null };
	let bytes = 0; // UTF-8 bytes of p.output: the offset we are at
	let stopped = false;
	let timer: ReturnType<typeof setTimeout> | null = null;
	let polling = false;
	let socketLost = false; // the socket refused or dropped our topic: poll even while it is open
	const setTimer = opts.setTimer ?? setTimeout;
	const clearTimer = opts.clearTimer ?? clearTimeout;

	// one piece of output, from wherever it came: kept only when it starts where ours ends
	const take = (e: JobEvent) => {
		if (stopped || p.finished) return;
		if (e.output.length && e.offset === bytes) {
			p.output += e.output;
			bytes = e.next;
		} else if (e.output.length && e.offset < bytes && e.next > bytes) {
			// overlaps what we have (a resubscribe raced the old socket): keep only the new bytes
			p.output += decoder.decode(encoder.encode(e.output).slice(bytes - e.offset));
			bytes = e.next;
		}
		p.state = e.state;
		p.truncated = e.truncated;
		if (e.finished && e.next <= bytes) {
			p.finished = true;
			p.result = e.result ?? null;
		}
		onUpdate({ ...p });
		if (p.finished) stop();
	};

	const fail = (why: string) => {
		if (stopped || p.finished) return;
		p.finished = true;
		p.state = 'gone';
		p.error = why;
		onUpdate({ ...p });
		stop();
	};

	const unsubscribe = socket
		? socket.subscribe(`jobs/${id}`, (data) => take(data as JobEvent), {
				from: () => bytes,
				onLost: () => {
					socketLost = true;
					if (!stopped && !polling) {
						if (timer) clearTimer(timer);
						timer = null;
						void poll();
					}
				},
			})
		: () => {};

	const poll = async () => {
		timer = null;
		if (stopped) return;
		if (!socket || socket.state !== 'open' || socketLost) {
			if (!polling) {
				polling = true;
				try {
					const j = await api.job(id, bytes);
					take({
						state: j.state,
						finished: j.finished,
						offset: bytes,
						output: j.output,
						next: j.next,
						truncated: j.truncated,
						result: j.result,
					});
				} catch (err) {
					// gone (pruned, or never ours) or no longer ours to read: polling again will not help
					if (err instanceof ApiError && (err.status === 404 || err.status === 403)) {
						fail(err.status === 404 ? 'The job is gone (finished jobs are kept for an hour).' : err.message);
					}
					// anything else: the next poll tries again
				} finally {
					polling = false;
				}
			}
		}
		if (!stopped) timer = setTimer(poll, opts.pollMs ?? 1000);
	};

	function stop() {
		stopped = true;
		if (timer) clearTimer(timer);
		timer = null;
		unsubscribe();
	}

	void poll();
	return stop;
}
