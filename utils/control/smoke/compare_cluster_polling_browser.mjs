import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { accessSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { fileURLToPath } from 'node:url';

// Usage: CHROMIUM=/path/to/chromium node utils/control/smoke/compare_cluster_polling_browser.mjs [built-gui-dir]
const root = resolve(dirname(fileURLToPath(import.meta.url)), '../../..');
const gui = resolve(process.argv[2] ?? resolve(root, 'hs-control/web/dist'));
accessSync(resolve(gui, 'index.html'));
const mockPath = resolve(root, 'hs-control/web/walk/mock.mjs');
const profile = mkdtempSync(resolve(tmpdir(), 'hs-cluster-poll-cdp-'));
const chromiumPath = process.env.CHROMIUM || '/usr/bin/chromium';
const mock = spawn(process.execPath, [mockPath, gui, '0'], { stdio: ['ignore', 'pipe', 'inherit'] });
let browser;
let ws;

try {
	const first = await createInterface({ input: mock.stdout })[Symbol.asyncIterator]().next();
	assert.match(first.value, /^mock on [1-9]\d*$/);
	const base = `http://127.0.0.1:${first.value.split(' ').at(-1)}`;
	browser = spawn(chromiumPath, [
		'--headless=new', '--no-sandbox', '--disable-gpu', '--disable-dev-shm-usage',
		'--remote-debugging-port=0', `--user-data-dir=${profile}`, 'about:blank'
	], { stdio: ['ignore', 'ignore', 'inherit'], detached: true });

	let port;
	for (let i = 0; i < 100; i++) {
		try {
			port = Number(readFileSync(resolve(profile, 'DevToolsActivePort'), 'utf8').split('\n')[0]);
			break;
		} catch { await new Promise(r => setTimeout(r, 50)); }
	}
	assert(port, 'Chromium DevTools did not start');
	const targetResponse = await fetch(`http://127.0.0.1:${port}/json/new?${encodeURIComponent(base)}`, { method: 'PUT' });
	assert.equal(targetResponse.status, 200);
	const target = await targetResponse.json();
	ws = new WebSocket(target.webSocketDebuggerUrl);
	await new Promise((resolve, reject) => {
		ws.addEventListener('open', resolve, { once: true });
		ws.addEventListener('error', reject, { once: true });
	});
	let nextId = 1;
	const pending = new Map();
	ws.addEventListener('message', event => {
		const message = JSON.parse(event.data);
		if (!message.id) return;
		const item = pending.get(message.id);
		if (!item) return;
		pending.delete(message.id);
		message.error ? item.reject(new Error(message.error.message)) : item.resolve(message.result);
	});
	const cdp = (method, params = {}) => new Promise((resolve, reject) => {
		const id = nextId++;
		pending.set(id, { resolve, reject });
		ws.send(JSON.stringify({ id, method, params }));
	});
	const evaluate = async expression => (await cdp('Runtime.evaluate', { expression, returnByValue: true })).result.value;
	await cdp('Page.enable');
	await cdp('Runtime.enable');
	await new Promise(r => setTimeout(r, 300));
	await evaluate(`sessionStorage.setItem('hs-control.session', JSON.stringify({token:'tok1',expires:9999999999,admin:{id:1,name:'owner1',role:'owner',permissions:['cluster.read','cluster.manage','status.read']},role:'owner',must_change_password:false})); location.hash='/cluster'`);
	await cdp('Page.reload');
	await new Promise(r => setTimeout(r, 300));
	await evaluate("location.hash='/cluster'");
	for (let i = 0; i < 100; i++) {
		if (await evaluate("document.querySelector('h1')?.textContent === 'Cluster'")) break;
		await new Promise(r => setTimeout(r, 50));
	}
	assert.equal(await evaluate("document.querySelector('h1')?.textContent"), 'Cluster');
	const count = async () => (await (await fetch(`${base}/__log`)).json()).filter(row => row.startsWith('GET /api/v1/cluster')).length;
	for (let i = 0; i < 100 && await count() < 2; i++) await new Promise(r => setTimeout(r, 50));
	assert((await count()) >= 2, 'visible small-cluster page did not poll at one second');
	const beforeHidden = await count();
	const backgroundResponse = await fetch(`http://127.0.0.1:${port}/json/new?about:blank`, { method: 'PUT' });
	assert.equal(backgroundResponse.status, 200);
	const backgroundTarget = await backgroundResponse.json();
	for (let i = 0; i < 40 && await evaluate('document.visibilityState') !== 'hidden'; i++) await new Promise(r => setTimeout(r, 25));
	assert.equal(await evaluate('document.visibilityState'), 'hidden', 'opening another tab did not hide the Cluster page');
	await new Promise(r => setTimeout(r, 1500));
	assert.equal(await count(), beforeHidden, 'hidden Cluster page continued polling');
	await fetch(`http://127.0.0.1:${port}/json/close/${backgroundTarget.id}`);
	for (let i = 0; i < 40 && await evaluate('document.visibilityState') !== 'visible'; i++) await new Promise(r => setTimeout(r, 25));
	assert.equal(await evaluate('document.visibilityState'), 'visible', 'closing the other tab did not reveal the Cluster page');
	for (let i = 0; i < 20 && await count() === beforeHidden; i++) await new Promise(r => setTimeout(r, 25));
	assert((await count()) > beforeHidden, 'visible Cluster page did not refresh immediately');
	console.log('PASS Cluster page polls a small cluster, pauses when hidden, and refreshes on return.');
} finally {
	try { ws?.close(); } catch {}
	if (browser?.pid) {
		try { process.kill(-browser.pid, 'SIGTERM'); } catch {}
		if (browser.exitCode === null) await new Promise(resolve => browser.once('exit', resolve));
	}
	mock.kill('SIGTERM');
	if (mock.exitCode === null) await new Promise(resolve => mock.once('exit', resolve));
	await new Promise(r => setTimeout(r, 100));
	rmSync(profile, { recursive: true, force: true, maxRetries: 10, retryDelay: 100 });
}
