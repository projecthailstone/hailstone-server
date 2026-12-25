// Run against a packaged walk mock on 127.0.0.1:33108. No disk logs or host clipboard access.
// PLAYWRIGHT_CORE=/path/to/playwright-core node utils/control/smoke/compare_log_browser.mjs
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';

const port = Number(process.env.LOG_MOCK_PORT ?? 33108);
assert(Number.isInteger(port) && port > 0 && port <= 65535);
const base = 'http://127.0.0.1:' + port;
const { chromium } = createRequire(import.meta.url)(process.env.PLAYWRIGHT_CORE || 'playwright-core');

async function serverLogs(page) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const queries = [], writes = [], reloadWrites = [];
	let reloadReads = 0;
	const processes = Array.from({ length: 51 }, (_, i) => ({
		id: String(51 - i), at: String(1765600000 - i), node: 'fixture', process: 'zonehost-2',
		pid: String(7000 - i), kind: 'exit', exit: '1', signal: '', zone: 'qeynos',
		message: 'synthetic-raw-message', arguments: 'synthetic-arguments',
	}));
	const original = { log_category_id: '22', log_category_description: 'Quest progress',
		log_to_console: '0', log_to_file: '3', log_to_gmsay: '1', log_to_discord: '0', discord_webhook_id: '0' };
	let stored = original, categoryReads = 0;
	await page.route(base + '/api/v1/logs?*', route => {
		const query = Object.fromEntries(new URL(route.request().url()).searchParams);
		queries.push(query);
		if (!query.q) return route.fallback(); // Exercise the packaged walk mock's default event.
		const offset = Number(query.offset);
		const matches = processes.filter(row => row.process.includes(query.q));
		return route.fulfill({ json: { rows: matches.slice(offset, offset + 50), more: matches.length > offset + 50 } });
	});
	// Keep category changes entirely in this page. Model a concurrent edit before the first save.
	await page.route(base + '/api/v1/log-settings', route => {
		if (route.request().method() === 'GET') {
			categoryReads++;
			return route.fulfill({ json: { rows: [stored, { ...original, log_category_id: '21',
				log_category_description: 'Zone transfers' }] } });
		}
		writes.push(route.request().postDataJSON());
		if (writes.length === 1) {
			stored = { ...original, log_to_gmsay: '0' };
			return route.fulfill({ status: 409, json: { error: { code: 'stale', message: 'Log category changed' } } });
		}
		stored = writes.at(-1).row;
		return route.fulfill({ json: { message: 'Log category saved' } });
	});
	await page.route(base + '/api/v1/webhooks', route => route.fulfill({ json: { rows: [
		{ id: '8', name: 'Synthetic ops', fingerprint: 'f'.repeat(64), configured: true, deleted: false,
			missing: false, inRange: true, categories: [], events: [] },
	] } }));
	await page.route(base + '/api/v1/reloads', route => {
		if (route.request().method() === 'GET') {
			reloadReads++;
			return route.fulfill({ json: { types: [{ id: 13, name: 'Logs' }], available: true } });
		}
		reloadWrites.push(route.request().postDataJSON());
		return route.fulfill({ json: { message: 'Reload dispatched by world' } });
	});
	await page.goto(base + '/#/logs');
	await main.getByText('restart', { exact: true }).waitFor();
	assert.equal(queries[0].hours, '24');
	const processName = main.getByRole('searchbox', { name: 'Process' });
	await processName.fill(' zonehost-2 ');
	await main.getByLabel('Window').selectOption('168');
	await button('Search / refresh').click();
	await main.getByText('7000', { exact: true }).waitFor();
	assert.equal(await main.getByText('zonehost-2', { exact: true }).count(), 50);
	assert.doesNotMatch(await main.innerText(), /synthetic-raw-message|synthetic-arguments/);
	await button('Next').click();
	await main.getByText('6950', { exact: true }).waitFor();
	assert.deepEqual(queries.at(-1), { q: 'zonehost-2', offset: '50', hours: '168' });
	assert(await button('Next').isDisabled());
	await button('Previous').click();
	await main.getByText('7000', { exact: true }).waitFor();
	await processName.fill('absent');
	await button('Search / refresh').click();
	await main.getByText('No matching records.', { exact: true }).waitFor();
	assert.equal(await main.locator('tbody tr').count(), 0);
	assert.equal(categoryReads, 0);
	console.log('Verified process window, search, pagination, empty results and lifecycle fields');

	const categories = main.locator('details').filter({ hasText: 'Log categories' });
	await categories.locator('summary').click();
	const filter = categories.getByLabel('Category name');
	await filter.fill('QUEST');
	const quest = categories.locator('tbody tr').filter({ hasText: 'Quest progress' });
	await quest.waitFor();
	assert.equal(await categories.locator('tbody tr').count(), 1);
	const reason = 'Review synthetic events';
	for (const before of [original, { ...original, log_to_gmsay: '0' }]) {
		await button('Edit category').click();
		assert.equal(await categories.getByLabel('File').inputValue(), '3');
		assert.equal(await categories.getByLabel('GM say').inputValue(), before.log_to_gmsay);
		await categories.getByLabel('Console').selectOption('2');
		assert(await button('Save category').isDisabled());
		await categories.getByLabel('Reason').fill(reason);
		page.once('dialog', dialog => dialog.accept());
		await button('Save category').click();
		if (before === original) {
			await categories.getByText('Log category changed').waitFor();
			await button('Close editor').click();
			await button('Refresh categories').click();
			await quest.locator('td').nth(3).getByText('Off', { exact: true }).waitFor();
		} else {
			await categories.getByText('Settings saved. Reload dispatched by world').waitFor();
			await quest.getByText('Detail', { exact: true }).waitFor();
		}
		assert.deepEqual(writes.at(-1), { before, row: { ...before, log_to_console: '2' }, reason });
	}
	assert.equal(writes.length, 2);
	assert.equal(reloadReads, 1);
	assert.deepEqual(reloadWrites, [{ id: 13, reason }]);
	await button('Edit category').click();
	const beforeRoute = { ...stored };
	await categories.getByLabel('Discord', { exact: true }).selectOption('1');
	await categories.getByLabel('Discord webhook').selectOption('8');
	await categories.getByLabel('Reason').fill('Assign synthetic route');
	page.once('dialog', dialog => dialog.accept());
	await button('Save category').click();
	await categories.getByText('Settings saved. Reload dispatched by world').waitFor();
	assert.deepEqual(writes.at(-1), { before: beforeRoute, row: { ...beforeRoute,
		log_to_discord: '1', discord_webhook_id: '8' }, reason: 'Assign synthetic route' });
	assert.deepEqual(reloadWrites.at(-1), { id: 13, reason: 'Assign synthetic route' });
	assert.equal(reloadReads, 2);
	await page.evaluate(() => {
		const session = JSON.parse(sessionStorage.getItem('hs-control.session'));
		session.admin.permissions = ['logs.read', 'cluster.manage'];
		sessionStorage.setItem('hs-control.session', JSON.stringify(session));
	});
	await page.reload();
	await main.getByText('restart', { exact: true }).waitFor();
	await categories.locator('summary').click();
	await categories.getByLabel('Category name').fill('QUEST');
	await button('Edit category').click();
	await categories.getByLabel('Console').selectOption('1');
	await categories.getByLabel('Reason').fill('Restricted cluster-read fixture');
	page.once('dialog', dialog => dialog.accept());
	await button('Save category').click();
	await categories.getByText('Settings saved. Ask a cluster operator to apply the Logs reload.').waitFor();
	assert.equal(reloadReads, 2);
	assert.equal(reloadWrites.length, 2);
	await page.evaluate(() => {
		const session = JSON.parse(sessionStorage.getItem('hs-control.session'));
		session.admin.permissions = ['logs.read'];
		sessionStorage.setItem('hs-control.session', JSON.stringify(session));
	});
	await page.reload();
	await main.getByText('restart', { exact: true }).waitFor();
	await categories.locator('summary').click();
	await quest.getByText('Detail (legacy 3)', { exact: true }).waitFor();
	assert.equal(await button('Edit category').count(), 0);
	assert.equal(await main.locator('a[href="#/player-events"]').count(), 0);
	await page.unroute(base + '/api/v1/logs?*');
	await page.unroute(base + '/api/v1/log-settings');
	await page.unroute(base + '/api/v1/webhooks');
	await page.unroute(base + '/api/v1/reloads');
	console.log('Verified log-category routing, automatic reload, restricted reload permissions, stale edits, legacy levels and read-only access');
}

