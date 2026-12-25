// Point the packaged walk mock at loopback port 33108. Use an H.264-capable Chromium.
// node utils/control/smoke/compare_clips.mjs BETA_SOURCE PREVIEW_ASSETS_DIRECTORY
import assert from 'node:assert/strict';
import { readFileSync, readdirSync } from 'node:fs';
import { createRequire } from 'node:module';
import { basename, resolve } from 'node:path';

const [source, assets] = process.argv.slice(2);
assert(source && assets, 'Supply beta source and the extracted assets directory');
const base = 'http://127.0.0.1:33108';
const { chromium } = createRequire(import.meta.url)(process.env.PLAYWRIGHT_CORE || 'playwright-core');
const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
try {
	const page = await browser.newPage();
	await page.route('**/*', route => new URL(route.request().url()).origin === base ? route.continue() : route.abort());
	await page.goto(base);
	assert(await page.evaluate(() => !!document.createElement('video').canPlayType('video/mp4; codecs="avc1.42E01E"')),
		'Choose an H.264-capable browser with CHROMIUM_PATH');
	await page.fill('input[autocomplete=username]', 'owner1');
	await page.fill('input[type=password]', 'pw');
	await page.click('button:has-text("Log in")');
	await page.fill('input[autocomplete=one-time-code]', '123456');
	await page.click('button:has-text("Continue")');
	await page.waitForSelector('td:has-text("qeynos")');
	await page.goto(base + '/#/asset-viewer?kind=player');
	const main = page.locator('main');
	const files = main.getByLabel('Preview files');
	await files.waitFor();
	const requests = [];
	page.on('request', r => { if (!r.url().startsWith('blob:')) requests.push(r.method()); });
	for (const [kind, folder, manifest] of [
		['player', 'player-animations', 'player-animations'],
		['emitter', 'emitters', 'emitters'],
		['spell', 'spell_animations', 'spell-animations-map'],
	]) {
		const entries = JSON.parse(readFileSync(resolve(source, 'internal/http/staticmaps', manifest + '.json'), 'utf8'));
		const names = entries[0].contents.map(entry => basename(entry.name)).sort();
		const path = resolve(assets, folder);
		assert.deepEqual(readdirSync(path).filter(name => /^\d+\.mp4$/.test(name)).sort(), names);
		assert(names.every(name => /^\d+\.mp4$/.test(name)));
		names.sort((a, b) => parseInt(a, 10) - parseInt(b, 10));
		await main.getByLabel('Preview type').selectOption(kind);
		await files.setInputFiles(names.map(name => resolve(path, name)));
		await main.getByText('1–12 of ' + names.length + ' · 0 skipped').waitFor();
		if (kind === 'spell') {
			await main.getByLabel('Spell name map').setInputFiles(resolve(source, 'internal/http/staticmaps/spell-icon-anim-name-map.json'));
			await main.getByText(/animation IDs mapped/).waitFor();
			await main.getByLabel('Nimbuses only').check();
			await main.getByText('1–12 of 146 · 0 skipped').waitFor();
			await main.getByLabel('Nimbuses only').uncheck();
		}
		for (let i = 0; i < names.length; i += 12) {
			const group = names.slice(i, i + 12);
			const buttons = main.locator('button[aria-label^="Open "][aria-label$=".mp4"]');
			await buttons.first().scrollIntoViewIfNeeded();
			assert.deepEqual(await buttons.evaluateAll(nodes => nodes.map(n => n.ariaLabel.slice(5))), group);
			for (const button of await buttons.all()) {
				await button.scrollIntoViewIfNeeded();
				await button.evaluate(async el => {
					const deadline = performance.now() + 6000;
					while (performance.now() < deadline) {
						const video = el.querySelector('video');
						if (video && video.readyState >= 2 && video.videoWidth && !video.paused && !video.seeking &&
							video.currentTime > 0 && video.muted && video.loop && video.currentSrc.startsWith('blob:')) return;
						if (el.innerText.includes('Preview unavailable')) break;
						await new Promise(resolve => setTimeout(resolve, 40));
					}
					throw new Error('Playback failed for ' + el.ariaLabel);
				});
			}
			if (!i) {
				await buttons.first().click();
				const dialog = main.getByRole('dialog');
				await dialog.locator('video[controls]').waitFor();
				await dialog.getByRole('button', { name: 'Close', exact: true }).click();
			}
			if (i + 12 < names.length) await main.getByRole('button', { name: 'Next', exact: true }).click();
		}
		console.log(kind, names.length, 'ordered clips played');
	}
	assert.deepEqual(requests, []);
} finally {
	await browser.close();
}
