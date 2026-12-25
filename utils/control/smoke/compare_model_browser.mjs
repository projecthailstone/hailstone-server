// node utils/control/smoke/compare_model_browser.mjs BETA_SOURCE ASSETS_DIRECTORY
// Start the packaged walk mock at 127.0.0.1:33108 first. Use authorized local
// media only. No beta code or styles are loaded, and no images are written.
import assert from 'node:assert/strict';
import { existsSync, readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { join, resolve } from 'node:path';

const [beta, assets] = process.argv.slice(2);
assert(beta && assets && process.argv.length === 4, 'Supply the beta source and the directory containing sprites/');
const sprites = resolve(assets, existsSync(join(assets, 'sprites')) ? 'sprites' : '.');
const base = 'http://127.0.0.1:33108';
const { chromium } = createRequire(import.meta.url)(process.env.PLAYWRIGHT_CORE || 'playwright-core');

function sheet(stem, kind) {
	const manifest = kind === 'race' ? 'npc-models-map' : 'objects-map';
	const source = readFileSync(join(beta, 'internal/http/staticmaps', manifest + '.json'), 'utf8');
	const expected = JSON.parse(source)[0].contents.map(entry => entry.name.split('/').at(-1));
	const css = join(sprites, stem + '.css');
	const png = join(sprites, stem + '.png');
	const names = new Set();
	const cells = readFileSync(css, 'utf8').trim().split(/\r?\n/).map(line => {
		const match = /^\.(object|race-models)-ctn-([0-9]+(?:-[0-9]+)*)(-sm)?\s*\{.*? -(\d+)px -(\d+)px; height: (\d+)px; width: (\d+)px;/.exec(line);
		assert(match, 'Unexpected sprite selector for ' + stem);
		const [, prefix, numbers, small, x, y, h, w] = match;
		assert.equal(prefix, kind === 'item' ? 'object' : 'race-models');
		assert.equal(!!small, stem.endsWith('-sm'));
		const key = numbers.split('-').map(Number);
		assert.equal(key.length, kind === 'item' ? 1 : 4);
		const name = 'CTN_' + key.join('_') + '.png';
		assert(!names.has(name), 'Duplicate selector for ' + name);
		names.add(name);
		return { name, key, x: Number(x), y: Number(y), w: Number(w), h: Number(h) };
	});
	assert.equal(cells.length, expected.length);
	assert(expected.every(name => names.has(name)), 'Sprite selectors do not match ' + manifest);
	const sorted = [...cells].sort((a, b) => {
		for (let i = 0; i < a.key.length; i++) if (a.key[i] !== b.key[i]) return a.key[i] - b.key[i];
		return 0;
	});
	return { css, png, cells, sorted };
}

// Build an independent expected image from the source sheet and CSS coordinates.
// Compare RGBA inside the browser so no pixel data leaves the page.
async function checkCanvas(canvas, cell) {
	await canvas.waitFor();
	const result = await canvas.evaluate(async (el, { x, y, w, h }) => {
		const image = window.referenceSheet;
		if (!w || !h || x + w > image.width || y + h > image.height) return { bounds: false };
		const ref = document.createElement('canvas');
		ref.width = el.width;
		ref.height = el.height;
		const ctx = ref.getContext('2d');
		const scale = Math.min(ref.width / w, ref.height / h);
		const crop = await createImageBitmap(image, x, y, w, h);
		ctx.drawImage(crop, (ref.width - w * scale) / 2, (ref.height - h * scale) / 2, w * scale, h * scale);
		crop.close();
		const expected = ctx.getImageData(0, 0, ref.width, ref.height).data;
		const painted = expected.some((value, i) => i % 4 === 3 && value > 0);
		const actual = el.getContext('2d');
		for (let tries = 0; tries < 90; tries++) {
			if (el.dataset.failed) break;
			const pixels = actual.getImageData(0, 0, el.width, el.height).data;
			if (pixels.every((value, index) => value === expected[index])) return { bounds: true, equal: true, painted };
			await new Promise(resolve => requestAnimationFrame(resolve));
		}
		return { bounds: true, equal: false, painted };
	}, cell);
	assert(result.bounds, 'Out of bounds crop ' + cell.name);
	assert(result.equal, 'Unexpected preview pixels for ' + cell.name);
	return result.painted;
}

const browser = await chromium.launch({ headless: true });
try {
	const page = await browser.newPage();
	await page.route('**/*', route => new URL(route.request().url()).origin === base ? route.continue() : route.abort());
	await page.goto(base);
	await page.fill('input[autocomplete=username]', 'owner1');
	await page.fill('input[type=password]', 'pw');
	await page.click('button:has-text("Log in")');
	await page.fill('input[autocomplete=one-time-code]', '123456');
	await page.click('button:has-text("Continue")');
	await page.waitForSelector('td:has-text("qeynos")');
	await page.goto(base + '/#/asset-viewer');
	const main = page.locator('main');
	const mode = main.getByRole('combobox', { name: 'Preview type' });
	const files = main.getByLabel('Model sprite files', { exact: true });
	const filter = main.getByLabel('Filter previews', { exact: true });
	const cards = main.locator('button[aria-label^="Open CTN_"]');
	const open = name => main.getByRole('button', { name: 'Open ' + name, exact: true });
	const dialog = main.getByRole('dialog', { name: 'Asset preview' });
	await mode.waitFor();
	let requests = 0;
	page.on('request', () => requests++);
	const errors = [];
	page.on('pageerror', e => errors.push(e.message));
	// An independent file input supplies the reference PNG. The app may clear
	// its own file selection as soon as import starts.
	await page.evaluate(() => {
		const input = document.createElement('input');
		input.type = 'file';
		input.hidden = true;
		input.id = 'reference-sheet';
		document.body.append(input);
	});
	const reference = page.locator('#reference-sheet');
	for (const stem of ['objects', 'race-models', 'race-models-sm']) {
		const kind = stem === 'objects' ? 'item' : 'race';
		const { css, png, cells, sorted } = sheet(stem, kind);
		await mode.selectOption(kind);
		await reference.setInputFiles(png);
		await reference.evaluate(async input => {
			window.referenceSheet = await createImageBitmap(input.files[0]);
			input.value = '';
		});
		await files.setInputFiles([css, png]);
		await main.getByText('1–12 of ' + cells.length + ' · 0 skipped', { exact: true }).waitFor();
		const labels = () => cards.evaluateAll(buttons => buttons.map(el => el.getAttribute('aria-label').slice(5)));
		assert.deepEqual(await labels(), sorted.slice(0, 12).map(cell => cell.name));
		await main.getByRole('button', { name: 'Next', exact: true }).click();
		assert.deepEqual(await labels(), sorted.slice(12, 24).map(cell => cell.name));
		await main.getByRole('button', { name: 'Previous', exact: true }).click();
		const samples = cells.filter(cell => Math.min(cell.w, cell.h) >= 12);
		assert(samples.length > 12);
		let painted = 0;
		for (let i = 0; i <= 12; i++) {
			const cell = samples[Math.floor(i * (samples.length - 1) / 12)];
			await filter.fill(cell.name);
			const card = open(cell.name);
			await card.waitFor();
			assert.equal(await cards.count(), 1);
			if (await checkCanvas(card.locator('canvas'), cell)) painted++;
			if (i % 6 === 0) {
				await card.click();
				await checkCanvas(dialog.locator('canvas'), cell);
				await dialog.getByRole('button', { name: 'Close' }).click();
			}
		}
		assert(painted >= 10, 'Insufficient nonempty samples for ' + stem);
		await main.getByRole('button', { name: 'Clear files', exact: true }).click();
		assert.equal(await cards.count(), 0);
		await page.evaluate(() => { window.referenceSheet.close(); delete window.referenceSheet; });
		console.log(stem, cells.length, 'gallery entries, 13 thumbnails and 3 enlarged previews verified');
	}
	assert.deepEqual(errors, []);
	assert.equal(requests, 0, 'Opening model sheets must not make network requests');
} finally {
	await browser.close();
}
