// node utils/control/smoke/compare_race_browser.mjs /path/to/spire-beta
// Start the packaged walk mock on 127.0.0.1:33108 first. No client images are needed.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { resolve } from 'node:path';

const [beta] = process.argv.slice(2);
assert(beta, 'Supply the Spire beta checkout');
const inventory = resolve(beta, 'internal/http/staticmaps/race-inventory-map.json');
const constants = resolve(beta, 'frontend/src/app/constants/eq-race-constants.ts');
const { races } = JSON.parse(readFileSync(inventory, 'utf8'));
races.sort((a, b) => a.race_id - b.race_id);
const aliases = new Map([...readFileSync(constants, 'utf8').matchAll(/'(\d+)':\s*'([^']+)'/g)]
	.map(m => [Number(m[1]), m[2]]));
const ids = rows => rows.map(r => r.race_id);
const playable = races.filter(r => r.is_playable);
const zones = new Map();
for (const race of races) {
	for (const source of race.sources ?? []) {
		for (const zone of source.zones ?? []) {
			if (!zones.has(zone.id)) zones.set(zone.id, new Set());
			zones.get(zone.id).add(race.race_id);
		}
	}
}
assert(playable.length && playable.length < races.length && aliases.size && zones.size);

const base = 'http://127.0.0.1:33108';
const { chromium } = createRequire(import.meta.url)(process.env.PLAYWRIGHT_CORE || 'playwright-core');
const browser = await chromium.launch({ headless: true });
try {
	const page = await browser.newPage();
	await page.route('**/*', route => new URL(route.request().url()).origin === base ? route.continue() : route.abort());
	// Force a denied clipboard without touching the host clipboard.
	await page.addInitScript(() => Object.defineProperty(navigator, 'clipboard', {
		value: { writeText: async () => { throw new DOMException('Denied', 'NotAllowedError'); } },
	}));
	await page.goto(base);
	await page.fill('input[autocomplete=username]', 'owner1');
	await page.fill('input[type=password]', 'pw');
	await page.click('button:has-text("Log in")');
	await page.fill('input[autocomplete=one-time-code]', '123456');
	await page.click('button:has-text("Continue")');
	await page.waitForSelector('td:has-text("qeynos")');
	await page.goto(base + '/#/asset-viewer?kind=race');
	const main = page.locator('main');
	const directory = main.getByRole('region', { name: 'Race directory' });
	const details = directory.getByRole('region', { name: 'Race details' });
	const inspect = id => directory.getByRole('button', { name: 'Inspect race #' + id, exact: true });
	const query = directory.getByLabel('Search races');
	const zone = directory.getByLabel('Filter by zone');
	const global = directory.getByLabel('Include global models');
	const reset = directory.getByRole('button', { name: 'Reset race filters' });
	const params = () => new URLSearchParams(new URL(page.url()).hash.split('?')[1]);
	const loadInventory = async () => {
		await main.getByLabel('Race inventory').setInputFiles(inventory);
		await main.getByText(races.length + ' races mapped', { exact: true }).waitFor();
	};
	const loadAliases = async () => {
		await main.getByLabel('Race aliases').setInputFiles(constants);
		await main.getByText(aliases.size + ' aliases loaded', { exact: true }).waitFor();
	};
	const shown = async () => {
		const more = directory.getByRole('button', { name: 'Load more races' });
		while (await more.count()) await more.evaluate(b => b.click());
		return directory.locator('button[aria-label^="Inspect race #"]').evaluateAll(buttons =>
			buttons.map(b => Number(b.getAttribute('aria-label').split('#')[1])));
	};
	const requests = [];
	page.on('request', req => requests.push(req.method()));
	await loadInventory();
	assert.deepEqual(await shown(), ids(races));
	for (const race of [...playable, races.find(r => !r.is_playable)]) {
		await inspect(race.race_id).evaluate(b => b.click());
		const title = await details.locator('h3').innerText();
		assert(title.startsWith('#' + race.race_id + ' '));
		assert.equal(title.includes('· Playable'), !!race.is_playable);
	}
	console.log('Verified', races.length, 'race IDs and', playable.length, 'playable labels');

	await inspect(1).click();
	const human = races.find(r => r.race_id === 1);
	const source = human.sources.find(s => s.models?.[0]?.code);
	const location = source.models[0].code + ',' + source.source_file.replace(/\.(eqg|s3d)$/i, '');
	for (const [label, value] of [['Copy race ID', '1'], ['location · ' + location, location]]) {
		await details.getByRole('button', { name: label }).first().click();
		const manual = details.getByLabel('Copy manually');
		await manual.waitFor();
		assert.equal(await manual.inputValue(), value);
		assert(await manual.evaluate(el => el.readOnly && el.selectionStart === 0 && el.selectionEnd === el.value.length));
	}
	const alias = aliases.get(18);
	assert(alias && !races.find(r => r.race_id === 18).description.includes(alias));
	await query.fill(alias);
	assert(!await inspect(18).count());
	await loadAliases();
	assert((await inspect(18).innerText()).includes(alias));
	assert.equal(params().get('raceSearch'), alias);
	await reset.click();
	console.log('Verified alias search and clipboard fallback for race ID and model location');

	const options = await zone.evaluate(el => Array.from(el.options).slice(1).map(o => [Number(o.value), o.textContent]));
	assert.equal(options.length, zones.size);
	for (const [id, label] of options) assert(label.endsWith('(' + zones.get(id).size + ')'), 'Zone ' + id);
	for (const id of [14, 383, 9]) {
		await zone.selectOption(String(id));
		for (const include of [true, false]) {
			await global.setChecked(include);
			const expected = races.filter(r => zones.get(id).has(r.race_id) || (include && r.sources?.some(s => s.is_global)));
			assert.deepEqual(await shown(), ids(expected));
			assert.equal(params().get('zoneSearch'), String(id));
			assert.equal(params().get('global'), include ? null : '0');
		}
	}
	const archive = races.find(r => r.race_id === 44).sources.find(s => s.zones?.some(z => z.id === 9)).source_file;
	const combined = aliases.get(44) + ' ' + archive;
	await query.fill(combined);
	await inspect(44).click();
	assert.equal(params().get('race'), '44');
	const saved = page.url();
	await reset.click();
	assert.equal(await zone.inputValue(), '0');
	assert.equal(await query.inputValue(), '');
	await page.goto(saved);
	await page.waitForFunction(() => document.querySelector('button[aria-label="Inspect race #44"]')?.getAttribute('aria-pressed') === 'true');
	assert.equal(await query.inputValue(), combined);
	assert.equal(await zone.inputValue(), '9');
	assert(!await global.isChecked());
	assert.deepEqual(await shown(), [44]);
	await details.getByRole('button', { name: 'Copy race ID' }).click();
	await details.getByLabel('Copy manually').waitFor();
	const last = races.at(-1).race_id;
	await page.goto(base + '/#/asset-viewer?kind=race&race=' + last);
	await inspect(last).waitFor();
	assert.equal(await details.getByLabel('Copy manually').count(), 0);
	await inspect(races[0].race_id).click();
	assert(await inspect(last).isVisible(), 'Choosing an earlier entry preserves the expanded list');
	assert.deepEqual(requests, [], 'Race browsing must stay local');
	console.log('Verified', zones.size, 'zone counts, three zone filters with and without global models, and URL restoration');
} finally {
	await browser.close();
}
