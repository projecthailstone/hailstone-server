// Run against the packaged walk mock on 127.0.0.1:33108 from the matching checkout.
// PLAYWRIGHT_CORE=/path/to/playwright-core node utils/control/smoke/compare_guide_browser.mjs
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import operatorGuide from '../../../hs-control/web/tools/operator-guide.mjs';

// Use the same public topic list as the packager. Parse the generator's JSON
// without evaluating JavaScript or loading any code from the dashboard.
function sourceTopics() {
	const cwd = process.cwd();
	try {
		process.chdir(fileURLToPath(new URL('../../../hs-control/web/', import.meta.url)));
		const plugin = operatorGuide();
		const source = plugin.load.call({ addWatchFile() {} }, plugin.resolveId('virtual:operator-guide'));
		assert(source.startsWith('export default '));
		return JSON.parse(source.slice('export default '.length));
	} finally {
		process.chdir(cwd);
	}
}

const topics = sourceTopics();
assert(topics.length >= 35);
assert.equal(new Set(topics.map(t => t.slug)).size, topics.length);
const port = Number(process.env.GUIDE_MOCK_PORT ?? 33108);
assert(Number.isInteger(port) && port > 0 && port <= 65535);
const base = 'http://127.0.0.1:' + port;
const pathFor = t => '#/guide?' + new URLSearchParams({ topic: t.slug });
const { chromium } = createRequire(import.meta.url)(process.env.PLAYWRIGHT_CORE || 'playwright-core');
const browser = await chromium.launch({ headless: true });
try {
	const page = await browser.newPage();
	const errors = [], unexpected = [];
	page.on('pageerror', err => errors.push(err.message));
	let checking = false;
	await page.route('**/*', route => {
		const request = route.request();
		const url = new URL(request.url());
		if (url.origin !== base || (checking && (request.method() !== 'GET' || url.pathname.startsWith('/api/')))) {
			unexpected.push(request.method() + ' ' + url.pathname);
			return route.abort();
		}
		return route.continue();
	});
	await page.goto(base);
	await page.fill('input[autocomplete=username]', 'owner1');
	await page.fill('input[type=password]', 'pw');
	await page.click('button:has-text("Log in")');
	await page.fill('input[autocomplete=one-time-code]', '123456');
	await page.click('button:has-text("Continue")');
	await page.waitForSelector('td:has-text("qeynos")');
	checking = true;
	await page.locator('nav a[href="#/guide"]').click();
	const main = page.locator('main');
	const index = main.getByRole('complementary', { name: 'Guide topics' });
	const links = index.getByRole('link');
	const article = main.getByRole('article');
	const search = main.getByRole('searchbox', { name: 'Search topics' });
	const current = async t => {
		await article.getByRole('heading', { name: t.title, exact: true }).waitFor();
		assert.equal(await index.locator('[aria-current="page"]').getAttribute('href'), pathFor(t));
	};
	await current(topics[0]);
	assert.deepEqual(await links.evaluateAll(rows => rows.map(a => [a.innerText, a.getAttribute('href')])),
		topics.map(t => [t.title, pathFor(t)]));

	let tables = 0, samples = 0;
	const missingText = new Set();
	const plain = text => text.replace(/\[([^\]]+)\]\([^)]+\)/g, '$1').replaceAll('**', '').replaceAll('`', '').trim();
	for (const topic of topics) {
		await page.goto(base + '/' + pathFor(topic));
		await current(topic);
		const rendered = await article.evaluate(el => ({
			code: Array.from(el.querySelectorAll('pre'), pre => pre.textContent),
			tables: Array.from(el.querySelectorAll('table'), table => Array.from(table.rows, row =>
				Array.from(row.cells, cell => [cell.tagName, cell.textContent.trim()]))),
			text: el.innerText.replace(/\s+/g, ' '),
		}));
		const code = [];
		const body = topic.body.replace(/^```[^\n]*\n([\s\S]*?)^```[ \t]*$/gm, (_, sample) => {
			code.push(sample.trim());
			return '';
		});
		assert.deepEqual(rendered.code, code, topic.title + ' code');
		const grids = [];
		for (const block of body.split(/\n\s*\n/).map(b => b.trim()).filter(Boolean)) {
			if (block.startsWith('|')) {
				const rows = block.split('\n');
				assert.match(rows[1], /^\|[ |:-]+$/);
				grids.push([rows[0], ...rows.slice(2)].map((line, i) => line.slice(1, -1).split('|')
					.map(cell => [i === 0 ? 'TH' : 'TD', plain(cell)])));
			} else {
				if (!rendered.text.includes(plain(block).replace(/\s+/g, ' '))) missingText.add(topic.title);
			}
		}
		assert.deepEqual(rendered.tables, grids, topic.title + ' tables');
		samples += code.length;
		tables += grids.length;
	}
	assert(tables && samples);
	console.log('Verified', topics.length, 'guide routes,', tables, 'tables and', samples, 'code samples');

	// Exercise the actual links in reverse order, including links below the scroll area.
	for (let i = topics.length - 2; i >= 0; --i) {
		await links.nth(i).click();
		await current(topics[i]);
		assert.equal(page.url(), base + '/' + pathFor(topics[i]));
	}
	await page.goBack();
	await current(topics[1]);
	await page.goForward();
	await current(topics[0]);
	const url = page.url();
	for (const query of ['WAYPOINTS  grid:number', 'SkillCaps.txt', 'quest.npc', 'currency_delivery', 'no-guide-result-937163']) {
		const expected = topics.filter(t => query.toLowerCase().split(/\s+/).every(term =>
			(t.title + ' ' + t.body).toLowerCase().includes(term)));
		await search.fill(query);
		assert.deepEqual(await links.allInnerTexts(), expected.map(t => t.title));
		if (expected.length) await current(expected[0]);
		else {
			assert.equal(await article.count(), 0);
			await main.getByText('No matching topics.', { exact: true }).waitFor();
		}
		assert.equal(page.url(), url);
	}
	await search.fill('');
	await current(topics[0]);
	assert.equal(await links.count(), topics.length);
	assert.deepEqual(errors, []);
	assert.deepEqual(unexpected, []);
	assert.deepEqual([...missingText], [], 'Guide text differs from the source manual. Check the build and these topics.');
	console.log('Verified topic navigation, browser history, local search and no API or write requests');
} finally {
	await browser.close();
}
