// PLAYWRIGHT_CORE=/path/to/playwright-core node utils/control/smoke/compare_dashboard_browser.mjs BETA_SOURCE BUILT_GUI
// Starts a fresh loopback walk mock. Never point lock checks at a running game.
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { readFileSync, accessSync } from 'node:fs';
import { createRequire } from 'node:module';
import { resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { fileURLToPath } from 'node:url';

const [source, gui] = process.argv.slice(2);
assert(source && gui, 'Expected BETA_SOURCE and BUILT_GUI');
accessSync(resolve(gui, 'index.html'));
const beta = name => readFileSync(resolve(source, 'frontend/src/views/admin', name + '.vue'), 'utf8');
// Do not execute downloaded code. Check the source assumptions behind the reference cases.
const zonesSource = beta('ZoneServers');
for (const predicate of [
	'z.is_static_zone === true', 'z.is_static_zone === false',
	'z.number_players === 0 && z.zone_id > 0', 'z.number_players === 0 && z.zone_id === 0',
	'z.zone_name.toLowerCase().includes(search)', 'z.zone_long_name.toLowerCase().includes(search)',
	'z.client_port.toString().includes(search)', 'c.name.toLowerCase().includes(search)',
	'a.number_players > b.number_players'
]) assert(zonesSource.includes(predicate), 'Review beta ZoneServers predicate ' + predicate);
assert.match(beta('Dashboard'), /players-online-component/);
assert.match(beta('Dashboard'), /dashboard-process-counts/);
const header = beta('layout/AdminHeader');
assert.match(header, /get-lock-status/);
assert.match(header, /confirm\([^)]+\)\)\s*\{\s*SpireApi\.v1\(\)\.post\("eqemuserver\/toggle-server-lock"/);

// A shared process runs two instances. An idle world slot has no matching host or static flag.
const servers = [
	[1, 'forest', 'North Forest', 7, 0, 50, true],
	[2, 'forest', 'North Forest', 7, 4, 1, false],
	[3, 'valley', 'Green Valley', 8, 0, 0, false],
	[4, '', '', 0, 0, 0, undefined]
].map(([id, zone_name, zone_long_name, zone_id, instance, number_players, is_static_zone]) =>
	({id, zone_name, zone_long_name, zone_id, instance, number_players, is_static_zone, client_port:7000 + id}));
const roster = Array.from({length:51}, (_,i) => ({
	id:i + 1, name:i === 50 ? 'Finch' : 'Ranger' + i, zone:7, instance:i === 50 ? 4 : 0, state:'in zone',
	class_name:'Druid', race_name:'Elf', level:22, guild_name:'Thistle', client_name:'RoF2', selection:'PRIVATE'
}));
const zoneIDs = text => servers.filter(z => [z.zone_name, z.zone_long_name, String(z.client_port),
	...roster.filter(p => p.zone === z.zone_id && p.instance === z.instance).map(p => p.name)]
	.some(value => value.toLowerCase().includes(text.toLowerCase()))).map(z => z.id);
const groups = {
	static:z => z.is_static_zone === true, dynamic:z => z.is_static_zone === false,
	sleeping:z => z.number_players === 0 && z.zone_id > 0, ready:z => z.number_players === 0 && z.zone_id === 0
};
const now = () => Math.floor(Date.now() / 1000);
const host = (pid, ids) => ({
	host:String(pid), node:'mock', process:'zone-' + pid, pid, connected:true, accepting:true, state:'up',
	zones:servers.filter(z => ids.includes(z.id)).map(z => ({
		zone:z.zone_name, zone_id:z.zone_id, instance_id:z.instance, static:z.is_static_zone,
		players:z.number_players, port:z.client_port
	}))
});
const hosts = [host(101, [1,2]), host(102, [3])];
const { chromium } = createRequire(import.meta.url)(process.env.PLAYWRIGHT_CORE || 'playwright-core');
const mock = spawn(process.execPath, [fileURLToPath(new URL('../../../hs-control/web/walk/mock.mjs', import.meta.url)),
	resolve(gui), '0'], {stdio:['ignore', 'pipe', 'inherit']});
let browser;
try {
	const first = await createInterface({input:mock.stdout})[Symbol.asyncIterator]().next();
	assert.match(first.value, /^mock on [1-9]\d*$/);
	const base = 'http://127.0.0.1:' + first.value.split(' ').at(-1);
	browser = await chromium.launch({headless:true});
	const errors = [], blocked = [], writes = [], offsets = [];
	let mode = 'fresh', fault = 0, connected = true, reader = false;
	const page = await browser.newPage();
	page.setDefaultTimeout(6000);
	page.on('pageerror', e => errors.push(e.message));
	let world;
	await page.routeWebSocket(/.*/, socket => {
		assert.equal(new URL(socket.url()).origin, base.replace('http:', 'ws:'));
		socket.onMessage(raw => {
			const message = JSON.parse(raw);
			if (message.type === 'subscribe' && message.topics.includes('world')) world = socket;
		});
	});
	await page.route('**/*', async route => {
		const request = route.request();
		const url = new URL(request.url());
		const key = request.method() + ' ' + url.pathname;
		if (url.origin !== base || (reader && /^(GET \/api\/v1\/(players|cluster|processes)|POST \/api\/v1\/world-lock)/.test(key)) ||
			(request.method() !== 'GET' &&
			!/^POST \/api\/v1\/(auth\/(login|totp|ws-ticket)|world-lock)$/.test(key))) {
			blocked.push(key);
			return route.abort();
		}
		switch (key) {
		case 'GET /api/v1/status':
			return route.fulfill({json:{build:'fixture', world:{connected}, zones:servers.map(z => ({
				id:z.id, short_name:z.zone_name, long_name:z.zone_long_name, zone_id:z.zone_id, instance:z.instance,
				players:z.number_players, port:z.client_port, booting:false
			}))}});
		case 'GET /api/v1/cluster':
			return route.fulfill({json:{at:now(), loaded:true, placement:[], hosts}});
		case 'GET /api/v1/players': {
			const offset = Number(url.searchParams.get('offset'));
			offsets.push(offset);
			return route.fulfill({json:{rows:roster.slice(offset, offset + 50), total:roster.length}});
		}
		case 'GET /api/v1/processes':
			return route.fulfill({json:{nodes:[{
				node:'mock', connected:true, compatible:true, machine:'PRIVATE', metrics_at:now() - (mode === 'stale' ? 60 : 0),
				system:{
					os:'Linux', arch:'x86_64', kernel:'6.12.4', cpu_count:3, uptime_s:600, hostname:'PRIVATE',
					cpu_cores:[30,null,20.5], cpu_pct:25.3, memory_pct:0,
					disk_read_bps:1024, disk_write_bps:0, net_rx_bps:512, net_tx_bps:1048576
				},
				processes:hosts.map((h,i) => ({
					name:h.process, pid:h.pid, state:'running', kind:'zonehost', uptime_s:400 + i, release:'walk1',
					memory:mode === 'pending' ? null : {cpu_pct:i ? 144 : 13, rss_kb:5120 + i * 1024}
				}))
			}]}});
		case 'POST /api/v1/world-lock':
			writes.push(request.postDataJSON());
			if (fault === 'lost') {
				// The mock committed the update, but the operator never received its reply.
				const response = await route.fetch();
				assert.equal(response.status(), 200);
				await response.dispose();
				return route.abort('failed');
			}
			if (fault) return route.fulfill({status:fault, json:{error:{message:'Synthetic refusal'}}});
		}
		return route.continue();
	});
	await page.goto(base);
	await page.fill('input[autocomplete=username]', 'owner1');
	await page.fill('input[type=password]', 'pw');
	await page.click('button:has-text("Log in")');
	await page.fill('input[autocomplete=one-time-code]', '123456');
	await page.click('button:has-text("Continue")');
	const panel = page.getByRole('region', {name:'Zone servers', exact:true});
	const rows = panel.locator('table').first().locator('tbody tr');
	const ids = () => rows.evaluateAll(list => list.map(row => Number(row.cells[0].textContent)));
	const search = panel.getByLabel('Zone search');
	const filter = panel.getByLabel('Zone filter');
	const button = name => page.getByRole('button', {name, exact:true});
	await panel.getByText(/Multiple servers for forest × 2/).waitFor();
	await panel.getByText(/Servers by host/).waitFor();
	assert.deepEqual(await ids(), [1,2,3,4]);
	for (const [group, matches] of Object.entries(groups)) {
		const expected = servers.filter(matches).map(z => z.id);
		assert((await panel.innerText()).includes(expected.length + ' ' + (group === 'ready' ? 'ready to boot' : group)));
		await filter.selectOption(group);
		assert.deepEqual(await ids(), expected, group);
	}
	await filter.selectOption('');
	assert.deepEqual(offsets, []);
	await panel.getByLabel('Show players').check();
	await button('More players').click();
	await panel.getByText(/Finch \(level 22\)/).waitFor();
	for (const probe of ['FOREST','green','7003','fInCh']) {
		await search.fill(probe);
		assert.deepEqual(await ids(), zoneIDs(probe));
	}
	assert.match(await rows.innerText(), /Elf · Druid · Thistle · RoF2/);
	assert(!page.url().toLowerCase().includes('finch'));
	await search.fill('');
	await panel.getByLabel('Show processes').check();
	await panel.getByText(/Highest zone host CPU 144%/).waitFor();
	assert.match(await panel.innerText(), /Highest RSS 6.0 MiB · Longest uptime 00:06:41/);
	assert.match(await panel.innerText(), /2 zonehost/);
	const usage = panel.getByRole('table', {name:'Host utilization'});
	const usageCells = await usage.locator('tbody tr').first().locator('td').allInnerTexts();
	assert.deepEqual(usageCells, ['mock','25.3%','0%','1.0 KiB/s','0 B/s','512 B/s','1.0 MiB/s']);
	await usage.getByText('Logical CPU usage for mock').click();
	await usage.getByText(/20\.5%/).waitFor();
	assert.deepEqual(await usage.locator('meter').evaluateAll(ms => ms.map(m => m.value)), [30,20.5]);
	assert.match(await usage.innerText(), /#1\s+—/);
	assert.doesNotMatch(await panel.innerText(), /PRIVATE/);
	assert.equal(await rows.filter({hasText:'13%'}).count(), 2);
	await panel.getByLabel('Sort zones').selectOption('cpu');
	assert.deepEqual(await ids(), [3,1,2,4]);
	const update = () => world.send(JSON.stringify({type:'event', topic:'world', data:{connected, zones:4}}));
	for (let i = 0; i < 3; i++) {
		update();
		await rows.getByText('144%', {exact:true}).waitFor();
		await panel.getByText(/Finch \(level 22\)/).waitFor();
		assert.match(await usage.innerText(), /25\.3%/);
	}
	assert.deepEqual(offsets, [0,50]);
	assert.match(await panel.innerText(), /Highest zone host CPU 144%/);
	assert.match(await usage.innerText(), /1\.0 KiB\/s/);
	await button('Reset filters').click();
	assert.doesNotMatch(await panel.innerText(), /Finch|Supervised processes/);

	const lock = page.getByRole('region', {name:'World lock'});
	const reason = lock.getByLabel('World lock reason');
	assert(await button('Lock world').isDisabled());
	await reason.fill('é'.repeat(101));
	assert(await button('Lock world').isDisabled());
	await reason.fill('Maintenance');
	let approved = false;
	page.on('dialog', d => approved ? d.accept() : d.dismiss());
	await button('Lock world').click();
	assert.equal(writes.length, 0);
	assert.equal(await reason.inputValue(), 'Maintenance');
	approved = true;
	await button('Lock world').click();
	await button('Unlock world').waitFor();
	assert.deepEqual(writes, [{before:false, locked:true, reason:'Maintenance'}]);
	for (const status of [409,503]) {
		fault = status;
		await reason.fill('Reopen');
		const count = writes.length;
		await button('Unlock world').click();
		await lock.getByRole('alert').waitFor();
		assert.equal(await reason.count(), 0);
		await button('Refresh world lock').click();
		await reason.waitFor();
		assert.equal(writes.length, count + 1);
	}
	fault = 0;
	await reason.fill('Reopen');
	await button('Unlock world').click();
	await button('Lock world').waitFor();
	assert.deepEqual(writes.at(-1), {before:true, locked:false, reason:'Reopen'});
	connected = false;
	update();
	await lock.getByText('World disconnected').waitFor();
	assert.equal(await reason.count(), 0);
	connected = true;
	update();
	await button('Lock world').waitFor();
	assert.equal(writes.length, 4);
	fault = 'lost';
	await reason.fill('Maintenance');
	await button('Lock world').click();
	await lock.getByRole('alert').waitFor();
	assert.equal(await reason.count(), 0);
	await button('Refresh world lock').click();
	await button('Unlock world').waitFor();
	assert.equal(writes.length, 5);
	fault = 0;
	await reason.fill('Reopen');
	await button('Unlock world').click();
	await button('Lock world').waitFor();

	// The synthetic reader has only Status permission. Block optional fetches as well as checking the controls.
	reader = true;
	await page.evaluate(() => {
		const session = JSON.parse(sessionStorage.getItem('hs-control.session'));
		session.admin.permissions = ['status.read'];
		sessionStorage.setItem('hs-control.session', JSON.stringify(session));
	});
	await page.reload();
	await lock.getByText('Unlocked', {exact:true}).waitFor();
	await panel.getByText(/Multiple servers for forest × 2/).waitFor();
	assert.equal(await reason.count(), 0);
	assert.equal(await panel.getByLabel('Show players').count(), 0);
	assert.equal(await panel.getByLabel('Show processes').count(), 0);
	assert.equal(writes.length, 6);
	assert.deepEqual(errors, []);
	assert.deepEqual(blocked, []);
	console.log('PASS synthetic dashboard and world lock. Four filters, four searches, two roster pages, shared hosts, host utilization, CPU breakdown, stale and replacement metrics, cancellation, lock, conflicts, lost reply, disconnect, unlock and read-only access.');
} finally {
	mock.kill();
	await browser?.close();
}