const browser = await chromium.launch({ headless: true });
try {
	const page = await browser.newPage();
	const errors = [], requests = [];
	let checking = false;
	page.on('pageerror', e => errors.push(e.message));
	page.on('websocket', socket => socket.on('framesent', () => {
		if (checking) requests.push('WebSocket frame');
	}));
	await page.route('**/*', route => {
		const req = route.request();
		if (checking || new URL(req.url()).origin !== base) {
			requests.push(req.method());
			return route.abort();
		}
		return route.continue();
	});
	await page.addInitScript(() => {
		// A file handle returns a fresh immutable browser File on every read.
		const log = window.testLog = { text: '', reads: 0, revision: 1, denied: false };
		Object.defineProperty(window, 'showOpenFilePicker', { value: async () => [{
			async getFile() {
				log.reads++;
				if (log.denied) throw new DOMException('Synthetic read failure', 'NotAllowedError');
				return new File([log.text], 'zone_fixture.log', { lastModified: log.revision });
			},
		}] });
		Object.defineProperty(navigator, 'clipboard', { value: {
			writeText: async () => { throw new DOMException('Denied', 'NotAllowedError'); },
		} });
	});
	await page.clock.install();
	await page.goto(base);
	await page.fill('input[autocomplete=username]', 'owner1');
	await page.fill('input[type=password]', 'pw');
	await page.click('button:has-text("Log in")');
	await page.fill('input[autocomplete=one-time-code]', '123456');
	await page.click('button:has-text("Continue")');
	await page.waitForSelector('td:has-text("qeynos")');
	await serverLogs(page);
	await page.getByRole('link', { name: 'Review local logs', exact: true }).click();
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const view = main.getByRole('region', { name: 'Log viewer' });
	const table = view.getByRole('table', { name: 'Log lines' });
	const rows = () => table.locator('tbody tr').evaluateAll(list => list.map(tr => Array.from(tr.cells, c => c.textContent)));
	const reads = () => page.evaluate(() => window.testLog.reads);
	const replace = text => page.evaluate(next => {
		window.testLog.text = next;
		window.testLog.revision++;
	}, text);
	const poll = () => page.clock.fastForward(2500);
	const file = (name, text) => ({ name, mimeType: 'text/plain', buffer: Buffer.from(text) });
	await button('Follow local log').waitFor();
	checking = true;

	const snapshots = main.getByLabel('Log files', { exact: true });
	const hidden = 'password=synthetic-marker';
	const rotated = 'zone_fixture.log.20261220-235959';
	await snapshots.setInputFiles([file(rotated, 'Old event\n' + hidden + '\n'),
		file('world_fixture.log.1', 'Other event\n')]);
	const type = main.getByRole('combobox', { name: 'File type' });
	const query = main.getByLabel('Search log text');
	const matches = main.getByRole('region', { name: 'Log matches' });
	await type.selectOption('zone');
	await main.getByLabel('File name').fill('FIXTURE');
	await query.fill('event');
	await button('Search files').click();
	await matches.getByText('Old event').waitFor();
	assert.equal(await matches.locator('tbody tr').count(), 1);
	await query.fill('synthetic-marker');
	await button('Search files').click();
	await matches.getByText('No matches.', { exact: true }).waitFor();
	await button('Reset filters').click();
	assert.equal(await query.inputValue(), '');
	assert.equal(await matches.count(), 0);
	assert.equal(await main.getByRole('table', { name: 'Selected files' }).locator('tbody tr').count(), 2);
	await button('View ' + rotated).click();
	await table.getByText('Old event').waitFor();
	assert.deepEqual(await rows(), [['1', 'Old event'], ['2', '[Sensitive line hidden]']]);
	await button('Close log').click();
	console.log('Verified rotation snapshots, filtered search, masked lines and inventory reset');

	const initial = 'Booted\n' + hidden + '\nPart';
	await replace(initial);
	await button('Follow local log').click();
	await table.getByText('Part', { exact: true }).waitFor();
	assert.deepEqual(await rows(), [['1', 'Booted'], ['2', '[Sensitive line hidden]'], ['3', 'Part']]);
	const appended = initial + 'ial café\r\nNext event\n';
	await replace(appended);
	await poll();
	await table.getByText('Next event').waitFor();
	assert.deepEqual(await rows(), [['1', 'Booted'], ['2', '[Sensitive line hidden]'], ['3', 'Partial café'], ['4', 'Next event']]);
	await button('Pause').click();
	const stopped = await reads();
	await replace(appended + 'Queued event\n');
	await poll();
	assert.equal(await reads(), stopped);
	assert.equal(await table.getByText('Queued event').count(), 0);
	await button('Resume').click();
	await table.getByText('Queued event').waitFor();
	assert.equal((await rows()).length, 5);
	const filter = view.getByLabel('Filter lines');
	await filter.fill('synthetic-marker');
	assert(await button('Copy excerpt').isDisabled());
	await filter.fill('EVENT');
	page.once('dialog', dialog => dialog.accept());
	await button('Copy excerpt').click();
	const manual = view.getByLabel('Manual excerpt');
	await manual.waitFor();
	assert.equal(await manual.inputValue(), '4: Next event\n5: Queued event');
	await filter.fill('');
	assert.equal(await manual.count(), 0);
	assert(!(await main.innerText()).includes('synthetic-marker'));
	console.log('Verified follow, partial-line append, pause, resume and filtered manual copy');

	await replace('New generation\n' + 'Another row\n'.repeat(10));
	await poll();
	await view.getByText(/Log replaced or truncated/).waitFor();
	assert.deepEqual((await rows())[0], ['1', 'New generation']);
	assert.equal((await rows()).length, 11);
	await replace('Reset\n');
	await poll();
	await table.getByText('Reset', { exact: true }).waitFor();
	assert.deepEqual(await rows(), [['1', 'Reset']]);
	await page.evaluate(() => { window.testLog.denied = true; });
	await poll();
	await view.getByRole('alert').waitFor();
	assert.equal(await table.count(), 0);
	assert(await button('Copy excerpt').isDisabled());
	await page.evaluate(() => { window.testLog.denied = false; });
	await button('Resume').click();
	await table.getByText('Reset', { exact: true }).waitFor();
	await button('Clear session').click();
	const cleared = await reads();
	await poll();
	assert.equal(await reads(), cleared);
	assert.equal(await view.count(), 0);
	assert.equal(await main.getByRole('region', { name: 'Log inventory' }).count(), 0);
	assert.equal(page.url(), base + '/#/local-logs');
	assert.deepEqual(errors, []);
	assert.deepEqual(requests, []);
	console.log('Verified replacement, truncation, read failure, recovery, session clear and no HTTP or WebSocket uploads');
} finally {
	await browser.close();
}
