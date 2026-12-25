// Run against the local dashboard mock only. Supply the unmodified beta
// query/expansion-stats and HS expansion-stats JSON from equivalent fixtures.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { join } from 'node:path';

const [root, betaPath, hsPath] = process.argv.slice(2);
assert(hsPath, 'expected beta checkout, beta aggregate JSON, HS aggregate JSON');
const beta = JSON.parse(readFileSync(betaPath, 'utf8')).data;
const hs = JSON.parse(readFileSync(hsPath, 'utf8'));
const source = readFileSync(join(root, 'frontend/src/app/constants/eq-expansions.ts'), 'utf8');
const constants = source.split('export const EXPANSIONS_FULL = {')[1].split('};')[0];
const names = [];
for (const row of constants.matchAll(/^\s*(\d+):\s*\{name:\s*'((?:\\.|[^'])*)'/gm)) {
	assert.equal(Number(row[1]), names.length);
	names.push(row[2].replaceAll("\\'", "'"));
}
assert.equal(names.length, 27);
assert.deepEqual(hs.names, names);
const tables = Object.keys(beta).sort();
assert(tables.length > 0);
assert.deepEqual(hs.rows.map(r => r.table).sort(), tables);
for (const { table, counts } of hs.rows) {
	const entries = beta[table] ?? [];
	const expected = Object.fromEntries(entries.map(r => [r.min_expansion, r.count]));
	assert.equal(entries.length, Object.keys(expected).length);
	assert.deepEqual(counts, expected, table);
}
// HS also exposes any numeric expansion IDs outside the named beta columns.
const observed = Object.values(beta).flatMap(entries => (entries ?? []).map(row => Number(row.min_expansion)));
const ids = [...new Set([...names.keys(), ...observed])].sort((a, b) => a - b);
const headers = ids.map(id => names[id] ?? 'Expansion ' + id);
const { chromium } = createRequire(import.meta.url)(process.env.PLAYWRIGHT_CORE || 'playwright-core');
const browser = await chromium.launch({ headless: true });
try {
	const page = await browser.newPage();
	const base = 'http://127.0.0.1:33107';
	await page.route(base + '/api/v1/expansion-stats', route => route.fulfill({ json: hs }));
	await page.goto(base);
	await page.fill('input[autocomplete=username]', 'owner1');
	await page.fill('input[type=password]', 'pw');
	await page.click('button:has-text("Log in")');
	await page.fill('input[autocomplete=one-time-code]', '123456');
	await page.click('button:has-text("Continue")');
	await page.waitForSelector('td:has-text("qeynos")');
	await page.goto(base + '/#/tools');
	await page.getByRole('button', { name: 'Load expansion counts' }).click();
	const table = page.getByRole('table', { name: 'Minimum expansion by table' });
	await table.waitFor();
	assert.deepEqual(await table.locator('thead th').allTextContents(), ['Table', ...headers]);
	const rendered = await table.locator('tbody tr').evaluateAll(rows =>
		rows.map(row => [...row.cells].map(cell => cell.textContent)));
	assert.deepEqual(rendered.map(r => r[0]).sort(), tables);
	for (const [name, ...values] of rendered) {
		const expected = new Map((beta[name] ?? []).map(r => [Number(r.min_expansion), r.count]));
		assert.deepEqual(values, ids.map(id => expected.get(id) ?? '0'), name);
	}
	console.log('Matched', tables.length, 'tables and', ids.length * tables.length, 'rendered expansion counts.');
} finally {
	await browser.close();
}
