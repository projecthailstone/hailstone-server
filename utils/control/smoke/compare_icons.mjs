// Supply the beta checkout and an authorized local uifiles/default directory.
// Start the packaged walk mock on loopback port 33108 first. No image export.
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readdirSync, readFileSync } from 'node:fs';
import { resolve } from 'node:path';

const [beta, folder] = process.argv.slice(2);
assert(folder, 'Expected Spire beta source and a client sheet directory');
const files = readdirSync(folder).filter(name => /^dragitem[1-9]\d*\.dds$/i.test(name));
assert(files.length > 0);
const available = new Set();
for (const name of files) {
	const sheet = Number(name.match(/\d+/)[0]);
	for (let i = 0; i < 36; ++i) available.add(500 + (sheet - 1) * 36 + i);
}
const { chromium } = createRequire(import.meta.url)(process.env.PLAYWRIGHT_CORE || 'playwright-core');
const browser = await chromium.launch({ headless: true });
try {
	const page = await browser.newPage();
	const base = 'http://127.0.0.1:33108';
	await page.route('**/*', route => {
		const url = new URL(route.request().url());
		return url.origin === base || url.protocol === 'data:' ? route.continue() : route.abort();
	});
	await page.goto(base);
	await page.fill('input[autocomplete=username]', 'owner1');
	await page.fill('input[type=password]', 'pw');
	await page.click('button:has-text("Log in")');
	await page.fill('input[autocomplete=one-time-code]', '123456');
	await page.click('button:has-text("Continue")');
	await page.waitForSelector('td:has-text("qeynos")');
	await page.goto(base + '/#/item-icons');
	const local = page.getByRole('region', { name: 'Local icons' });
	const writes = [];
	page.on('request', req => { if (req.method() !== 'GET') writes.push(req.method()); });
	await local.getByLabel('Local PNG or DDS files').setInputFiles(files.map(f => resolve(folder, f)));
	await local.getByText('of ' + available.size + ' local icons', { exact: false }).waitFor({ timeout: 90000 });
	const shown = () => local.locator('button[aria-label^="Icon #"]').evaluateAll(
		nodes => nodes.map(n => Number(n.getAttribute('aria-label').split('#')[1])));
	const sort = (a, b) => a - b;
	const ids = [...available].sort(sort);
	const next = local.getByRole('button', { name: 'Next icons' });
	const pages = async expected => {
		for (let i = 0; i < expected.length; i += 50) {
			assert.deepEqual(await shown(), expected.slice(i, i + 50));
			if (i + 50 < expected.length) await next.evaluate(button => button.click());
		}
		if (!expected.length) assert.deepEqual(await shown(), []);
		else assert(await next.isDisabled());
	};
	await pages(ids);
	console.log('Verified', files.length, 'client sheets and', ids.length, 'icon positions');
	await local.locator('summary').click();
	for (const kind of ['slot', 'type']) {
		const path = resolve(beta, 'frontend/src/constants/item-' + kind + '-icon-mapping.json');
		const groups = Object.entries(JSON.parse(readFileSync(path, 'utf8')));
		await local.getByLabel(kind === 'slot' ? 'Slot icon map' : 'Type icon map').setInputFiles(path);
		await local.getByText('the local ' + kind + ' map', { exact: false }).waitFor();
		const select = local.getByLabel('Gallery ' + kind);
		for (const [key, raw] of groups) {
			const values = [...new Set(raw)];
			await select.selectOption(key);
			assert((await select.locator('option:checked').textContent()).includes('(' + values.length + ' icons)'));
			await pages(values.filter(id => available.has(id)).sort(sort));
		}
		console.log('Verified', groups.length, kind, 'groups');
	}
	const manifest = resolve(beta, 'internal/http/staticmaps/item-icons-map.json');
	const catalog = new Set(JSON.parse(readFileSync(manifest, 'utf8'))[0].contents
		.map(row => Number(row.name.match(/item_(\d+)\.png$/)?.[1])).filter(id => id <= 10000));
	await local.getByRole('button', { name: 'Reset gallery' }).click();
	await local.getByLabel('Beta icon catalog').setInputFiles(manifest);
	await local.getByText('Showing ' + catalog.size + ' beta catalog IDs', { exact: false }).waitFor();
	await pages([...catalog].sort(sort));
	for (const kind of ['slot', 'type']) {
		const path = resolve(beta, 'frontend/src/constants/item-' + kind + '-icon-mapping.json');
		for (const [key, raw] of Object.entries(JSON.parse(readFileSync(path, 'utf8')))) {
			await local.getByLabel('Gallery ' + kind).selectOption(key);
			await pages([...new Set(raw)].filter(id => catalog.has(id)).sort(sort));
		}
	}
	console.log('Matched', catalog.size, 'beta IDs with', ids.filter(id => catalog.has(id)).length, 'local frames');
	await local.getByRole('button', { name: 'Clear maps' }).click();
	await local.getByRole('button', { name: 'Clear icons' }).click();
	assert.deepEqual(await shown(), []);
	assert.deepEqual(writes, []);
} finally {
	await browser.close();
}
