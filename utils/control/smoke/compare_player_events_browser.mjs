// Start hs-control/web/walk/mock.mjs with a packaged dashboard on loopback.
// PLAYWRIGHT_CORE=/path/to/playwright-core node utils/control/smoke/compare_player_events_browser.mjs
// All player event reads and saves are intercepted in memory.
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';

const port = Number(process.env.PLAYER_EVENTS_MOCK_PORT ?? 33108);
assert(Number.isInteger(port) && port > 0 && port <= 65535);
const base = 'http://127.0.0.1:' + port;
const { chromium } = createRequire(import.meta.url)(process.env.PLAYWRIGHT_CORE || 'playwright-core');
const browser = await chromium.launch({ headless: true });
try {
	// A non-UTC browser catches accidental interpretation of UTC input in local time.
	const page = await browser.newPage({ timezoneId: 'America/Chicago' });
	page.setDefaultTimeout(8000);
	// Freeze the page before navigation so interval boundaries never depend on
	// browser startup, CI load or a real sleep. Network replies remain async.
	const now = Date.now();
	await page.clock.install({ time: new Date(now - 60000) });
	await page.clock.pauseAt(new Date(now));
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const field = key => main.locator('#event-' + key);
	const rows = main.locator('tbody tr');
	const cells = row => row.locator('td').allTextContents();
	const errors = [], reads = [], writes = [], reloads = [];
	let reloadReads = 0;
	let reloadStatusReads = 0;
	page.on('pageerror', e => errors.push(e.message));

	const loot = Array.from({ length: 51 }, (_, i) => ({
		id: String(151 - i), character_id: '11', event_type_id: '9', event_type_name: 'Loot item',
		zone_id: '4', instance_id: String(50 - i), created_at: String(1791203450 - i),
		event_data: 'fixture-payload', account_id: 'fixture-account', x: 'fixture-position',
	}));
	const events = [
		{ ...loot[0], id: '152', event_type_id: '10', event_type_name: 'Zone join', created_at: '1791203451' },
		...loot, { ...loot[0], id: '100', created_at: '1791203399' },
	];
	const initial = { id: '9', event_name: 'Loot item', event_enabled: '1', retention_days: '0', etl_enabled: '1' };
	const concurrent = { ...initial, retention_days: '60', etl_enabled: '0' };
	let stored = initial;
	let failNextRefresh = false;

	await page.route('**/*', route => {
		const request = route.request();
		const url = new URL(request.url());
		if (url.origin !== base) {
			errors.push('Unexpected external request');
			return route.abort();
		}
		if (url.pathname === '/api/v1/reloads/status') {
			reloadStatusReads++;
			if (reloadStatusReads === 1)
				return route.fulfill({ status: 503, json: { error: { code: 'unavailable', message: 'Synthetic status failure' } } });
			return route.fulfill({ json: { found: true, world_epoch: 2, generation: 901, type: 13,
				world_outcome: 'succeeded', outcome: 'succeeded', settled: true,
				zones: [{ zone_server_id: 44, outcome: 'succeeded' }] } });
		}
		if (url.pathname === '/api/v1/reloads') {
			if (request.method() === 'GET') {
				reloadReads++;
				return route.fulfill({ json: { available: true, types: [{ id: 17, name: 'NPC Spells' }, { id: 13, name: 'Logs' }] } });
			}
			reloads.push(request.postDataJSON());
			if (reloads.length === 1) return route.fulfill({ status: 409, json: { error: { code: 'unavailable', message: 'World offline' } } });
			if (reloads.length === 2) return route.abort('connectionreset');
			return route.fulfill({ json: { message: 'Reload dispatched; checking world and zone handler results.',
				generation: 901, tracked: true } });
		}
		if (url.pathname !== '/api/v1/player-events') return route.continue();
		if (request.method() === 'POST') {
			const body = request.postDataJSON();
			writes.push(body);
			// Another operator changed retention and ETL while the first editor was open.
			if (writes.length === 1) stored = concurrent;
			if (body.before.retention_days !== stored.retention_days) {
				return route.fulfill({ status: 409, json: { error: { code: 'stale', message: 'Event settings changed' } } });
			}
			stored = body.row;
			return route.fulfill({ json: { message: 'Event settings saved' } });
		}
		const q = Object.fromEntries(url.searchParams);
		reads.push(q);
		if (q.action === 'settings') return route.fulfill({ json: {
			rows: [{ ...stored, discord_webhook_id: 'fixture-hook' },
				{ ...initial, id: '19', event_name: 'Zone join', retention_days: '7' }], more: false,
		} });
		if (failNextRefresh) {
			failNextRefresh = false;
			return route.fulfill({ status: 503, json: { error: { code: 'unavailable', message: 'Event fixture unavailable' } } });
		}
		const matches = events.filter(e => ['event_type_id', 'zone_id', 'character_id'].every(k => !q[k] || e[k] === q[k])
			&& (!q.q || e.event_type_name.toLowerCase().includes(q.q.toLowerCase()))
			&& (!q.from || Number(e.created_at) >= Number(q.from)) && (!q.to || Number(e.created_at) <= Number(q.to)));
		const offset = Number(q.offset);
		return route.fulfill({ json: { rows: matches.slice(offset, offset + 50), more: matches.length > offset + 50 } });
	});

	await page.goto(base);
	await page.fill('input[autocomplete=username]', 'owner1');
	await page.fill('input[type=password]', 'pw');
	await page.click('button:has-text("Log in")');
	await page.fill('input[autocomplete=one-time-code]', '123456');
	await page.click('button:has-text("Continue")');
	await page.waitForSelector('td:has-text("qeynos")');
	await page.goto(base + '/#/logs');
	await main.getByRole('link', { name: 'Player event logs' }).click();
	await main.getByText('Zone join (#10)', { exact: true }).waitFor();
	assert.deepEqual(reads, [{ action: 'events', offset: '0' }]);
	assert.equal(await rows.count(), 50);
	assert.deepEqual(await cells(rows.first()), ['152', '2026-10-05 12:30:51', '11', 'Zone join (#10)', '4', '50']);
	assert.doesNotMatch(await main.innerText(), /fixture-/);
	assert(await button('Previous').isDisabled());
	const auto = field('auto');
	const interval = field('interval');
	const paused = async ms => {
		const before = reads.length;
		await page.clock.fastForward(ms);
		assert.equal(reads.length, before, 'Unexpected request while refresh should be idle');
	};
	assert(!await auto.isChecked());
	assert.equal(await interval.inputValue(), '5000');
	assert.deepEqual(await interval.locator('option').evaluateAll(options => options.map(o => o.value)),
		['1000', '5000', '10000', '60000']);
	await paused(10000);
	await button('Load event types').click();
	const eventType = field('event_type_id');
	assert.equal(await eventType.getAttribute('list'), 'event-types');
	const typeOption = main.locator('#event-types option[value="9"]');
	await typeOption.waitFor({ state: 'attached' });
	assert.equal(await typeOption.evaluate(option => option.label), 'Loot item');
	assert.deepEqual(reads.at(-1), { action: 'settings' });
	assert.equal(await eventType.inputValue(), '');
	assert.equal(await rows.count(), 50);

	const filters = { q: 'LoOt', event_type_id: '9', character_id: '11', zone_id: '4',
		from: '2026-10-05T12:30', to: '2026-10-05T12:30:50' };
	const expected = { ...filters, action: 'events', offset: '0', from: '1791203400', to: '1791203450' };
	for (const [key, value] of Object.entries(filters)) await field(key).fill(value);
	await button('Search events').click();
	await main.getByText('2026-10-05 12:30:51').waitFor({ state: 'detached' });
	assert.deepEqual(reads.at(-1), expected);
	assert.equal(await rows.count(), 50);
	assert.deepEqual(await cells(rows.first()), ['151', '2026-10-05 12:30:50', '11', 'Loot item (#9)', '4', '50']);
	const refresh = async (ms, status = 200) => {
		const previous = reads.length;
		// Wait for the new row to render, since polling leaves inputs enabled
		// and schedules the next interval only after consuming the response.
		if (status === 200) loot[0].instance_id = String(8000 + previous);
		const response = page.waitForResponse(r => {
			const url = new URL(r.url());
			return url.pathname === '/api/v1/player-events' && url.searchParams.get('action') === 'events';
		});
		await page.clock.fastForward(ms);
		assert.equal((await response).status(), status);
		if (status === 200) await rows.first().getByText(loot[0].instance_id, { exact: true }).waitFor();
		assert.deepEqual(reads.slice(previous), [expected]);
	};
	await auto.check();
	await paused(4999);
	await refresh(1);
	await interval.selectOption('1000');
	await paused(999);
	await refresh(1);
	const hidden = value => page.evaluate(flag => {
		if (flag) Object.defineProperty(document, 'hidden', { configurable: true, value: true });
		else delete document.hidden;
		document.dispatchEvent(new Event('visibilitychange'));
	}, value);
	await hidden(true);
	await paused(3000);
	await hidden(false);
	await paused(999);
	await refresh(1);
	failNextRefresh = true;
	await refresh(1000, 503);
	await main.getByRole('alert').filter({ hasText: 'Event fixture unavailable' }).waitFor();
	await main.getByText(/Run a successful search to resume/).waitFor();
	assert.equal((await cells(rows.first())).at(-1), loot[0].instance_id);
	await paused(3000);
	await button('Search events').click();
	await main.getByText(/Event fixture unavailable/).waitFor({ state: 'detached' });
	await main.locator('#event-q:enabled').waitFor();
	await refresh(1000);
	console.log('Verified numeric event suggestions, opt-in polling, interval changes, visibility and manual recovery');
	// Merely typing into a draft filter must not change which records the next page contains.
	await field('q').fill('absent');
	await main.getByText(/Apply or reset the filters to resume/).waitFor();
	await paused(3000);
	await button('Next').click();
	await main.getByText('2026-10-05 12:30:00').waitFor();
	assert.deepEqual(reads.at(-1), { ...expected, offset: '50' });
	assert.deepEqual(await cells(rows.first()), ['101', '2026-10-05 12:30:00', '11', 'Loot item (#9)', '4', '0']);
	assert.equal(await rows.count(), 1);
	assert(await button('Next').isDisabled());
	await field('q').fill(filters.q);
	await main.getByText(/Return to the first page to resume/).waitFor();
	await paused(3000);
	await button('Previous').click();
	await main.getByText('2026-10-05 12:30:50').waitFor();
	assert.deepEqual(reads.at(-1), expected);
	await refresh(1000);
	await field('q').fill('absent');
	await button('Search events').click();
	await main.getByText('No matching events.').waitFor();
	assert.equal(reads.at(-1).q, 'absent');
	const count = reads.length;
	for (const [key, value, message] of [
		['character_id', '4294967296', /32-bit integer/],
		['from', '2026-10-05T12:30:51', /End time precedes/],
		['q', 'é'.repeat(51), /100 UTF-8 bytes/],
	]) {
		await field(key).fill(value);
		await button('Search events').click();
		await main.getByRole('alert').filter({ hasText: message }).waitFor();
		await field(key).fill(filters[key]);
	}
	assert.equal(reads.length, count);
	await button('Reset filters').click();
	await main.getByText('Zone join (#10)').waitFor();
	assert.deepEqual(reads.at(-1), { action: 'events', offset: '0' });
	for (const key of Object.keys(filters)) assert.equal(await field(key).inputValue(), '');
	console.log('Verified metadata, UTC bounds, applied filters, pagination, validation and reset');

	await button('Event settings').click();
	await main.getByText('No expiration').waitFor();
	assert.deepEqual(reads.at(-1), { action: 'settings' });
	await paused(3000);
	assert.doesNotMatch(await main.innerText(), /fixture-hook/);
	const search = main.getByPlaceholder('Filter settings');
	const settingsReads = reads.length;
	await search.fill(' JOIN ');
	assert.equal(await rows.count(), 1);
	assert.deepEqual((await cells(rows.first())).slice(0, 2), ['19', 'Zone join']);
	await search.fill('absent');
	await main.getByText('No matching settings.').waitFor();
	await search.fill('9');
	assert.equal(await rows.count(), 1);
	assert.equal(reads.length, settingsReads);
	const reason = 'Adjust synthetic event retention';
	const save = button('Save settings');
	for (const before of [initial, concurrent]) {
		await button('Edit #9').click();
		assert(await button('Events').isDisabled());
		assert.equal(await field('retention').inputValue(), before.retention_days);
		assert.equal(await field('reason').inputValue(), '');
		await field('enabled').uncheck();
		await button('30 days').click();
		assert.equal(await button('30 days').getAttribute('aria-pressed'), 'true');
		await main.getByText(/Shortening retention/).waitFor();
		assert(await save.isDisabled());
		await field('reason').fill(' ' + reason + ' ');
		await field('retention').fill('3651');
		assert(await save.isDisabled());
		await button('No expiration').click();
		assert.equal(await field('retention').inputValue(), '0');
		assert.equal(await main.getByText(/Shortening retention/).count(), 0);
		await button('30 days').click();
		if (before === initial) {
			let prompt = '';
			page.once('dialog', d => { prompt = d.message(); return d.dismiss(); });
			await save.click();
			assert.match(prompt, /Shortening retention/);
			assert.equal(writes.length, 0);
			assert.equal(await field('retention').inputValue(), '30');
		}
		page.once('dialog', d => d.accept());
		await save.click();
		if (before === initial) {
			await main.getByText('Event settings changed').waitFor();
			assert.equal(reloadReads, 0);
			assert.equal(await field('retention').inputValue(), '30');
			await button('Close editor').click();
			await button('Event settings').click();
			await main.getByText('60 days').waitFor();
		} else {
			await main.getByText('Event settings saved').waitFor();
			await rows.getByText('30 days').waitFor();
			assert.deepEqual((await cells(rows.first())).slice(0, 5), ['9', 'Loot item', 'Disabled', '30 days', 'Disabled']);
		}
		assert.deepEqual(writes.at(-1), { before, row: { ...before, event_enabled: '0', retention_days: '30' }, reason });
	}
	console.log('Verified settings search, presets, warning, cancellation, conflict, refreshed ETL and audit reason');
	const panel = main.getByRole('region', { name: 'Server reloads' });
	await panel.getByText('Logs', { exact: true }).waitFor();
	assert.equal(reloadReads, 1);
	assert.equal(await panel.locator('select').count(), 0);
	assert.doesNotMatch(await panel.innerText(), /NPC Spells/);
	const request = button('Request reload');
	assert(await request.isDisabled());
	const reloadReason = 'Apply synthetic log settings';
	await panel.getByLabel(/Reason/).fill(reloadReason);
	for (let attempt = 1; attempt <= 3; attempt++) {
		let prompt = '';
		page.once('dialog', d => { prompt = d.message(); return d.accept(); });
		await request.click();
		assert.match(prompt, /Request Logs reload/);
		if (attempt === 1) await panel.getByText(/World offline/).waitFor();
		if (attempt === 2) {
			await panel.getByText(/unreachable/).waitFor();
			assert.match(await panel.innerText(), /reload may have been dispatched/);
			page.once('dialog', d => d.dismiss());
			await request.click();
			assert.equal(reloads.length, 2);
		}
		if (attempt === 3) {
			await panel.getByText(/checking world and zone handler results/).waitFor();
			await panel.getByText(/status unavailable: Synthetic status failure/).waitFor();
			await panel.getByRole('button', { name: 'Check result again', exact: true }).click();
			await panel.getByText('Logs reload generation 901: succeeded').waitFor();
			await panel.getByText('World and zone results mean their Logs handler returned. The loaders do not report database read results.').waitFor();
			await panel.getByText('Zone server 44: handler completed').waitFor();
		}
		assert.equal(reloads.length, attempt);
		assert.deepEqual(reloads.at(-1), { id: 13, reason: reloadReason });
	}
	assert(await request.isDisabled());
	assert.equal(await panel.getByLabel(/Reason/).inputValue(), '');
	console.log('Verified Logs dispatch receipts, lost response, failed status-poll retry and handler-only wording');
	await button('Events').click();
	await main.getByText('Zone join (#10)').waitFor();
	assert(await auto.isChecked());
	await auto.uncheck();
	await paused(3000);
	console.log('Verified no automatic reads during filter edits, later pages, settings and explicit pause');

	async function permissions(list) {
		await page.evaluate(permissions => {
			const session = JSON.parse(sessionStorage.getItem('hs-control.session'));
			session.admin.permissions = permissions;
			sessionStorage.setItem('hs-control.session', JSON.stringify(session));
		}, list);
		await page.reload();
	}
	await permissions(['players.read', 'logs.read']);
	await main.getByText('Zone join (#10)').waitFor();
	await button('Event settings').click();
	await main.getByText('30 days').waitFor();
	assert.equal(await main.getByRole('button', { name: /Edit #/ }).count(), 0);
	assert.equal(await main.locator('#event-enabled, #event-retention, a[href="#/cluster"]').count(), 0);
	assert.equal(await panel.count(), 0);
	const allowed = reads.length;
	for (const single of ['players.read', 'logs.read']) {
		await permissions([single, 'cluster.manage']);
		await main.getByText('This page requires logs.read and players.read.').waitFor();
		assert.equal(await button('Event settings').count(), 0);
		assert.equal(reads.length, allowed);
	}
	assert.equal(writes.length, 2);
	assert.deepEqual(errors, []);
	console.log('Verified read-only settings and both direct-link permission guards');
} finally {
	await browser.close();
}
