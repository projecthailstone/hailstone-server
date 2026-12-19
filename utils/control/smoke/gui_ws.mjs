// WebSocket half of gui_http.sh (docs/server/management.md slice 7). Node 22 or newer (its built-in WebSocket).
//
//   node gui_ws.mjs URL TICKET MODE
//
// URL is hs-control's http://host:port, TICKET one from POST auth/ws-ticket. MODE:
//   topics  subscribe to world, content.version, changesets and audit (expects "subscribed" with all four), then
//           ping (expects pong), an unknown topic and jobs/999999999 (each expects "subscribed" with it under
//           "refused", the job's reason "no such job")
//   hold    subscribe to world and wait up to 40 s for the server to close the socket; prints the close code
// Prints one line per check, "PASS ..." or "FAIL ...", and exits 1 if any failed.
const [url, ticket, mode] = process.argv.slice(2);
if (!url || !ticket || !mode) {
	console.error('usage: node gui_ws.mjs URL TICKET topics|hold');
	process.exit(2);
}
let failed = false;
const pass = (m) => console.log(`PASS ${m}`);
const fail = (m) => {
	console.log(`FAIL ${m}`);
	failed = true;
};

const ws = new WebSocket(`${url.replace(/^http/, 'ws')}/api/v1/ws?ticket=${encodeURIComponent(ticket)}`);
const inbox = [];
let waiter = null;
ws.onmessage = (e) => {
	let m;
	try {
		m = JSON.parse(String(e.data));
	} catch {
		fail(`a message that is not JSON: ${String(e.data).slice(0, 80)}`);
		return;
	}
	inbox.push(m);
	waiter?.();
};
let closed = null;
ws.onclose = (e) => {
	closed = e.code;
	waiter?.();
};

function next(pred, ms) {
	return new Promise((resolve) => {
		const deadline = setTimeout(() => {
			waiter = null;
			resolve(null);
		}, ms);
		const look = () => {
			const i = inbox.findIndex(pred);
			if (i >= 0) {
				clearTimeout(deadline);
				waiter = null;
				resolve(inbox.splice(i, 1)[0]);
			} else if (closed !== null) {
				clearTimeout(deadline);
				waiter = null;
				resolve(null);
			}
		};
		waiter = look;
		look();
	});
}

const opened = await new Promise((resolve) => {
	ws.onopen = () => resolve(true);
	ws.onerror = () => resolve(false);
	setTimeout(() => resolve(false), 5000);
});
if (!opened) {
	fail('the WebSocket did not open with a fresh ticket');
	process.exit(1);
}
pass('the WebSocket opened with a fresh ticket');

if (mode === 'topics') {
	const all = ['world', 'content.version', 'changesets', 'audit'];
	ws.send(JSON.stringify({ type: 'subscribe', topics: all }));
	const sub = await next((m) => m.type === 'subscribed' || m.type === 'error', 5000);
	if (sub?.type === 'subscribed' && all.every((t) => sub.topics?.includes(t))) pass(`subscribed to ${all.join(', ')}`);
	else fail(`subscribe answered ${JSON.stringify(sub)}`);
	ws.send(JSON.stringify({ type: 'ping' }));
	(await next((m) => m.type === 'pong', 5000)) ? pass('ping answered pong') : fail('no pong');
	const refusedOf = async (topic) => {
		ws.send(JSON.stringify({ type: 'subscribe', topics: [topic] }));
		const r = await next((m) => m.type === 'subscribed', 5000);
		return r?.refused?.find((x) => x.topic === topic)?.why ?? null;
	};
	const bad = await refusedOf('no.such.topic');
	bad ? pass(`an unknown topic refused: ${bad}`) : fail('an unknown topic was not refused');
	const job = await refusedOf('jobs/999999999');
	job && /no such job/.test(job) ? pass('a job that does not exist refused') : fail(`jobs/999999999: ${job}`);
	ws.close(1000);
} else if (mode === 'hold') {
	ws.send(JSON.stringify({ type: 'subscribe', topics: ['world'] }));
	await next((m) => m.type === 'subscribed', 5000);
	await next(() => false, 40000);
	console.log(`CLOSE ${closed ?? 'none'}`);
	if (closed === null) ws.close(1000);
} else {
	fail(`unknown mode ${mode}`);
}
process.exit(failed ? 1 : 0);
