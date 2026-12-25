import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { accessSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { fileURLToPath } from 'node:url';

// Usage: CHROMIUM=/path/to/chromium node utils/control/smoke/compare_crash_triage_browser.mjs [built-gui-dir]
const root = resolve(dirname(fileURLToPath(import.meta.url)), '../../..');
const gui = resolve(process.argv[2] ?? resolve(root, 'hs-control/web/dist'));
accessSync(resolve(gui, 'index.html'));
const mockPath = resolve(root, 'hs-control/web/walk/mock.mjs');
const profile = mkdtempSync(resolve(tmpdir(), 'hs-crash-triage-cdp-'));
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
	await evaluate(`sessionStorage.setItem('hs-control.session', JSON.stringify({token:'tok1',expires:9999999999,admin:{id:1,name:'owner1',role:'owner',permissions:['logs.read','cluster.read','cluster.manage']},role:'owner',must_change_password:false})); location.hash='/crashes'`);
	await cdp('Page.reload');
	await new Promise(r => setTimeout(r, 300));
	await evaluate("location.hash='/crashes'");
	const waitFor = async (expression, message) => {
		for (let i = 0; i < 100; i++) {
			if (await evaluate(expression)) return;
			await new Promise(r => setTimeout(r, 50));
		}
		assert.fail(message + '\n' + (await evaluate('document.body.innerText')));
	};
	await waitFor("document.querySelector('h1')?.textContent === 'Crashes'", 'Crashes page did not open');
	const inspectStack = "Array.from(document.querySelectorAll('button')).find(b => b.getAttribute('aria-label')?.startsWith('Inspect stack '))";
	const readMembers = async () => await evaluate("Array.from(document.querySelectorAll('section[aria-label=\\\"Stack members\\\"] table tbody tr')).map(tr => { const c = Array.from(tr.cells).map(td => td.textContent.trim()); return {release:c[0],id:c[3],state:c[4]}; })");
	const openStackMembers = async () => {
		await waitFor("[...document.querySelectorAll('button')].some(b => b.textContent.trim() === 'Stack groups')", 'Stack groups action missing');
		await evaluate("[...document.querySelectorAll('button')].find(b => b.textContent.trim() === 'Stack groups').click()");
		await waitFor("Array.from(document.querySelectorAll('section')).some(s => s.getAttribute('aria-label') === 'Crash stack groups')", 'Stack group list did not open');
		await waitFor(`${inspectStack} !== undefined`, 'Synthetic stack group missing');
		await evaluate(`${inspectStack}?.click()`);
		await waitFor("Array.from(document.querySelectorAll('section')).some(s => s.getAttribute('aria-label') === 'Stack members')", 'Stack members did not open');
		await waitFor("document.querySelectorAll('section[aria-label=\\\"Stack members\\\"] table tbody tr').length === 2", 'Stack member rows did not load');
	};
	await openStackMembers();
	assert.deepEqual(await readMembers(), [
		{ release: 'a'.repeat(40), id: '990', state: 'open' },
		{ release: 'b'.repeat(40), id: '989', state: 'resolved' },
	], 'initial members preserve their release-specific states');
	const reviewDecision = async summary => {
		await waitFor("[...document.querySelectorAll('button')].some(b => b.textContent.trim() === 'Review stack decision')", 'Stack decision action missing');
		await evaluate("[...document.querySelectorAll('button')].find(b => b.textContent.trim() === 'Review stack decision').click()");
		await waitFor(`document.querySelector('textarea') && Array.from(document.querySelectorAll('section')).find(s => s.getAttribute('aria-label') === 'Stack members')?.innerText.includes(${JSON.stringify(summary)})`, `Stack decision review did not show ${summary}`);
	};
	const enterDecision = async (summary, button) => {
		await reviewDecision(summary);
		await evaluate("window.confirm = () => true; document.querySelector('textarea')?.focus();");
		await cdp('Input.insertText', { text: 'Synthetic parity browser acceptance' });
		await waitFor(`[...document.querySelectorAll('button')].some(b => b.textContent.trim() === ${JSON.stringify(button)} && !b.disabled)`, `${button} did not enable`);
		await evaluate(`[...document.querySelectorAll('button')].find(b => b.textContent.trim() === ${JSON.stringify(button)}).click()`);
	};
	await enterDecision('2 events: 1 open, 1 resolved', 'Resolve (1)');
	await openStackMembers();
	assert.deepEqual(await readMembers(), [
		{ release: 'a'.repeat(40), id: '990', state: 'resolved' },
		{ release: 'b'.repeat(40), id: '989', state: 'resolved' },
	], 'resolve updates the open member and preserves the already-resolved state');
	await enterDecision('2 events: 0 open, 2 resolved', 'Reopen (2)');
	await openStackMembers();
	assert.deepEqual(await readMembers(), [
		{ release: 'a'.repeat(40), id: '990', state: 'open' },
		{ release: 'b'.repeat(40), id: '989', state: 'open' },
	], 'reopen updates both release-specific members');
	await reviewDecision('2 events: 2 open, 0 resolved');
	console.log('PASS synthetic crash stack browser review, resolve and reopen across two releases.');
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
