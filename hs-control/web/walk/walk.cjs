// A headless browser walk of the built GUI against mock.mjs (no hs-control, no database): login with TOTP, no cookie
// and sessionStorage only, the socket's ticket and subscribe, Status with a live event, Quests, the editor under the
// real CSP (CodeMirror in a shadow root), the debounced check, a 409 into the merge view, save, a test job streamed
// over the socket, history, a submitted change set rejected with a note, Audit and verify, a token shown once,
// Account, logout closing the socket, and no CSP violation in the console. Slice M8: Content (sections, search, the
// row form checked as you type, references, a new draft in the header), the change set's diff, a conflict at validate
// resolved by "take theirs, reapply mine" (a rebase put), publish, Policy (an edit into a new draft, the client form's
// diff, an unknown key's warning), the spells buff note, and Admins (a new account's temporary password, a role
// change). Slice M9: Quest data (the list, a bad new name refused), Captain_Tillin's conversation editor (the hail reply
// edited with a {link:...}, the byte counter, the dead link found and then answered by a new say rule with a say
// action), the Links and JSON tabs, a 409 on save into the conflict view, "keep mine, based on theirs", and publish.
// Not part of the build: it needs
// playwright-core and its headless Chromium, which are not vendored.
//
//   node hs-control/web/walk/mock.mjs build/bin/hs-control-web 3105 &
//   PLAYWRIGHT_CORE=/path/to/node_modules/playwright-core WALK_SHOTS=/tmp/shots node hs-control/web/walk/walk.cjs
const { chromium } = require(process.env.PLAYWRIGHT_CORE || 'playwright-core');
const BASE = process.env.WALK_URL || 'http://127.0.0.1:3105';
const SHOTS = process.env.WALK_SHOTS || require('node:os').tmpdir();
// A busy build machine can take longer to render the editor. This only changes
// browser waits, never the server deadlines or the expected results.
const waitScale = Math.max(1, Number(process.env.WALK_WAIT_SCALE) || 1);
const results = [];
const ok = (name, cond, extra = '') => { results.push(`${cond ? 'PASS' : 'FAIL'} ${name}${extra ? ' — ' + extra : ''}`); };
async function checkEmoteGroups(page) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const field = name => main.getByLabel(name, { exact: true });
	const list = url => url.pathname === '/api/v1/content/npc_emotes';
	const groupQueries = [];
	const record = request => {
		const url = new URL(request.url());
		if (url.pathname === '/api/v1/emote-groups') groupQueries.push(Object.fromEntries(url.searchParams));
	};
	page.on('request', record);
	await page.goto(BASE + '/#/content/npc_emotes?emoteid=42&event_=4&type=0');
	await main.locator('a:has-text("id=31")').waitFor();
	const lines = await main.locator('tbody').innerText();
	ok('emote filters include Say (zero) and show named events', lines.includes('Hailed') && lines.includes('Say') && !lines.includes('Over here'));
	await field('Delivery').selectOption('');
	await button('Search').click();
	await button('More').waitFor();
	await field('Group ID').fill('43');
	ok('a draft emote group cannot reuse the previous cursor', await button('More').isDisabled());
	await field('Group ID').fill('42');
	await field('search').fill('Over');
	let release;
	const gate = new Promise(resolve => { release = resolve; });
	await page.route(list, async route => { await gate; await route.continue(); }, { times: 1 });
	const started = page.waitForRequest(req => list(new URL(req.url())));
	await button('Search').click();
	await started;
	await field('search').fill('Hello');
	release();
	await main.getByText('Choose Search to apply the new filters.').waitFor();
	ok('editing a pending emote query discards late rows and URL changes',
		!(await main.locator('tbody').innerText()).includes('Over here') && !page.url().includes('q=Over') && await button('More').isDisabled());
	await field('Delivery').selectOption('0');
	await button('Reset filters').click();
	await main.locator('button[type=submit]:enabled').waitFor();
	ok('emote reset clears all four inputs and the cursor scope', !(await field('search').inputValue()) &&
		!(await field('Group ID').inputValue()) && !(await field('Delivery').inputValue()) && !(await field('Event').inputValue()) &&
		!page.url().split('#')[1].includes('?') && await button('More').isEnabled());
	await button('More').click();
	await main.locator('a:has-text("id=32")').waitFor();
	ok('the applied emote cursor appends the sibling delivery', await main.locator('tbody tr').count() === 2);
	await main.locator('a:has-text("id=31")').click();
	const inspect = button('Check published group 42');
	await inspect.waitFor();
	ok('opening an emote does not fetch the group automatically', groupQueries.length === 0);
	await inspect.click();
	const group = main.getByRole('region', { name: 'Published group 42' });
	const guard = group.getByRole('link', { name: /^#7 a_guard/ });
	await guard.waitFor();
	await group.getByText(/Over here!/).waitFor();
	const [path, params] = (await guard.getAttribute('href')).split('?');
	const summary = await group.innerText();
	ok('shared group lists published sibling lines, NPC totals and spawn zones',
		summary.includes('Over here!') && summary.includes('NPCs using this group (26)') && summary.includes('east, west') &&
		summary.includes('No spawn zones') && await button('Previous NPCs').isDisabled());
	ok('the spawn summary links to the exact NPC type', path === '#/content/npc_types/row' &&
		new URLSearchParams(params).get('key') === '{"id":"7"}');
	await button('Next NPCs').click();
	await group.getByRole('link', { name: '#125 fixture_sentry_25' }).waitFor();
	ok('the second NPC page replaces the first and shows its zones',
		!await guard.count() && (await group.innerText()).includes('north') && await button('Next NPCs').isDisabled());
	await button('Previous NPCs').click();
	await guard.waitFor();
	ok('NPC pages stay on the selected published group', groupQueries.every(q => q.group === '42') &&
		groupQueries.map(q => q.offset).join() === '0,25,0');
	page.off('request', record);
	const failSummary = status => page.route(url => url.pathname === '/api/v1/emote-groups',
		route => route.fulfill({ status, json: { error: { code: 'unavailable', message: 'Spawn zones unavailable' } } }),
		{ times: 1 });
	await failSummary(404);
	await inspect.click();
	await group.getByText(/Spawn zones unavailable on this controller/).waitFor();
	ok('older controllers give a limited NPC list without claiming missing spawn points',
		await guard.isVisible() && !(await group.innerText()).includes('No spawn zones') &&
		await group.getByRole('link', { name: 'NPCs using this group' }).getAttribute('href') === '#/content/npc_types?emoteid=42');
	await failSummary(503);
	await inspect.click();
	await button('Retry NPCs').waitFor();
	await group.getByText(/Over here!/).waitFor();
	ok('an unavailable summary keeps published lines and hides old NPCs', !await guard.count() &&
		await group.getByRole('link', { name: 'Published lines' }).getAttribute('href') === '#/content/npc_emotes?emoteid=42');
	await button('Retry NPCs').click();
	await guard.waitFor();
	ok('retry recovers published zones', (await group.innerText()).includes('east, west'));
}
async function checkEmoteIds(page) {
	const suggest = page.getByRole('button', { name: 'Suggest IDs', exact: true });
	const suggestion = url => url.pathname === '/api/v1/emote-ids';
	const requests = [];
	const collect = req => {
		if (suggestion(new URL(req.url())) || (req.method() === 'PUT' && req.url().endsWith('/rows'))) requests.push(req);
	};
	page.on('request', collect);
	ok('published emote edits cannot request new IDs', !await suggest.count());
	await page.click('button:has-text("Copy as a new row")');
	await page.waitForSelector('h1:has-text("new row")');
	await suggest.waitFor();
	ok('copy keeps the group and needs a new line ID', await page.inputValue('#f-emoteid') === '42' &&
		await page.inputValue('#f-id') === '' && await page.isDisabled('button:has-text("Save to")') && !requests.length);
	await suggest.click();
	await page.waitForFunction(() => document.querySelector('#f-id')?.value === '33');
	ok('copy suggestions keep the published group', await page.inputValue('#f-emoteid') === '42' && await suggest.isDisabled());

	await page.goto(BASE + '/#/content/npc_emotes/row?new=1');
	await page.waitForFunction(() => document.querySelector('#f-emoteid')?.value === '');
	ok('new emote suggestions are opt-in', await page.inputValue('#f-id') === '' && requests.length === 1);
	await suggest.click();
	await page.waitForFunction(() => document.querySelector('#f-emoteid')?.value === '71');
	ok('new rows skip group IDs assigned to NPCs without published lines', await page.inputValue('#f-id') === '33' &&
		await page.inputValue('#f-type') === '0' && await page.inputValue('#f-event_') === '1');
	await page.fill('#f-id', '');
	await page.fill('#f-emoteid', '');
	let release;
	const gate = new Promise(resolve => { release = resolve; });
	await page.route(suggestion, async route => { await gate; await route.continue(); }, { times: 1 });
	const started = page.waitForRequest(req => suggestion(new URL(req.url())));
	await suggest.click();
	const pending = await started;
	await page.fill('#f-id', '777');
	const finished = page.waitForEvent('requestfinished', req => req === pending);
	release();
	await finished;
	await page.evaluate(() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve))));
	ok('typing a line ID discards a pending suggestion', await page.inputValue('#f-id') === '777' &&
		await page.inputValue('#f-emoteid') === '');
	await page.route(suggestion, route => route.fulfill({ json: { id: '33', emoteid: '' } }), { times: 1 });
	await suggest.click();
	await page.getByText('No available group ID.').waitFor();
	ok('exhausted group IDs stay blank and leave the typed line ID alone',
		await page.inputValue('#f-id') === '777' && await page.inputValue('#f-emoteid') === '');
	await suggest.click();
	await page.waitForFunction(() => document.querySelector('#f-emoteid')?.value === '71');
	ok('retry fills only the missing group', await page.inputValue('#f-id') === '777' && await suggest.isDisabled());
	page.off('request', collect);
	ok('suggestions only read published IDs without reserving draft rows', requests.length === 5 &&
		requests.every(req => req.method() === 'GET' && !new URL(req.url()).search));
}
async function checkClientImport(page, spell) {
	const review = page.getByRole('region', { name: 'Review client file' });
	const input = review.getByLabel('Local client file', { exact: true });
	const apply = review.getByRole('button', { name: 'Apply to form' });
	const name = spell ? 'spells_us.txt' : 'dbstr_us.txt';
	const choose = text => input.setInputFiles({ name, mimeType: 'text/plain', buffer: Buffer.from(text) });
	const requests = [];
	const track = req => requests.push(req);
	await input.waitFor();
	page.on('request', track);
	if (!spell) {
		for (const [text, message] of [
			['701^0^Other type^0\n', /No matching row/],
			['701^6^Missing trailer^7\n', /Invalid trailer/],
			['701^6^First^0\n701^6^Second^0\n', /Duplicate row/],
		]) {
			await choose(text);
			await review.getByRole('alert').filter({ hasText: message }).waitFor();
			ok('client import rejects ' + message.source.toLowerCase() + ' without changing the row',
				(!await apply.count() || await apply.isDisabled()) && await page.inputValue('#f-value') === 'Winter shield\nAbsorbs damage.');
		}
	}
	const value = spell ? 'Cedar shield' : 'Winter lantern · café';
	await choose(spell ? '20^Other spell^11\n3^Cedar shield^25\n' :
		'701^0^Other type^0\r\n702^6^Other ID^0\r\n701^6^Winter lantern · café^0\r\n');
	await review.getByRole('cell', { name: value, exact: true }).waitFor();
	const field = spell ? '#f-name' : '#f-value';
	const original = spell ? 'Control Test Spell' : 'Winter shield\nAbsorbs damage.';
	ok(name + ' previews only the matching row before changing the form',
		await page.inputValue(field) === original && await review.locator('tbody tr').count() === (spell ? 2 : 1) &&
		!(await review.innerText()).includes('Other type'));
	if (!spell) await page.screenshot({ path: SHOTS + '/client-import.png', fullPage: true });
	await apply.click();
	ok(name + ' applies matching fields without overwriting the key or writing a draft',
		!await review.count() && await page.inputValue(field) === value && await page.inputValue('#f-id') === (spell ? '3' : '701') &&
		(spell ? await page.inputValue('#f-buffduration') === '25' : await page.inputValue('#f-type') === '6') &&
		requests.length > 0 && requests.every(req => req.method() === 'GET' && req.url() === BASE + '/api/v1/client-file-columns'));
	page.off('request', track);
}
async function checkFlagDirectory(page, publish, cancel) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', {name,exact:true});
	const field = label => main.getByLabel(label);
	const usage = main.getByRole('region',{name:'Flag usage'});
	const status = field('Flag status');
	const action = field('Reference action');
	const writes = [];
	const record = req => {
		if (req.method() === 'POST' && req.url().endsWith('/api/v1/flags')) writes.push(req.postDataJSON());
	};
	await page.goto(BASE + '/#/flags');
	await main.getByText('2 matching flags · Page 1').waitFor();
	await status.selectOption('0');
	await button('Search').click();
	await main.getByText('1 matching flag · Page 1').waitFor();
	ok('Disabled filter preserves both global counts', await button('Open #52').isVisible() &&
		!await button('Open #51').count() && await main.getByText('All flags · 1 enabled · 1 disabled').isVisible());
	await status.selectOption('1');
	await field('Search definitions').fill('Snowfall');
	await button('Search').click();
	await main.getByText('0 matching flags · Page 1').waitFor();
	ok('Flag status intersects notes search', !await button('Open #52').count());
	await button('Reset filters').click();
	await button('Open #51').click();
	await usage.getByText('2 affected tables · 2 require enabled · 1 require disabled').waitFor();
	await field('Reference filter').selectOption('content_flags_disabled');
	ok('Flag usage filters samples without changing totals', await usage.locator('li').count() === 1 &&
		(await usage.locator('li').innerText()).includes('doors.content_flags_disabled · 1 · Sample keys 802'));
	await button('Copy token').click();
	await main.getByText(/Token copied\.|Clipboard unavailable.*frost_gate/).waitFor();
	if (!publish) {
		ok('Reader can inspect references without definition or reference changes', !await action.count() &&
			!await button('Copy flag').count() && !await button('Save flag').count() && await page.isDisabled('#f-enabled'));
		return;
	}
	page.on('request',record);
	await page.uncheck('#f-enabled');
	ok('Dirty definition blocks concurrent reference changes and copies', await action.isDisabled() && await button('Copy flag').isDisabled());
	await button('Reset flag').click();
	await button('Copy flag').click();
	ok('Copy keeps only flag notes and status', !await page.inputValue('#f-flag_name') &&
		await page.inputValue('#f-notes') === 'Winter spawns' && await page.isChecked('#f-enabled') && !await usage.count());
	await button('Close editor').click();

	const usageURL = url => url.pathname === '/api/v1/flags' && url.searchParams.get('action') === 'usage';
	const alterUsage = overrides => page.route(usageURL,async route => {
		const response = await route.fetch();
		await route.fulfill({response,json:{...await response.json(),...overrides}});
	},{times:1});
	await alterUsage({writable:false});
	await button('Open #51').click();
	await usage.getByText(/unavailable for this configuration/).waitFor();
	ok('Non-writable usage hides direct reference actions', !await action.count());
	await button('Close editor').click();

	const prepareRename = async () => {
		await button('Open #51').click();
		await action.selectOption('rename');
		await field('New flag token').fill('winter_gate');
		await field('Reference reason').fill('Update winter references');
		await field('Confirm flag token').fill('frost_gate');
	};
	await alterUsage({snapshot:'expired'});
	await prepareRename();
	cancel();
	await button('Rename flag').click();
	ok('Cancelling reference rename leaves changes unsent', !writes.length && await button('Rename flag').isEnabled());
	await button('Rename flag').click();
	await usage.getByRole('alert').filter({hasText:'Refresh the flag before retrying.'}).waitFor();
	ok('Stale usage requires a new review', writes.length === 1 && writes[0].snapshot === 'expired' &&
		await action.isDisabled() && await button('Rename flag').isDisabled());
	await button('Close editor').click();
	await prepareRename();
	await field('Reference filter').selectOption('content_flags');
	await button('Rename flag').click();
	await main.getByText('winter_gate',{exact:true}).waitFor();
	const rename = writes[1];
	ok('Rename includes the saved definition, new token, fresh snapshot and independent reason',
		rename.action === 'rename' && rename.before.flag_name === 'frost_gate' && rename.row.flag_name === 'winter_gate' &&
		rename.snapshot === 'usage-51-1' && rename.reason === 'Update winter references');
	await button('Open #51').click();
	await action.selectOption('replace');
	await button('Search replacements').click();
	const replacement = field('Replacement flag');
	await replacement.selectOption('52');
	ok('Source cannot be selected as replacement', !await replacement.locator('option[value="51"]').count());
	await field('Find replacement').fill('snow_gate');
	ok('Changing the replacement search clears the selection', !await replacement.count());
	await button('Search replacements').click();
	await replacement.selectOption('52');
	await field('Confirm flag token').fill('frost_gate');
	await field('Reference reason').fill('Switch winter references');
	ok('Replacement rejects the old source token', await button('Replace references').isDisabled());
	await field('Confirm flag token').fill('winter_gate');
	await button('Replace references').click();
	await button('Open #51').click();
	await usage.getByText('No references found.').waitFor();
	ok('Replacement keeps both definitions and validates the target', writes[2].action === 'replace' &&
		writes[2].replacement.id === '52' && writes[2].replacement.flag_name === 'snow_gate' &&
		writes[2].snapshot === 'usage-51-2' && await page.inputValue('#f-flag_name') === 'winter_gate');
	await button('Close editor').click();
	await button('Open #52').click();
	await usage.getByText('2 affected tables · 2 require enabled · 1 require disabled').waitFor();
	await action.selectOption('remove');
	await field('Confirm flag token').fill('snow_gate');
	ok('Removing references requires its own reason', await button('Remove references').isDisabled());
	await field('Reference reason').fill('Retire winter references');
	await button('Remove references').click();
	await button('Open #52').click();
	await usage.getByText('No references found.').waitFor();
	ok('Removing references retains the flag and sends no delete or reload', writes.length === 4 &&
		writes[3].action === 'remove' && writes[3].snapshot === 'usage-52-3' && await page.inputValue('#f-flag_name') === 'snow_gate');
	await button('Close editor').click();
	page.off('request',record);
}
async function checkTitleDirectory(page, editor, cancel) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact:true });
	const category = main.getByLabel('Title category');
	const classes = main.getByLabel('Filter by class');
	const skill = main.getByLabel('Filter by skill');
	const open = id => button('Open #' + id);
	const field = key => main.locator('#f-' + key);
	const queries = [], writes = [];
	// The walkthrough shares one mock login. Simulate the reader's restricted server response.
	const endpoint = url => url.pathname === '/api/v1/titles';
	if (!editor) await page.route(endpoint, route => {
		const url = new URL(route.request().url());
		url.searchParams.set('mockReader','1');
		return route.continue({ url:url.href });
	});
	const record = req => {
		const url = new URL(req.url());
		if (url.pathname !== '/api/v1/titles') return;
		if (req.method() === 'POST') writes.push(req.postDataJSON());
		else if (!url.searchParams.get('action')) queries.push(url.searchParams);
	};
	page.on('request', record);
	try {
		await page.goto(BASE + '/#/titles');
		await main.getByText('52 matching titles · Page 1').waitFor();
		const linked = main.locator('tbody tr').filter({ hasText:'Baker' });
		const requirements = await linked.innerText();
		ok('Title requirements resolve items and only expose character names to player readers',
			requirements.includes('Flour') && requirements.includes('1H Blunt') && requirements.includes('Wren') === editor);
		const search = main.getByLabel('Search definitions');
		await search.fill('Wren');
		await button('Search').click();
		await main.getByText(editor ? '1 matching title · Page 1' : '0 matching titles · Page 1').waitFor();
		ok('Only player readers can search titles by character name', await open(42).isVisible() === editor);
		await search.fill('Flour');
		const itemSearch = page.waitForResponse(response => {
			const url = new URL(response.url());
			return endpoint(url) && url.searchParams.get('q') === 'Flour';
		});
		await button('Search').click();
		await itemSearch;
		await main.getByText('1 matching title · Page 1').waitFor();
		ok('Title search resolves item names from content', await open(42).isVisible());
		await button('Reset filters').click();
		await main.getByText('52 matching titles · Page 1').waitFor();
		if (!editor) {
			await open(42).click();
			await field('item_id').waitFor();
			ok('Title reader can inspect links but cannot copy, edit or grant titles',
				!(await main.innerText()).includes('Wren') && await field('existing-set').isDisabled() &&
				!await button('Copy title').count() && !await button('Clear character').count() && !writes.length);
			await button('Close editor').click();
			return;
		}
		await button('Next').click();
		await open(148).waitFor();
		ok('Title directory pages by fifty with the unfiltered total', queries.at(-1).get('offset') === '50' &&
			await main.locator('tbody tr').count() === 2 && !await open(41).count());
		await category.selectOption('linked');
		ok('Edited title filters block paging through older results', await button('Previous').isDisabled());
		await classes.selectOption('1');
		await skill.selectOption('0');
		await button('Search').click();
		await open(42).waitFor();
		const request = queries.at(-1);
		ok('Linked titles take precedence over progression and preserve skill zero',
			request.get('class') === '1' && request.get('skill_id') === '0' && request.get('category') === 'linked' &&
			!await open(43).count() && await main.getByText('1 matching title · Page 1').isVisible());
		await open(42).click();
		for (const label of ['Clear item','Clear character','Clear set']) await button(label).click();
		ok('Clearing title links uses distinct unset values and prevents copying dirty rows',
			await field('item_id').inputValue() === '-1' && await field('char_id').inputValue() === '-1' &&
			await field('title_set').inputValue() === '0' && await button('Copy title').isDisabled());
		await button('Reset title').click();
		ok('Title reset restores saved links and counts the original only once', await field('item_id').inputValue() === '501' &&
			await field('char_id').inputValue() === '12' && await main.getByText('2 titles in this set after saving.').isVisible());
		await button('Close editor').click();
		await category.selectOption('progression');
		await button('Search').click();
		await open(43).click();
		await button('Clear skill').click();
		await button('Clear AA').click();
		ok('Title progression controls clear skill and AA bounds together', (await Promise.all(
			['skill_id','min_skill_value','max_skill_value','min_aa_points','max_aa_points'].map(key => field(key).inputValue())
		)).every(value => value === '-1') && await field('class').inputValue() === '1');
		await button('Reset title').click();
		cancel();
		await button('Copy title').click();
		ok('Declining title copy preserves the source', await button('Copy title').isVisible() && !writes.length);
		await button('Copy title').click();
		await main.getByText(/Copy of title #43/).waitFor();
		await field('existing-set').selectOption('6');
		ok('Title copy retains requirements and counts sets outside the filtered page',
			await main.getByText('2 titles in this set after saving.').isVisible() &&
			await field('skill_id').inputValue() === '0' && await field('min_aa_points').inputValue() === '3' &&
			await button('Save title').isDisabled() && !writes.length);
		await field('prefix').fill('Skilled copy');
		await main.locator('#definition-reason').fill('Test title copy');
		await button('Save title').click();
		await open(149).waitFor();
		const copy = writes[0];
		ok('Saving a copied title requests a new ID and leaves the source intact', writes.length === 1 && copy.action === 'save' &&
			copy.before === null && copy.row.id === '0' && copy.row.title_set === '6' && copy.row.prefix === 'Skilled copy' &&
			copy.row.min_skill_value === '5' && copy.row.max_skill_value === '50' && await open(43).isVisible());
		await button('Reset filters').click();
		await main.getByText('53 matching titles · Page 1').waitFor();
		await category.selectOption('special');
		await button('Search').click();
		await main.getByText('2 matching titles · Page 1').waitFor();
		ok('Special titles include status and set grants after linked and progression matches',
			await open(41).isVisible() && await open(44).isVisible() && !await open(42).count() && !await open(149).count());
		await button('Reset filters').click();
		await main.getByText('53 matching titles · Page 1').waitFor();
	} finally {
		page.off('request', record);
		if (!editor) await page.unroute(endpoint);
	}
}
async function checkAuraDirectory(page, access) {
	const main = page.locator('main');
	const group = main.getByLabel('Aura group', { exact:true });
	const query = main.getByLabel('search', { exact:true });
	const search = main.getByRole('button', { name:'Search', exact:true });
	const shield = main.getByRole('link', { name:/^type=20 ·/ });
	const trap = main.getByRole('link', { name:/^type=21 ·/ });
	const requests = [];
	const collect = request => {
		if (new URL(request.url()).pathname === '/api/v1/aura-directory') requests.push(request);
	};
	page.on('request', collect);
	try {
		await page.goto(BASE + '/#/content/auras');
		if (access === 'denied') {
			await main.getByText(/requires content\.read/i).waitFor();
			ok('Auras require content access before resolving linked spells', !requests.length);
			return;
		}
		await shield.waitFor();
		await group.selectOption('support');
		await search.click();
		await trap.waitFor({ state:'detached' });
		ok('Support auras include zero-valued friendly behavior', await shield.isVisible() && requests.length > 0);
		await group.selectOption('world');
		await query.fill('entry TRAP');
		await search.click();
		await trap.waitFor();
		ok('World aura search matches behavior names', !await shield.count());
		await group.selectOption('scripted');
		await search.click();
		await trap.waitFor({ state:'detached' });
		ok('Scripted aura filtering excludes world traps', !await shield.count());
		await group.selectOption('all');
		await query.fill('Control Test Spell');
		await search.click();
		ok('Aura filters stay local and never expose copy actions to readers', requests.length === 1 &&
			!await main.getByRole('link', { name:'Copy aura' }).count());
		await trap.click();
		await main.getByText(/Casting spell lacks Persistent Effect/).first().waitFor();
		ok('Aura readers see missing casting effects without save controls', await main.locator('#f-type').isDisabled() &&
			!await main.getByRole('button', { name:/^Save to/ }).count());
	} finally {
		page.off('request', collect);
	}
}
async function checkAuraIcons(page) {
	const main = page.locator('main');
	const icon = main.locator('#f-icon');
	await main.getByText(/Effect spell icon #701/).first().waitFor();
	ok('Aura visualization reflects the stored radius and pulse interval',
		await main.getByRole('img', { name:'Aura radius 25 units' }).isVisible() &&
		await main.getByRole('img', { name:'Cast interval 5 s' }).isVisible());
	await main.getByText('Choose spell icon', { exact:true }).click();
	const requests = [];
	const collect = request => requests.push(request);
	page.on('request', collect);
	try {
		const files = main.getByLabel('Spell icon files', { exact:true });
		const buffer = await redPng(page);
		await files.setInputFiles({ name:'item_1.png', mimeType:'image/png', buffer });
		await main.getByRole('alert').filter({ hasText:/numbered spell icon/ }).waitFor();
		ok('Wrong icon naming preserves the inherited icon', await icon.inputValue() === '-1');
		await files.setInputFiles({ name:'1.png', mimeType:'image/png', buffer });
		await main.getByRole('button', { name:'Use spell icon 1', exact:true }).click();
		const pixel = await main.locator('canvas[aria-label="Selected icon 1"]').evaluate(canvas =>
			Array.from(canvas.getContext('2d').getImageData(4, 4, 1, 1).data));
		ok('Aura icon selection uses a local PNG without uploading', await icon.inputValue() === '1' &&
			pixel.join() === '255,0,0,255' &&
			!requests.some(request => request.method() !== 'GET' || request.url().includes('1.png')));
		await main.getByRole('button', { name:'Use effect spell icon', exact:true }).click();
		ok('Resetting the aura icon restores effect inheritance', await icon.inputValue() === '-1');
	} finally {
		page.off('request', collect);
	}
	await main.locator('#f-spell_id').fill('20');
	await main.getByText(/Effect spell also triggers an aura/).first().waitFor();
	ok('Selecting a persistent effect warns about nested auras', await main.locator('#f-type').inputValue() === '20');
}
async function checkEvolutionDirectory(page, access) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const link = name => main.getByRole('link', { name, exact: true });
	const field = name => main.getByLabel(name, { exact: true });
	const pages = [], options = [], writes = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/content/items_evolving_details') pages.push(url.searchParams.get('after'));
		if (url.pathname === '/api/v1/evolution-options') options.push(url.searchParams.get('kind'));
		if (url.pathname.startsWith('/api/v1/changesets') && req.method() !== 'GET') writes.push(req);
	};
	page.on('request', collect);
	try {
		if (access === 'denied') {
			await page.goto(BASE + '/#/evolving-items?evoId=61');
			await main.getByText(/requires content.read/).waitFor();
			ok('Evolution browser checks content access before requesting chains', !pages.length && !options.length);
			return;
		}
		await page.goto(BASE + '/#/content/items');
		await link('Evolving items').click();
		await button('Preview #61').waitFor();
		await link('Level 1').waitFor();
		ok('Evolution directory follows cursors and links the stage by detail key',
			pages.join() === ',2' && await link('Level 1').getAttribute('href') === '#/content/items_evolving_details/row?key=' +
			encodeURIComponent(JSON.stringify({ id:'82' })));
		const search = field('Evolution or item');
		await search.fill('eMBer');
		ok('An item name selects the complete matching chain', await button('Preview #61').isVisible() &&
			await link('Level 1').isVisible() && await link('Level 2').isVisible() && !await button('Preview #62').count());
		await search.fill('61');
		await field('Evolution type').selectOption('2');
		ok('Evolution ID and progression type filter locally and preserve other levels',
			await link('Level 1').isVisible() && await link('Level 2').isVisible() && pages.length === 2);
		await field('Evolution type').selectOption('');
		await search.fill('');
		if (access === 'reader') {
			await button('Preview #62').click();
			ok('Evolution readers inspect published chains without draft actions', !await link('Add level').count() &&
				!await link('New evolution').count() && !await button('Preview #63').count() && !writes.length);
			const endPage = url => url.pathname === '/api/v1/content/items_evolving_details' && url.searchParams.get('after') === '2';
			await page.route(endPage, async route => {
				const result = await (await route.fetch()).json();
				const item = result.items[0];
				item.type = '3';
				item.sub_type = '1.65535';
				for (let i = 1; i <= 24; i++) {
					result.items.push({ ...item, key:{ id:String(83 + i) }, item_evo_id:String(62 + i) });
				}
				await route.fulfill({ json: result });
			}, { times:2 });
			await page.route(url => url.pathname === '/api/v1/evolution-options',
				route => route.fulfill({ status:503, json:{ message:'Unavailable' } }), { times:1 });
			await button('Refresh chains').click();
			await main.getByText(/Some names are unavailable/).waitFor();
			const stages = main.getByRole('table', { name:'Evolution stages' });
			ok('Missing race metadata keeps stored IDs visible', (await stages.innerText()).includes('#1, #65535'));
			await button('Refresh chains').click();
			await stages.getByText(/Human/).waitFor();
			ok('Refreshing resolves race names without dropping unlisted IDs',
				(await stages.innerText()).includes('Human (#1), #65535') && options.join() === 'race,race');
			await button('Next chains').click();
			await button('Preview #86').click();
			ok('Evolution chains page independently of server cursors', await button('Next chains').isDisabled() &&
				await main.getByRole('heading', { name:'Evolution #86', exact:true }).isVisible());
			await page.route(endPage, route => route.fulfill({ json: { items:[{key:{id:'81'},item_evo_id:'62'}], next:null } }), { times:1 });
			await button('Refresh chains').click();
			await main.getByText(/Stage selection changed/).waitFor();
			ok('Duplicate detail keys across pages hide the stale chain', !await stages.count() && !writes.length);
			return;
		}
		await search.fill('Flame');
		ok('New draft stages resolve item names for chain searches', await button('Preview #61').isVisible() &&
			await link('Flame Ring (#603)').isVisible() && !await button('Preview #63').count());
		await search.fill('');
		await button('Preview #61').click();
		await link('Level 3').waitFor();
		await main.getByText(/North Qeynos/).first().waitFor();
		ok('Evolution directory combines edited, added and deleted stages in the selected draft',
			!await button('Preview #62').count() && await button('Preview #63').isVisible() &&
			(await main.innerText()).includes('Raid EXP') && options.includes('zone'));
		await link('Add level').click();
		const stageValues = () => Promise.all(['id','item_evo_id','item_evolve_level','type','sub_type','required_amount']
			.map(key => main.locator('#f-' + key).inputValue()));
		ok('Next evolution level uses a fresh detail ID and copies the latest draft goal',
			(await stageValues()).join() === '86,61,4,4,1.2,40' && !(await main.locator('#f-item_id').inputValue()));
		await page.goto(BASE + '/#/evolving-items?evoId=63');
		await link('New evolution').click();
		ok('New evolution starts a distinct chain after draft IDs', (await stageValues()).join() === '86,64,1,1,0,1');
		await page.goto(BASE + '/#/content/items?q=Ice');
		await link('id=604').click();
		await button('Find evolution chain').click();
		await search.fill('Ash');
		await button('Use chain #61').click();
		ok('Item chain lookup changes only the evolution ID and stages nothing automatically',
			await main.locator('#f-evoid').inputValue() === '61' && await main.locator('#f-evomax').inputValue() === '1' &&
			await main.locator('#f-evolvinglevel').inputValue() === '1' && !writes.length);
	} finally {
		page.off('request', collect);
	}
}
async function checkContentStrings(page) {
	const list = BASE + '/#/content/db_str';
	const type = page.getByLabel('String type', { exact: true });
	const save = page.getByRole('button', { name: /^Save to/ });
	const open = async value => {
		await page.locator('main tbody tr').filter({ hasText: value }).locator('a[href*="/db_str/row"]').click();
		await page.waitForSelector('textarea#f-value');
	};
	const write = async (button = save) => {
		const request = page.waitForRequest(r => r.method() === 'PUT' && r.url().endsWith('/rows'));
		await button.click();
		return (await request).postDataJSON();
	};
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact:true });
	const query = main.getByLabel('search', { exact:true });
	const endpoint = url => url.pathname === '/api/v1/content/db_str';
	const searches = [];
	const collect = req => {
		const url = new URL(req.url());
		if (endpoint(url)) searches.push(url.searchParams);
	};
	page.on('request', collect);
	await page.goto(list + '?type=13');
	await main.getByText(/Showing 1–50 of 51 strings/).waitFor();
	ok('String browser starts on a bounded first page', await button('Previous strings').isDisabled() &&
		await main.locator('tbody tr').count() === 50 && searches.at(-1).get('limit') === '50');
	await button('Next strings').click();
	await main.getByText(/Showing 51–51 of 51 strings/).waitFor();
	ok('String cursor replaces the previous page and updates the URL', await main.locator('tbody tr').count() === 1 &&
		await button('Next strings').isDisabled() && searches.at(-1).get('after') === '50' && page.url().includes('page=2'));
	await open('Fixture class 50');
	await main.getByRole('link', { name:'db_str', exact:true }).click();
	await main.getByText(/Showing 51–51 of 51 strings/).waitFor();
	ok('String breadcrumb returns to the same category and page', await type.inputValue() === '13' &&
		searches.at(-1).get('after') === '50');
	await button('Previous strings').click();
	await main.getByText(/Showing 1–50 of 51 strings/).waitFor();
	await query.fill('Code');
	await button('Search').click();
	await main.getByText(/Showing 1–1 of 1 string/).waitFor();
	await button('Clear search').click();
	await main.getByText(/Showing 1–50 of 51 strings/).waitFor();
	ok('Clear search retains the selected string type', await type.inputValue() === '13' && !await query.inputValue());
	await type.selectOption('');
	await query.fill('701');
	await button('Search').click();
	await page.waitForSelector('td:has-text("Winter banner")');
	ok('string ID search includes separate types and excludes same digits in other values',
		searches.at(-1).get('id') === '701' && !searches.at(-1).get('q') && await page.locator('main tbody tr').count() === 2 &&
		(await page.innerText('main tbody')).includes('Winter shield'));
	await type.selectOption('6');
	await page.fill('[aria-label="search"]', 'Winter');
	await page.getByRole('button', { name: 'Search', exact: true }).click();
	await page.waitForSelector('td:has-text("Winter banner")', { state: 'detached' });
	await page.waitForSelector('td:has-text("Winter shield")');
	ok('string type and text search combine', await page.locator('main tbody tr').count() === 1 &&
		(await type.locator('option:checked').innerText()).includes('Spell Description'));
	await open('Winter shield');
	ok('string editor locks both key fields and preserves line breaks', await page.isDisabled('#f-id') &&
		await page.isDisabled('#f-type') && await page.inputValue('#f-value') === 'Winter shield\nAbsorbs damage.');
	await checkClientImport(page, false);
	const markup = 'Top<br>Second<BR />Third<br/><b>literal</b>';
	await page.fill('#f-value', markup);
	const formatted = page.getByRole('region', { name:'String preview' }).locator('pre');
	ok('String preview converts line breaks without rendering markup or rewriting the source',
		await formatted.textContent() === 'Top\nSecond\nThird\n<b>literal</b>' &&
		!await formatted.locator('b').count() && await page.inputValue('#f-value') === markup);
	await page.fill('#f-value', 'Winter^shield');
	ok('string field delimiters cannot enter a draft', await save.isDisabled());
	await page.fill('#f-value', '   ');
	ok('blank content strings cannot be saved', await save.isDisabled());
	await page.fill('#f-value', 'é'.repeat(30001));
	ok('content string limit counts UTF-8 bytes', await save.isDisabled());
	const replacement = 'Winter shield\nAbsorbs 25% of damage.\nDuration · 30 s';
	await page.fill('#f-value', replacement);
	const preview = page.getByRole('region', { name: 'String preview' });
	ok('string preview preserves line breaks and warns about legacy export',
		await preview.locator('pre').textContent() === replacement && (await preview.innerText()).includes('Legacy text export'));
	await page.screenshot({ path: SHOTS + '/content-strings.png', fullPage: true });
	const edit = await write();
	ok('multiline string draft updates the exact type and ID', edit.table === 'db_str' && edit.op === 'update' &&
		edit.key.id === '701' && edit.key.type === '6' && edit.row.value === replacement && !!edit.base_hash);
	await page.waitForSelector('main >> text=/changes this row/');
	await page.goto(list + '?type=0');
	// Expose premature form rendering while the change set overlay is pending.
	await page.route(/\/api\/v1\/changesets\/\d+$/, async route => {
		await new Promise(resolve => setTimeout(resolve, 300));
		await route.continue();
	}, { times: 1 });
	await open('Winter banner');
	ok('type zero remains distinct from a spell with the same ID',
		await page.inputValue('#f-type') === '0' && await page.inputValue('#f-value') === 'Winter banner');
	const remove = await write(page.getByRole('button', { name: 'Delete in the draft' }));
	ok('string deletion targets only the banner revision', remove.op === 'delete' && remove.table === 'db_str' &&
		remove.key.type === '0' && remove.key.id === '701' && !!remove.base_hash && remove.base_hash !== edit.base_hash);
	await page.waitForSelector('main >> text=/deletes this row/');
	await page.goto(list + '?type=6');
	await open('Winter shield');
	ok('deleting another type preserves the multiline draft', await page.inputValue('#f-value') === replacement);
	await page.goto(list + '?type=0');
	await page.getByRole('button', { name: 'New row' }).click();
	await page.getByRole('button', { name: 'Suggest ID' }).click();
	await page.waitForFunction(() => document.querySelector('#f-id')?.value === '1');
	ok('type zero suggests the first free positive ID', await page.inputValue('#f-type') === '0');
	await page.fill('#f-id', '2147483648');
	await page.fill('#f-value', 'Autumn banner');
	ok('new strings inherit type zero and reject oversized IDs', await page.inputValue('#f-type') === '0' && await save.isDisabled());
	await page.fill('#f-id', '701');
	await button('Check ID').click();
	await main.getByText(/ID 701 already exists for this type/).waitFor();
	const lookup = searches.at(-1);
	ok('A published compound key blocks creation even with a pending deletion', await save.isDisabled() &&
		lookup.get('id') === '701' && lookup.get('type') === '0' && lookup.get('limit') === '1');
	await page.fill('#f-id', '703');
	await button('Check ID').click();
	await main.getByText(/ID 703 is available for this type/).waitFor();
	ok('Changing the string ID permits checking an unused key', await save.isEnabled());
	await page.fill('#f-id', '701');
	let resume;
	const hold = new Promise(resolve => { resume = resolve; });
	const finished = page.waitForResponse(r => endpoint(new URL(r.url())));
	await page.route(endpoint, async route => { await hold; await route.continue(); }, { times:1 });
	const started = page.waitForRequest(req => endpoint(new URL(req.url())));
	await button('Check ID').click();
	await started;
	await page.fill('#f-id', '703');
	resume();
	await (await finished).finished();
	await page.evaluate(() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve))));
	ok('A late ID check cannot block a different key', await save.isEnabled() && !await main.getByText(/ID 701 already exists/).count());
	page.off('request', collect);
	await type.selectOption('other');
	await page.getByLabel('Custom string type').fill('099');
	ok('custom type rejects leading zeros', await save.isDisabled());
	await page.getByLabel('Custom string type').fill('99');
	ok('custom numeric string types allow drafts', await save.isEnabled());
	await type.selectOption('0');
	const insert = await write();
	ok('new string uses the filtered compound key', insert.op === 'insert' && insert.key.id === '703' &&
		insert.key.type === '0' && insert.row.value === 'Autumn banner');
	await page.waitForSelector('main >> text=/inserts this row/');
	await page.goto(list + '?type=0');
	await button('New row').click();
	await page.fill('#f-id', '703');
	await page.fill('#f-value', 'Second banner');
	const duplicateWrites = [];
	const monitor = req => {
		if (req.method() !== 'GET' && new URL(req.url()).pathname.startsWith('/api/v1/changesets')) duplicateWrites.push(req);
	};
	page.on('request', monitor);
	try {
		await save.click();
		await main.getByText(/ID 703 is already in draft #\d+ for this type/).waitFor();
		ok('Saving a duplicate string key cannot overwrite an earlier draft insert', await save.isDisabled() && !duplicateWrites.length);
	} finally {
		page.off('request', monitor);
	}
	await main.getByRole('link', { name:'Cancel', exact:true }).click();
	await main.getByText('Winter banner', { exact:true }).first().waitFor();
}
async function checkSpawnStatus(page, cancel) {
	const main = page.locator('main');
	const panel = main.getByRole('region', { name: 'Spawn status #7101' });
	const button = name => panel.getByRole('button', { name, exact: true });
	const instance = panel.getByLabel('Instance ID', { exact: true });
	const reason = panel.getByLabel('Reason', { exact: true });
	const reads = [], posts = [], drafts = [];
	const endpoint = url => url.pathname === '/api/v1/spawn-status';
	const collect = req => {
		const url = new URL(req.url());
		if (endpoint(url)) {
			if (req.method() === 'GET') reads.push(Object.fromEntries(url.searchParams));
			else posts.push(req.postDataJSON());
		}
		if (url.pathname.startsWith('/api/v1/changesets') && req.method() !== 'GET') drafts.push(req);
	};
	page.on('request', collect);
	try {
		await page.goto(BASE + '/#/spawn-editor?group=7001');
		const inspect = main.getByRole('button', { name: 'Check status #7101', exact: true });
		await inspect.waitFor();
		ok('Spawn overrides load only on request', !reads.length);
		await inspect.click();
		await panel.getByText(/Effective state: Enabled/).waitFor();
		ok('Spawn status opens the published point and base instance', reads.length === 1 &&
			reads[0].point === '7101' && reads[0].instance === '0' && await instance.inputValue() === '0');
		if (!cancel) {
			ok('Spawn status readers have no runtime change controls', !await reason.count() &&
				!await panel.getByRole('button', { name: /^(Disable point|Enable point|Reset override)$/ }).count());
			await button('Close status').click();
			await panel.waitFor({ state: 'detached' });
			return;
		}
		await instance.fill('65536');
		ok('Invalid instance clears the prior status and blocks lookup',
			!await panel.getByText(/Effective state/).count() && await button('Refresh status').isDisabled());
		await instance.fill('33');
		// A concurrent change replaced the base row after this synthetic read.
		await page.route(endpoint, async route => {
			const response = await route.fetch();
			const status = await response.json();
			await route.fulfill({ json: { ...status, base: { ...status.base, id: '79' } } });
		}, { times: 1 });
		await button('Refresh status').click();
		await panel.getByText(/Inherits instance 0/).waitFor();
		ok('Spawn changes require a reason and inherited state has no row to reset',
			await button('Disable point').isDisabled() && await button('Reset override').isDisabled());
		await reason.fill('Verify scoped spawn status');
		cancel();
		const prompt = page.waitForEvent('dialog');
		await button('Disable point').click();
		ok('Cancelling a spawn override preserves the selection and sends no action',
			(await prompt).message().includes('7101') && !posts.length && await button('Disable point').isEnabled());
		await button('Disable point').click();
		await panel.getByRole('alert').waitFor();
		ok('Spawn conflict clears the selection and waits for manual refresh',
			posts.length === 1 && posts[0].before.base.id === '79' && posts[0].before.instance === '33' &&
			reads.length === 2 && !await panel.getByText(/Effective state/).count() && await button('Refresh status').isEnabled());
		await button('Refresh status').click();
		await panel.getByText(/Inherits instance 0/).waitFor();
		const change = async (label, expected) => {
			await reason.fill('Verify scoped spawn status');
			await button(label).click();
			await panel.getByText(expected).waitFor();
			return posts.at(-1);
		};
		const disable = await change('Disable point', /Instance override: Disabled/);
		ok('Disable checks the full current record and affects only the requested instance',
			disable.action === 'disable' && disable.reason === 'Verify scoped spawn status' && disable.before.base.id === '80' &&
			disable.before.override === null && disable.before.instance === '33' && disable.before.point === '7101' &&
			await panel.getByText(/Effective state: Disabled/).isVisible());
		const enable = await change('Enable point', /Instance override: Enabled/);
		ok('Enable updates the existing disabled instance override', enable.action === 'enable' &&
			enable.before.override.disabled && !enable.before.enabled && !enable.before.base.disabled);
		const reset = await change('Reset override', /Inherits instance 0/);
		ok('Reset restores inheritance and refreshes outside the draft',
			reset.action === 'reset' && reset.before.override.id === enable.before.override.id && !reset.before.override.disabled &&
			reads.length === 6 && reads.slice(1).every(r => r.point === '7101' && r.instance === '33') &&
			posts.length === 4 && !drafts.length && await panel.getByText(/Effective state: Enabled/).isVisible());
		// Lose the response after storing an explicit override equal to the inherited state.
		await page.route(endpoint, async route => {
			await route.fetch();
			await route.fulfill({ status: 503, json: { error: { code: 'unavailable', message: 'Response unavailable' } } });
		}, { times: 1 });
		await reason.fill('Keep enabled during a base change');
		await button('Enable point').click();
		await panel.getByRole('alert').waitFor();
		await button('Refresh status').click();
		await panel.getByText(/Instance override: Enabled/).waitFor();
		ok('Manual refresh recovers a committed pin after a lost response without replaying it',
			posts.length === 5 && posts.at(-1).before.override === null && posts.at(-1).before.enabled &&
			reads.length === 7 && !await reason.inputValue());
		await change('Reset override', /Inherits instance 0/);
	} finally {
		page.off('request', collect);
	}
}
async function checkSpawnDrafts(page, writes, draft) {
	const main = page.locator('main');
	const group = main.getByRole('region', { name: 'Spawn group 7001' });
	const button = (panel, name) => panel.getByRole('button', { name, exact: true });
	const preview = panel => button(panel, 'Preview draft rows').click();
	const urls = new Set(writes.filter(req => req.method() === 'PUT').map(req => req.url()));
	const stage = async (panel, count, title) => {
		const before = writes.length;
		await button(panel, 'Stage in new draft').click();
		await panel.getByText(new RegExp('Confirmed ' + count + ' of ' + count + ' rows')).waitFor();
		const [create, ...puts] = writes.slice(before);
		const href = await panel.getByRole('link', { name: /^draft #/ }).getAttribute('href');
		const target = BASE + '/api/v1/' + href.slice(2) + '/rows';
		ok(title + ' stages only the previewed rows in a separate draft', create.method() === 'POST' &&
			create.url().endsWith('/changesets') && !urls.has(target) && puts.length === count &&
			puts.every(req => req.method() === 'PUT' && req.url() === target) &&
			await page.evaluate(() => sessionStorage.getItem('hs-control.draft')) === draft);
		urls.add(target);
		return puts.map(req => req.postDataJSON());
	};
	const operation = async action => {
		await button(main, 'Reset filters').click();
		await button(main, 'Inspect NPC #7').click();
		await group.getByText('Clone, balance or remove group').click();
		await group.getByLabel('Group operation').selectOption(action);
		await preview(group);
	};
	await operation('balance');
	const initialWrites = writes.length;
	await page.route(url => url.pathname === '/api/v1/spawn-groups' && url.searchParams.get('group') === '7001', async route => {
		const result = await (await route.fetch()).json();
		result.items[0].entries[0].row.chance = '75';
		await route.fulfill({ json: result });
	}, { times: 1 });
	await button(group, 'Stage in new draft').click();
	await group.getByRole('alert').filter({ hasText: /group changed/i }).waitFor();
	ok('A changed group blocks staging before a draft is created', writes.length === initialWrites);
	await operation('balance');
	const weights = await stage(group, 2, 'Weight balancing');
	ok('Balance checks both published entry versions and splits 100 evenly',
		weights.map(r => r.key.npcID).join(',') === '7,101' && weights.every(r => r.table === 'spawnentry' &&
			r.key.spawngroupID === '7001' && r.op === 'update' && r.partial && r.base_hash && r.row.chance === '50'));
	await operation('remove');
	const removed = await stage(group, 5, 'Group removal');
	ok('Removal includes both entries, both zone versions and the group with their base hashes',
		removed.every(r => r.op === 'delete' && r.base_hash) &&
		removed.filter(r => r.table === 'spawnentry').map(r => r.key.npcID).join(',') === '7,101' &&
		removed.filter(r => r.table === 'spawn2').map(r => r.key.id).join(',') === '7101,7102' &&
		removed.at(-1).table === 'spawngroup' && removed.at(-1).key.id === '7001');
	await button(main, 'Reset filters').click();
	const create = main.locator('details').filter({ has: page.locator('summary').filter({ hasText: 'Create group with NPC and point' }) });
	const input = name => create.getByLabel(name, { exact: true });
	await create.locator('summary').first().click();
	await input('New group ID').fill('7051');
	await input('New group name').fill('Autumn sentry');
	await input('Existing NPC ID').fill('7');
	await input('Unused point ID').fill('7105');
	await input('Zone short name').fill('east');
	await input('X').fill('-14.25');
	await input('Y').fill('18');
	await input('Z').fill('23');
	await preview(create);
	const stageButton = button(create, 'Stage in new draft');
	await stageButton.waitFor();
	const before = writes.length;
	await input('Draft NPC name or ID').fill('silent_sentry');
	await button(create, 'Find draft npc').click();
	await button(create, 'silent_sentry (#126)').click();
	ok('NPC selection replaces the draft NPC and invalidates the prior plan',
		await input('Existing NPC ID').inputValue() === '126' && !await stageButton.count());
	await preview(create);
	await stageButton.waitFor();
	await create.getByText('Browse draft zones', { exact: true }).click();
	const picker = create.getByRole('region', { name: 'Draft zones' });
	await picker.getByRole('searchbox', { name: 'Zone name or number' }).fill('fallvale');
	await button(picker, 'Find zones').click();
	await button(picker, 'Use fallvale version 1').click();
	ok('Zone selection replaces both zone and version and invalidates the plan before writing',
		await input('Zone short name').inputValue() === 'fallvale' && await input('Version').inputValue() === '1' &&
		!await stageButton.count() && writes.length === before);
	await preview(create);
	const [header, entry, point] = await stage(create, 3, 'Group creation');
	ok('Spawn creation links the new group to the chosen NPC and versioned point',
		header.table === 'spawngroup' && header.key.id === '7051' && header.row.name === 'Autumn sentry' &&
		entry.table === 'spawnentry' && entry.key.npcID === '126' && entry.key.spawngroupID === '7051' && entry.row.chance === '100' &&
		point.table === 'spawn2' && point.key.id === '7105' && point.row.spawngroupID === '7051' &&
		point.row.zone === 'fallvale' && point.row.version === '1' && point.row.x === '-14.25' &&
		[header, entry, point].every(r => r.op === 'insert'));
}
async function checkSpawnEditor(page, access) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const link = name => main.getByRole('link', { name, exact: true });
	const field = name => main.getByLabel(name, { exact: true });
	const group = main.getByRole('region', { name: 'Spawn group 7001' });
	const queries = [], selections = [], writes = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/spawn-npcs') queries.push(url.searchParams);
		if (url.pathname === '/api/v1/spawn-groups') selections.push(url.searchParams);
		if (url.pathname.startsWith('/api/v1/changesets') && req.method() !== 'GET') writes.push(req);
	};
	page.on('request', collect);
	try {
		if (access === 'denied') {
			await page.goto(BASE + '/#/spawn-editor');
			await main.getByText(/requires content.read/).waitFor();
			ok('Spawn editor checks content access before reading NPCs or groups', !queries.length && !selections.length);
			return;
		}
		await page.goto(BASE + '/#/content/spawnentry');
		await link('Spawn editor').click();
		await button('Inspect NPC #7').waitFor();
		ok('Spawn editor starts with assigned NPCs only for ' + access,
			queries[0].get('spawned') === '1' && !selections.length && !await button('Inspect NPC #126').count());
		await button('Inspect NPC #7').click();
		await group.waitFor();
		ok('Spawn inspection includes other group members and links the exact point and zone version',
			selections.at(-1).get('npc') === '7' && (await group.innerText()).includes('fixture_sentry_1') &&
			await link('Map #7101').getAttribute('href') === '#/zone-map?q=east&version=0&spawn=7101' &&
			await link('Map #7102').getAttribute('href') === '#/zone-map?q=west&version=1&spawn=7102');
		if (access === 'reader') {
			ok('Spawn reader has view links and no draft controls', await link('View group').isVisible() &&
				await link('View entry #7').isVisible() && await link('View point #7101').isVisible() &&
				!await main.getByRole('link', { name: /^(Edit |Add |New group|Copy )/ }).count());
			await page.route(url => url.pathname === '/api/v1/spawn-groups', route => route.fulfill({
				json: { items: [{ group: { id: '7001' }, entries: [], points: [] }] },
			}), { times: 1 });
			await field('Group ID').fill('7002');
			await button('Open group').click();
			await main.getByText(/Unexpected spawn group/).waitFor();
			ok('Mismatched spawn selection hides the stale group', !await group.count() && !writes.length);
			return;
		}
		await field('Include unassigned NPCs').check();
		await button('Search NPCs').click();
		await button('Inspect NPC #103').waitFor();
		await button('Next NPCs').click();
		await button('Inspect NPC #126').waitFor();
		ok('Spawn editor includes unassigned NPCs on demand and pages through all results',
			queries.at(-1).get('offset') === '25' && queries.at(-1).get('spawned') === '0' && !await group.count());
		const searches = queries.length;
		await main.getByText('Browse filter zones', { exact: true }).click();
		const zones = main.getByRole('region', { name: 'Filter zones' });
		await zones.getByRole('searchbox', { name: 'Zone name or number' }).fill('987');
		await button('Find zones').click();
		await button('Add fallvale version 0').click();
		await button('Add fallvale version 1').click();
		ok('Zone picker deduplicates versions and waits for explicit NPC search',
			await field('Zone short names').inputValue() === 'fallvale' && queries.length === searches && await button('Previous NPCs').isDisabled());
		await field('Zone short names').fill('WEST, north, west');
		await field('NPC name or ID').fill('fixture');
		await button('Search NPCs').click();
		await button('Inspect NPC #101').waitFor();
		ok('Spawn zone filters match any selected zone, retaining other zones on matching NPCs',
			queries.at(-1).get('zones') === 'west,north' && queries.at(-1).get('q') === 'fixture' &&
			await button('Inspect NPC #102').isVisible() && (await main.innerText()).includes('east') &&
			!await button('Inspect NPC #7').count() && !await button('Inspect NPC #103').count());
		await button('Reset filters').click();
		await button('Inspect NPC #7').waitFor();
		await field('Group ID').fill('7001');
		await button('Open group').click();
		await group.waitFor();
		const address = page.url();
		const open = async name => {
			await page.goto(address);
			await group.waitFor();
			await link(name).click();
		};
		const save = async () => {
			const request = page.waitForRequest(req => req.method() === 'PUT' && req.url().endsWith('/rows'));
			await main.getByRole('button', { name: /^Save to/ }).click();
			return (await request).postDataJSON();
		};
		ok('Opening a group directly keeps the entry composite key and group editor links',
			selections.at(-1).get('group') === '7001' && await link('New group').isVisible() &&
			await link('Edit group').getAttribute('href') === '#/content/spawngroup/row?key=' + encodeURIComponent('{"id":"7001"}') &&
			await link('Edit entry #7').getAttribute('href') === '#/content/spawnentry/row?key=' + encodeURIComponent('{"spawngroupID":"7001","npcID":"7"}'));
		await link('Edit point #7101').click();
		await main.locator('#f-respawntime').fill('875');
		const edit = await save();
		await main.getByText(/Saved to change set/).waitFor();
		ok('Spawn point edit drafts only the changed timer against the published version',
			edit.table === 'spawn2' && edit.op === 'update' && edit.key.id === '7101' && edit.base_hash &&
			edit.row.respawntime === '875' && Object.keys(edit.row).length === 1);
		await open('Copy point #7101');
		ok('Point copy uses published data, preserving group and zone with a blank key',
			!await main.locator('#f-id').inputValue() && await main.locator('#f-zone').inputValue() === 'east' &&
			await main.locator('#f-spawngroupID').inputValue() === '7001' && await main.locator('#f-respawntime').inputValue() === '1200');
		await main.locator('#f-id').fill('7104');
		await main.locator('#f-x').fill('35');
		const copy = await save();
		await main.getByText(/inserts this row/).waitFor();
		ok('Copied point drafts a distinct key and position', copy.table === 'spawn2' && copy.op === 'insert' &&
			copy.key.id === '7104' && copy.row.x === '35' && copy.row.spawngroupID === '7001');
		await open('Add point');
		ok('New spawn point inherits only the selected group and point defaults',
			await main.locator('#f-spawngroupID').inputValue() === '7001' && !await main.locator('#f-zone').inputValue() &&
			await main.locator('#f-respawntime').inputValue() === '1200');
		await main.getByText('Browse point zones', { exact: true }).click();
		await main.getByRole('region', { name: 'Point zones' }).getByRole('searchbox', { name: 'Zone name or number' }).fill('Winter Valley');
		await button('Find zones').click();
		await button('Use fallvale version 1').click();
		ok('Point picker sets the chosen zone and version together',
			await main.locator('#f-zone').inputValue() === 'fallvale' && await main.locator('#f-version').inputValue() === '1');
		await open('Add entry');
		ok('New spawn entry defaults to the selected group and full weight',
			await main.locator('#f-spawngroupID').inputValue() === '7001' && await main.locator('#f-chance').inputValue() === '100' &&
			!await main.locator('#f-npcID').inputValue());
		await field('NPC name or ID').fill('silent_sentry');
		await button('Find npc').click();
		await button('silent_sentry (#126)').click();
		await main.locator('#f-chance').fill('10');
		const add = await save();
		await main.getByText(/inserts this row/).waitFor();
		ok('NPC picker inserts the composite entry key in the same draft without publishing',
			add.table === 'spawnentry' && add.op === 'insert' && add.key.spawngroupID === '7001' && add.key.npcID === '126' &&
			add.row.chance === '10' && writes.length === 3 && writes.every(req => req.url() === writes[0].url()));
		await page.goto(address);
		await group.waitFor();
		ok('Spawn group browser excludes unpublished additions', !await link('Edit entry #126').count() && !await link('Edit point #7104').count());
		const draft = await page.evaluate(() => sessionStorage.getItem('hs-control.draft'));
		await page.goto(BASE + '/#/changesets/' + draft);
		ok('Spawn changes default to next boot', await field('spawns').inputValue() === 'next_boot');
		await field('spawns').selectOption('repop');
		await main.getByText(/A repop despawns every NPC/).waitFor();
		ok('Choosing repop warns about encounter and timer resets before any publish', writes.length === 3);
		await page.goto(address);
		await group.waitFor();
		await group.getByText('Clone, balance or remove group').click();
		await group.getByLabel('New group ID').fill('7050');
		await group.getByLabel('New group name').fill('Copy of gate');
		await group.getByRole('button', { name: 'Preview draft rows' }).click();
		await group.getByRole('button', { name: 'Stage in new draft' }).click();
		await group.getByText(/Confirmed 3 of 3 rows/).waitFor();
		const cloned = writes.slice(4).map(req => req.postDataJSON());
		ok('Group clone uses an independent draft with the two siblings and no points',
			writes.length === 7 && writes[3].method() === 'POST' && writes[4].url() !== writes[0].url() &&
			cloned[0].row.name === 'Copy of gate' && cloned[0].key.id === '7050' &&
			cloned[1].key.npcID === '7' && cloned[2].key.npcID === '101' &&
			cloned.slice(1).every(row => row.key.spawngroupID === '7050') &&
			await page.evaluate(() => sessionStorage.getItem('hs-control.draft')) === draft);
		await checkSpawnDrafts(page, writes, draft);
	} finally {
		page.off('request', collect);
	}
}
async function checkBotSpellLists(page, access) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const link = name => main.getByRole('link', { name, exact: true });
	const field = name => main.getByLabel(name, { exact: true });
	const table = main.getByRole('table', { name: 'Bot spell entries' });
	const entries = table.locator('tbody tr');
	const lists = [], groups = [], writes = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/bot-spell-lists') lists.push(url);
		if (url.pathname === '/api/v1/content/bot_spells_entries') groups.push(url.searchParams.get('npc_spells_id'));
		if (url.pathname.startsWith('/api/v1/changesets') && req.method() !== 'GET') writes.push(req);
	};
	page.on('request', collect);
	try {
		if (access === 'denied') {
			await page.goto(BASE + '/#/bot-spell-lists?id=3002');
			await main.getByText(/requires content.read/).waitFor();
			ok('Bot spell lists require content access before reading headers or spells', !lists.length && !groups.length);
			return;
		}
		await page.goto(BASE + '/#/content/npc_spells');
		await link('Bot spell lists').click();
		const preview = button('Preview #3002');
		await preview.waitFor();
		const search = field('Class, list name or ID');
		await search.fill('Warrior');
		ok('Only published class headers appear in the bot directory', !await preview.count() && !await button('Preview #50').count());
		await search.fill('cleRic');
		await preview.waitFor();
		ok('Class filtering is local and defers bot spells until preview', lists.length === 1 && !groups.length);
		await preview.click();
		await link('Entry #10').waitFor();
		const direct = entries.filter({ has: page.getByRole('link', { name: 'Entry #10', exact: true }) });
		const directText = await direct.innerText();
		ok('Bot list shows inherited and overridden parent rows beside direct spells', groups.sort().join() === '3002,50' &&
			directText.includes('Direct') && (await entries.filter({ has: page.getByRole('link', { name: 'Entry #9', exact: true }) }).innerText()).includes('Inherited') &&
			(await entries.filter({ has: page.getByRole('link', { name: 'Entry #11', exact: true }) }).innerText()).includes('Overridden'));
		ok('Bot list resolves spell mana and milliseconds while keeping bucket conditions',
			directText.includes('75 (spell)') && directText.includes('2.5 s (spell)') &&
			directText.includes('guild_gate') && directText.includes('member'));
		await field('Spell name or ID').fill('sHield');
		ok('Spell name filter includes inherited spells', await entries.count() === 1 && await link('Entry #9').isVisible());
		await field('Spell name or ID').fill('3');
		ok('Spell ID filter excludes unrelated parent spells', !await link('Entry #9').count() && await link('Entry #10').isVisible());
		await field('Spell name or ID').fill('');
		await button('Priority').click();
		const sorted = await entries.getByRole('link', { name: /^Entry #/ }).allInnerTexts();
		await button('Priority').click();
		const reversed = await entries.getByRole('link', { name: /^Entry #/ }).allInnerTexts();
		ok('Bot priorities sort numerically without more queries', sorted.indexOf('Entry #10') < sorted.indexOf('Entry #11') &&
			reversed.indexOf('Entry #10') > reversed.indexOf('Entry #11') && groups.length === 2);
		if (access === 'reader') {
			ok('Bot list readers inspect entries without add controls', !await link('Add bot spell').count() &&
				await link('Entry #10').getAttribute('href') === '#/content/bot_spells_entries/row?key=' + encodeURIComponent(JSON.stringify({ id: '10' })) && !writes.length);
			const directPage = url => url.pathname === '/api/v1/content/bot_spells_entries' && url.searchParams.get('npc_spells_id') === '3002';
			await page.route(directPage, async route => {
				const result = await (await route.fetch()).json();
				const more = new URL(route.request().url()).searchParams.get('after') === 'cursor';
				const items = Array.from({ length: more ? 1 : 100 }, (_, i) => {
					const id = String((more ? 1100 : 1000) + i);
					return { ...result.items[0], id, key: { id } };
				});
				await route.fulfill({ json: { ...result, items, next: more ? null : 'cursor' } });
			}, { times: 2 });
			await button('Reset filters').click();
			await preview.click();
			await button('Next spells').click();
			ok('Bot preview follows server cursors and pages the combined list locally',
				await link('Entry #1100').isVisible() && !await link('Entry #1000').count() && await button('Next spells').isDisabled());
			await field('Spell name or ID').fill('Control');
			ok('Filtering a large bot list resets its current page', await link('Entry #1000').isVisible() && await button('Previous spells').isDisabled());
			await page.route(directPage, route => route.fulfill({ json: { items: [{ key:{ id:'10' }, npc_spells_id:'50' }], next:null } }), { times: 1 });
			await button('Reset filters').click();
			await preview.click();
			await main.getByText(/Bot spell entries changed/).waitFor();
			ok('A mismatched bot list response shows no stale or partial entries', !await table.count() && !writes.length);
			return;
		}
		ok('Bot preview includes selected draft entries', (await entries.filter({ hasText: 'Entry #12' }).innerText()).includes('Lull'));
		await link('Add bot spell').click();
		await main.locator('#f-id').waitFor();
		ok('New bot spell skips draft ID 12 and preserves the class and level limits',
			await main.locator('#f-id').inputValue() === '13' && await main.locator('#f-npc_spells_id').inputValue() === '3002' &&
			await main.locator('#f-minlevel').inputValue() === '1' && await main.locator('#f-maxlevel').inputValue() === '255');
		await field('Spell name or ID').fill('Hidden');
		await button('Find spell').click();
		await button('Hidden trap (#21)').click();
		await main.locator('#f-type').selectOption('1');
		await button('Suggest spell type').click();
		await page.waitForFunction(() => document.querySelector('#f-type')?.value === '2');
		const save = main.getByRole('button', { name: /^Save to/ });
		await main.locator('#f-bucket_name').fill('fixture_gate');
		ok('Bot draft requires a complete bucket condition', await save.isDisabled() && !writes.length);
		await main.locator('#f-bucket_value').fill('ready');
		await save.click();
		await main.getByText(/inserts this row/).waitFor();
		const add = writes[0].postDataJSON();
		ok('Bot spell suggestion uses bot Root and stages a single entry without publishing', writes.length === 1 &&
			add.table === 'bot_spells_entries' && add.op === 'insert' && add.key.id === '13' && add.row.spell_id === '21' &&
			add.row.type === '2' && add.row.npc_spells_id === '3002' && add.row.bucket_name === 'fixture_gate' && add.row.bucket_value === 'ready');
	} finally {
		page.off('request', collect);
	}
}
async function checkNpcSpellLists(page, access) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const link = name => main.getByRole('link', { name, exact: true });
	const editor = access === 'editor';
	const queries = [], writes = [];
	const collect = req => {
		const url = new URL(req.url());
		if (/^\/api\/v1\/(npc-spell-lists|npc-spell-users|content\/npc_spells_entries)$/.test(url.pathname)) queries.push(url);
		if (url.pathname.startsWith('/api/v1/changesets') && req.method() !== 'GET') writes.push(req);
	};
	page.on('request', collect);
	try {
		if (access === 'denied') {
			await page.goto(BASE + '/#/npc-spell-lists');
			await main.getByText(/requires content.read/).waitFor();
			ok('NPC spell lists require content access before reading lists or NPCs', !queries.length);
			return;
		}
		const browse = async () => {
			await page.goto(BASE + '/#/content/npc_spells');
			await link('NPC spell lists').click();
			await button('Preview #3002').waitFor();
		};
		await browse();
		if (editor) {
			ok('NPC spell list browser defers entries and NPCs until preview', queries.length === 1 &&
				queries[0].pathname.endsWith('/npc-spell-lists') && await link('New list').isVisible());
			const sortId = button('Sort by ID');
			const previews = main.getByRole('button', { name: /^Preview #/ });
			await sortId.click();
			const smallest = await previews.first().innerText();
			await sortId.click();
			ok('NPC spell list sorting reverses this page without another query',
				smallest === 'Preview #50' && await previews.last().innerText() === smallest && queries.length === 1);
			await button('Next lists').click();
			await button('Preview #4025').waitFor();
			ok('NPC spell list paging reaches the last partial page', queries.at(-1).searchParams.get('offset') === '25' &&
				await button('Next lists').isDisabled());
			await button('Previous lists').click();
			await button('Preview #50').waitFor();
			const search = main.getByRole('searchbox', { name: 'List name or ID' });
			await search.fill('leri');
			await button('Search lists').click();
			await button('Preview #50').waitFor({ state: 'detached' });
			await button('Preview #3002').waitFor();
			ok('NPC spell lists match a name fragment', queries.at(-1).searchParams.get('q') === 'leri' &&
				await main.getByRole('button', { name: /^Preview #/ }).count() === 1);
			await search.fill('50');
			await button('Search lists').click();
			await button('Preview #50').waitFor();
			ok('NPC spell lists support exact ID search', !await button('Preview #3002').count());
			await button('Reset filters').click();
			await button('Preview #3002').waitFor();
		}
		await button('Preview #3002').click();
		const row = source => main.locator('tbody tr').filter({ has: page.getByText(source, { exact: true }) });
		await row('Inherited').waitFor();
		await main.getByText('NPCs using this list (26)').waitFor();
		await main.getByText(/east, west/).first().waitFor();
		const groups = queries.filter(u => u.pathname.endsWith('/npc_spells_entries')).map(u => u.searchParams.get('npc_spells_id'));
		ok('NPC spell preview distinguishes inherited, direct and overridden spells for ' + access,
			groups.includes('3002') && groups.includes('50') && (await row('Direct').innerText()).includes('Control Test Spell') &&
			(await row('Inherited').innerText()).includes('Shield field') && (await row('Overridden').innerText()).includes('Control Test Spell'));
		if (!editor) {
			ok('NPC spell reader can inspect entries without draft controls',
				await link('View list').count() > 0 && await link('View #100').isVisible() && !await link('New list').count() && !await link('Add entry').count() &&
				!await link('Edit #100').count() && !writes.length);
			await page.route(url => url.pathname === '/api/v1/content/npc_spells_entries' && url.searchParams.get('npc_spells_id') === '50',
				route => route.fulfill({ json: { table: 'npc_spells_entries', items: [], next: 'more' } }), { times: 1 });
			await button('Preview #50').click();
			await main.getByText(/exceeds 500 entries/).waitFor();
			ok('NPC spell preview withholds incomplete lists and clears the previous selection',
				!await link('View #100').count() && await link('Direct entries').getAttribute('href') === '#/content/npc_spells_entries?npc_spells_id=50');
			return;
		}
		await button('Next NPCs').click();
		const last = main.locator('a').filter({ hasText: 'fixture_sentry_25' });
		await last.waitFor();
		ok('Linked NPCs page independently with spawn zones and exact row keys',
			queries.at(-1).searchParams.get('id') === '3002' && queries.at(-1).searchParams.get('offset') === '25' &&
			await last.getAttribute('href') === '#/content/npc_types/row?key=' + encodeURIComponent(JSON.stringify({ id: '125' })) &&
			(await main.innerText()).includes('north'));
		await button('Previous NPCs').click();
		await main.getByText(/east, west/).first().waitFor();
		await link('Edit #100').click();
		await main.locator('#f-priority').fill('6');
		const save = async () => {
			const request = page.waitForRequest(req => req.method() === 'PUT' && req.url().endsWith('/rows'));
			await main.getByRole('button', { name: /^Save to/ }).click();
			return (await request).postDataJSON();
		};
		const edit = await save();
		await main.getByText(/Saved to change set/).waitFor();
		ok('NPC spell entry update targets only the direct entry in a draft',
			edit.table === 'npc_spells_entries' && edit.op === 'update' && edit.key.id === '100' && edit.row.priority === '6');
		await browse();
		await button('Preview #3002').click();
		await link('Add entry').click();
		await main.locator('#f-id').fill('103');
		ok('NPC spell entry inherits the selected list and casting defaults',
			await main.locator('#f-npc_spells_id').inputValue() === '3002' && await main.locator('#f-type').inputValue() === '1' &&
			await main.locator('#f-minlevel').inputValue() === '0' && await main.locator('#f-maxlevel').inputValue() === '255' &&
			await main.locator('#f-manacost').inputValue() === '-1' && await main.locator('#f-recast_delay').inputValue() === '-1');
		await main.getByLabel('Spell name or ID').fill('Hidden');
		await button('Find spell').click();
		await button('Hidden trap (#21)').click();
		ok('Choosing a spell preserves the current type', await main.locator('#f-type').inputValue() === '1');
		await button('Suggest spell type').click();
		await page.waitForFunction(() => document.querySelector('#f-type')?.value === '4');
		await main.locator('#f-minlevel').fill('20');
		await main.locator('#f-maxlevel').fill('10');
		ok('Invalid NPC spell level range blocks the draft', await main.getByRole('button', { name: /^Save to/ }).isDisabled());
		await main.locator('#f-maxlevel').fill('60');
		const add = await save();
		await main.getByText(/inserts this row/).waitFor();
		ok('NPC spell creation and update share one draft with no publish',
			add.table === 'npc_spells_entries' && add.op === 'insert' && add.key.id === '103' && add.row.spellid === '21' &&
			add.row.npc_spells_id === '3002' && add.row.type === '4' && writes.length === 2 && writes[0].url() === writes[1].url());
		await page.goto(BASE + '/#/npc-spell-lists?id=3002');
		await row('Direct').waitFor();
		ok('Published NPC spell preview keeps pending draft entries and priorities separate',
			!await link('Edit #103').count() && await row('Direct').locator('td').nth(5).innerText() === '2');
	} finally {
		page.off('request', collect);
	}
}
async function checkTradeskills(page, access, cancel) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const field = name => main.getByLabel(name, { exact: true });
	const lists = [], details = [], choices = [], writes = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/recipes') lists.push(url.searchParams);
		if (url.pathname === '/api/v1/recipe') details.push(url.searchParams.get('id'));
		if (url.pathname === '/api/v1/task-choices') choices.push(url.searchParams);
		if (url.pathname.startsWith('/api/v1/changesets') && req.method() !== 'GET') writes.push(req);
	};
	page.on('request', collect);
	try {
		if (access === 'denied') {
			await page.goto(BASE + '/#/tradeskills?id=8');
			await main.getByText(/requires content.read/).waitFor();
			ok('Tradeskill access is checked before requesting recipes', !lists.length && !details.length && !choices.length);
			return;
		}
		const preview = button('Preview recipe changes');
		const stage = button('Stage recipe draft');
		const name = field('Recipe name');
		const skill = field('Tradeskill');
		const open = async id => {
			await page.goto(BASE + '/#/tradeskills?id=' + id);
			await name.waitFor();
		};
		await page.goto(BASE + '/#/content/tradeskill_recipe');
		await main.getByRole('link', { name: 'Tradeskill editor', exact: true }).click();
		await button('Preview #8').waitFor();
		ok('Recipes show published skill totals without preloading entries or item choices', !details.length && !choices.length &&
			(await skill.locator('option[value="60"]').innerText()).includes('2') &&
			(await skill.locator('option[value="65"]').innerText()).includes('25'));
		await button('Next recipes').click();
		await button('Preview #34').waitFor();
		ok('Recipe directory pages by 25', lists.at(-1).get('offset') === '25' && await button('Next recipes').isDisabled());
		await button('Previous recipes').click();
		await button('Preview #8').click();
		await name.waitFor();
		const published = await main.innerText();
		ok('Published recipe resolves learning item, ingredient and product independently of the selected draft',
			details.join() === '8' && await name.inputValue() === 'Loaf' && await field('Learned by item ID').inputValue() === '503' &&
			published.includes('Token') && published.includes('Flour') && published.includes('Bread') &&
			published.includes('Oven (#15)') && !await field('Salvage #4').count());
		if (access === 'reader') {
			ok('Tradeskill readers cannot change recipes or entries', await name.isDisabled() && await field('Component #2').isDisabled() &&
				!await button('New recipe').count() && !await button('Clone recipe').count() && !await button('Delete recipe').count() &&
				!await button('Add component').count() && !await preview.count() && !writes.length);
			return;
		}
		await skill.selectOption('60');
		ok('Unsubmitted tradeskill filters disable paging and old previews',
			await button('Next recipes').isDisabled() && await button('Preview #9').isDisabled());
		await field('Sort recipes').selectOption('trivial');
		await field('Direction').selectOption('desc');
		await button('Search recipes').click();
		await button('Preview #10').waitFor({ state: 'detached' });
		await button('Preview #9').waitFor();
		ok('Filtering by baking sorts both recipes by descending trivial and clears prior details',
			lists.at(-1).get('skill') === '60' && lists.at(-1).get('sort') === 'trivial' &&
			lists.at(-1).get('direction') === 'desc' && !await name.count() &&
			await main.getByRole('button', { name: /^Preview #/ }).first().innerText() === 'Preview #9');
		await button('Trivial').click();
		await button('Preview #8').waitFor();
		ok('Clicking the recipe header reverses the selected ordering', lists.at(-1).get('direction') === 'asc' &&
			await main.getByRole('button', { name: /^Preview #/ }).first().innerText() === 'Preview #8');
		await field('Maximum trivial').fill('32');
		await field('Recipe name or ID').fill('LOaf');
		await button('Search recipes').click();
		await button('Preview #9').waitFor({ state: 'detached' });
		await button('Preview #8').waitFor();
		const query = lists.at(-1);
		ok('Recipe title, maximum trivial and skill combine while other skill totals remain published',
			query.get('q') === 'LOaf' && query.get('maxTrivial') === '32' && query.get('skill') === '60' &&
			(await skill.locator('option[value="65"]').innerText()).includes('25'));
		await button('Reset filters').click();
		await button('Preview #10').click();
		await main.getByText(/Missing item #9901/).first().waitFor();
		ok('Missing recipe item stays visible after filter reset', !await field('Maximum trivial').inputValue() && !await skill.inputValue());
		await button('Preview #9').click();
		await field('Component #6').waitFor();
		ok('An entry can be both an ingredient and salvage', await field('Component #6').inputValue() === '2' &&
			await field('Salvage #6').inputValue() === '1' && (await main.innerText()).includes('Component slots used: 2 / 10'));
		const draft = await page.evaluate(() => sessionStorage.getItem('hs-control.draft'));
		const drafts = new Set();
		const submit = async (label, count, remove = false) => {
			const start = writes.length;
			if (!remove) await preview.click();
			await stage.click();
			await main.getByText(new RegExp('Confirmed ' + count + ' of ' + count + ' rows')).waitFor();
			const [create, ...puts] = writes.slice(start);
			ok('Separate tradeskill draft for ' + label, create.method() === 'POST' && create.url().endsWith('/changesets') &&
				puts.length === count && !drafts.has(puts[0].url()) && puts.every(req => req.method() === 'PUT' && req.url() === puts[0].url()) &&
				await page.evaluate(() => sessionStorage.getItem('hs-control.draft')) === draft);
			drafts.add(puts[0].url());
			return puts.map(req => req.postDataJSON());
		};
		await field('Component #6').fill('11');
		await preview.click();
		await main.getByText(/Entry #6 · componentcount/).waitFor();
		ok('An invalid ingredient count cannot be staged', !await stage.count() && !writes.length);
		await button('Decrease Component #6').click();
		ok('Ingredient quantity stops at ten', await field('Component #6').inputValue() === '10' &&
			await button('Increase Component #6').isDisabled());
		await button('Add failure').click();
		await button('Add component').evaluate(node => node.scrollIntoView({ block: 'center' }));
		await button('Use #501').dragTo(button('Add component'));
		ok('Dragging a failure candidate to components uses the destination role',
			await field('Component #10').inputValue() === '1' && await field('Failure #10').inputValue() === '0');
		await preview.click();
		await main.getByText(/Use 1 to 10 components in total/).waitFor();
		ok('The slot limit includes all ingredients', !await stage.count() && !writes.length);
		await button('Reset editor').click();
		await button('Remove entry #7').click();
		await preview.click();
		await main.getByText(/Add a success product or mark the recipe as a quest/).waitFor();
		await field('Quest combine').check();
		await preview.click();
		ok('Quest combines permit a recipe without a success item', await stage.isVisible() && !writes.length);
		await button('Reset editor').click();
		await field('Salvage #6').fill('2');
		await preview.click();
		cancel();
		const prompt = page.waitForEvent('dialog');
		await stage.click();
		ok('Declining recipe review leaves no draft', (await prompt).message().includes('9') && !writes.length);
		await field('Trivial').fill('80');
		ok('Changing the recipe invalidates the reviewed plan', !await stage.count());
		await preview.click();
		await page.route(url => url.pathname === '/api/v1/recipe', async route => {
			const latest = await (await route.fetch()).json();
			latest.entries[1].componentcount = '3';
			await route.fulfill({ json: latest });
		}, { times: 1 });
		await stage.click();
		await main.getByText(/Recipe data changed/).waitFor();
		ok('Unseen ingredient changes block draft creation', !writes.length);
		await page.route(url => url.pathname === '/api/v1/recipe', async route => {
			const malformed = await (await route.fetch()).json();
			malformed.entries[0].recipe_id = '8';
			await route.fulfill({ json: malformed });
		}, { times: 1 });
		await button('Preview #9').click();
		await main.getByText(/Recipe entry selection changed/).waitFor();
		ok('A recipe cannot display entries belonging to another record', !await name.count() && !await stage.count());
		await open('9');
		await button('Remove entry #8').click();
		await button('Restore entry #8').click();
		await field('Failure #8').fill('2');
		await field('Success #7').fill('4');
		await button('Increase Salvage #6').click();
		await button('Increase Salvage #6').click();
		await field('Skill needed').fill('23');
		const updated = await submit('edited roles and recipe header', 4);
		const entry = id => updated.find(r => r.table === 'tradeskill_recipe_entries' && r.key.id === id)?.row;
		ok('Role updates retain untouched component quantities and restore removed entries',
			updated.every(r => r.op === 'update' && r.base_hash && r.partial && Object.keys(r.row).length === 1) &&
			updated.some(r => r.table === 'tradeskill_recipe' && r.key.id === '9' && r.row.skillneeded === '23') &&
			entry('6')?.salvagecount === '3' && entry('7')?.successcount === '4' && entry('8')?.failcount === '2');
		await open('9');
		await button('Clone recipe').click();
		const clone = await submit('cloned recipe', 5);
		ok('Recipe clone starts disabled with independent entry IDs and all roles',
			clone.every(r => r.op === 'insert') && clone.some(r => r.table === 'tradeskill_recipe' && r.key.id === '35' &&
				r.row.enabled === '0' && r.row.name === 'Sourdough (Clone)') &&
			['10','11','12','13'].every(id => clone.some(r => r.table === 'tradeskill_recipe_entries' &&
				r.key.id === id && r.row.recipe_id === '35')) &&
			clone.some(r => r.row.item_id === '501' && r.row.componentcount === '2' && r.row.salvagecount === '1'));
		await open('9');
		await button('Delete recipe').click();
		const deleted = await submit('recipe removal', 5, true);
		ok('Recipe removal includes exactly its published entries and header', deleted.every(r => r.op === 'delete' && r.base_hash) &&
			deleted.some(r => r.table === 'tradeskill_recipe' && r.key.id === '9') &&
			['5','6','7','8'].every(id => deleted.some(r => r.table === 'tradeskill_recipe_entries' && r.key.id === id)));
		await page.goto(BASE + '/#/tradeskills');
		await button('New recipe').click();
		await name.fill('Test recipe');
		ok('New recipes begin disabled with a free published ID', !await field('Enabled').isChecked() &&
			await field('Recipe ID').inputValue() === '35');
		await field('Recipe skill').selectOption('60');
		await field('Learning flags').fill('38');
		await field('Learning mode 1 or 5').check();
		await field('Suppress learn message').check();
		ok('Recipe learning controls preserve unlisted and legacy mode bits', await field('Learning flags').inputValue() === '53');
		await field('World container').selectOption('14');
		await button('Add world container').click();
		await field('World container').selectOption('14');
		await button('Add world container').click();
		await main.getByText(/Container already selected/).waitFor();
		const roles = [['component','501','componentcount'], ['success','502','successcount'], ['failure','503','failcount'],
			['salvage','601','salvagecount'], ['container','602','iscontainer']];
		for (const [role, id] of [...roles, ['learning item','603']]) {
			await button((role === 'learning item' ? 'Find ' : 'Add ') + role).click();
			await field('Choice name or ID').fill(id);
			await button('Find choices').click();
			await button('Use #' + id).click();
			ok('Recipe picker resolves ' + role + ' #' + id, choices.at(-1).get('kind') === 'item' && choices.at(-1).get('q') === id);
		}
		await field('Enabled').check();
		const inserted = await submit('new recipe with world and item containers', 7);
		ok('New recipe differentiates the learning item, every item role and world container',
			inserted.every(r => r.op === 'insert') && inserted.some(r => r.table === 'tradeskill_recipe' &&
				r.key.id === '35' && r.row.tradeskill === '60' && r.row.learned_by_item_id === '603' && r.row.must_learn === '53') &&
			inserted.some(r => r.table === 'tradeskill_recipe_entries' && r.row.item_id === '14' && r.row.iscontainer === '1') &&
			roles.every(([,id,column]) => inserted.some(r => r.table === 'tradeskill_recipe_entries' &&
				r.row.item_id === id && r.row[column] === '1' && r.row.recipe_id === '35')));
		await open('8');
		const overlay = main.getByRole('link', { name: 'View with the current draft', exact: true });
		await name.fill('Unsaved loaf');
		cancel();
		await overlay.click();
		ok('Declining navigation retains unsaved recipe edits', await name.inputValue() === 'Unsaved loaf');
		await button('Reset editor').click();
		await overlay.click();
		await main.locator('td:has-text("Salvage × 1")').waitFor();
		ok('Recipe editor returns to the selected draft with unpublished salvage',
			await page.evaluate(() => sessionStorage.getItem('hs-control.draft')) === draft && (await main.innerText()).includes('Component × 2'));
	} finally {
		page.off('request', collect);
	}
}
async function checkTasks(page, access, cancel) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const field = name => main.getByLabel(name, { exact: true });
	const directory = [], details = [], choices = [], writes = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/tasks') directory.push(url.searchParams);
		if (url.pathname === '/api/v1/task') details.push(url.searchParams.get('id'));
		if (url.pathname === '/api/v1/task-choices') choices.push(url.searchParams);
		if (url.pathname.startsWith('/api/v1/changesets') && req.method() !== 'GET') writes.push(req);
	};
	page.on('request', collect);
	try {
		if (access === 'denied') {
			await page.goto(BASE + '/#/tasks?id=11');
			await main.getByText(/requires content.read/).waitFor();
			ok('Tasks require content read access before loading', !directory.length && !details.length && !choices.length);
			return;
		}
		const select = button('Preview #11');
		const title = field('Task title');
		const activity = field('Activity');
		const preview = button('Preview task changes');
		const stage = button('Stage task draft');
		const open = async id => {
			await page.goto(BASE + '/#/tasks?id=' + id);
			await title.waitFor();
		};
		await page.goto(BASE + '/#/content/tasks');
		await main.getByRole('link', { name: 'Task editor', exact: true }).click();
		await select.waitFor();
		ok('Task directory defers activity and picker requests', !details.length && !choices.length && !await button('Preview #36').count());
		await button('Next tasks').click();
		await button('Preview #36').waitFor();
		ok('Task directory paginates by ID', directory.at(-1).get('offset') === '25' && await button('Next tasks').isDisabled());
		await button('Previous tasks').click();
		await select.waitFor();
		await field('Task title or ID').fill('deLivery');
		await button('Search tasks').click();
		await button('Preview #12').waitFor({ state: 'detached' });
		await select.click();
		await title.waitFor();
		ok('Title search opens the matching shared task and its ordered objectives',
			directory.at(-1).get('q') === 'deLivery' && details.join() === '11' && await title.inputValue() === 'Gate delivery' &&
			await field('Task type').inputValue() === '1' && await activity.locator('option').count() === 3 &&
			await field('Lock activity').inputValue() === '0' && await field('Activity type').inputValue() === '1');
		await activity.selectOption('2');
		ok('Published activity selection shows description and prerequisite without another fetch',
			await field('Activity description').inputValue() === 'Objective 2' && await field('Prerequisite').inputValue() === '0' &&
			details.length === 1);
		ok('Task editor identifies the linked task set and unavailable class restrictions',
			(await main.innerText()).includes('Task sets · #9') && (await main.innerText()).includes('Class restrictions are unavailable'));
		const disclosure = main.locator('summary').filter({ hasText: 'Quest journal preview' });
		const journal = main.getByRole('region', { name: 'Quest journal preview' });
		const complete = id => journal.getByRole('button', { name: 'Complete #' + id + ' locally' });
		await disclosure.click();
		ok('Task journal initially hides locked objectives', await complete(0).isVisible() &&
			await journal.getByText('Hidden', { exact: true }).count() === 2);
		await complete(0).click();
		ok('Journal progression unlocks sequential and prerequisite objectives together',
			await complete(1).isVisible() && await complete(2).isVisible());
		await complete(2).click();
		await complete(1).click();
		await journal.getByText(/All required objectives complete/).waitFor();
		await button('Reset progression').click();
		ok('Resetting the journal preserves activity selection and sends no task edits', await complete(0).isVisible() &&
			await button('Reset progression').isDisabled() && await activity.inputValue() === '2' &&
			details.length === 1 && !choices.length && !writes.length);
		if (access === 'editor') {
			await complete(0).click();
			await title.fill('Local journal edit');
			ok('Editing the task resets the journal and shows its unsaved title',
				await complete(0).isVisible() && (await journal.innerText()).includes('Local journal edit'));
			await button('Reset editor').click();
		}
		await disclosure.click();
		if (access === 'reader') {
			ok('Readers can inspect activities but cannot edit, clone or delete tasks', await title.isDisabled() &&
				await field('Goal count').isDisabled() && !await preview.count() && !await button('Clone task').count() &&
				!await button('Add activity').count() && !await button('New task').count() && !await button('Delete task').count() && !writes.length);
			return;
		}
		const draft = await page.evaluate(() => sessionStorage.getItem('hs-control.draft'));
		const drafts = new Set();
		const submit = async (name, count, remove = false) => {
			const before = writes.length;
			if (!remove) await preview.click();
			await stage.click();
			await main.getByText(new RegExp('Confirmed ' + count + ' of ' + count + ' rows')).waitFor();
			const [create, ...puts] = writes.slice(before);
			ok('Separate task review draft for ' + name, create.method() === 'POST' && create.url().endsWith('/changesets') &&
				puts.length === count && !drafts.has(puts[0].url()) && puts.every(req => req.method() === 'PUT' && req.url() === puts[0].url()) &&
				await page.evaluate(() => sessionStorage.getItem('hs-control.draft')) === draft);
			drafts.add(puts[0].url());
			return puts.map(req => req.postDataJSON());
		};
		ok('A task set link blocks task deletion', await button('Delete task').isDisabled());
		await activity.selectOption('0');
		await button('Remove activity').click();
		await main.getByText(/Clear the lock or prerequisite/).waitFor();
		ok('Removing a referenced activity is blocked', await activity.locator('option').count() === 3 && !writes.length);
		await field('Prerequisite').selectOption('2');
		await preview.click();
		await main.getByText(/prerequisites contain a cycle/).waitFor();
		ok('Task activity cycles cannot be staged', !await stage.count() && !writes.length);
		await button('Reset editor').click();
		await field('Minimum players').fill('7');
		await preview.click();
		await main.getByText(/Maximum players is below minimum/).waitFor();
		ok('Inverted player requirements block a shared task draft', !await stage.count() && !writes.length);
		await field('Experience').fill('-4512');
		const hints = await main.innerText();
		ok('Task duration and encoded experience are readable', hints.includes('0h 15m 0s') &&
			hints.includes('12% of a level, capped at level 45.'));
		await button('Reset editor').click();
		await title.fill('Fixture title');
		await preview.click();
		cancel();
		const dialog = page.waitForEvent('dialog');
		await stage.click();
		ok('Cancelling task staging creates no draft', (await dialog).message().includes('11') && !writes.length);
		await field('Goal count').fill('3');
		ok('Editing an activity invalidates the reviewed task plan', !await stage.count());
		await preview.click();
		await page.route(url => url.pathname === '/api/v1/task', async route => {
			const changed = await (await route.fetch()).json();
			changed.activities[2].goalcount = '4';
			await route.fulfill({ json: changed });
		}, { times: 1 });
		await stage.click();
		await main.getByText(/Task data changed/).waitFor();
		ok('A concurrent activity update prevents stale task staging', !writes.length);
		await page.route(url => url.pathname === '/api/v1/task', async route => {
			const partial = await (await route.fetch()).json();
			partial.activities[1].taskid = '12';
			await route.fulfill({ json: partial });
		}, { times: 1 });
		await select.click();
		await main.getByText(/Task activity selection changed/).waitFor();
		ok('The editor rejects activities from another task', !await title.count() && !await stage.count());
		await open('11');
		await button('Move activity down').click();
		ok('Moving an objective preserves its lock and selection', await field('Lock activity').inputValue() === '1' &&
			await activity.inputValue() === '1' && await field('Activity description').inputValue() === 'Objective 0');
		await activity.selectOption('2');
		ok('Reordered prerequisites follow the original objective', await field('Prerequisite').inputValue() === '1');
		const moved = await submit('activity reordering', 4);
		const objective = id => moved.find(r => r.table === 'task_activities' && r.key.taskid === '11' && r.key.activityid === id)?.row;
		ok('Reordering updates only affected objective keys and header with version checks',
			moved.every(r => r.op === 'update' && r.partial && r.base_hash) &&
			moved.some(r => r.table === 'tasks' && r.key.id === '11' && r.row.lock_activity_id === '1') &&
			objective('0')?.target_name === 'Beta' && objective('1')?.target_name === 'Alpha' && objective('2')?.req_activity_id === '1');
		await open('12');
		ok('Quest-controlled activity shows Lua using the selected task and activity IDs',
			(await main.innerText()).includes('client:UpdateTaskActivity(12, 0, 1)'));
		await button('Delete task').click();
		const removed = await submit('task deletion', 2, true);
		ok('Deletion checks the original activity and task before staging both', removed.every(r => r.op === 'delete' && r.base_hash) &&
			removed.some(r => r.table === 'task_activities' && r.key.taskid === '12' && r.key.activityid === '0') &&
			removed.some(r => r.table === 'tasks' && r.key.id === '12'));
		await open('13');
		await title.fill('Broken sequence');
		await preview.click();
		await main.getByText(/Activity IDs must start at 0/).waitFor();
		await button('Reset editor').click();
		await button('Reindex activities').click();
		const repaired = await submit('activity ID repair', 2);
		ok('Reindexing a gap inserts the missing slot and deletes the displaced key',
			repaired.every(r => r.table === 'task_activities' && r.key.taskid === '13') &&
			repaired.some(r => r.key.activityid === '1' && r.op === 'insert' && r.row.target_name === 'Beta') &&
			repaired.some(r => r.key.activityid === '2' && r.op === 'delete' && r.base_hash));
		await open('14');
		ok('At twenty objectives a task cannot add or clone another activity',
			await activity.locator('option').count() === 20 && await button('Add activity').isDisabled() && await button('Clone activity').isDisabled());
		await open('16');
		ok('A selectable reward task remains read-only without its reward sets',
			await title.isDisabled() && !await preview.count() && !await button('Clone task').count() &&
			(await main.innerText()).includes('Selectable reward sets require separate management'));
		await open('11');
		await button('Clone task').click();
		const cloned = await submit('task cloning', 4);
		ok('A clone starts disabled with a new ID, preserves objectives and excludes task sets',
			cloned.every(r => r.op === 'insert') && cloned.some(r => r.table === 'tasks' && r.key.id === '37' &&
				r.row.title === 'Gate delivery (Clone)' && r.row.enabled === '0') &&
			['0','1','2'].every(id => cloned.some(r => r.table === 'task_activities' && r.key.taskid === '37' && r.key.activityid === id)));
		await page.goto(BASE + '/#/tasks');
		await button('New task').click();
		await title.fill('New fixture');
		ok('A new task starts disabled with one quest-controlled activity', await field('Task ID').inputValue() === '37' &&
			!await field('Enabled').isChecked() && await activity.locator('option').count() === 1 && await field('Goal method').inputValue() === '2');
		await field('Task ID').fill('38');
		await field('Activity description').fill('First step');
		await button('Clone activity').click();
		ok('Clone activity copies the description under a new ID', await activity.inputValue() === '1' &&
			await field('Activity description').inputValue() === 'First step');
		await field('Activity description').fill('Second step');
		await button('Add activity').click();
		await button('Remove activity').click();
		const added = await submit('task creation', 3);
		ok('A custom task ID is applied to both new objective keys', added.some(r => r.table === 'tasks' && r.key.id === '38') &&
			['First step', 'Second step'].every((text, i) => added.some(r => r.table === 'task_activities' && r.key.taskid === '38' &&
				r.key.activityid === String(i) && r.row.taskid === '38' && r.row.description_override === text)));
		await open('11');
		const pick = async (label, kind, q, id) => {
			await button('Find ' + label).click();
			if (kind === 'zone' && q === 'North') {
				await button('Next choices').click();
				await button('Use #48').waitFor();
				ok('Task picker pages through zone IDs', choices.at(-1).get('offset') === '20');
			}
			await field('Choice name or ID').fill(q);
			if (kind === 'zone' && q === 'North') ok('Changing zone search removes previous choices', !await button('Use #48').count());
			await button('Find choices').click();
			await button('Use #' + id).waitFor();
			if (kind === 'request') ok('Request group shows the first task and total uses',
				(await main.getByRole('region', { name: 'Task lookup' }).innerText()).includes('Gate blessing · 2 tasks'));
			await button('Use #' + id).click();
			const query = choices.at(-1);
			ok('Task picker resolves ' + label + ' #' + id, query.get('kind') === kind && query.get('q') === q && query.get('offset') === '0');
		};
		await pick('reward items', 'item', 'Flour', '501');
		await pick('reward items', 'item', '501', '501');
		ok('Duplicate reward choices leave the stored list intact', await field('Reward items').inputValue() === '501' &&
			(await main.innerText()).includes('Already selected.'));
		await pick('reward items', 'item', 'Bread', '502');
		await pick('activity items', 'item', 'Token', '503');
		await pick('NPCs', 'npc', '101', '101');
		await pick('zones', 'zone', 'North', '801');
		await pick('zones', 'zone', 'Lost', '10');
		await pick('replay groups', 'replay', '77', '77');
		await pick('request groups', 'request', '88', '88');
		const chosen = await submit('task and activity choices', 2);
		ok('Task selectors serialize reward, timer, zone and match lists with runtime separators',
			chosen.some(r => r.table === 'tasks' && r.key.id === '11' && r.row.reward_id_list === '501|502' &&
				r.row.replay_timer_group === '77' && r.row.request_timer_group === '88') &&
			chosen.some(r => r.table === 'task_activities' && r.key.taskid === '11' && r.key.activityid === '0' &&
				r.row.item_id_list === '503' && r.row.npc_match_list === '101' && r.row.zones === '801;10'));
	} finally {
		page.off('request', collect);
	}
}
async function checkFactionAssignments(page, details, submit, cancel) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const field = name => main.getByLabel(name, { exact: true });
	const links = main.getByRole('link', { name: /^patrol_/ });
	const search = field('Assigned NPC name or ID');
	const start = details.length;
	await page.goto(BASE + '/#/factions?mode=npc&id=604');
	await main.getByText('Assigned NPCs (8295)', { exact: true }).waitFor();
	ok('Large faction directory renders the first 100 assignments', await links.count() === 100 &&
		await button('Previous NPCs').isDisabled() && (await links.first().innerText()).includes('#20000'));
	await button('Last NPCs').click();
	ok('Faction directory last page includes the final 95 assignments', await button('Next NPCs').isDisabled() &&
		await links.count() === 95 && (await links.last().innerText()).includes('#28294'));
	await search.fill('PATROL_010');
	ok('Searching by NPC name resets the local page and includes matches from other pages',
		await links.count() === 10 && await button('Previous NPCs').isDisabled() && (await links.first().innerText()).includes('#20100'));
	await search.fill('28294');
	ok('Assignment search resolves an exact NPC ID without another detail request',
		await links.count() === 1 && (await links.first().innerText()).includes('patrol_8294') && details.length === start + 1);
	if (!submit) {
		ok('Read-only assignment browsing hides editing controls', !await field('Select NPC #28294').count() &&
			!await field('Select page NPCs').count() && !await field('Target template ID').count());
		return;
	}
	await search.fill('');
	const selectPage = field('Select page NPCs');
	for (let i = 0; i < 5; i++) {
		await selectPage.check();
		await button('Next NPCs').click();
	}
	ok('Assignment editor enforces the 500-NPC limit across pages', await selectPage.isDisabled() &&
		await field('Select NPC #20500').isDisabled() && (await main.innerText()).includes('500 selected across all pages'));
	await button('Clear NPC selection').click();
	await field('Select NPC #20000').check();
	await button('Next NPCs').click();
	await field('Select NPC #20101').check();
	await button('Previous NPCs').click();
	ok('Previous page retains selection and reports hidden NPCs', await field('Select NPC #20000').isChecked() &&
		(await main.innerText()).includes('2 selected across all pages (1 outside this page)'));
	await field('Selected NPCs only').check();
	ok('Selected-only view combines NPCs from different pages', await links.count() === 2 &&
		await field('Select NPC #20101').isChecked() && await selectPage.isChecked());
	await search.fill('28294');
	await main.getByText('No matching assignments.').waitFor();
	ok('Empty selection filter cannot select stale assignments', !await links.count() && await selectPage.isDisabled());
	await field('Selected NPCs only').uncheck();
	await field('Target template ID').fill('602');
	await button('Preview faction changes').click();
	const stage = button('Stage faction draft');
	ok('Preview includes both hidden selections and excludes the visible unselected NPC',
		(await main.innerText()).includes('Move all 2 selected NPCs') && await stage.isVisible() && !await field('Select NPC #28294').isChecked());
	await field('Select NPC #28294').check();
	ok('Changing filtered selections invalidates the prior preview', !await stage.count());
	await field('Select NPC #28294').uncheck();
	await button('Preview faction changes').click();
	cancel();
	const confirmed = page.waitForEvent('dialog');
	await stage.click();
	ok('Assignment confirmation states the complete selection size', (await confirmed).message().includes('all 2 selected NPCs'));
	const moved = await submit('Cross-page assignment', 2);
	ok('Cross-page draft includes only the two selected NPCs', ['20000', '20101'].every(id => moved.some(row =>
		row.table === 'npc_types' && row.op === 'update' && row.key.id === id && row.partial && row.base_hash &&
		row.row.npc_faction_id === '602' && Object.keys(row.row).length === 1)));
	await page.route(url => url.pathname === '/api/v1/faction', async route => {
		const partial = await (await route.fetch()).json();
		partial.npcs.pop();
		await route.fulfill({ json: partial });
	}, { times: 1 });
	await button('Preview #604').click();
	await main.getByText(/Faction selection changed/).waitFor();
	ok('Incomplete assignment response discards previous results and selection', !await links.count() &&
		!await search.count() && !await stage.count());
}
async function checkFactions(page, access, cancel) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const field = name => main.getByLabel(name, { exact: true });
	const list = [], details = [], writes = [], rows = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/factions') list.push(url.searchParams);
		if (url.pathname === '/api/v1/faction') details.push(url.searchParams);
		if (url.pathname.startsWith('/api/v1/changesets') && req.method() !== 'GET') writes.push(req);
		if (url.pathname.startsWith('/api/v1/content/') && url.pathname.endsWith('/row'))
			rows.push({ table: url.pathname.split('/')[4], key: JSON.parse(url.searchParams.get('key')) });
	};
	page.on('request', collect);
	try {
		if (access === 'denied') {
			await page.goto(BASE + '/#/factions?mode=player&id=31');
			await main.getByText(/requires content.read/).waitFor();
			ok('Faction access is checked before requesting records', !list.length && !details.length);
			return;
		}
		const preview = button('Preview faction changes');
		const stage = button('Stage faction draft');
		const open = async (mode, id) => {
			await page.goto(BASE + '/#/factions?mode=' + mode + '&id=' + id);
			await field(mode === 'player' ? 'Faction name' : 'Template name').waitFor();
		};
		await page.goto(BASE + '/#/content/faction_list');
		await main.getByRole('link', { name: 'Faction editor', exact: true }).click();
		await button('Preview #31').waitFor();
		ok('Faction directory starts in player mode and loads details on demand',
			list.at(-1).get('kind') === 'player' && !details.length && !await button('Preview #56').count());
		await button('Next factions').click();
		await button('Preview #56').waitFor();
		ok('Faction directory pages by 25', list.at(-1).get('offset') === '25' && await button('Next factions').isDisabled());
		await button('Previous factions').click();
		await button('Preview #31').waitFor();
		await field('Faction name or ID').fill('gAtE');
		ok('Pending faction searches cannot page through old results', await button('Next factions').isDisabled());
		await button('Search factions').click();
		await button('Preview #32').waitFor({ state: 'detached' });
		await button('Preview #31').click();
		await field('Faction name').waitFor();
		const text = await main.innerText();
		ok('Faction search opens a player record with NPC template, item and task references',
			list.at(-1).get('q') === 'gAtE' && details.at(-1).get('id') === '31' && text.includes('Gate keepers') &&
			text.includes('Gate delivery') && text.includes('Token') && await field('Base standing').inputValue() === '-50');
		ok('Faction modifiers retain race, class and deity targets, bounds and heroic values',
			await field('Modifier type 1').inputValue() === 'c' && await field('Modifier target 1').inputValue() === '1' &&
			await field('Modifier type 2').inputValue() === 'd' && await field('Modifier type 3').inputValue() === 'r' &&
			await field('Modifier target 2').inputValue() === '201' && await field('Use faction bounds').isChecked() &&
			await field('Minimum standing').inputValue() === '-1500' && await field('Heroic 3').inputValue() === '3');
		if (access === 'reader') {
			ok('Player faction reader has no editing actions', await field('Faction name').isDisabled() &&
				!await button('New faction').count() && !await button('Add modifier').count() && !await preview.count());
			await open('npc', '601');
			ok('Template reader cannot stage NPC moves or standing changes', await field('Template name').isDisabled() &&
				!await button('New template').count() && !await button('Add standing').count() && !await field('Select NPC #7').count() &&
				!await preview.count() && !writes.length);
			await checkFactionAssignments(page, details);
			return;
		}
		const draft = await page.evaluate(() => sessionStorage.getItem('hs-control.draft'));
		const drafts = new Set();
		const submit = async (label, count, remove = false) => {
			const start = writes.length;
			if (!remove) await preview.click();
			await stage.click();
			await main.getByText(new RegExp('Confirmed ' + count + ' of ' + count + ' rows')).waitFor();
			const [create, ...puts] = writes.slice(start);
			ok('Separate faction draft for ' + label.toLowerCase(), create.method() === 'POST' && create.url().endsWith('/changesets') &&
				puts.length === count && !drafts.has(puts[0].url()) && puts.every(req => req.method() === 'PUT' && req.url() === puts[0].url()) &&
				await page.evaluate(() => sessionStorage.getItem('hs-control.draft')) === draft);
			drafts.add(puts[0].url());
			return puts.map(req => req.postDataJSON());
		};
		ok('Linked factions cannot be deleted', await button('Delete faction').isDisabled());
		await field('Minimum standing').fill('1501');
		await preview.click();
		await main.getByText(/Minimum exceeds maximum/).first().waitFor();
		await button('Reset editor').click();
		await field('Modifier type 2').selectOption('c');
		await field('Modifier target 2').selectOption('1');
		await preview.click();
		await main.getByText(/Duplicate modifier/).waitFor();
		ok('Bounds and duplicate modifier validation prevents staging', !await stage.count() && !writes.length);
		await button('Reset editor').click();
		await field('Faction name').fill('Revised gate');
		cancel();
		await button('NPC templates').click();
		ok('Declining to discard a faction edit keeps the selected record',
			await field('Faction name').inputValue() === 'Revised gate' && details.length === 1);
		await preview.click();
		cancel();
		const prompt = page.waitForEvent('dialog');
		await stage.click();
		ok('Declining faction staging creates no draft', (await prompt).message().includes('31') && !writes.length);
		await field('Base standing').fill('-25');
		ok('Changing the reviewed standing requires another preview', !await stage.count() && !writes.length);
		await preview.click();
		await page.route(url => url.pathname === '/api/v1/faction', async route => {
			const changed = await (await route.fetch()).json();
			changed.modifiers[0].mod = '-20';
			await route.fulfill({ json: changed });
		}, { times: 1 });
		await stage.click();
		await main.getByText(/Faction data changed/).waitFor();
		ok('Concurrent modifier edits invalidate the entire faction preview before writing', !writes.length);
		await page.route(url => url.pathname === '/api/v1/faction', async route => {
			const invalid = await (await route.fetch()).json();
			invalid.modifiers[0].faction_id = '32';
			await route.fulfill({ json: invalid });
		}, { times: 1 });
		await button('Preview #31').click();
		await main.getByText(/Faction selection changed/).waitFor();
		ok('A modifier for another faction cannot be opened in the editor', !await preview.count() && !writes.length);
		await open('player', '31');
		await field('Base standing').fill('90');
		await field('Heroic 2').fill('8');
		await field('Modifier preset 1').selectOption('500');
		await button('Remove modifier 3').click();
		const updated = await submit('Standing and modifier changes', 4);
		ok('Faction changes preserve unchanged modifier IDs and patch only altered fields',
			updated.every(r => r.base_hash && (r.op === 'delete' || (r.op === 'update' && r.partial && Object.keys(r.row).length === 1))) &&
			updated.some(r => r.table === 'faction_list' && r.key.id === '31' && r.row.base === '90') &&
			updated.some(r => r.table === 'faction_base_data' && r.key.client_faction_id === '31' && r.row.unk_hero2 === '8') &&
			updated.some(r => r.table === 'faction_list_mod' && r.key.id === '71' && r.row.mod === '500') &&
			updated.some(r => r.table === 'faction_list_mod' && r.key.id === '73' && r.op === 'delete'));
		await open('player', '32');
		await field('Use faction bounds').check();
		await button('Add modifier').click();
		await field('Modifier type 1').selectOption('c');
		await field('Modifier target 1').selectOption('2');
		await field('Modifier amount 1').fill('-120');
		const additions = await submit('Missing bounds and new modifier', 2);
		ok('New bounds and modifier use the selected faction and a suggested modifier ID',
			additions.every(r => r.op === 'insert') && additions.some(r => r.table === 'faction_base_data' &&
				r.key.client_faction_id === '32' && r.row.min === '-2000' && r.row.max === '2000') &&
			additions.some(r => r.table === 'faction_list_mod' && r.key.id === '74' && r.row.faction_id === '32' &&
				r.row.mod_name === 'c2' && r.row.mod === '-120'));
		await open('player', '33');
		await button('Delete faction').click();
		const deleted = await submit('Unreferenced faction removal', 3, true);
		ok('Faction deletion includes its bounds and modifier and preserves unrelated records',
			deleted.every(r => r.op === 'delete' && r.base_hash) &&
			deleted.some(r => r.table === 'faction_list' && r.key.id === '33') &&
			deleted.some(r => r.table === 'faction_base_data' && r.key.client_faction_id === '33') &&
			deleted.some(r => r.table === 'faction_list_mod' && r.key.id === '70'));
		await page.goto(BASE + '/#/factions');
		await button('New faction').click();
		await button('Suggest free ID').click();
		await field('Faction name').fill('New faction fixture');
		const [created] = await submit('New player faction', 1);
		ok('Player faction creation proposes the first free ID', created.table === 'faction_list' && created.op === 'insert' &&
			created.key.id === '1' && created.row.name === 'New faction fixture');
		await button('NPC templates').click();
		await button('Preview #601').click();
		await field('Template name').waitFor();
		ok('Template mode resets search and loads NPC standing, task and assignment references',
			list.at(-1).get('kind') === 'npc' && !list.at(-1).get('q') && details.at(-1).get('id') === '601' &&
			await field('Primary faction ID').inputValue() === '31' && await field('Standing update 3').inputValue() === '2' &&
			(await main.innerText()).includes('Gate blessing') && await button('Delete template').isDisabled());
		await field('Standing faction ID 2').fill('31');
		await preview.click();
		await main.getByText(/Duplicate standing/).waitFor();
		await button('Reset editor').click();
		await field('Ignore primary assist').check();
		await field('Standing update 1').selectOption('3');
		const lookup = async (location, search, q, id) => {
			await button(location).click();
			await field('Lookup name or ID').fill(q);
			await button(search).click();
			await button('Use #' + id).click();
		};
		await lookup('Choose faction 2', 'Find player factions', '35', '35');
		await field('Select NPC #7').check();
		await lookup('Choose template', 'Find templates', 'scouts', '602');
		rows.length = 0;
		const matrix = await submit('Standing matrix and selected NPC move', 5);
		const entry = (op, id) => matrix.find(r => r.table === 'npc_faction_entries' && r.op === op &&
			r.key.npc_faction_id === '601' && r.key.faction_id === id);
		ok('Changing a standing target replaces its composite key and preserves other matrix rows',
			matrix.some(r => r.table === 'npc_faction' && r.key.id === '601' && r.row.ignore_primary_assist === '1') &&
			entry('update', '31')?.row.temp === '3' && entry('delete', '32')?.base_hash && entry('insert', '35')?.row.temp === '1' &&
			rows.some(r => r.table === 'faction_list' && r.key.id === '35'));
		ok('Only selected NPCs move to a verified template',
			rows.some(r => r.table === 'npc_faction' && r.key.id === '602') &&
			matrix.some(r => r.table === 'npc_types' && r.key.id === '7' && r.op === 'update' && r.partial && r.base_hash &&
				r.row.npc_faction_id === '602' && Object.keys(r.row).length === 1));
		await button('Preview #601').click();
		await field('Select all NPCs').check();
		const cleared = await submit('Bulk unassignment', 2);
		ok('Target zero detaches both NPCs without modifying the template',
			['7', '101'].every(id => cleared.some(r => r.table === 'npc_types' && r.key.id === id && r.row.npc_faction_id === '0')));
		await button('New template').click();
		await button('Suggest free ID').click();
		await field('Template name').fill('New template fixture');
		await lookup('Choose primary', 'Find player factions', 'gate', '31');
		await button('Add standing').click();
		await field('Standing faction ID 1').fill('31');
		await field('Player change 1').fill('-14');
		await field('NPC reaction 1').selectOption('-1');
		await button('Copy standing 1').click();
		await field('Standing faction ID 2').fill('32');
		const template = await submit('New NPC template', 3);
		ok('A copied standing preserves reaction and player change under a new faction key',
			template.some(r => r.table === 'npc_faction' && r.key.id === '1' && r.row.primaryfaction === '31') &&
			['31','32'].every(id => template.some(r => r.table === 'npc_faction_entries' && r.op === 'insert' &&
				r.key.npc_faction_id === '1' && r.key.faction_id === id && r.row.value === '-14' && r.row.npc_value === '-1')));
		await button('Preview #603').click();
		await button('Delete template').click();
		const [empty] = await submit('Unused template removal', 1, true);
		ok('Deleting an unused template checks the published header', empty.op === 'delete' && empty.base_hash &&
			empty.table === 'npc_faction' && empty.key.id === '603');
		await checkFactionAssignments(page, details, submit, cancel);
	} finally {
		page.off('request', collect);
	}
}
async function checkLoot(page, access, cancel) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const link = name => main.getByRole('link', { name, exact: true });
	const field = name => main.getByLabel(name, { exact: true });
	const rowURL = (table, key) => '#/content/' + table + '/row?key=' + encodeURIComponent(JSON.stringify(key));
	const searches = [], previews = [], choices = [], writes = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/loot-tables') searches.push(url.searchParams);
		if (url.pathname === '/api/v1/loot-table') previews.push(url.searchParams.get('id'));
		if (url.pathname === '/api/v1/loot-choices') choices.push(url.searchParams);
		if (url.pathname.startsWith('/api/v1/changesets') && req.method() !== 'GET') writes.push(req);
	};
	page.on('request', collect);
	try {
		if (access === 'denied') {
			await page.goto(BASE + '/#/loot?id=55');
			await main.getByText(/requires content.read/).waitFor();
			ok('Loot access is checked before requests', !searches.length && !previews.length && !choices.length);
			return;
		}
		await page.goto(BASE + '/#/content/loottable');
		await link('Loot editor').click();
		const select = button('Preview #55');
		await select.waitFor();
		ok('Loot list includes unassigned tables without loading details', !previews.length && await button('Preview #58').isVisible());
		await select.click();
		const action = access === 'reader' ? 'View' : 'Edit';
		const table = link(action + ' table #55');
		await table.waitFor();
		const text = await main.innerText();
		ok('Loot preview resolves items, restrictions and exact row keys', previews[0] === '55' &&
			text.includes('Flour') && text.includes('Required gate') && text.includes('Disabled winter') &&
			await table.getAttribute('href') === rowURL('loottable', { id: '55' }) &&
			await link(action + ' drop #301').getAttribute('href') === rowURL('lootdrop', { id: '301' }) &&
			await link(action + ' link #301').getAttribute('href') === rowURL('loottable_entries', { loottable_id: '55', lootdrop_id: '301' }) &&
			await link(action + ' item #501').getAttribute('href') === rowURL('lootdrop_entries', { lootdrop_id: '301', item_id: '501' }));
		if (access === 'reader') {
			ok('Loot readers cannot stage changes, create tables or detach NPCs', !writes.length && !await link('New loot table').count() &&
				!await button('Clone table').count() && !await button('Unlink NPC #7').count() && !await button('Add item to #301').count());
			return;
		}
		await button('Collapse all drops').click();
		ok('Loot summaries remain visible when item lists are collapsed', !await link('Edit item #501').isVisible() &&
			await main.getByText(/Drop #301 · Gate supplies/).isVisible());
		await button('Expand all drops').click();
		ok('Shared drop deletion is blocked while unlinking remains available', await button('Delete drop #301').isDisabled() &&
			await button('Unlink drop #301').isEnabled() && await button('Delete drop #302').isEnabled());
		await button('Preview #56').click();
		await link('Edit table #56').waitFor();
		ok('Global loot references prevent table removal', await button('Remove table').isDisabled());
		await button('Preview #57').click();
		await main.getByText(/Missing drop #303/).first().waitFor();
		ok('Unresolved drops and items remain visible and block cloning', (await main.innerText()).includes('Missing item #9901') &&
			await button('Clone table').isDisabled() && await button('Clone drop #304').isDisabled());
		await button('Next tables').click();
		await button('Preview #105').waitFor();
		ok('Loot pages advance by fifty and discard previous details', searches.at(-1).get('offset') === '50' &&
			await button('Next tables').isDisabled() && !await link('Edit table #57').count());
		await button('Previous tables').click();
		await select.waitFor();
		await field('Loot table name or ID').fill('guard');
		await field('Drop name or ID').fill('supplies');
		await field('Loot item name or ID').fill('flour');
		await button('Search loot').click();
		await button('Preview #56').waitFor({ state: 'detached' });
		await select.waitFor();
		const query = searches.at(-1);
		ok('Loot filters combine table, drop and item', query.get('q') === 'guard' && query.get('drop') === 'supplies' &&
			query.get('item') === 'flour' && query.get('offset') === '0' && !await button('Preview #57').count());
		await field('Loot item name or ID').fill('503');
		await button('Search loot').click();
		await main.getByText('No matching loot tables.').waitFor();
		ok('An item in another drop on the same table does not match', searches.at(-1).get('item') === '503' &&
			searches.at(-1).get('drop') === 'supplies' && !await select.count());
		await button('Reset filters').click();
		await button('Preview #56').waitFor();
		await link('New loot table').click();
		ok('New loot table proposes the next published ID', await main.locator('#f-id').inputValue() === '106');
		await page.goto(BASE + '/#/loot?id=55');
		await table.waitFor();
		const preview = button('Preview loot changes');
		const stage = button('Stage loot draft');
		const draft = await page.evaluate(() => sessionStorage.getItem('hs-control.draft'));
		await button('Remove table').click();
		await preview.click();
		cancel();
		const dialog = page.waitForEvent('dialog');
		await stage.click();
		ok('Cancelling loot removal creates no draft', (await dialog).message().includes('55') && !writes.length);
		await page.route(url => url.pathname === '/api/v1/loot-table', async route => {
			const latest = await (await route.fetch()).json();
			latest.drops[0].uses = '3';
			await route.fulfill({ json: latest });
		}, { times: 1 });
		await stage.click();
		await main.getByText(/Loot data changed/).waitFor();
		ok('Loot staging detects changed drop sharing before creating the draft', !writes.length);
		await select.click();
		await button('Add item to #301').click();
		await field('Choice name or ID').fill('503');
		await button('Find choices').click();
		await button('Use #503').click();
		await preview.click();
		await page.route(url => url.pathname === '/api/v1/loot-choices', route =>
			route.fulfill({ json: { total: 0, items: [] } }), { times: 1 });
		await stage.click();
		await main.getByText(/Loot data changed/).waitFor();
		ok('A removed loot choice blocks staging before draft creation', !writes.length && choices.at(-1).get('q') === '503');
		const drafts = new Set();
		const run = async (operation, count, setup) => {
			await select.click();
			await button(operation).click();
			if (setup) await setup();
			const start = writes.length;
			await preview.click();
			await stage.click();
			await main.getByText(new RegExp('Confirmed ' + count + ' of ' + count + ' rows')).waitFor();
			const [create, ...puts] = writes.slice(start);
			ok(operation + ' stages a separate loot review draft', create.method() === 'POST' && create.url().endsWith('/changesets') &&
				puts.length === count && !drafts.has(puts[0].url()) && puts.every(req => req.method() === 'PUT' && req.url() === puts[0].url()) &&
				await page.evaluate(() => sessionStorage.getItem('hs-control.draft')) === draft);
			drafts.add(puts[0].url());
			return puts.map(req => req.postDataJSON());
		};
		const nameTarget = id => async () => {
			ok('Loot copy suggests free ID ' + id, await field('Target ID').inputValue() === id);
			await field('Target name').fill('Copy ' + id);
		};
		const clone = await run('Clone table', 3, nameTarget('106'));
		ok('Table clone copies cash and roll settings and links existing drops', clone.every(r => r.op === 'insert') &&
			clone.some(r => r.table === 'loottable' && r.key.id === '106' && r.row.name === 'Copy 106' && r.row.avgcoin === '25') &&
			['301', '302'].every(id => clone.some(r => r.table === 'loottable_entries' && r.key.loottable_id === '106' &&
				r.key.lootdrop_id === id && r.row.probability === '75')));
		const copy = await run('Clone drop #301', 4, nameTarget('305'));
		ok('Drop clone preserves both items and their restrictions in a new drop', copy.every(r => r.op === 'insert') &&
			copy.some(r => r.table === 'lootdrop' && r.key.id === '305' && r.row.name === 'Copy 305') &&
			copy.some(r => r.table === 'loottable_entries' && r.key.lootdrop_id === '305' && r.key.loottable_id === '55') &&
			['501', '502'].every(id => copy.some(r => r.table === 'lootdrop_entries' && r.key.lootdrop_id === '305' &&
				r.key.item_id === id && r.row.chance === '40' && r.row.content_flags === 'gate')));
		const choose = (kind, q, id) => async () => {
			await field('Choice name or ID').fill(q);
			await button('Find choices').click();
			await button('Use #' + id).click();
			ok('Loot picker searches published ' + kind + ' choices', choices.at(-1).get('kind') === kind && choices.at(-1).get('q') === q);
		};
		const [item] = await run('Add item to #301', 1, choose('item', 'token', '503'));
		ok('Adding an item stages the selected composite key and initial chance', item.op === 'insert' && item.table === 'lootdrop_entries' &&
			item.key.lootdrop_id === '301' && item.key.item_id === '503' && item.row.chance === '10' && item.row.item_charges === '1');
		const [attach] = await run('Link drop', 1, choose('drop', '304', '304'));
		ok('Linking an existing drop stages only a link', attach.op === 'insert' && attach.table === 'loottable_entries' &&
			attach.key.loottable_id === '55' && attach.key.lootdrop_id === '304' && attach.row.probability === '100');
		const [unlink] = await run('Unlink drop #301', 1);
		ok('Unlinking a shared drop retains its items', unlink.op === 'delete' && unlink.base_hash && unlink.table === 'loottable_entries' &&
			unlink.key.lootdrop_id === '301' && unlink.key.loottable_id === '55');
		const create = await run('Add drop', 2, nameTarget('305'));
		ok('A new drop includes a link to the selected table', create.every(r => r.op === 'insert') &&
			create.some(r => r.table === 'lootdrop' && r.key.id === '305') &&
			create.some(r => r.table === 'loottable_entries' && r.key.loottable_id === '55' && r.key.lootdrop_id === '305'));
		const deleted = await run('Delete drop #302', 3);
		ok('Deleting an exclusive drop removes its one link, item entry and header', deleted.every(r => r.op === 'delete' && r.base_hash) &&
			deleted.some(r => r.table === 'loottable_entries' && r.key.lootdrop_id === '302') &&
			deleted.some(r => r.table === 'lootdrop_entries' && r.key.lootdrop_id === '302' && r.key.item_id === '503') &&
			deleted.some(r => r.table === 'lootdrop' && r.key.id === '302'));
		const [npc] = await run('Unlink NPC #7', 1);
		ok('Detaching an NPC changes only its loot reference', npc.table === 'npc_types' && npc.key.id === '7' && npc.op === 'update' &&
			npc.base_hash && npc.partial && npc.row.loottable_id === '0' && Object.keys(npc.row).length === 1);
		const remove = await run('Remove table', 4);
		ok('Table removal detaches NPC and both links while preserving drop records',
			remove.every(r => r.base_hash) && remove.some(r => r.table === 'npc_types' && r.op === 'update' && r.partial &&
				r.key.id === '7' && r.row.loottable_id === '0' && Object.keys(r.row).length === 1) &&
			remove.filter(r => r.table === 'loottable_entries' && r.op === 'delete' && r.key.loottable_id === '55').length === 2 &&
			remove.some(r => r.table === 'loottable' && r.op === 'delete' && r.key.id === '55'));
		const before = writes.length;
		await link('Edit item #501').click();
		const save = main.getByRole('button', { name: /^Save to draft/ });
		await main.locator('#f-chance').fill('150');
		await main.locator('#f-npc_max_level').fill('5');
		ok('Loot item editor rejects reversed NPC level bounds', await save.isDisabled() && writes.length === before);
		await main.locator('#f-npc_max_level').fill('0');
		await save.click();
		await main.getByText(/Saved to change set/).waitFor();
		const edit = writes.at(-1).postDataJSON();
		ok('Loot row accepts an unbounded maximum and a relative weight above 100', writes.length === before + 1 &&
			edit.op === 'update' && edit.table === 'lootdrop_entries' && edit.base_hash && edit.key.lootdrop_id === '301' &&
			edit.key.item_id === '501' && edit.row.npc_max_level === '0' && edit.row.chance === '150');
	} finally {
		page.off('request', collect);
	}
}
async function checkMerchants(page, access, cancel) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const link = name => main.getByRole('link', { name, exact: true });
	const field = name => main.getByLabel(name, { exact: true });
	const rowField = name => main.locator('#f-' + name);
	const searches = [], previews = [], writes = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/merchants') searches.push(url.searchParams);
		if (url.pathname === '/api/v1/merchant') previews.push(url.searchParams.get('id'));
		if (url.pathname.startsWith('/api/v1/changesets') && req.method() !== 'GET') writes.push(req);
	};
	page.on('request', collect);
	try {
		if (access === 'denied') {
			await page.goto(BASE + '/#/merchants?id=4001');
			await main.getByText(/requires content.read/).waitFor();
			ok('Merchant access is checked before querying lists or inventory', !searches.length && !previews.length);
			return;
		}
		await page.goto(BASE + '/#/content/merchantlist');
		await link('Merchant lists').click();
		await button('Preview #4001').waitFor();
		ok('Merchant lists include unassigned inventories without preloading slots',
			!previews.length && await button('Preview #4002').isVisible());
		await button('Preview #4001').click();
		const slot = link(access === 'reader' ? 'View slot #1' : 'Edit slot #1');
		await slot.waitFor();
		const text = await main.innerText();
		ok('Merchant preview resolves the shared NPCs, prices, restrictions and exact slot key',
			previews[0] === '4001' && text.includes('fixture_sentry_1') && text.includes('Flour') &&
			text.includes('1 pp 2 gp 3 sp 4 cp') && text.includes('Level 12+') && text.includes('Probability 70%') &&
			text.includes('Required flags winter') && await slot.getAttribute('href') === '#/content/merchantlist/row?key=' +
				encodeURIComponent('{"merchantid":"4001","slot":"1"}'));
		if (access === 'reader') {
			ok('Merchant reader cannot add, move or remove inventory',
				!await link('New merchant').count() && !await link('Add slot').count() && !await link('Edit slot #1').count() &&
				!await button('Move slot #2 up').count() && !await button('Remove merchant list').count() && !writes.length);
			return;
		}
		await button('Preview #4002').click();
		await link('View slot #0').waitFor();
		ok('Legacy slot zero remains visible but blocks moving a neighbor into it and deleting the whole list',
			await button('Move slot #1 up').isDisabled() && await button('Remove merchant list').isDisabled() &&
			!await link('Edit slot #0').count());
		await button('Next merchants').click();
		await button('Preview #4026').waitFor();
		ok('Merchant paging clears the previous inventory', searches.at(-1).get('offset') === '25' &&
			await button('Next merchants').isDisabled() && !await slot.count());
		await button('Preview #4026').click();
		await main.getByText('Missing item #9901', { exact: true }).waitFor();
		ok('Merchant inventory retains unresolved item IDs', previews.at(-1) === '4026');
		await button('Previous merchants').click();
		await button('Preview #4001').waitFor();
		await field('Merchant name or ID').fill('sentry');
		await field('Item name or ID').fill('flou');
		await field('Merchant zone').fill('WEST');
		await field('Merchant version').fill('0');
		await button('Search merchants').click();
		await main.getByText(/No matching merchants/).waitFor();
		await field('Merchant version').fill('-1');
		await button('Search merchants').click();
		await button('Preview #4001').waitFor();
		const query = searches.at(-1);
		ok('Merchant filters combine NPC, item and zone across versions',
			query.get('q') === 'sentry' && query.get('item') === 'flou' && query.get('zone') === 'west' &&
			query.get('version') === '-1' && !await button('Preview #4002').count());
		await main.getByText('Browse merchant zones', { exact: true }).click();
		await field('Zone name or number').fill('North Gate');
		await button('Find zones').click();
		await button('Use north version 0').click();
		await field('Merchant name or ID').fill('4026');
		await field('Item name or ID').fill('8001');
		await button('Search merchants').click();
		await button('Preview #4026').waitFor();
		ok('Merchant zone picker and exact numeric filters target one list and version',
			searches.at(-1).get('zone') === 'north' && searches.at(-1).get('version') === '0' &&
			searches.at(-1).get('item') === '8001' && !await button('Preview #4001').count());
		await button('Reset filters').click();
		await button('Preview #4002').waitFor();
		await link('New merchant').click();
		ok('Merchant creation suggests a free list ID and first slot',
			await rowField('merchantid').inputValue() === '4027' && await rowField('slot').inputValue() === '1');
		const open = async () => {
			await page.goto(BASE + '/#/merchants?id=4001');
			await slot.waitFor();
		};
		await open();
		await link('Add slot').click();
		ok('Adding inventory preserves the selected merchant and advances the slot',
			await rowField('merchantid').inputValue() === '4001' && await rowField('slot').inputValue() === '3');
		await field('Merchant item name or ID').fill('Token');
		await button('Find merchant item').click();
		await button('Token (#503)').click();
		await main.getByRole('checkbox', { name: 'Warrior', exact: true }).uncheck();
		ok('Merchant class checkboxes preserve the other eligibility bits', await rowField('classes_required').inputValue() === '65534');
		await rowField('probability').fill('101');
		const save = main.getByRole('button', { name: /^Save to draft/ });
		ok('Merchant row rejects invalid probability before drafting', await save.isDisabled() && !writes.length);
		await rowField('probability').fill('90');
		await save.click();
		await main.getByText(/inserts this row/).waitFor();
		const add = writes[0].postDataJSON();
		ok('Merchant item picker inserts the chosen item in the active draft',
			writes.length === 1 && add.table === 'merchantlist' && add.op === 'insert' &&
			add.key.merchantid === '4001' && add.key.slot === '3' && add.row.item === '503' && add.row.probability === '90' && add.row.classes_required === '65534');
		await open();
		const draft = await page.evaluate(() => sessionStorage.getItem('hs-control.draft'));
		const stage = button('Stage merchant draft');
		await button('Move slot #2 up').click();
		cancel();
		const confirm = page.waitForEvent('dialog');
		await stage.click();
		ok('Declining a merchant move creates no draft', (await confirm).message().includes('#4001') && writes.length === 1);
		await page.route(url => url.pathname === '/api/v1/merchant', async route => {
			const latest = await (await route.fetch()).json();
			latest.items[0].row.probability = '60';
			await route.fulfill({ json: latest });
		}, { times: 1 });
		await stage.click();
		await main.getByText(/Merchant data changed/).waitFor();
		ok('Concurrent inventory change stops the merchant draft before writing', writes.length === 1);
		const stageRows = async action => {
			await button('Preview #4001').click();
			await button(action).click();
			const before = writes.length;
			await stage.click();
			await main.getByText(/Confirmed 2 of 2 rows/).waitFor();
			const [create, ...puts] = writes.slice(before);
			ok(action + ' uses a separate review draft', create.method() === 'POST' && create.url().endsWith('/changesets') &&
				puts.length === 2 && puts.every(r => r.method() === 'PUT' && r.url() === puts[0].url() && r.url() !== writes[0].url()) &&
				await page.evaluate(() => sessionStorage.getItem('hs-control.draft')) === draft);
			return puts.map(req => req.postDataJSON()).sort((a, b) => Number(a.key.slot) - Number(b.key.slot));
		};
		const swapped = await stageRows('Move slot #2 up');
		ok('Merchant reorder moves all item restrictions while retaining the published slot keys',
			swapped.every((r, i) => r.op === 'update' && r.base_hash && r.key.merchantid === '4001' && r.key.slot === String(i + 1) &&
				!('slot' in r.row) && !('merchantid' in r.row)) && swapped[0].row.item === '502' && swapped[1].row.item === '501' &&
			swapped[0].row.level_required === '12' && swapped[0].row.probability === '70' && swapped[0].row.content_flags === 'winter' &&
			swapped[0].row.alt_currency_cost === '8' && swapped[1].row.content_flags === '');
		const removed = await stageRows('Remove merchant list');
		ok('Removing a merchant stages only published slot deletions without publishing',
			removed.every((r, i) => r.table === 'merchantlist' && r.op === 'delete' && r.base_hash &&
				r.key.merchantid === '4001' && r.key.slot === String(i + 1)) && writes.length === 7 && writes[2].url() !== writes[5].url());
		await slot.click();
		await rowField('level_required').fill('9');
		await save.click();
		await main.getByText(/Saved to change set/).waitFor();
		const edit = writes.at(-1).postDataJSON();
		ok('Single-slot edits retain the composite key and base hash in the active draft',
			writes.at(-1).url() === writes[0].url() && edit.op === 'update' && edit.partial && edit.base_hash &&
			edit.key.merchantid === '4001' && edit.key.slot === '1' && edit.row.level_required === '9');
		await link('Merchant lists').click();
		await link('New merchant').click();
		await rowField('item').fill('501');
		await save.click();
		await main.getByText(/inserts this row/).waitFor();
		const first = writes.at(-1).postDataJSON();
		ok('Creating the first slot defines a new inventory without assigning it to any NPC',
			writes.length === 9 && writes.at(-1).url() === writes[0].url() && first.table === 'merchantlist' &&
			first.op === 'insert' && first.key.merchantid === '4027' && first.key.slot === '1' && first.row.item === '501');
	} finally {
		page.off('request', collect);
	}
}
async function checkNpcAssignments(page, editable) {
	const main = page.locator('main');
	const summary = main.getByText('NPC assignments', { exact: true });
	const select = name => main.getByRole('combobox', { name, exact: true });
	const button = name => main.getByRole('button', { name, exact: true });
	const link = name => main.getByRole('link', { name, exact: true });
	const formValue = field => main.locator('#f-' + field).inputValue();
	const field = select('Assignment field');
	const search = main.getByRole('searchbox', { name: 'Assignment search' });
	const reads = [], writes = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/npc-choices') reads.push(url.searchParams);
		if (url.pathname.startsWith('/api/v1/changesets') && req.method() !== 'GET') writes.push(req);
	};
	page.on('request', collect);
	try {
		await page.goto(BASE + '/#/content/npc_types/row?key=' + encodeURIComponent('{"id":"103"}'));
		await main.locator('#f-merchant_id').waitFor();
		await summary.click();
		if (!editable) {
			await field.selectOption('merchant_id');
			await search.fill('4001');
			await button('Find choices').click();
			await main.getByText('Test merchant 1', { exact: true }).waitFor();
			ok('NPC readers can inspect assignment choices without applying them',
				await main.locator('#f-merchant_id').isDisabled() && !await button('Clear assignment').count() &&
				await select('NPC class').isDisabled() && await select('NPC race').isDisabled() && await select('NPC body type').isDisabled() &&
				!await button('Use #4001').count() && reads.length === 1 && !writes.length);
			return;
		}
		await select('NPC class').selectOption('3');
		await select('NPC race').selectOption('1');
		await select('NPC body type').selectOption('3');
		ok('Named class, race and body type options fill NPC fields without looking up assignments',
			await formValue('class') === '3' && await formValue('race') === '1' && await formValue('bodytype') === '3' && !reads.length);
		await field.selectOption('merchant_id');
		await button('Find choices').click();
		await button('Use #4001').waitFor();
		await button('Next choices').click();
		await button('Use #4026').waitFor();
		ok('Merchant assignments page by 25 and show the final slot count',
			reads.at(-1).get('field') === 'merchant_id' && reads.at(-1).get('offset') === '25' &&
			await button('Next choices').isDisabled() && await main.getByText('Test merchant 26', { exact: true }).isVisible() &&
			await main.locator('tbody tr').filter({ hasText: 'Test merchant 26' }).getByText('27', { exact: true }).isVisible());
		await button('Previous choices').click();
		await button('Use #4001').waitFor();
		await search.fill('é'.repeat(41));
		ok('Assignment search discards old choices on input and enforces its UTF-8 limit',
			!await button('Use #4001').count() && await button('Find choices').isDisabled());
		await search.fill('4001');
		await button('Find choices').click();
		await button('Use #4001').click();
		await button('Clear assignment').click();
		ok('Clearing the merchant selection restores zero and removes the inventory link',
			await formValue('merchant_id') === '0' && !await link('Merchant inventory').count());
		const choices = [
			['merchant_id', '4026', '4026'], ['loottable_id', 'cache', '56'], ['npc_faction_id', 'gate', '601'],
			['npc_spells_id', 'Appren', '50'], ['npc_spells_effects_id', 'cold', '71'], ['alt_currency_id', 'token', '91'],
		];
		for (const [column, query, id] of choices) {
			await field.selectOption(column);
			await search.fill(query);
			await button('Find choices').click();
			await button('Use #' + id).click();
			const params = reads.at(-1);
			ok('NPC assignment ' + column + ' uses the selected ID', params.get('field') === column &&
				params.get('q') === query && params.get('offset') === '0' && await formValue(column) === id);
		}
		ok('NPC assignment links follow the local choices before saving',
			await link('Merchant inventory').getAttribute('href') === '#/content/merchantlist?merchantid=4026' &&
			await link('Faction entries').getAttribute('href') === '#/content/npc_faction_entries?npc_faction_id=601' &&
			await link('Faction editor').getAttribute('href') === '#/factions?mode=npc&id=601' &&
			await link('Alternate currency').getAttribute('href') === '#/content/alternate_currency/row?key=' + encodeURIComponent('{"id":"91"}') &&
			await link('NPC spell lists').getAttribute('href') === '#/npc-spell-lists?id=50' && !writes.length);
		await main.getByRole('button', { name: /^Save to draft/ }).click();
		await main.getByText(/Saved to change set/).waitFor();
		const edit = writes[0].postDataJSON();
		ok('NPC assignments produce one version-checked draft update with numeric IDs only',
			writes.length === 1 && writes[0].method() === 'PUT' && edit.table === 'npc_types' && edit.key.id === '103' &&
			edit.base_hash && edit.op === 'update' && edit.partial && Object.keys(edit.row).length === choices.length + 3 &&
			edit.row.class === '3' && edit.row.race === '1' && edit.row.bodytype === '3' &&
			choices.every(([column, , id]) => edit.row[column] === id));
	} finally {
		page.off('request', collect);
	}
}
async function checkNpcEditor(page, editable) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const link = name => main.getByRole('link', { name, exact: true });
	const input = name => main.locator('#f-' + name);
	const slider = name => main.getByRole('slider', { name, exact: true });
	const writes = [], lootReads = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/npc-loot') lootReads.push(url.searchParams.get('id'));
		if (new URL(req.url()).pathname.startsWith('/api/v1/changesets') && req.method() !== 'GET') writes.push(req);
	};
	page.on('request', collect);
	try {
		await page.goto(BASE + '/#/content/npc_types/row?key=' + encodeURIComponent('{"id":"101"}'));
		await input('level').waitFor();
		ok('NPC row links the selected spawn groups, spell list and loot table',
			await link('Loot editor').getAttribute('href') === '#/loot?id=57' &&
			await link('Inspect spawn groups').getAttribute('href') === '#/spawn-editor?npc=101' &&
			await link('NPC spell lists').getAttribute('href') === '#/npc-spell-lists?id=3002' &&
			await link('Emote lines').getAttribute('href') === '#/content/npc_emotes?emoteid=42' &&
			await link('Loot entries').getAttribute('href') === '#/content/loottable_entries?loottable_id=57' &&
			await link('Loot table').getAttribute('href') === '#/content/loottable/row?key=' + encodeURIComponent('{"id":"57"}'));
		const loot = main.getByText('Published NPC loot', { exact: true });
		ok('NPC loot waits for an explicit request', !lootReads.length);
		await loot.click();
		const drop = main.locator('summary').filter({ hasText: '#304 Broken supplies' });
		await drop.waitFor();
		ok('NPC loot shows stored currency, roll settings and missing drop references',
			lootReads.join() === '101' && (await main.innerText()).includes('Cash 10–45 · Average 25') &&
			(await drop.innerText()).includes('75% × 2 · 2 items') && await main.getByText(/#303 Missing drop/).isVisible());
		await drop.click();
		const item = main.locator('tbody tr').filter({ has: page.getByRole('link', { name: '#501 Flour', exact: true }) });
		const text = await item.innerText();
		ok('NPC drop preview links the published item and drop, preserves filters and flags missing items',
			await link('Open drop').getAttribute('href') === '#/content/lootdrop/row?key=' + encodeURIComponent('{"id":"304"}') &&
			await link('#501 Flour').getAttribute('href') === '#/content/items/row?key=' + encodeURIComponent('{"id":"501"}') &&
			text.includes('40% × 3') && text.includes('8–20') && text.includes('2–64') &&
			text.includes('Expansion 1–6 · Required gate · Disabled winter') && await main.getByText('Missing item #9901').isVisible());
		await loot.click();
		await drop.waitFor({ state: 'detached' });
		if (!editable) {
			await page.route(url => url.pathname === '/api/v1/npc-loot', route =>
				route.fulfill({ json: { id: '102', loottable_id: '0', loottable: null, drops: [] } }), { times: 1 });
			await loot.click();
			await main.getByText(/NPC selection changed/).waitFor();
			ok('NPC loot refuses a mismatched response without showing previous entries',
				!await drop.count() && !await main.getByText('No loot table assigned.').count());
		}
		const apply = button('Apply suggested combat');
		const fill = button('Auto-fill level stats');
		const abilities = main.getByText('Edit special abilities', { exact: true });
		if (!editable) {
			ok('NPC readers cannot change combat, ranges or special abilities',
				await input('special_abilities').isDisabled() && (!await apply.count() || await apply.isDisabled()) &&
				(!await fill.count() || await fill.isDisabled()) && (!await slider('Aggro radius').count() || await slider('Aggro radius').isDisabled()) &&
				!await abilities.count() && !writes.length);
			return;
		}
		await input('level').fill('60');
		await apply.click();
		ok('Suggested combat changes damage and attack settings without overwriting HP or AC',
			await input('mindmg').inputValue() === '72' && await input('maxdmg').inputValue() === '150' &&
			await input('attack_delay').inputValue() === '25' && await input('attack_speed').inputValue() === '0' &&
			await input('attack_count').inputValue() === '2' && await input('hp').inputValue() === '60' &&
			await input('AC').inputValue() === '20');
		await fill.click();
		ok('NPC level defaults calculate HP and AC from the edited level',
			await input('hp').inputValue() === '3240' && await input('AC').inputValue() === '210');
		await input('aggroradius').fill('95');
		ok('NPC aggro range tracks direct field edits', await slider('Aggro radius').inputValue() === '95');
		await slider('Aggro radius').press('ArrowRight');
		await slider('Assist radius').press('ArrowLeft');
		const rings = main.getByRole('img', { name: 'NPC ranges' }).locator('circle');
		ok('Aggro and assist sliders update the matching NPC fields',
			await input('aggroradius').inputValue() === '100' && await input('assistradius').inputValue() === '65' &&
			Number(await rings.nth(0).getAttribute('r')) > Number(await rings.nth(1).getAttribute('r')));
		await abilities.click();
		const code = main.getByLabel('Ability code', { exact: true });
		ok('NPC ability editor starts with the stored code', await code.inputValue() === '24,1');
		const next = '1,1,6000,97^6,1';
		await code.fill(next);
		await button('Load abilities').click();
		ok('Loading an ability code only previews it', await input('special_abilities').inputValue() === '24,1');
		await button('Apply abilities to form').click();
		ok('Applying NPC suggestions and abilities leaves changes local until Save',
			await input('special_abilities').inputValue() === next && !writes.length);
		await main.getByRole('button', { name: /^Save to draft/ }).click();
		await main.getByText(/Saved to change set/).waitFor();
		const edit = writes[0].postDataJSON();
		ok('NPC draft preserves the base hash and changes only edited gameplay fields',
			writes.length === 1 && writes[0].method() === 'PUT' && edit.table === 'npc_types' && edit.key.id === '101' &&
			edit.base_hash && edit.partial && edit.op === 'update' && edit.row.special_abilities === next &&
			edit.row.level === '60' && edit.row.hp === '3240' && edit.row.AC === '210' &&
			edit.row.aggroradius === '100' && edit.row.assistradius === '65' && !('face' in edit.row) && !('name' in edit.row));
	} finally {
		page.off('request', collect);
	}
}
async function checkNpcBatch(page) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const pick = id => main.getByRole('checkbox', { name: 'Select NPC #' + id, exact: true });
	const bulk = main.getByRole('region', { name: 'Bulk NPC edit' });
	const field = name => bulk.getByRole(['NPC field', 'Operation'].includes(name) ? 'combobox' : 'textbox', { name, exact: true });
	const searches = [], writes = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/npc-search') searches.push(url.searchParams);
		if (url.pathname.startsWith('/api/v1/changesets') && req.method() !== 'GET') writes.push(req);
	};
	page.on('request', collect);
	try {
		const draft = await page.evaluate(() => sessionStorage.getItem('hs-control.draft'));
		await page.goto(BASE + '/#/npc-search');
		await pick('7').check();
		await pick('101').check();
		await main.getByText(/Selected IDs: 7, 101/).waitFor();
		await main.locator('#npc-zone').fill('NORTH');
		await main.locator('#npc-version').fill('1');
		ok('Editing the NPC zone clears the selection before the next search', !await bulk.count());
		await button('Search NPCs').click();
		await main.getByText('No matching NPCs.').waitFor();
		ok('NPC zone version is exact and never falls back to version zero',
			searches.at(-1).get('zone') === 'north' && searches.at(-1).get('version') === '1' &&
			await main.getByText('Matching NPCs in north version 1: 0').isVisible());
		await main.getByText('Browse NPC zones', { exact: true }).click();
		const zones = main.getByRole('region', { name: 'NPC zones' });
		await zones.getByRole('searchbox', { name: 'Zone name or number' }).fill('North Gate');
		await button('Find zones').click();
		await button('Use north version 0').click();
		await button('Search NPCs').click();
		await pick('102').waitFor();
		const names = main.getByRole('checkbox', { name: /^Select NPC #/ });
		ok('NPC zone picker requests exact version zero with uppercase names first',
			searches.at(-1).get('version') === '0' && searches.at(-1).get('sort') === 'zone_name' &&
			await main.getByText('Matching NPCs in north version 0: 2').isVisible() &&
			await names.count() === 2 && await names.first().getAttribute('aria-label') === 'Select NPC #102');
		await button('Select page').click();
		await main.getByText(/Selected IDs: 102, 125/).waitFor();
		await button('Sort by Zone name order').click();
		await page.waitForURL(/direction=desc/);
		await pick('125').waitFor();
		ok('Descending zone order reverses the name groups and clears the previous selection',
			await names.first().getAttribute('aria-label') === 'Select NPC #125' && !await bulk.count() &&
			!await pick('125').isChecked() && !await pick('102').isChecked());
		await button('Select page').click();
		await button('Clear selection').click();
		ok('Clear selection closes the NPC batch editor', !await bulk.count() && !await pick('125').isChecked());
		await pick('102').check();
		await pick('125').check();
		await field('NPC field').selectOption('level');
		await field('Operation').selectOption('set');
		await field('Value').fill('42');
		const preview = button('Preview NPC edits'), stage = button('Stage NPC edits in new draft');
		await preview.click();
		await stage.waitFor();
		await field('Value').fill('43');
		ok('Editing a bulk value invalidates its preview without changing a draft', !await stage.count() && !writes.length);
		await field('Operation').selectOption('range');
		await field('Minimum').fill('44');
		await field('Maximum').fill('47');
		await preview.click();
		await stage.waitFor();
		const values = bulk.locator('tbody td:last-child');
		const rolled = await values.allInnerTexts();
		ok('Each random level preview falls inside the chosen range',
			rolled.length === 2 && rolled.every(v => Number.isInteger(Number(v)) && Number(v) >= 44 && Number(v) <= 47));
		await field('Operation').selectOption('percent');
		await field('Percent of current').fill('200');
		await preview.click();
		await stage.waitFor();
		ok('Set, range and percent previews leave published NPCs and drafts unchanged',
			!writes.length && (await values.allInnerTexts()).sort().join(',') === '24,70');
		let release;
		const gate = new Promise(resolve => { release = resolve; });
		const put = url => /^\/api\/v1\/changesets\/\d+\/rows$/.test(url.pathname);
		await page.route(put, async route => { await gate; await route.continue(); }, { times: 1 });
		const started = page.waitForRequest(req => put(new URL(req.url())));
		try {
			await stage.click();
			await started;
			ok('Staging locks NPC selection, search and sorting until the draft is complete',
				await button('Clear selection').isDisabled() && await pick('102').isDisabled() &&
				await button('Search NPCs').isDisabled() && await button('Sort by HP').isDisabled());
		} finally { release(); }
		await bulk.getByText(/Confirmed 2 of 2 NPCs/).waitFor();
		const [create, ...puts] = writes;
		const edits = puts.map(req => req.postDataJSON());
		ok('Bulk percentage edits stage only selected NPC levels with checked versions',
			edits.length === 2 && edits.every(r => r.table === 'npc_types' && r.op === 'update' && r.base_hash &&
				r.partial && Object.keys(r.row).join() === 'level') &&
			edits.find(r => r.key.id === '102')?.row.level === '24' && edits.find(r => r.key.id === '125')?.row.level === '70');
		ok('NPC batch stages one separate draft without switching the active draft or publishing',
			create.method() === 'POST' && create.url().endsWith('/changesets') && puts.every(req => req.method() === 'PUT' &&
				req.url() === puts[0].url() && req.url().endsWith('/rows') && !req.url().endsWith('/' + draft + '/rows')) &&
			await page.evaluate(() => sessionStorage.getItem('hs-control.draft')) === draft);
	} finally {
		page.off('request', collect);
	}
}
async function checkNpcSearch(page, access) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const input = field => main.locator('#npc-' + field);
	const rows = main.locator('tbody tr');
	const queries = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/npc-search') queries.push(url.searchParams);
	};
	page.on('request', collect);
	try {
		if (access === 'denied') {
			await page.goto(BASE + '/#/npc-search');
			await main.getByText(/requires content.read/).waitFor();
			ok('NPC search checks content access before requesting options or rows', !queries.length && !await input('q').count());
			return;
		}
		await page.goto(BASE + '/#/content/npc_types');
		await main.getByRole('link', { name: 'NPC search', exact: true }).click();
		const first = rows.first();
		const link = name => first.getByRole('link', { name, exact: true });
		const editor = access === 'editor';
		const record = link(editor ? 'Edit' : 'View');
		await record.waitFor();
		const key = encodeURIComponent(JSON.stringify({ id: '7' }));
		const path = '#/content/npc_types/row?';
		ok('NPC search opens the correct published row for ' + access,
			await record.getAttribute('href') === path + 'key=' + key && queries[0].get('options') === '1' &&
			(await first.innerText()).includes('Warrior (#1)') && (await first.innerText()).includes('Human (#1)') &&
			(await first.innerText()).includes('Humanoid (#1)'));
		if (!editor) {
			ok('NPC search reader has no change, copy or selection actions', !await main.getByRole('link', { name: /^(Copy|Edit)$/ }).count() &&
				!await main.getByRole('checkbox', { name: /^Select NPC #/ }).count() && !await button('Select page').count());
			return;
		}
		ok('NPC search copy opens a new row based on the selected key',
			await link('Copy').getAttribute('href') === path + 'new=1&like=' + key);
		await first.getByText('Details', { exact: true }).click();
		ok('NPC details include zero values and secondary stats',
			await first.getByText('Mana 0', { exact: true }).isVisible() &&
			await first.getByText('Assist radius 70', { exact: true }).isVisible());
		await input('add-classes').selectOption('0');
		await button('Search NPCs').click();
		await main.getByText('No matching NPCs.').waitFor();
		ok('NPC class zero is an explicit filter, distinct from all classes', queries.at(-1).get('classes') === '0');
		const waitFirst = id => first.locator('td').first().getByText(id, { exact: true }).waitFor();
		await input('q').fill('fixture_sentry_');
		await input('levelOp').selectOption('ge');
		await input('level').fill('11');
		await input('classes').fill('1, 2,1');
		await input('add-races').selectOption('1');
		await input('add-races').selectOption('2');
		await input('bodytype').fill('1');
		await input('limit').selectOption('10');
		await button('Add column filter').click();
		await main.getByLabel('Column 1', { exact: true }).selectOption('hp');
		await main.getByLabel('Comparison 1', { exact: true }).selectOption('gt');
		await main.getByLabel('Value 1', { exact: true }).fill('65');
		await button('Search NPCs').click();
		await waitFirst('102');
		const params = queries.at(-1);
		ok('NPC search normalizes class and race sets and combines level, body type and column filters',
			params.get('classes') === '1,2' && params.get('races') === '1,2' && params.get('bodytype') === '1' &&
			params.get('levelOp') === 'ge' && params.get('level') === '11' && params.get('q') === 'fixture_sentry_' &&
			params.get('filters') === JSON.stringify([{ field: 'hp', op: 'gt', value: '65' }]) && await rows.count() === 10);
		await button('Sort by HP').click();
		await page.waitForURL(/sort=hp/);
		await waitFirst('102');
		await button('Sort by HP').click();
		await waitFirst('123');
		await button('Next').click();
		await waitFirst('102');
		const second = queries.at(-1);
		ok('NPC pagination retains descending numeric sort and all filters',
			second.get('sort') === 'hp' && second.get('direction') === 'desc' && second.get('offset') === '10' &&
			second.get('filters') === params.get('filters') && await rows.count() === 1 && await button('Next').isDisabled());
		const saved = page.url();
		await main.getByRole('link', { name: 'NPC types', exact: true }).click();
		await main.getByRole('link', { name: 'NPC search', exact: true }).waitFor();
		await page.goto(saved);
		await waitFirst('102');
		ok('NPC bookmarked search restores page and advanced filters',
			queries.at(-1).get('offset') === '10' && await main.getByLabel('Value 1', { exact: true }).inputValue() === '65');
		await button('Previous').click();
		await waitFirst('123');
		await input('q').fill('7');
		ok('NPC search blocks paging through stale filters', await button('Next').isDisabled());
		await button('Reset filters').click();
		await waitFirst('7');
		ok('NPC reset clears saved filters, sorting and page size',
			new URL(page.url()).hash === '#/npc-search' && !await input('q').inputValue() &&
			await input('limit').inputValue() === '50' && !queries.at(-1).has('filters') && await rows.count() > 10);
		await input('q').fill('0007');
		await button('Search NPCs').click();
		await page.waitForFunction(() => document.querySelectorAll('main tbody tr').length === 1);
		ok('NPC numeric search matches only the exact ID', await record.getAttribute('href') === path + 'key=' + key);
	} finally {
		page.off('request', collect);
	}
}
async function checkZoneMap(page, allowed) {
	const main = page.locator('main');
	const link = page.locator('nav a[href="#/zone-map"]');
	const queries = [];
	const paths = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/zone-map') queries.push(url.searchParams);
		if (url.pathname === '/api/v1/zone-paths') paths.push(url.searchParams.get('id'));
	};
	page.on('request', collect);
	if (!allowed) {
		await page.goto(BASE + '/#/zone-map');
		await main.getByText(/requires content.read/).waitFor();
		ok('zone maps require content access before loading zones or paths', !queries.length && !paths.length && !await link.count());
		page.off('request', collect);
		return;
	}
	const button = name => main.getByRole('button', { name, exact: true });
	const row = name => main.locator('tbody tr').filter({ hasText: name });
	const open = name => row(name).getByRole('button', { name: 'Open map' }).click();
	const search = main.getByLabel('Zone name or number', { exact: true });
	const expansion = main.getByLabel('Expansion', { exact: true });
	const bind = main.getByRole('combobox', { name: 'Bind', exact: true });
	const combat = main.getByRole('combobox', { name: 'Combat', exact: true });
	const svg = main.getByRole('img', { name: 'Zone map', exact: true });
	const selected = main.getByRole('region', { name: 'Selected point' });
	await link.click();
	await row('Autumn Valley').waitFor();
	await button('Next').click();
	await row('Test area 47').waitFor();
	ok('zone list pages by 50 rows', queries.at(-1).get('offset') === '50' && await button('Next').isDisabled());
	await search.fill('987');
	await button('Search').click();
	await row('Winter Valley').waitFor();
	ok('zone number search includes each version', await main.locator('tbody tr').count() === 2 && await row('Autumn Valley').isVisible());
	ok('Zone map links NPC search to the exact selected version and zone name order',
		await row('Winter Valley').getByRole('link', { name: 'Zone NPCs' }).getAttribute('href') === '#/npc-search?zone=fallvale&version=1&sort=zone_name');
	await open('Winter Valley');
	await main.getByText(/No zone records/).waitFor();
	ok('empty zone versions use the selected row ID and retain the safe point',
		queries.at(-1).get('id') === '102' && await button('Select safe point').isVisible());
	ok('path grids are loaded only on demand', paths.length === 0 && !await svg.locator('polyline').count());
	await button('Load paths').click();
	const grid = main.getByRole('combobox', { name: 'Path grid', exact: true });
	const line = svg.locator('polyline[data-grid="71"]');
	const waypoints = svg.locator('circle[data-kind="waypoint"]');
	await line.waitFor({ state: 'attached' });
	ok('a zone version without points can still load its shared paths',
		paths[0] === '102' && await grid.inputValue() === '71' && await waypoints.count() === 2);
	await button('Select waypoint #1').click();
	await selected.waitFor();
	ok('selected waypoints have no unrelated content links', !await selected.locator('a').count());
	await grid.selectOption('72');
	ok('changing grids removes the former path and selection', !await line.count() && await waypoints.count() === 1 &&
		!await selected.count() && paths.length === 1);
	await button('Load more waypoints').click();
	await main.getByText(/2 waypoints · Stored sequence/).waitFor();
	ok('additional waypoints extend the selected grid', await grid.inputValue() === '72' && await waypoints.count() === 2);
	await button('Hide paths').click();
	ok('hiding paths preserves the zone safe point', !await waypoints.count() && await button('Select safe point').isVisible());
	await button('Back to zones').click();
	await search.fill('valley');
	await expansion.fill('-1');
	await bind.selectOption('1');
	await combat.selectOption('0');
	await button('Search').click();
	await row('Winter Valley').waitFor({ state: 'detached' });
	await row('Autumn Valley').waitFor();
	const query = queries.at(-1);
	ok('zone search combines expansion, nonzero bind and disabled combat', query.get('expansion') === '-1' &&
		query.get('bind') === '1' && query.get('combat') === '0' && await main.locator('tbody tr').count() === 1);
	await open('Autumn Valley');
	await svg.waitFor();
	const spawn = svg.locator('circle[data-kind="spawn"][data-id="801"]');
	ok('wildcard exits stay in the point list and are excluded from map bounds', queries.at(-1).get('id') === '101' &&
		!await svg.locator('[data-id="805"]').count() && await row('Wildcard').count() === 1);
	await spawn.click();
	await selected.getByText('Spawn #801', { exact: true }).waitFor();
	for (const [kind, id, table] of [['spawn', '801', 'spawn2'], ['door', '802', 'doors'], ['trap', '803', 'traps'], ['exit', '804', 'zone_points']]) {
		if (kind !== 'spawn') await button('Select ' + kind + ' #' + id).click();
		const editor = selected.getByRole('link', { name: 'Open ' + table, exact: true });
		const href = await editor.getAttribute('href');
		const [path, params] = href.split('?');
		ok('zone ' + kind + ' links to its precise editor key', path === '#/content/' + table + '/row' &&
			new URLSearchParams(params).get('key') === JSON.stringify({ id }));
	}
	const original = await spawn.getAttribute('cx');
	await button('Zoom in').click();
	ok('zoom changes the map transform', (await svg.locator('g[transform]').first().getAttribute('transform')).includes('scale(1.5)'));
	await button('Tilted').click();
	ok('tilted view changes the plotted projection', original !== await spawn.getAttribute('cx'));
	await button('Load paths').click();
	await line.waitFor({ state: 'attached' });
	ok('both zone versions load the same grid under distinct row IDs', paths.join(',') === '102,102,101' && await waypoints.count() === 2);
	await page.screenshot({ path: SHOTS + '/zone-map.png', fullPage: true });
	await button('Fit map').click();
	await main.getByRole('combobox', { name: 'Point kind', exact: true }).selectOption('door');
	ok('point filters hide excluded markers and their selection', !await spawn.count() &&
		await svg.locator('circle[data-id="802"]').count() === 1 && !await selected.getByRole('link', { name: 'Open zone_points' }).count());
	await button('Back to zones').click();
	await search.fill('lostvale');
	await expansion.fill('');
	await bind.selectOption('');
	await combat.selectOption('');
	await button('Search').click();
	await open('Lost Valley');
	await main.getByRole('alert').filter({ hasText: /Zone no longer available/ }).waitFor();
	ok('removed zones leave no stale map or point links', !await svg.count() && !await selected.count());
	page.off('request', collect);
}
// Generate a solid red PNG in memory so the tests need no game files.
async function redPng(page) {
	return Buffer.from(await page.evaluate(() => {
		const canvas = document.createElement('canvas');
		canvas.width = canvas.height = 8;
		const ctx = canvas.getContext('2d');
		ctx.fillStyle = '#ff0000';
		ctx.fillRect(0, 0, 8, 8);
		return canvas.toDataURL('image/png').split(',')[1];
	}), 'base64');
}
async function checkAssetViewer(page, allowed) {
	const main = page.locator('main');
	const link = page.locator('nav a[href="#/asset-viewer"]');
	const files = main.getByLabel('Preview files', { exact: true });
	if (!allowed) {
		await page.goto(BASE + '/#/asset-viewer');
		await main.getByText(/requires content.read/).waitFor();
		ok('asset previews require content access', !await link.count() && !await files.count());
		return;
	}
	const type = main.getByRole('combobox', { name: 'Preview type', exact: true });
	const filter = main.getByLabel('Filter previews', { exact: true });
	const open = name => main.getByRole('button', { name: 'Open ' + name, exact: true });
	const dialog = page.getByRole('dialog');
	const close = async () => {
		await dialog.getByRole('button', { name: 'Close', exact: true }).click();
		await dialog.waitFor({ state: 'hidden' });
	};
	const requests = [];
	const collect = req => { if (!req.url().startsWith('blob:')) requests.push(req); };
	page.on('request', collect);
	await link.click();
	await type.selectOption('item');
	const buffer = await redPng(page);
	const png = name => ({ name, mimeType: 'image/png', buffer });
	const race = 'CTN_1_0_2_3.png';
	await files.setInputFiles([png('CTN_42.png'), png('CTN_81.png'), png(race)]);
	await open('CTN_42.png').waitFor();
	ok('item preview skips race filenames', !await open(race).count() && /1 skipped/.test(await main.innerText()));
	await main.getByLabel('Item name or ID').fill('trail');
	await main.getByLabel('Item type').selectOption('0');
	await main.getByLabel('Equipment slot').selectOption('0');
	await main.getByRole('button', { name: 'Find models' }).click();
	await main.getByText('1 matching model IDs in published items.').waitFor();
	ok('item model filters include type and slot zero without transmitting files',
		!await open('CTN_81.png').count() && await open('CTN_42.png').isVisible() && requests.length === 1 &&
		requests[0].method() === 'GET' && new URL(requests[0].url()).pathname === '/api/v1/item-models' &&
		!requests[0].url().includes('CTN_'));
	requests.length = 0;
	ok('published model name search records the term', page.url().includes('search=trail'));
	await page.goto(BASE + '/#/asset-viewer?search=shield');
	await page.waitForFunction(() => document.querySelector('main input[maxlength="80"]')?.value === 'shield');
	ok('restoring an item model link needs an explicit published search', await open('CTN_81.png').isVisible() && requests.length === 0);
	await main.getByRole('button', { name: 'Reset item filters' }).click();
	await open('CTN_81.png').waitFor();
	const groups = main.getByRole('region', { name: 'Local model groups' });
	const modelSlot = groups.getByRole('combobox', { name: 'Model slot', exact: true });
	const modelType = groups.getByRole('combobox', { name: 'Model type', exact: true });
	const slotMap = groups.getByLabel('Slot model map', { exact: true });
	const typeMap = groups.getByLabel('Type model map', { exact: true });
	const modelFile = (name, data) => ({ name, mimeType: 'application/json', buffer: Buffer.from(JSON.stringify(data)) });
	const groupParams = () => new URLSearchParams(new URL(page.url()).hash.split('?')[1]);
	await slotMap.setInputFiles(modelFile('item-slot-idfile-mapping.json', { 18: ['IT42', 'IT42', 'IT1', 'IT'] }));
	await modelSlot.selectOption('18');
	await open('CTN_81.png').waitFor({ state: 'detached' });
	ok('paired model slots count distinct usable IDs and show only available images',
		await open('CTN_42.png').isVisible() && groupParams().get('itemModelSlot') === '18' &&
		(await modelSlot.locator('option:checked').innerText()).includes('Earring (2 models)'));
	await slotMap.setInputFiles(modelFile('item-slot-idfile-mapping.json', { 18: ['bad'] }));
	await groups.getByText(/Expected item-slot-idfile-mapping\.json/).waitFor();
	ok('invalid slot map preserves previous results', await modelSlot.inputValue() === '18' &&
		await open('CTN_42.png').isVisible() && !await open('CTN_81.png').count());
	await typeMap.setInputFiles(modelFile('item-type-model-mapping.json', { 0: ['IT81', 'IT43'] }));
	await modelType.selectOption('0');
	await open('CTN_81.png').waitFor();
	ok('model type zero replaces a slot filter and changes the URL', !await open('CTN_42.png').count() &&
		!groupParams().has('itemModelSlot') && groupParams().get('itemModelType') === '0');
	await groups.getByRole('button', { name: 'Reset model group' }).click();
	ok('resetting local model groups restores both previews and clears the URL filter',
		await open('CTN_42.png').isVisible() && await open('CTN_81.png').isVisible() && !groupParams().has('itemModelType'));
	await modelSlot.selectOption('18');
	await open('CTN_81.png').waitFor({ state: 'detached' });
	await groups.getByRole('button', { name: 'Clear model maps' }).click();
	ok('clearing model maps removes the filter without sending files', await open('CTN_81.png').isVisible() &&
		await open('CTN_42.png').isVisible() && !groupParams().has('itemModelSlot') && !requests.length);
	await filter.fill('42');
	ok('preview filtering narrows the local file list', !await open('CTN_81.png').count() && await open('CTN_42.png').isVisible());
	await open('CTN_42.png').click();
	await dialog.locator('canvas').waitFor();
	await page.waitForFunction(() => {
		const canvas = document.querySelector('dialog[open] canvas');
		return canvas?.getContext('2d').getImageData(canvas.width / 2, canvas.height / 2, 1, 1).data[3] === 255;
	});
	ok('item preview draws the selected PNG', await dialog.locator('canvas').evaluate(canvas =>
		canvas.getContext('2d').getImageData(canvas.width / 2, canvas.height / 2, 1, 1).data.join(',') === '255,0,0,255'));
	await page.screenshot({ path: SHOTS + '/asset-viewer.png', fullPage: true });
	await close();
	await type.selectOption('race');
	ok('changing preview type clears item files', !await open('CTN_42.png').count());
	const directory = main.getByRole('region', { name: 'Race directory' });
	const details = main.getByRole('region', { name: 'Race details' });
	const inspect = id => directory.getByRole('button', { name: 'Inspect race #' + id, exact: true });
	const raceTerm = directory.getByLabel('Search races', { exact: true });
	const zoneFilter = directory.getByRole('combobox', { name: 'Filter by zone', exact: true });
	const globalModels = directory.getByRole('checkbox', { name: 'Include global models' });
	const vale = { id: 9, short_name: 'vale', long_name: 'Snow Vale', import_type: 'Local' };
	await main.getByLabel('Race inventory').setInputFiles({
		name: 'race-inventory-map.json', mimeType: 'application/json',
		buffer: Buffer.from(JSON.stringify({ races: [{
			race_id: 1, description: 'Snow bird', male_gender_model_code: 'SNO',
			sources: [{ source_file: 'bird.s3d', is_global: false, models: [{ code: 'BIR', gender: 0 }],
				zones: [vale] }]
		}, {
			race_id: 7, description: 'Snow hare', female_gender_model_code: 'HRF',
			sources: [{ source_file: 'hare.s3d', is_global: false, zones: [{ ...vale, import_type: 'Imported' }] }]
		}, {
			race_id: 8, description: 'Wind sprite',
			sources: [{ source_file: 'wind.s3d', is_global: true, zones: [] }]
		}, {
			race_id: 9, description: 'Dune hare',
			sources: [{ source_file: 'dune.s3d', is_global: false, zones: [
				{ id: 10, short_name: 'dunes', long_name: 'Sandy Dunes', import_type: 'Local' }
			] }]
		}] }))
	});
	await inspect(7).waitFor();
	ok('race directory is searchable without loading any previews', await inspect(9).isVisible() &&
		!await main.locator('canvas').count() && requests.length === 0);
	await zoneFilter.selectOption('9');
	ok('zone filter includes local, imported and global models', await inspect(1).isVisible() &&
		await inspect(7).isVisible() && await inspect(8).isVisible() && !await inspect(9).count());
	await globalModels.uncheck();
	ok('excluding global models keeps the imported race', !await inspect(8).count() && await inspect(7).isVisible());
	await inspect(7).click();
	await raceTerm.fill('snow HRF');
	await page.waitForURL(url => new URLSearchParams(url.hash.split('?')[1]).get('raceSearch') === 'snow HRF');
	const params = new URLSearchParams(new URL(page.url()).hash.split('?')[1]);
	ok('race search combines name and model code with zone and global scope', !await inspect(1).count() &&
		await inspect(7).isVisible() && (await details.innerText()).includes('hare.s3d') &&
		params.get('kind') === 'race' && params.get('raceSearch') === 'snow HRF' &&
		params.get('zoneSearch') === '9' && params.get('global') === '0');
	await raceTerm.fill('');
	await inspect(1).click();
	ok('the race inspector links to its numeric selection and formats archive locations without the extension',
		new URLSearchParams(new URL(page.url()).hash.split('?')[1]).get('race') === '1' &&
		await details.getByRole('button', { name: 'Copy Male location · BIR,bird', exact: true }).isVisible());
	await files.setInputFiles([png(race), png('CTN_42.png')]);
	await open(race).waitFor();
	ok('adding race previews preserves the inventory and accepts four-part filenames', await inspect(7).isVisible() &&
		!await open('CTN_42.png').count() && await zoneFilter.inputValue() === '9' && await details.locator('canvas').count() === 1);
	await directory.getByRole('button', { name: 'Reset race filters' }).click();
	ok('race reset restores the full directory and leaves local images loaded',
		await zoneFilter.inputValue() === '0' && await inspect(9).isVisible() && await open(race).isVisible());
	const scope = main.getByLabel('Model availability');
	await scope.selectOption('Imported');
	await open(race).waitFor({state: 'detached'});
	await scope.selectOption('Local');
	await filter.fill('vale bird.s3d');
	await open(race).waitFor();
	ok('race preview matches local archives by name and zone', (await open(race).innerText()).includes('Snow bird'));
	await open(race).click();
	await dialog.locator('canvas').waitFor();
	ok('race dialog shows the matching model and zone', (await dialog.innerText()).includes('BIR') && (await dialog.innerText()).includes('Snow Vale'));
	await close();
	// Eight seconds leaves room to exercise both spell start times. The fallback only tests local
	// Blob handling on walk hosts without ffmpeg or its VP9 encoder.
	const clip = require('node:child_process').spawnSync('ffmpeg', [
		'-v', 'error', '-f', 'lavfi', '-i', 'color=c=red:s=16x16:r=12:d=8',
		'-c:v', 'libvpx-vp9', '-g', '12', '-movflags', 'frag_keyframe+empty_moov', '-f', 'mp4', 'pipe:1',
	], { timeout: 5000 });
	const encoded = clip.status === 0 && clip.stdout.length > 0;
	const videoBytes = encoded ? clip.stdout : Buffer.from('000000186674797069736f6d0000020069736f6d69736f32', 'hex');
	if (!encoded) console.warn('SKIP real preview playback checks because ffmpeg could not produce VP9 MP4');
	const control = name => main.getByRole('button', { name, exact: true });
	const thumbnail = open('42.mp4').locator('video');
	const waitPlaying = async (selector, start) => {
		await page.waitForFunction(({ selector, start }) => {
			const v = document.querySelector(selector);
			return v && v.readyState >= 2 && !v.paused && !v.seeking && v.currentTime > start + 0.05;
		}, { selector, start }, { timeout: start >= 3 ? 2800 : 8000 });
	};
	const waitInline = start => waitPlaying('button[aria-label="Open 42.mp4"] video', start);
	await page.bringToFront();
	for (const mode of ['spell', 'player', 'emitter']) {
		await type.selectOption(mode);
		if (mode === 'spell') {
			await files.setInputFiles({ name: '42.mp4', mimeType: 'video/mp4', buffer });
			await open('42.mp4').click();
			await main.getByRole('alert').filter({ hasText: /Cannot read this MP4/ }).waitFor();
			ok('a renamed PNG cannot open as a clip', !await dialog.isVisible());
		}
		const mp4 = name => ({ name, mimeType: 'video/mp4', buffer: videoBytes });
		await files.setInputFiles([mp4('42.mp4'), ...(mode === 'spell' ? [mp4('368.mp4')] : []), png('CTN_42.png')]);
		if (mode === 'spell') {
			await main.getByLabel('Spell name map').setInputFiles({
				name: 'spell-icon-anim-name-map.json', mimeType: 'application/json',
				buffer: Buffer.from(JSON.stringify([['Frost Test', 4, 42], ['Solar Test', 42, 4]]))
			});
			await main.getByText('2 animation IDs mapped').waitFor();
			await filter.fill('solar');
			await open('42.mp4').waitFor({state: 'detached'});
			await filter.fill('frost');
			ok('local spell map filters on animation ID independently of icon', await open('42.mp4').isVisible());
			const nimbus = main.getByRole('checkbox', { name: 'Nimbuses only' });
			await nimbus.check();
			await open('368.mp4').waitFor();
			ok('nimbus selection overrides name search and records the filter in the URL',
				!await open('42.mp4').count() && page.url().includes('nimbus=true') && !page.url().includes('.mp4'));
			await nimbus.uncheck();
			await open('42.mp4').waitFor();
			ok('spell clips default to the three-second start', await control('Start at 3 s').getAttribute('aria-pressed') === 'true');
		}
		if (encoded) {
			await open('42.mp4').scrollIntoViewIfNeeded();
			await waitInline(mode === 'spell' ? 3 : 0);
			ok(mode + ' thumbnail plays a muted looping local clip', await thumbnail.evaluate(v =>
				v.muted && v.loop && v.currentSrc.startsWith('blob:') && v.videoWidth === 16 && v.videoHeight === 16));
			await control('Pause previews').click();
			await page.waitForFunction(() => document.querySelector('button[aria-label="Open 42.mp4"] video')?.paused);
			const stopped = await thumbnail.evaluate(async v => {
				const time = v.currentTime;
				await new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve)));
				return { time, stable: v.paused && v.currentTime === time };
			});
			ok(mode + ' pause stops the preview clock', stopped.stable);
			await control('Play previews').click();
			await waitInline(stopped.time);
			ok(mode + ' playback resumes from the paused position', await thumbnail.evaluate(v => !v.paused && v.currentTime > 0));
			if (mode === 'spell') {
				await control('Start at 0 s').click();
				await waitInline(0);
				ok('spell start at zero rewinds the preview', await thumbnail.evaluate(v => v.currentTime < 3));
				await control('Start at 3 s').click();
				await waitInline(3);
				ok('spell start at three seeks forward', await thumbnail.evaluate(v => v.currentTime >= 3) &&
					page.url().includes('startVideoTime=3'));
			}
		}
		await open('42.mp4').click();
		const video = dialog.locator('video');
		await video.waitFor();
		ok(mode + ' preview uses a local video Blob', await video.evaluate(node => node.src.startsWith('blob:')) && !await open('CTN_42.png').count());
		if (encoded) {
			await waitPlaying('dialog[open] video', mode === 'spell' ? 3 : 0);
			ok(mode + ' dialog plays the synthetic clip with inline playback suspended', !await main.locator('.previews video').count() &&
				await video.evaluate(v => v.videoWidth === 16 && v.videoHeight === 16 && !v.paused));
		}
		await close();
		if (mode === 'spell') {
			await control('Reset previews').click();
			ok('reset restores both spell clips and the zero-second start', !await filter.inputValue() &&
				await open('42.mp4').isVisible() && await open('368.mp4').isVisible() &&
				await control('Start at 0 s').getAttribute('aria-pressed') === 'true');
		}
	}
	await main.getByRole('button', { name: 'Clear files', exact: true }).click();
	ok('clearing previews removes local files without network requests', !await open('42.mp4').count() && !requests.length);
	page.off('request', collect);
}
// Synthetic DXT5 sheet with distinct cells below and to the right of the origin.
function dragItemSheet() {
	const buffer = Buffer.alloc(128 + 65536);
	buffer.write('DDS ');
	for (const [pos, value] of [[4, 124], [8, 0x81007], [12, 256], [16, 256], [20, 65536], [76, 32], [80, 4], [108, 4096]]) {
		buffer.writeUInt32LE(value, pos);
	}
	buffer.write('DXT5', 84);
	for (let block = 0; block < 4096; block++) {
		const pos = 128 + 16 * block;
		const x = block % 64, y = Math.floor(block / 64);
		buffer[pos] = 255;
		buffer.writeUInt16LE(x >= 10 ? 0x001f : y >= 10 ? 0x07e0 : 0xf800, pos + 8);
	}
	return { name: 'dragitem1.dds', mimeType: 'application/octet-stream', buffer };
}
async function checkItemIcons(page, allowed) {
	const main = page.locator('main');
	const link = page.locator('nav a[href="#/item-icons"]');
	const calls = [];
	const collect = req => calls.push(req);
	page.on('request', collect);
	const metadata = () => calls.filter(req => new URL(req.url()).pathname === '/api/v1/item-icons');
	const galleryReads = () => calls.filter(req => new URL(req.url()).pathname === '/api/v1/item-icon-index');
	if (!allowed) {
		await page.goto(BASE + '/#/item-icons');
		await main.getByText(/requires content.read/).waitFor();
		ok('item icons require content access before reading item metadata or files', !metadata().length && !galleryReads().length &&
			!await link.count() && !await main.locator('input[type=file]').count());
		page.off('request', collect);
		return;
	}
	const local = main.getByRole('region', { name: 'Local icons' });
	const uses = main.getByRole('region', { name: 'Item uses' });
	const button = (region, name) => region.getByRole('button', { name, exact: true });
	const row = name => uses.locator('tbody tr').filter({ hasText: name });
	const files = local.getByLabel('Local PNG or DDS files', { exact: true });
	const gallerySlot = local.getByRole('combobox', { name: 'Gallery slot', exact: true });
	const galleryType = local.getByRole('combobox', { name: 'Gallery type', exact: true });
	const galleryTerm = local.getByRole('searchbox', { name: 'Find icons by item' });
	const galleryIDs = () => local.locator('button[aria-label^="Icon #"]').evaluateAll(buttons =>
		buttons.map(b => b.getAttribute('aria-label').slice(6)).join(','));
	const icon = uses.getByLabel('Icon ID', { exact: true });
	const term = uses.getByLabel('Item name or ID', { exact: true });
	const slot = uses.getByRole('combobox', { name: 'Slot', exact: true });
	const type = uses.getByRole('combobox', { name: 'Item type', exact: true });
	await link.click();
	await row('Red trail cap').waitFor();
	ok('item metadata paginates without local art', await uses.locator('tbody tr').count() === 50 &&
		(await row('Red trail cap').innerText()).includes('Missing icon #701'));
	await button(uses, 'Next').click();
	await row('Test bead 48').waitFor();
	await term.fill('é'.repeat(41));
	ok('invalid item searches block submission and stale pagination',
		await button(uses, 'Search').isDisabled() && await button(uses, 'Previous').isDisabled());
	await term.fill('trail');
	await slot.selectOption('0');
	await type.selectOption('0');
	await icon.fill('701');
	await button(uses, 'Search').click();
	await row('Red trail cap').waitFor();
	const query = new URL(metadata().at(-1).url()).searchParams;
	ok('item searches combine slot zero, type zero and icon ID on the first page',
		query.get('slot') === '0' && query.get('type') === '0' && query.get('q') === 'trail' &&
		query.get('icon') === '701' && Number(query.get('offset')) === 0 && await uses.locator('tbody tr').count() === 1);
	const buffer = await redPng(page);
	const png = id => ({ name: 'item_' + id + '.png', mimeType: 'image/png', buffer });
	const before = calls.length;
	await files.setInputFiles([png(701), ...Array.from({ length: 50 }, (_, i) => png(900 + i))]);
	await button(local, 'Icon #701').waitFor();
	const selector = 'main tbody canvas[aria-label="Icon #701"]';
	await page.waitForFunction(s => {
		const canvas = document.querySelector(s);
		return canvas?.getContext('2d').getImageData(0, 0, 1, 1).data.join(',') === '255,0,0,255';
	}, selector);
	await button(local, 'Next icons').click();
	await button(local, 'Icon #949').waitFor();
	ok('local icons page independently of item results', !await button(local, 'Icon #701').count() &&
		await row('Red trail cap').locator('canvas').count() === 1);
	await button(local, 'Previous icons').click();
	await files.setInputFiles([png(700), png(701)]);
	await local.getByText(/Duplicate icon ID/).waitFor();
	ok('duplicate icon IDs reject the entire batch', !await button(local, 'Icon #700').count() && await button(local, 'Icon #701').isVisible());
	await files.setInputFiles({ ...png(702), buffer: Buffer.from('invalid') });
	await local.getByText(/Invalid PNG/).waitFor();
	const oversized = Buffer.from(buffer);
	oversized.writeUInt32BE(513, 16);
	await files.setInputFiles([png(700), { ...png(702), buffer: oversized }]);
	await local.getByText(/PNG dimensions/).waitFor();
	ok('invalid dimensions discard earlier decoded images in the same selection', !await button(local, 'Icon #700').count());
	await files.setInputFiles({ ...png(702), buffer: Buffer.alloc(1024 * 1024 + 1) });
	await local.getByRole('alert').filter({ hasText: /1 MiB/ }).waitFor();
	ok('local decoding and failed imports preserve the prior canvas without network requests',
		calls.length === before && await page.locator(selector).count() === 1);
	await button(local, 'Icon #701').click();
	await row('Amber trail charm').waitFor();
	ok('icon usage clears other filters and finds both item references', !await term.inputValue() && !await slot.inputValue() &&
		!await type.inputValue() && await icon.inputValue() === '701' && await page.locator(selector).count() === 2);
	await page.screenshot({ path: SHOTS + '/item-icons.png', fullPage: true });
	await button(local, 'Clear icons').click();
	await row('Amber trail charm').getByText('Missing icon #701').waitFor();
	ok('clearing icons removes local artwork and never uploads file bytes', !await main.locator('canvas').count() &&
		calls.slice(before).length === 1 && calls.slice(before).every(req => req.method() === 'GET' && !req.postData() &&
			new URL(req.url()).pathname === '/api/v1/item-icons' && new URL(req.url()).searchParams.get('icon') === '701' &&
			req.url().length < 200 && !req.url().includes('item_701.png')));
	await button(uses, 'Reset filters').click();
	await row('Blue trail cap').waitFor();
	const galleryStart = calls.length;
	await files.setInputFiles([903, 10000, 901, 701, 902, 0].map(png));
	await button(local, 'Icon #10000').waitFor();
	ok('the gallery sorts numeric IDs and includes both beta range endpoints', await galleryIDs() === '0,701,901,902,903,10000');
	await gallerySlot.selectOption('18');
	ok('earring filter includes either ear and deduplicates paired usage',
		await galleryIDs() === '901,902,903' && page.url().endsWith('#/item-icons?iconSlot=18') &&
		(await gallerySlot.locator('option:checked').innerText()).includes('3 icons'));
	await galleryType.selectOption('0');
	ok('gallery type zero replaces the slot filter and excludes art missing locally',
		!await gallerySlot.inputValue() && await galleryIDs() === '701' && page.url().endsWith('#/item-icons?iconItemType=0'));
	const map = data => ({ name: 'icons.json', mimeType: 'application/json', buffer: Buffer.from(JSON.stringify(data)) });
	await local.getByText('Optional local icon maps', { exact: true }).click();
	await local.getByLabel('Type icon map', { exact: true }).setInputFiles(map({ 0: [901, 901, 903] }));
	await button(local, 'Icon #903').waitFor();
	ok('local type mappings replace published assignments without duplicates', await galleryIDs() === '901,903');
	await gallerySlot.selectOption('18');
	await local.getByLabel('Slot icon map', { exact: true }).setInputFiles(map({ 18: [701, 701, 901] }));
	await button(local, 'Icon #701').waitFor();
	ok('local slot mappings take precedence over published slots', await galleryIDs() === '701,901');
	await local.getByLabel('Slot icon map', { exact: true }).setInputFiles(map({ 18: [-1] }));
	await local.getByText(/Previous maps are unchanged/).waitFor();
	ok('invalid mapping data leaves the current gallery intact', await galleryIDs() === '701,901');
	await button(local, 'Clear maps').click();
	await button(local, 'Icon #903').waitFor();
	ok('clearing local mappings restores the published index and sends no files', await galleryIDs() === '901,902,903' &&
		calls.length === galleryStart);
	const priorReads = galleryReads().length;
	await galleryTerm.fill('qu');
	await galleryTerm.fill('trail');
	await button(local, 'Icon #701').waitFor();
	ok('debounced item name search displays one copy of available art shared by multiple items',
		await galleryIDs() === '701' && !await gallerySlot.inputValue() && !await galleryType.inputValue() &&
		page.url().endsWith('#/item-icons?search=trail') && galleryReads().length === priorReads + 1 &&
		new URL(galleryReads().at(-1).url()).searchParams.get('q') === 'trail');
	await galleryTerm.fill('Blue trail cap');
	await local.getByText('No matching local icons.').waitFor();
	ok('unavailable search artwork leaves no stale icon matches', !await galleryIDs());
	await button(local, 'Reset gallery').click();
	await button(local, 'Icon #10000').waitFor();
	ok('gallery reset removes URL filters and retains all loaded art', !await galleryTerm.inputValue() &&
		page.url().endsWith('#/item-icons') && await galleryIDs() === '0,701,901,902,903,10000');
	await page.route('**/api/v1/item-icon-index?*', route => route.fulfill({
		status: 422, json: { error: { code: 'large', message: 'Narrow the item name or ID.' } },
	}), { times: 1 });
	await galleryTerm.fill('oversized');
	await local.getByRole('alert').filter({ hasText: /Narrow the item name or ID/ }).waitFor();
	ok('an oversized gallery search hides stale matches', !await galleryIDs());
	await button(local, 'Reset gallery').click();
	await button(local, 'Icon #10000').waitFor();
	const sheet = dragItemSheet();
	await files.setInputFiles({ ...sheet, buffer: sheet.buffer.subarray(0, 130) });
	await local.getByRole('alert').filter({ hasText: /unsupported DDS/ }).waitFor();
	await files.setInputFiles([sheet, png(535)]);
	await local.getByText(/Duplicate icon ID #535/).waitFor();
	ok('truncated DDS and duplicate sheet cells leave previous icons intact', await galleryIDs() === '0,701,901,902,903,10000');
	await files.setInputFiles(sheet);
	await button(local, 'Icon #535').waitFor();
	const pixel = id => button(local, 'Icon #' + id).locator('canvas').evaluate(canvas =>
		canvas.getContext('2d').getImageData(24, 24, 1, 1).data.join(','));
	ok('DDS creates 36 icons in client column order with distinct cell pixels', (await galleryIDs()).split(',').length === 42 &&
		await pixel(500) === '255,0,0,255' && await pixel(501) === '0,255,0,255' && await pixel(506) === '0,0,255,255');
	ok('gallery searches only request server metadata', calls.slice(galleryStart).every(req =>
		req.method() === 'GET' && !req.postData() && new URL(req.url()).pathname === '/api/v1/item-icon-index' &&
		req.url().length < 200 && !req.url().includes('.png')));
	page.off('request', collect);
	await page.goto(BASE + '/#/tools');
	await page.getByRole('heading', { name: 'Table relationships' }).waitFor();
	await page.goto(BASE + '/#/item-icons?iconSlot=18');
	await row('Red trail cap').waitFor();
	ok('reopening a gallery URL restores its filter without retaining local files',
		await gallerySlot.inputValue() === '18' && !await main.locator('canvas').count());
}
async function checkClientFiles(page, allowed) {
	const main = page.locator('main');
	const link = page.locator('nav a[href="#/client-files"]');
	const requests = [];
	const collect = req => {
		if (new URL(req.url()).pathname === '/api/v1/client-files') requests.push(req);
	};
	page.on('request', collect);
	if (!allowed) {
		await page.goto(BASE + '/#/client-files');
		await main.getByText(/requires content.read and changes.publish/).waitFor();
		ok('content readers cannot export client files without publishing rights', !await link.count() &&
			!await main.getByRole('button', { name: /^Download/ }).count() && !requests.length);
		page.off('request', collect);
		return;
	}
	await link.click();
	const button = name => main.getByRole('button', { name: 'Download ' + name, exact: true });
	await button('dbstr_us.txt').waitFor();
	ok('client files are only requested on demand', requests.length === 0);
	let downloads = 0;
	const count = () => downloads++;
	page.on('download', count);
	await page.route('**/api/v1/client-files?type=dbstring', route => route.fulfill({
		status: 422, json: { error: { code: 'invalid', message: 'Fixture diagnostic marker' } },
	}), { times: 1 });
	await button('dbstr_us.txt').click();
	await main.getByRole('alert').filter({ hasText: /legacy format/i }).waitFor();
	ok('invalid legacy data produces a visible warning without downloading an error response',
		!downloads && !(await main.innerText()).includes('Fixture diagnostic marker') && await button('dbstr_us.txt').isEnabled());
	for (const [type, filename, expected] of [
		['spells', 'spells_us.txt', '6501^Cedar ward^^7\r\n'],
		['skills', 'SkillCaps.txt', '1^2^3^15\r\n1^2^4^20\r\n'],
		['basedata', 'BaseData.txt', '1^2^3^4^5^6^7^8^9^10\r\n'],
		['dbstring', 'dbstr_us.txt', '91^6^Café lantern^0\r\n'],
	]) {
		const pending = page.waitForEvent('download');
		await button(filename).click();
		const file = await pending;
		const chunks = [];
		for await (const chunk of await file.createReadStream()) chunks.push(chunk);
		const req = requests.at(-1);
		ok(filename + ' preserves the filename and exact export bytes', file.suggestedFilename() === filename &&
			Buffer.concat(chunks).equals(Buffer.from(expected)) && req.method() === 'GET' && new URL(req.url()).searchParams.get('type') === type);
		await file.delete();
	}
	ok('client file retries produce one download per successful request', downloads === 4 && requests.length === 5 &&
		!await main.getByRole('alert').count());
	await page.screenshot({ path: SHOTS + '/client-files.png', fullPage: true });
	page.off('download', count);
	page.off('request', collect);
}
async function checkStackComparison(page) {
	const main = page.locator('main');
	const files = main.getByLabel('Stack traces', { exact: true });
	const first = main.getByRole('list', { name: 'Trace 1' });
	const second = main.getByRole('list', { name: 'Trace 2' });
	const trace = (name, text) => ({ name, mimeType: 'text/plain', buffer: Buffer.from(text) });
	const linux = trace('private-linux.log', [
		'private-diagnostic', '#0 in privateFunction(privateArgument) at /private-path/worker.cpp:42',
		'#1 in run() at /private-path/loop.cpp:9',
	].join('\n'));
	const windows = line => trace('private-windows.txt',
		'C:\\private-path\\worker.cpp(' + line + ')\r\nC:\\private-path\\loop.cpp(9)\r\n');
	const requests = [];
	const collect = req => requests.push(req);
	page.on('request', collect);
	await files.setInputFiles([linux, windows(42)]);
	await main.getByText(/Stacks match\./).waitFor();
	const frames = async list => (await list.locator('li').allInnerTexts()).join('|');
	ok('local stack comparison matches Windows and Linux file locations in order',
		await frames(first) === 'worker.cpp:42|loop.cpp:9' && await frames(second) === 'worker.cpp:42|loop.cpp:9');
	ok('stack review omits trace names, paths, raw diagnostics and arguments',
		!await files.inputValue() && !/private-|privateFunction|privateArgument/.test(await main.innerText()));
	await page.screenshot({ path: SHOTS + '/stack-comparison.png', fullPage: true });
	await files.setInputFiles([linux, windows(43)]);
	await main.getByText(/Stacks differ\./).waitFor();
	ok('a single changed line prevents a stack match', await frames(second) === 'worker.cpp:43|loop.cpp:9');
	await files.setInputFiles([linux, trace('private-empty.txt', 'private-diagnostic')]);
	await main.getByText(/Comparison unavailable/).waitFor();
	ok('unrecognized traces remove the previous comparison without exposing text',
		!/Stacks differ|private-|worker\.cpp:43/.test(await main.innerText()));
	const truncated = trace('private-large.log', 'worker.cpp:42\nloop.cpp:9\n' + 'x'.repeat(8193));
	await files.setInputFiles([linux, truncated]);
	await main.getByText(/Truncated\. Limits/).waitFor();
	ok('truncation prevents a false match even with identical extracted frames',
		await frames(first) === await frames(second) && await main.getByText(/Comparison unavailable/).isVisible());
	const shared = '#0 in privateFunction(privateArgument) at /private-path/worker.cpp:42\n/private-path/loop.cpp:9';
	await files.setInputFiles([
		trace('private-a.log', shared),
		trace('private-b.log', shared),
		trace('private-c.log', shared),
		trace('private-d.log', 'other.cc:1'),
		trace('private-e.log', 'private-diagnostic'),
	]);
	await main.getByText('Traces: 1, 2, 3').waitFor();
	ok('batch groups identical traces with count and numbers',
		await main.getByText('Group 1 — 3 traces').isVisible());
	ok('batch shows representative frames once per group',
		await main.getByRole('list', { name: /^Group \d+ frames$/ }).count() === 2 &&
		await frames(main.getByRole('list', { name: 'Group 1 frames' })) === 'worker.cpp:42|loop.cpp:9');
	ok('batch lists unavailable traces separately',
		await main.getByText('Unavailable traces (empty or truncated): 5').isVisible());
	ok('batch omits names, paths, diagnostics and arguments',
		!/private-|privateFunction|privateArgument/.test(await main.innerText()));
	await page.screenshot({ path: SHOTS + '/stack-batch-grouping.png', fullPage: true });
	await main.getByRole('button', { name: 'Clear traces' }).click();
	ok('clearing batch removes groups and unavailable list without network requests',
		!await main.getByText(/Stack groups|Unavailable traces/).count() &&
		!await files.inputValue() && !requests.length);
	// Restore the pair for the existing clear check.
	await files.setInputFiles([linux, truncated]);
	await main.getByText(/Truncated\. Limits/).waitFor();
	await main.getByRole('button', { name: 'Clear traces' }).click();
	ok('clearing a stack comparison removes both traces without network requests',
		!await first.count() && !await second.count() && !await files.inputValue() && !requests.length);
	page.off('request', collect);
}
async function checkCrashArchive(page) {
  const panel = page.locator('section.panel')
    .filter({ has: page.getByRole('heading', { name: 'Crash Archive Review', exact: true }) });
  const input = panel.locator('#crash-export-file');
  const clear = panel.getByRole('button', { name: 'Clear', exact: true });
  const table = panel.locator(':scope > table');
  const groups = table.locator(':scope > tbody > tr');
  const details = panel.locator(':scope > details');
  const occurrences = details.locator('table tbody tr');
  const error = panel.locator('.error');
  const release = panel.locator('#filter-release');
  const openOnly = panel.getByLabel('Open only');

  const fp = 'a'.repeat(32);
  const row = (id, server_version, fingerprint, resolved) =>
    ({ id, server_version, fingerprint, resolved, created_at: `2026-01-0${id} 00:00:00` });
  const rows = [
    row(1, '5.11.0', fp, 0),
    row(2, '5.10.0', fp, 1),
    row(3, '5.11.0', '', 0),
    row(4, '5.10.0', '', 1),
  ];

  const until = async (predicate) => {
    for (let i = 0; i < 60; i++) {
      if (await predicate()) return true;
      await page.waitForTimeout(50);
    }
    return false;
  };
  const countIs = (locator, n) => until(async () => (await locator.count()) === n);
  const load = (data) => input.setInputFiles({
    name: 'export.json',
    mimeType: 'application/json',
    buffer: Buffer.from(JSON.stringify(data)),
  });
  const reset = async (label) => {
    await clear.click();
    ok(`${label}: clear removes table, details, filters and error`, await until(async () =>
      (await table.count()) + (await details.count()) +
      (await release.count()) + (await error.count()) === 0));
    ok(`${label}: clear resets file input`, await input.inputValue() === '');
  };

  const requests = [];
  const pageErrors = [];
  const onRequest = (r) => requests.push(r.url());
  const onSocket = (s) => requests.push(s.url());
  const onError = (e) => pageErrors.push(e.message);
  page.context().on('request', onRequest);
  page.on('websocket', onSocket);
  page.on('pageerror', onError);

  try {
    const wrap = (rows) => rows;
    await load([rows[0]]);
    ok('valid single-row export accepted', await countIs(groups, 1));
    await reset('positive control');

    await load(wrap([{ ...rows[0], crash_report: 'SECRET_REPORT_BODY' }]));
    ok('extra crash_report key shows generic Invalid export', await until(async () =>
      /^Invalid export\.?$/.test((await error.allTextContents()).join('').trim())));
    ok('rejected export renders no table', await table.count() === 0);
    ok('rejected content is not echoed', !(await panel.innerText()).includes('SECRET_REPORT_BODY'));
    await reset('rejection');

    await load(wrap(rows));
    const loaded = await countIs(groups, 3);
    ok('one shared group plus two separate empty groups', loaded);
    if (!loaded) return;

    const shared = groups.filter({ hasText: fp });
    const empty = groups.filter({ hasText: '(empty)' });
    ok('one shared fingerprint row', await shared.count() === 1);
    ok('two empty fingerprint rows', await empty.count() === 2);
    const cells = (await shared.locator('td').allTextContents()).map((s) => s.trim());
    ok('shared counts are total 2, open 1, resolved 1', cells.slice(1, 4).join() === '2,1,1');
    ok('shared group lists both releases',
      (cells[5] || '').split(', ').sort().join() === '5.10.0,5.11.0');

    await shared.getByRole('button', { name: 'Details' }).click();
    ok('shared drilldown has 2 occurrences', await countIs(occurrences, 2));
    const states = await occurrences.locator('td:nth-child(2)').allTextContents();
    ok('drilldown has one Open and one Resolved',
      states.map((s) => s.trim()).sort().join() === 'Open,Resolved');
    await details.getByRole('button', { name: 'Close' }).click();
    ok('drilldown closes', await countIs(details, 0));

    const emptyIds = [];
    for (let i = 0; i < await empty.count(); i++) {
      await empty.nth(i).getByRole('button', { name: 'Details' }).click();
      ok(`empty group ${i + 1} drilldown has 1 occurrence`, await countIs(occurrences, 1));
      emptyIds.push(...(await occurrences.locator('td:first-child').allTextContents()).map((s) => s.trim()));
      await details.getByRole('button', { name: 'Close' }).click();
      await countIs(details, 0);
    }
    ok('empty drilldowns show distinct records', emptyIds.sort().join() === '3,4');

    await release.fill('5.11');
    ok('partial release matches nothing', await countIs(groups, 0));
    await release.fill('5.11.0');
    await openOnly.check();
    ok('5.11.0 + Open only shows 2 groups', await countIs(groups, 2));
    await openOnly.uncheck();
    await release.fill('5.10.0');
    ok('5.10.0 without Open only shows 2 groups', await countIs(groups, 2));
    await openOnly.check();
    ok('resolved-only release + Open only shows 0 groups', await countIs(groups, 0));
    ok('summary reports 0 groups', await until(async () =>
      (await panel.getByText(/^0 groups,/).count()) === 1));

    await reset('after filtering');
    await load(wrap(rows));
    ok('reload after clear is unfiltered', await countIs(groups, 3));
    ok('filters reset after clear',
      await release.inputValue() === '' && !(await openOnly.isChecked()));
    await reset('final');
    await page.waitForTimeout(500);
  } finally {
    page.context().off('request', onRequest);
    page.off('websocket', onSocket);
    page.off('pageerror', onError);
    ok('no network requests during file review', requests.length === 0);
    ok('no page errors', pageErrors.length === 0);
  }
}
async function checkStackDecision(page) {
  const fields = ['id', 'at', 'node', 'process', 'kind', 'pid', 'exitCode', 'signal',
    'zone', 'release', 'revision', 'state', 'actor', 'reason', 'changedAt'];
  // The only open row is on page 2.
  const rows = Array.from({ length: 51 }, (_, i) => {
    const open = i === 50;
    const at = String(1700000000 - i * 60);
    return {
      id: String(1051 - i), at, node: 'node-01', process: 'server', kind: 'crash', pid: '4820',
      exitCode: '1', signal: '', zone: 'zone-a', release: i < 25 ? 'v2' : 'v1',
      revision: open ? '1' : '2', state: open ? 'open' : 'resolved',
      actor: open ? '' : 'manager', reason: open ? '' : 'Previously fixed', changedAt: open ? '' : at
    };
  });
  const reason = '界'.repeat(66) + 'ok'; // exactly 200 UTF-8 bytes
  const matcher = url => url.pathname === '/api/v1/crashes';
  const seen = [];
  const writes = [];
  let stack = '';
  let posts = 0;
  let invalid = false;

  const onRequest = request => {
    const url = new URL(request.url());
    if (!url.pathname.startsWith('/api/')) return;
    const method = request.method();
    if (method !== 'GET') writes.push(`${method} ${url.pathname}`);
    if (posts < 2) {
      const params = [...url.searchParams].sort(([a], [b]) => a.localeCompare(b));
      seen.push(`${method} ${url.pathname}?${new URLSearchParams(params)}`);
    }
  };

  const handler = async route => {
    const request = route.request();
    const query = new URL(request.url()).searchParams;
    if (request.method() === 'GET' && query.get('group') === 'stack') {
      return route.fulfill({json: {rows: [{stack: 'a'.repeat(64), total:'51', open:'1', resolved:'50', firstAt:'1699997000', lastAt:'1700000000'}], more:false}});
    }
    if (request.method() === 'GET' && query.has('exact_stack')) {
      const offset = Number(query.get('offset'));
      if (query.get('exact_stack') !== stack || ![0, 50].includes(offset)) invalid = true;
      return route.fulfill({ json: { stack, rows: rows.slice(offset, offset + 50), more: offset + 50 < rows.length } });
    }
    if (request.method() !== 'POST') return route.fallback();
    posts++;
    let exact = false;
    try {
      const body = request.postDataJSON();
      exact = Object.keys(body).sort().join() === 'action,before,reason,stack'
        && body.action === 'resolve_stack' && body.stack === stack && body.reason === reason
        && Array.isArray(body.before) && body.before.length === rows.length
        && body.before.every((row, i) => Object.keys(row).length === fields.length
          && fields.every(field => row[field] === rows[i][field]));
    } catch {}
    if (!exact || posts > 2) {
      invalid = true;
      return route.fulfill({ status: 400, json: { error: 'Bad request' } });
    }
    if (posts === 1) return route.fulfill({ status: 409, json: { error: 'Conflict' } });
    return route.fulfill({ status: 200, json: { message: 'Stack updated' } });
  };

  let passed = false;
  let routed = false;
  try {
    await page.route(matcher, handler);
    routed = true;
    await page.getByRole('button', { name: 'Stack groups', exact: true }).click();
    const inspect = page.getByRole('button', { name: /^Inspect stack [0-9a-f]{64}$/ }).first();
    await inspect.waitFor();
    stack = (await inspect.getAttribute('aria-label')).slice('Inspect stack '.length);
    await inspect.click();

    const review = page.getByRole('button', { name: 'Review stack decision', exact: true });
    const resolve = page.getByRole('button', { name: 'Resolve (1)', exact: true });
    const textbox = page.getByRole('textbox', { name: 'Reason (up to 200 UTF-8 bytes)', exact: true });
    const summary = page.getByText(/^51 events: 1 open, 50 resolved\./);
    await review.waitFor();
    // Let the member-list request from Inspect finish before recording the review.
    await page.waitForLoadState('networkidle');
    page.on('request', onRequest);

    await review.click();
    await summary.waitFor();
    await textbox.fill('界'.repeat(67)); // 201 bytes
    await page.getByText('Reason is too long.', { exact: true }).waitFor();
    if (!await resolve.isDisabled()) throw new Error('Oversized reason enabled Resolve');
    await textbox.fill(reason);
    await resolve.click();

    await page.getByText(/Outcome may be unknown. Refresh and review again\./).waitFor();
    await resolve.waitFor({ state: 'detached' });
    await textbox.waitFor({ state: 'detached' });
    if (posts !== 1) throw new Error('Unexpected retry');

    await review.click();
    await summary.waitFor();
    if (await textbox.inputValue() !== '') throw new Error('Reason survived invalidation');
    await textbox.fill(reason);
    await resolve.click();

    await page.getByRole('region', { name: 'Stack members', exact: true }).waitFor({ state: 'detached' });
    await page.getByRole('button', { name: 'Stack groups', exact: true }).waitFor();
    await page.getByText('Stack updated', { exact: true }).waitFor();
    await page.waitForLoadState('networkidle');

    const get = offset => `GET /api/v1/crashes?${new URLSearchParams({ exact_stack: stack, offset })}`;
    const attempt = [get('0'), get('50'), 'POST /api/v1/crashes?'];
    passed = !invalid && posts === 2
      && JSON.stringify(seen) === JSON.stringify([...attempt, ...attempt])
      && JSON.stringify(writes) === JSON.stringify(['POST /api/v1/crashes', 'POST /api/v1/crashes']);
    if (!passed) console.log('Requests:', seen, writes);
  } catch (error) {
    console.log(error);
  } finally {
    page.off('request', onRequest);
    if (routed) await page.unroute(matcher, handler);
  }
  ok('stack decision: full review, conflict, re-review, success', passed);
}
async function checkStackGroups(page) {
	const [a, b, c] = ['a', 'b', 'c'].map(ch => ch.repeat(64));
	const secret = 'RAW-DIAGNOSTIC-SENTINEL';
	const seen = [];
	let legacy = false;
	let held = null;
	let release = () => {};

	const crash = id => ({
		id, at: '1700000000', node: 'node-1', process: 'worker-1', kind: secret, pid: '1234',
		exitCode: '1', signal: secret, zone: 'zone-1', release: 'v1.0.0', revision: '1',
		state: 'open', actor: '', reason: '', changedAt: '', diagnostic: secret
	});
	const group = stack => ({
		stack, total: '2', open: '1', resolved: '1', firstAt: '1700000000', lastAt: '1700086400'
	});
	const matches = url => url.pathname === '/api/v1/crashes' &&
		(url.searchParams.get('group') === 'stack' || url.searchParams.has('exact_stack'));

	const handler = async route => {
		if (route.request().method() !== 'GET') return route.fallback();
		const query = new URL(route.request().url()).searchParams;
		const offset = Number(query.get('offset'));
		const stack = query.get('exact_stack');
		seen.push(`${stack ? 'members' : 'groups'}:${offset}`);
		if (legacy) return route.fulfill({ json: { rows: [crash('1')], more: false } });
		if (held) {
			const wait = held;
			held = null;
			await wait;
			return route.fulfill({ json: { rows: [group(c)], more: false } });
		}
		return route.fulfill({ json: stack
			? { stack, rows: [crash(offset ? '2' : '1')], more: !offset }
			: { rows: [group(offset ? b : a)], more: !offset } });
	};

	const button = name => page.getByRole('button', { name, exact: true });
	const groupsPanel = page.getByRole('region', { name: 'Crash stack groups', exact: true });
	const membersPanel = page.getByRole('region', { name: 'Stack members', exact: true });

	await page.route(matches, handler);
	try {
		await button('Stack groups').waitFor();
		ok('stack groups do not auto-load', await groupsPanel.count() === 0 && seen.length === 0);

		await button('Stack groups').click();
		await button(`Inspect stack ${a}`).waitFor();
		await button('Next groups').click();
		await button(`Inspect stack ${b}`).waitFor();
		ok('groups page by 50', seen.includes('groups:50'));

		await button(`Inspect stack ${b}`).click();
		await button('View crash 1').waitFor();
		const text = await membersPanel.textContent();
		ok('reader cannot start a stack decision', await button('Review stack decision').count() === 0);
		ok('member columns shown', ['v1.0.0', 'worker-1', 'open'].every(value => text.includes(value)));
		ok('raw diagnostics hidden', !text.includes(secret));
		await button('Next stack members').click();
		await button('View crash 2').waitFor();
		ok('members page by 50', seen.includes('members:50'));

		const before = seen.length;
		await button('Back to groups').click();
		await button(`Inspect stack ${b}`).waitFor();
		ok('back keeps group page without reload', seen.length === before);

		await button('Close stack groups').click();
		ok('close removes panel', await groupsPanel.count() === 0);

		legacy = true;
		await button('Stack groups').click();
		await groupsPanel.getByRole('alert').waitFor();
		ok('legacy group response rejected',
			(await groupsPanel.getByRole('alert').textContent()).includes('Unexpected report format'));
		legacy = false;
		await button('Retry groups').click();
		await button(`Inspect stack ${a}`).waitFor();
		ok('group retry recovers', true);

		legacy = true;
		await button(`Inspect stack ${a}`).click();
		await membersPanel.getByRole('alert').waitFor();
		ok('legacy member response rejected',
			(await membersPanel.getByRole('alert').textContent()).includes('Unexpected member format'));
		legacy = false;
		await button('Retry stack members').click();
		await button('View crash 1').waitFor();
		ok('member retry recovers', true);

		await button('Close stack groups').click();
		held = new Promise(resolve => { release = resolve; });
		const staleRequest = page.waitForRequest(request => matches(new URL(request.url())));
		await button('Stack groups').click();
		const stale = await staleRequest;
		await button('Close stack groups').click();
		await button('Stack groups').click();
		await button(`Inspect stack ${a}`).waitFor();
		const finished = page.waitForEvent('requestfinished', request => request === stale);
		release();
		await finished;
		await page.waitForTimeout(100);
		ok('stale response ignored after reopen', await button(`Inspect stack ${c}`).count() === 0);
		await button('Close stack groups').click();
	} finally {
		release();
		await page.unroute(matches, handler);
	}
}
async function checkCrashReleases(page) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const groups = main.getByRole('region', { name: 'Crash releases' });
	const releases = groups.locator('tbody tr');
	const release = 'a'.repeat(40);
	const group = name => releases.filter({ has: page.getByText(name, { exact: true }) });
	const events = main.locator('tbody tr').filter({ has: page.getByRole('button', { name: 'View crash', exact: true }) });
	const queries = [];
	const record = request => {
		const url = new URL(request.url());
		if (request.method() === 'GET' && url.pathname === '/api/v1/crashes') queries.push(Object.fromEntries(url.searchParams));
	};
	page.on('request', record);
	// An older API may ignore group and send the regular crash list.
	await page.route(url => url.pathname === '/api/v1/crashes' && url.searchParams.has('group'),
		route => route.fulfill({ json: { rows: [{ id: '801', release, revision: '0' }], more: false } }), { times: 1 });
	await button('Releases').click();
	await groups.getByRole('alert').waitFor();
	ok('plain crash details cannot masquerade as release totals', !await releases.count());
	await button('Retry releases').click();
	await group('Unknown release').waitFor();
	const counts = await group(release).locator('td').allTextContents();
	ok('crash release summaries separate builds sharing a prefix and count both states',
		queries[0].group === 'release' && queries[0].offset === '0' && counts.slice(1, 4).join() === '2,1,1' &&
		await group(release + '-dev-test').count() === 1 && await releases.count() === 50);
	await button('Next releases').click();
	await group((49).toString(16).padStart(40, '0')).waitFor();
	ok('release pagination advances independently of crash rows', queries.at(-1).offset === '50' &&
		queries.at(-1).group === 'release' && await releases.count() === 1 && await button('Next releases').isDisabled());
	await button('Previous releases').click();
	await group(release).getByRole('button', { name: 'View crashes' }).click();
	await events.filter({ hasText: 'fixture-0' }).waitFor({ state: 'detached' });
	await events.filter({ hasText: 'zonehost-1' }).waitFor();
	ok('selecting a release drills into exactly that build', queries.at(-1).exact_release === release &&
		queries.at(-1).offset === '0' && await events.count() === 2 && await events.filter({ hasText: 'world' }).count() === 1);
	await button('All crashes').click();
	await events.filter({ hasText: 'fixture-0' }).waitFor();
	await page.route(url => url.pathname === '/api/v1/crashes' && url.searchParams.get('group') === 'release',
		async route => {
			const response = await route.fetch();
			const body = await response.json();
			for (const row of body.rows) {
				delete row.stacks;
				delete row.resolvedStacks;
				if (row.release === release) Object.assign(row, { stacks: '3', resolvedStacks: '1' });
				if (row.release === release + '-dev-test') Object.assign(row, { stacks: '0', resolvedStacks: '0' });
			}
			await route.fulfill({ response, json: body });
		}, { times: 1 });
	await button('Releases').click();
	await group('Unknown release').waitFor();
	const stackText = async name => (await group(name).locator('td').nth(4).innerText()).trim();
	ok('release stacks show ratio, zero and older fallback',
		await stackText(release) === '1 / 3 (33%)' &&
		await stackText(release + '-dev-test') === '0 / 0' &&
		await stackText('Unknown release') === '—');
	await group('Unknown release').getByRole('button', { name: 'View crashes' }).click();
	await events.filter({ hasText: 'zonehost-1' }).waitFor({ state: 'detached' });
	await events.filter({ hasText: 'fixture-0' }).waitFor();
	ok('unknown releases use their own exact filter', queries.at(-1).exact_release === 'unknown' && await events.count() === 1);
	await button('All crashes').click();
	await events.filter({ hasText: 'zonehost-1' }).waitFor();
	ok('leaving release drilldown restores all crashes', !queries.at(-1).exact_release && await events.count() === 50);
	page.off('request', record);
}
async function checkStoredArchive(page, access) {
  const section = page.locator('section:has(> h3:text-is("Stored crash metadata"))');
  const button = name => section.getByRole('button', { name, exact: true });
  const reason = section.getByLabel('Stored crash change reason');
  const range = section.getByLabel('Local crash import range');
  const version = section.getByLabel('Exact stored release');
  const importButton = button('Import chosen crash chunk');
  const resolveButton = button('Resolve stored fingerprint group');

  await section.waitFor();

  if (access === 'reader') {
    for (const [name, locator] of [
      ['import button', importButton],
      ['resolve button', resolveButton],
      ['reopen button', button('Reopen stored fingerprint group')],
      ['reason input', reason],
      ['import range', range],
    ]) {
      ok(`reader has no ${name}`, await locator.count() === 0);
    }
    ok('crash readers can filter stored releases without write controls',
      await version.count() === 1 && await button('Filter by exact release').count() === 1);
    return;
  }

  const matcher = url => url.pathname === '/api/v1/crash-archive';
  const fingerprint = 'a'.repeat(32);
  const groupRows = [
    { id: 201, server_version: '5.11.0', created_at: '2026-01-01 00:00:00', resolved: 0, fingerprint, revision: 1 },
    { id: 202, server_version: '5.12.0', created_at: '2026-01-02 00:00:00', resolved: 0, fingerprint, revision: 2 },
  ];
  const writes = [];
  const gets = [];
  const canon = value => JSON.stringify(value, (key, v) =>
    v && typeof v === 'object' && !Array.isArray(v)
      ? Object.fromEntries(Object.entries(v).sort(([a], [b]) => a.localeCompare(b)))
      : v);

  const handler = async route => {
    const request = route.request();
    if (request.method() === 'GET') {
      const params = Object.fromEntries(new URL(request.url()).searchParams);
      gets.push(params);
      const pageRows = params.server_version
        ? groupRows.filter(row => row.server_version === params.server_version)
        : groupRows;
      return route.fulfill({
        json: { rows: params.fingerprint ? groupRows : pageRows, more: false },
      });
    }
    if (request.method() === 'POST') {
      const body = request.postDataJSON();
      writes.push(body);
      if (body.id) {
        const row = groupRows.find(item => item.id === body.id);
        if (row) { row.resolved = body.action === 'resolve' ? 1 : 0; row.revision++; }
      } else if (body.action === 'resolve' || body.action === 'reopen') {
        for (const row of groupRows) { row.resolved = body.action === 'resolve' ? 1 : 0; row.revision++; }
      }
      return route.fulfill({ json: { message: 'ok' } });
    }
    return route.fulfill({ status: 405, json: { message: 'method not allowed' } });
  };

  await page.route(matcher, handler);
  try {
    const rows = Array.from({ length: 101 }, (_, i) => ({
      id: i + 1,
      server_version: '5.11.0',
      created_at: '2026-01-01 00:00:00',
      resolved: 0,
      fingerprint,
    }));
    await page.locator('#crash-export-file').setInputFiles({
      name: 'synthetic-crashes.json',
      mimeType: 'application/json',
      buffer: Buffer.from(JSON.stringify(rows)),
    });
    await range.locator('option', { hasText: 'Rows 101 to 101 of 101' })
      .waitFor({ state: 'attached' });

    await reason.fill('bulk import test');
    ok('import requires an explicit range', await importButton.isDisabled());
    await range.selectOption('100');
    await importButton.click();
    await section.getByRole('status').filter({ hasText: 'Chunk imported' }).waitFor();

    ok('one exact import write', canon(writes) === canon([
      { action: 'import', reason: 'bulk import test', rows: [rows[100]] },
    ]));
    ok('import clears reason', await reason.inputValue() === '');
    ok('import clears range', await range.inputValue() === '-1');

    await version.fill('5.11.0');
    await button('Filter by exact release').click();
    await section.getByText('Stored records 1 to 1', { exact: true }).waitFor();
    ok('exact release filter sends only release and offset',
      gets.at(-1).server_version === '5.11.0' && gets.at(-1).offset === '0');
    await version.fill('5.12.0');
    await button('Load stored crash page').click();
    await section.getByText('Stored records 1 to 1', { exact: true }).waitFor();
    ok('paging keeps the applied release when the input has an unapplied edit',
      gets.at(-1).server_version === '5.11.0');
    await reason.fill('single record test');
    const storedRow = section.locator('table').first().locator('tbody tr').filter({ hasText: '201' });
    await storedRow.getByRole('button', { name: 'Resolve', exact: true }).click();
    await section.getByRole('status').filter({ hasText: 'Crash resolved' }).waitFor();
    ok('single record action posts its reviewed snapshot and refreshes the page',
      canon(writes[1]) === canon({ action: 'resolve', reason: 'single record test', id: 201, before: {
        ...groupRows[0], resolved: 0, revision: 1,
      } }) &&
      (await storedRow.locator('td').allTextContents()).map(s => s.trim()).slice(3, 6).join() === 'Yes,2026-01-01 00:00:00,2');
    await button('Clear release filter').click();
    await section.getByText('Stored records 1 to 2', { exact: true }).waitFor();

    await section.getByLabel('Stored fingerprint lookup').fill(fingerprint);
    await button('Look up stored fingerprint').click();
    await section.getByText('2 matching records across releases', { exact: true }).waitFor();

    ok('fingerprint lookup remains separate from the release filter',
      gets.at(-1).fingerprint === fingerprint && !gets.at(-1).server_version);
    const cells = await section.locator('table').last().locator('tbody tr')
      .evaluateAll(trs => trs.map(tr => [...tr.cells].map(td => td.textContent.trim())));
    ok('lookup shows both releases, refreshed state and revisions',
      canon(cells.map(c => [c[0], c[1], c[5]])) ===
      canon([['201', '5.11.0', '2'], ['202', '5.12.0', '2']]) &&
      cells[0][3] === 'Yes' && cells[1][3] === 'No');

    const groupBefore = groupRows.map(row => ({ ...row }));
    await reason.fill('resolve test');
    await resolveButton.click();
    await section.getByRole('status').filter({ hasText: 'Fingerprint group updated' }).waitFor();

    ok('group resolve is a separate additional write', writes.length === 3);
    ok('resolve sends the refreshed exact group snapshot', canon(writes[2]) === canon(
      { action: 'resolve', reason: 'resolve test', before: groupBefore, fingerprint },
    ));
    ok('resolve clears group', await section.locator('table').count() === 0 &&
      await section.getByText('matching records across releases').count() === 0);
    ok('resolve clears reason', await reason.inputValue() === '');
    ok('resolve is disabled afterwards', await resolveButton.isDisabled());

    await version.fill('5.11.0');
    await button('Filter by exact release').click();
    await section.getByText('Stored records 1 to 1', { exact: true }).waitFor();
    await page.route(url => matcher(url) && url.searchParams.has('server_version'),
      route => route.fulfill({ status: 503, json: { error: { code: 'offline', message: 'Refresh unavailable' } } }),
      { times: 1 });
    await reason.fill('reopen with failed refresh');
    await section.locator('table').first().locator('tbody tr')
      .getByRole('button', { name: 'Reopen', exact: true }).click();
    await section.getByRole('alert').filter({ hasText: 'Refresh unavailable' }).waitFor();
    ok('failed post-action refresh removes stale rows before retry',
      await section.locator('table').count() === 0 &&
      await section.getByText('Stored records 1 to 1', { exact: true }).count() === 0);
  } finally {
    await page.unroute(matcher, handler);
  }
}
async function checkCrashes(page, access) {
	const main = page.locator('main');
	const link = page.locator('nav a[href="#/crashes"]');
	const button = name => main.getByRole('button', { name, exact: true });
	const view = name => main.locator('tbody tr').filter({ hasText: name }).getByRole('button', { name: 'View crash' });
	const reason = main.getByLabel('Reason', { exact: true });
	const endpoint = req => new URL(req.url()).pathname === '/api/v1/crashes';
	const history = main.getByRole('region', { name: 'Decision history' });
	const decisions = history.locator('tbody tr');
	const decisionValues = () => decisions.evaluateAll(rows => rows.map(row =>
		Array.from(row.cells, cell => cell.textContent.trim()).slice(0, 4).join('|')));
	if (access === 'denied') {
		let requests = 0;
		page.on('request', req => { if (endpoint(req)) requests++; });
		await page.goto(BASE + '/#/crashes');
		await main.getByText(/requires logs\.read and cluster\.read/).waitFor();
		ok('log access alone cannot read crash history', !requests && !await link.count());
		return;
	}
	await link.click();
	await view('zonehost-1').waitFor();
	await checkStoredArchive(page, access);
	if (access === 'manager') await checkStackDecision(page);
	if (access === 'reader') {
		await checkCrashArchive(page);
		await checkStackGroups(page);
		await checkCrashReleases(page);
		const reads = [];
		const reports = [];
		const inspect = req => {
			const params = new URL(req.url()).searchParams;
			if (endpoint(req) && params.has('history')) reads.push(req.method() + ':' + params.get('history') + ':' + params.get('offset'));
			if (endpoint(req) && params.has('report')) reports.push(params.get('report'));
		};
		page.on('request', inspect);
		await view('world').click();
		const localReport = main.getByRole('region', { name: 'Local crash report', exact: true });
		await localReport.getByText('synthetic local crash report', { exact: false }).waitFor();
		ok('selected crash loads its event-matched local report',
			reports.at(-1) === '800' &&
			await main.getByRole('link', { name: 'Open local logs' }).getAttribute('href') === '#/logs' &&
			(await localReport.innerText()).includes('frame.cpp:42'));
		await button('Decision history').waitFor();
		ok('decision history is opt-in', !reads.length && !await history.count());
		await page.route(url => url.pathname === '/api/v1/crashes' && url.searchParams.has('history'),
			route => route.fulfill({ status: 503, json: { error: { code: 'offline', message: 'History unavailable' } } }), { times: 1 });
		await button('Decision history').click();
		await button('Retry history').click();
		await history.getByText('Restart confirmed').waitFor();
		const first = await decisionValues();
		ok('crash readers can retry and review the newest 50 decisions', first.length === 50 &&
			first[0] === '51|resolved|dev1|Restart confirmed' && first[49] === '2|open|dev1|World review 2' &&
			await button('Newer decisions').isDisabled());
		await button('Older decisions').click();
		await history.getByText('World review 1', { exact: true }).waitFor();
		ok('the oldest decision page ends at revision one',
			(await decisionValues()).join() === '1|resolved|dev1|World review 1' && await button('Older decisions').isDisabled());
		await button('Newer decisions').click();
		await history.getByText('Restart confirmed').waitFor();
		ok('decision pages stay scoped to the selected crash', reads.join() === 'GET:800:0,GET:800:0,GET:800:50,GET:800:0');
		await button('Refresh crash').click();
		await button('Decision history').waitFor();
		ok('refreshing the selected crash clears its decision history', !await history.count() && reads.length === 4);
		await button('Close').click();
		await view('zonehost-1').click();
		await main.getByText('No retained local crash report is available for this event.').waitFor();
		ok('old or uncaptured crash events report an unavailable local report', true);
		// Resolve the first read after a close and reopen of the same crash.
		let held;
		const pending = new Promise(resolve => { held = resolve; });
		await page.route(url => url.pathname === '/api/v1/crashes' && url.searchParams.has('history'),
			route => held(route), { times: 1 });
		await button('Decision history').click();
		const delayed = await pending;
		await button('Close history').click();
		await button('Decision history').click();
		await history.getByText('No decisions recorded.').waitFor();
		const completed = page.waitForEvent('requestfinished', req => req === delayed.request());
		await delayed.fulfill({ json: { rows: [{ revision: '1', reason: 'Discarded result', state: 'open', actor: '', changedAt: '' }], more: false } });
		await completed;
		await page.evaluate(() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve))));
		ok('closing and reopening history discards late results', await history.getByText('No decisions recorded.').isVisible());
		ok('unreviewed crashes have their own empty decision history', reads.at(-1) === 'GET:801:0' &&
			!await history.getByText('Restart confirmed').count());
		await button('Close history').click();
		page.off('request', inspect);
		ok('crash readers see details without triage actions', !await reason.count() &&
			!await button('Resolve crash').count() && !await button('Reopen crash').count());
		await checkStackComparison(page);
		return;
	}
	const state = main.getByRole('combobox', { name: 'Crash state', exact: true });
	const query = main.getByRole('searchbox', { name: 'Process name', exact: true });
	await query.fill('world');
	await main.getByLabel('Release prefix').fill('aaaa');
	await state.selectOption('resolved');
	const read = page.waitForRequest(req => endpoint(req) && req.method() === 'GET');
	await button('Search').click();
	const filter = new URL((await read).url()).searchParams;
	await view('zonehost-1').waitFor({ state: 'detached' });
	await view('world').waitFor();
	ok('crash search combines process, release and state', filter.get('release') === 'aaaa' && filter.get('q') === 'world' && filter.get('state') === 'resolved');
	await query.fill('zonehost-1');
	await state.selectOption('');
	await button('Search').click();
	await view('zonehost-1').click();
	const submit = async (label, text, code) => {
		await reason.fill(text);
		const post = page.waitForResponse(r => endpoint(r.request()) && r.request().method() === 'POST');
		await button(label).click();
		const response = await post;
		const body = response.request().postDataJSON();
		ok('crash action records the expected result for ' + text, response.status() === code && body.reason === text);
		return body;
	};
	ok('crash actions require a reason', await button('Resolve crash').isDisabled());
	await button('Decision history').click();
	await history.getByText('No decisions recorded.').waitFor();
	await submit('Resolve crash', 'Initial review', 409);
	await main.getByText('Crash changed. Refresh before acting again.').waitFor();
	ok('a stale crash selection blocks repeated submissions and hides stale history',
		await button('Resolve crash').isDisabled() && !await history.count() && !await button('Decision history').count());
	await button('Refresh crash').click();
	await main.getByText(/Reopened for review/).first().waitFor();
	await page.screenshot({ path: SHOTS + '/crashes.png', fullPage: true });
	const resolved = await submit('Resolve crash', 'Reviewed after restart', 200);
	ok('resolution compares the refreshed crash snapshot', resolved.action === 'resolve' && resolved.before.id === '801' &&
		resolved.before.revision === '2' && resolved.before.actor === 'dev1' && resolved.before.state === 'open');
	await button('Reopen crash').waitFor();
	const reopened = await submit('Reopen crash', 'New report received', 200);
	ok('reopening compares the prior resolution', reopened.action === 'reopen' && reopened.before.id === '801' &&
		reopened.before.revision === '3' && reopened.before.state === 'resolved' && reopened.before.reason === 'Reviewed after restart');
	await button('Resolve crash').waitFor();
	ok('reopened crash history retains the new reason', (await main.innerText()).includes('New report received'));
	await button('Decision history').click();
	await history.getByText('New report received').waitFor();
	ok('decision history preserves earlier operators and excludes rejected writes', (await decisionValues()).join('\n') === [
		'4|open|owner1|New report received', '3|resolved|owner1|Reviewed after restart',
		'2|open|dev1|Reopened for review', '1|resolved|dev1|Restart verified',
	].join('\n'));
	await button('Close history').click();
}
async function checkConfiguration(page) {
	const main = page.locator('main');
	const settings = main.getByRole('region', { name: 'Startup configuration' });
	const inventory = main.getByRole('region', { name: 'Webhook inventory' });
	const requests = [];
	const collect = req => requests.push({ url: new URL(req.url()), method: req.method() });
	page.on('request', collect);
	// Simulate failure of one independent read. Raw provider diagnostics
	// must stay out of the page even when the other endpoint succeeds.
	await page.route('**/api/v1/webhooks', route => route.fulfill({
		status: 503, json: { error: { code: 'unavailable', message: 'Fixture diagnostic marker' } },
	}), { times: 1 });
	await page.locator('nav a[href="#/configuration"]').click();
	await main.getByText(/Inventory unavailable/).waitFor();
	await settings.getByText('Unlimited (-1)', { exact: true }).waitFor();
	const setting = label => settings.getByText(label, { exact: true }).locator('xpath=following-sibling::dd[1]').innerText();
	ok('startup configuration reports only world and local address presence',
		await setting('World address') === 'Configured' && await setting('Local address') === 'Not configured');
	ok('startup configuration survives an inventory error without printing raw diagnostics',
		!(await main.innerText()).includes('Fixture diagnostic marker') && await setting('World lock') === 'Enabled' &&
		await setting('Telnet') === 'Disabled' && await setting('World HTTP') === 'Enabled');
	await main.getByRole('button', { name: 'Refresh inventory', exact: true }).click();
	await inventory.getByText('9000', { exact: true }).waitFor();
	const records = new Map(await inventory.locator('tbody tr').evaluateAll(rows => rows.map(row =>
		[row.cells[0].innerText, Array.from(row.cells, cell => cell.innerText)])));
	const configured = records.get('1') ?? [];
	ok('webhook inventory separates category IDs and event IDs',
		records.size === 5 && configured.length === 9 && configured[0] === '1' &&
		configured[2] === 'Configured' && configured[3] === 'Active' && configured[4] === 'In range' &&
		configured[5] === '14, 27' && configured[6] === '36');
	ok('webhook inventory distinguishes blank, deleted, orphan and out-of-range destinations',
		records.get('2')?.includes('Not configured') && records.get('3')?.includes('Deleted') &&
		records.get('4')?.includes('Orphan reference') && records.get('4')?.includes('41') &&
		records.get('9000')?.includes('Out of range'));
	const crash = main.getByRole('region', { name: 'Crash alert preview' });
	const record = crash.getByLabel('Local crash record');
	const read = (buffer, name = 'sample.rec') => record.setInputFiles({ name, mimeType: 'application/octet-stream', buffer });
	const before = requests.length;
	const line = changes => JSON.stringify({
		pid: 54321, time: 1765000000, signal: 11, thread_kind: 'zone',
		host: 'private-host', reason: 'private-reason', zone: 'private-zone', ...changes,
	});
	const sized = bytes => {
		const text = line({ thread_kind: 'db', reason: 'é'.repeat(1900) });
		return text + ' '.repeat(bytes - Buffer.byteLength(text) - 1) + '\n';
	};
	const invalid = [line({ pid: 0 }), line({ signal: 128 }), line({ time: 9999999999 }), line({ pid: true }),
		line({ signal: '11' }), line({}).replace('"signal":11', '"signal":11.0'), 'private-diagnostic'];
	await read(Buffer.concat([
		Buffer.from(invalid.join('\n') + '\n' + sized(4097) + sized(4096)), Buffer.from([255, 10]),
		Buffer.from(line({}) + '\r\n' + line({ thread_kind: 'private-thread' }) + '\n' + line({ thread_kind: 'network' })),
	]));
	const messages = crash.locator('li');
	await messages.nth(2).waitFor();
	ok('crash preview respects newline and byte limits and redacts all untrusted text',
		JSON.stringify(await messages.allTextContents()) === JSON.stringify(['db', 'zone', 'unknown'].map(kind =>
			'Hailstone zone process crashed <t:1765000000:F> (signal 11, ' + kind + ' thread).')) &&
		!/(private-|54321)/.test(await crash.innerText()) && !await record.inputValue());
	await read(Buffer.from(line({})));
	await crash.getByText(/No valid complete crash records/).waitFor();
	ok('an incomplete crash file replaces the prior preview', !await messages.count());
	await read(Buffer.alloc(65537));
	await crash.getByRole('status').filter({ hasText: /64 KiB/ }).waitFor();
	ok('oversized records stay out of the preview', !await messages.count());
	await read(Buffer.from(['host', 'network', 'job'].map(thread_kind => line({ thread_kind }) + '\n').join('')));
	await messages.nth(2).waitFor();
	ok('crash preview recognizes the remaining thread kinds', (await messages.allTextContents()).every((text, i) =>
		text.endsWith(', ' + ['host', 'network', 'job'][i] + ' thread).')));
	await page.screenshot({ path: SHOTS + '/configuration.png', fullPage: true });
	await crash.getByRole('button', { name: 'Clear preview' }).click();
	ok('clearing local crash alerts removes the preview without transmitting records',
		!await messages.count() && !await record.inputValue() && requests.length === before);
	page.off('request', collect);
	ok('configuration inspection makes no writes or external calls',
		requests.every(({ url, method }) => url.origin === new URL(BASE).origin && (method === 'GET' || url.pathname === '/api/v1/auth/ws-ticket')) &&
		!await inventory.locator('a[href], textarea').count() &&
		(await inventory.locator('input[type=password]').evaluateAll(inputs => inputs.every(input => input.value === ''))));
}
async function checkQuestLifetime(ctx, session) {
	const KEY = 'hs-control.session';
	const VALUE_URL = '**/api/v1/quest-state/value';
	const isValuePost = req =>
		new URL(req.url()).pathname === '/api/v1/quest-state/value' && req.method() === 'POST';
	const seed = (page, data) => page.addInitScript(
		({ key, data }) => sessionStorage.setItem(key, JSON.stringify(data)), { key: KEY, data });
	const view = page => {
		const main = page.locator('main');
		const row = main.locator('tbody tr').filter({ hasText: 'gate%_shared' });
		return {
			main, row,
			tab: main.getByRole('button', { name: 'Player buckets', exact: true }),
			inspect: row.getByRole('button', { name: 'Inspect', exact: true }),
			hide: row.getByRole('button', { name: 'Hide', exact: true }),
			search: main.getByRole('searchbox', { name: 'Key contains', exact: true }),
			value: main.locator('tbody pre'),
			alert: main.getByRole('alert'),
		};
	};

	let viewer, owner, release;
	let viewerPosts = 0;
	const countViewerPost = req => { if (isValuePost(req)) viewerPosts++; };

	try {
		viewer = await ctx.newPage();
		viewer.on('request', countViewerPost);
		await seed(viewer, {
			...session,
			admin: { ...session.admin, permissions: ['players.read', 'logs.read', 'quests.edit'] },
		});
		const reloadCalls = [];
		const collectReloadCall = req => {
			if (new URL(req.url()).pathname === '/api/v1/reloads') reloadCalls.push(req.method());
		};
		viewer.on('request', collectReloadCall);
		await viewer.goto(BASE + '/#/quest-state');
		const v = view(viewer);
		await v.tab.click();
		await v.row.waitFor();
		ok('metadata-only user gets no bucket reload panel or request', reloadCalls.length === 0 &&
			await viewer.getByRole('region', { name: 'Bucket cache reload', exact: true }).count() === 0);
		viewer.off('request', collectReloadCall);
		ok('no bucket history without audit.read', await v.main.locator('summary').filter({ hasText: 'Bucket history' }).count() === 0);
		ok('metadata-only reader sees quest rows', await v.row.count() === 1);
		ok('metadata-only reader has no Inspect',
			await v.main.getByRole('button', { name: 'Inspect', exact: true }).count() === 0);

		owner = await ctx.newPage();
		await seed(owner, session);
		await owner.clock.install();
		await owner.goto(BASE + '/#/quest-state');
		await owner.clock.pauseAt(Date.now() + 60_000);
		const o = view(owner);
		await o.tab.click();
		await o.row.waitFor();

		// Exact 60 s lifetime
		await o.inspect.click();
		await o.value.waitFor();
		await owner.clock.fastForward(59_999);
		ok('value still shown at 59999 ms', await o.value.count() === 1);
		await owner.clock.fastForward(1);
		await o.value.waitFor({ state: 'detached' });
		ok('value removed at 60000 ms', await o.value.count() === 0);

		// Late success after a search edit
		const gate = new Promise(resolve => { release = resolve; });
		await owner.route(VALUE_URL, async route => {
			await gate;
			await route.fulfill({ json: { value: 'late-value' } });
		});
		const sent = owner.waitForRequest(isValuePost);
		await o.inspect.click();
		await sent;
		await o.search.fill('other');
		const answered = owner.waitForResponse(res => isValuePost(res.request()));
		release();
		await (await answered).finished();
		// MessageChannel is not faked by the paused clock
		await owner.evaluate(async () => {
			for (let i = 0; i < 2; i++) await new Promise(resolve => {
				const channel = new MessageChannel();
				channel.port1.onmessage = () => { channel.port1.close(); resolve(); };
				channel.port2.postMessage(null);
			});
		});
		ok('late response shows no value', await o.value.count() === 0);
		await owner.unroute(VALUE_URL);

		const runtimeTab = o.main.getByRole('button', { name: 'Runtime buckets', exact: true });
		const gateRow = o.main.locator('tbody tr').filter({ hasText: 'quest_gate' });
		const gatePre = gateRow.locator('pre');
		const gateInspect = gateRow.getByRole('button', { name: 'Inspect', exact: true });

		// CRLF is read-only
		await runtimeTab.click();
		await owner.route(VALUE_URL, route => route.fulfill({ json: { value: 'a\r\nb' } }));
		await gateInspect.click();
		await gatePre.waitFor();
		ok('CRLF value is read-only with explanation',
			await gatePre.textContent() === 'a\r\nb' &&
			await gateRow.locator('textarea').count() === 0 &&
			await gateRow.getByText('contains carriage returns').count() === 1);
		await owner.unroute(VALUE_URL);

		// Confirmed success after the value expired
		await o.tab.click();
		await o.row.waitFor();
		await runtimeTab.click();
		const UPDATE_URL = '**/api/v1/quest-state/update';
		const updateGate = new Promise(resolve => { release = resolve; });
		await owner.route(VALUE_URL, route => route.fulfill({ json: { value: 'closed' } }));
		await owner.route(UPDATE_URL, async route => {
			await updateGate;
			await route.fulfill({ json: { ok: true } });
		});
		await gateInspect.click();
		await gateRow.locator('textarea').fill('opened');
		await gateRow.getByRole('textbox', { name: 'Reason', exact: true }).fill('late success');
		const updateSent = owner.waitForRequest(req =>
			new URL(req.url()).pathname === '/api/v1/quest-state/update' && req.method() === 'POST');
		owner.once('dialog', dialog => dialog.accept());
		await gateRow.getByRole('button', { name: 'Save value', exact: true }).click();
		await updateSent;
		await owner.clock.fastForward(60_000);
		await gatePre.waitFor({ state: 'detached' });
		ok('pending save value expires', await gatePre.count() === 0);
		const refreshed = owner.waitForResponse(res =>
			new URL(res.url()).pathname === '/api/v1/quest-state' && res.request().method() === 'GET');
		release();
		ok('late success refreshes the list', (await refreshed).ok());
		await owner.unroute(UPDATE_URL);
		await owner.unroute(VALUE_URL);

		await o.tab.click();
		await o.row.waitFor();

		// 403
		await o.search.fill('');
		await owner.route(VALUE_URL, route => route.fulfill({
			status: 403,
			json: { error: { code: 'forbidden', message: 'insufficient permissions' } },
		}));
		ok('no alert before 403', await o.alert.count() === 0);
		await o.inspect.click();
		await o.alert.first().waitFor();
		ok('403 shows an alert and no value', await o.value.count() === 0);
		if (await o.hide.count()) await o.hide.click();
		await owner.unroute(VALUE_URL);

		// 401
		await owner.route(VALUE_URL, route => route.fulfill({
			status: 401,
			json: { error: { code: 'unauthorized', message: 'session expired' } },
		}));
		await o.inspect.click();
		await owner.waitForURL(/#\/login/);
		await owner.locator('input[type="password"]').waitFor();
		ok('401 clears the session and shows login',
			await owner.evaluate(key => sessionStorage.getItem(key), KEY) === null);

		ok('metadata-only reader sent no value POST', viewerPosts === 0);
	} finally {
		release?.();
		viewer?.off('request', countViewerPost);
		await owner?.close();
		await viewer?.close();
	}
}

async function checkQuestState(page) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const field = name => main.getByRole(name === 'Key contains' ? 'searchbox' : 'combobox', { name, exact: true });
	const row = text => main.locator('tbody tr').filter({ hasText: text });
	const requests = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/quest-state') requests.push({ method: req.method(), query: url.searchParams });
	};
	page.on('request', collect);
	await page.locator('nav a[href="#/quest-state"]').click();
	await row('gate%_shared').waitFor();
	ok('player bucket metadata distinguishes permanent and expired keys', await main.locator('tbody tr').count() === 50 &&
		(await row('gate%_shared').innerText()).includes('Permanent') && (await row('gate%_closed').innerText()).includes('expired'));
	await button('Next').click();
	await row('chapter_47').waitFor();
	ok('quest state pagination advances fifty records', requests.at(-1).query.get('offset') === '50' && await button('Next').isDisabled());
	await field('Key contains').fill('é'.repeat(65));
	ok('oversized key searches block submission and stale pagination', await button('Search').isDisabled() && await button('Previous').isDisabled());
	await field('Key contains').fill('%_');
	await field('Scope').selectOption('character');
	await field('State').selectOption('active');
	await button('Search').click();
	await row('gate%_open').waitFor();
	const filtered = requests.at(-1).query;
	ok('quest state combines literal text, scope and active filters from page one', filtered.get('q') === '%_' &&
		filtered.get('mode') === 'player' && filtered.get('scope') === 'character' && filtered.get('state') === 'active' &&
		filtered.get('offset') === '0' && await main.locator('tbody tr').count() === 1 &&
		await row('gate%_open').locator('td').last().innerText() === '124');
	await page.screenshot({ path: SHOTS + '/quest-state.png', fullPage: true });
	await button('Total 51').click();
	await row('gate%_shared').waitFor();
	const total = requests.at(-1).query;
	ok('total keeps key and clears scope and state', total.get('q') === '%_' && !total.has('scope') &&
		!total.has('state') && await main.locator('tbody tr').count() === 3);
	await button('Expired 1').click();
	await row('gate%_open').waitFor({ state: 'detached' });
	await row('gate%_closed').waitFor();
	const expired = requests.at(-1).query;
	ok('expired keeps key and shows expired rows', expired.get('q') === '%_' && expired.get('state') === 'expired' &&
		await main.locator('tbody tr').count() === 1);
	await button('Runtime buckets').click();
	await row('instance_access').waitFor();
	ok('runtime buckets clear previous filters and show composite scope', requests.at(-1).query.get('mode') === 'runtime' &&
		!await field('Key contains').inputValue() && !await field('Scope').inputValue() && !await field('State').inputValue() &&
		(await row('instance_access').innerText()).includes('composite'));
	await button('Quest globals').click();
	await row('legacy_event').waitFor();
	ok('quest globals treat zero expiry as the UTC epoch', requests.at(-1).query.get('mode') === 'globals' &&
		(await row('legacy_event').innerText()).includes('1970-01-01 00:00:00'));
	ok('quest state stays read-only even for owners', requests.every(req => req.method === 'GET') &&
		!await main.getByRole('button', { name: /^(Save|Edit|New|Delete)/ }).count());
	const posts = [];
	const collectPost = req => {
		if (new URL(req.url()).pathname === '/api/v1/quest-state/value' && req.method() === 'POST')
			posts.push(req.postDataJSON());
	};
	page.on('request', collectPost);
	await button('Player buckets').click();
	await row('gate%_shared').waitFor();
	{
		const history = main.locator('details').filter({ has: page.locator('summary', { hasText: 'Bucket history' }) });
		if (!await history.evaluate(d => d.open)) await history.locator('summary').click();
		const load = history.getByRole('button', { name: 'Load history', exact: true });
		const spire = history.getByRole('button', { name: 'Load Spire history', exact: true });
		const older = history.getByRole('button', { name: 'Older changes', exact: true });
		const isSpire = url => url.pathname === '/api/v1/quest-state/spire-history';

		await history.getByLabel('Bucket ID').fill('1');
		await load.click();
		const empty = history.getByText('No HS Control history recorded for this ID.');
		await history.locator('p strong').first().or(empty).waitFor();

		let release;
		const gate = new Promise(resolve => release = resolve);
		const hold = async route => { await gate; await route.continue(); };
		await page.route(isSpire, hold);
		const [request] = await Promise.all([
			page.waitForRequest(r => isSpire(new URL(r.url()))),
			spire.click(),
		]);
		ok('switch clears previous page', await history.locator('p strong').count() === 0 && await empty.count() === 0);
		release();
		await history.getByText('Legacy player bucket').waitFor();
		await page.unroute(isSpire, hold);
		const first = new URL(request.url()).searchParams;
		ok('Spire query is player 1', first.get('mode') === 'player' && first.get('id') === '1' && !first.get('before'));
		ok('Spire source labelled', await history.getByText('Active source: Legacy Spire').isVisible());

		const [next] = await Promise.all([
			page.waitForRequest(r => isSpire(new URL(r.url()))),
			older.click(),
		]);
		await history.getByText('Older legacy entry').waitFor();
		ok('Spire cursor is exact', new URL(next.url()).searchParams.get('before') === '9007199254740993');

		await Promise.all([
			page.waitForResponse(r => new URL(r.url()).pathname === '/api/v1/quest-state/history'),
			load.click(),
		]);
		ok('switch back to HS Control', await history.getByText('Active source: HS Control').isVisible()
			&& await history.getByText('Older legacy entry').count() === 0);
	}
	const inspect = row('gate%_shared').getByRole('button', { name: 'Inspect', exact: true });
	const value = main.locator('tbody pre');
	await inspect.click();
	await value.waitFor();
	ok('inspect renders literal text', await value.textContent() === '<example>');
	await row('gate%_shared').getByRole('button', { name: 'Hide', exact: true }).click();
	await value.waitFor({ state: 'detached' });
	ok('hide clears value', await value.count() === 0);
	await inspect.click();
	await value.waitFor();
	await field('Key contains').fill('gate');
	await value.waitFor({ state: 'detached' });
	ok('search edit clears value', await value.count() === 0);
	ok('exactly two value POSTs', posts.length === 2 && posts.every(p => p.mode === 'player' && p.row?.id === '3'));
	const panel = main.getByRole('region', { name: 'Bucket cache reload', exact: true });
	const reloadPosts = [];
	const collectReload = req => {
		if (new URL(req.url()).pathname === '/api/v1/reloads' && req.method() === 'POST')
			reloadPosts.push(req.postDataJSON());
	};
	page.on('request', collectReload);
	await button('Quest globals').click();
	await panel.waitFor({ state: 'detached' });
	await button('Runtime buckets').click();
	const reason = panel.getByRole('textbox', { name: /^Reason/ });
	const send = panel.getByRole('button', { name: 'Request reload', exact: true });
	await reason.waitFor();
	ok('bucket reload has no selector and does not auto-dispatch', await panel.getByRole('combobox').count() === 0 &&
		reloadPosts.length === 0 && await send.isDisabled());
	await button('Player buckets').click();
	await row('gate%_shared').waitFor();
	await reason.fill('  refresh buckets  ');
	await send.click();
	const result = panel.getByRole('status');
	await result.waitFor();
	ok('bucket reload sends id and trimmed reason', reloadPosts.length === 1 &&
		reloadPosts[0].id === 7 && reloadPosts[0].reason === 'refresh buckets');
	ok('bucket reload shows result and clears reason', await result.textContent() === 'Reload dispatched by world' &&
		await reason.inputValue() === '');
	await reason.fill('second check');
	ok('bucket type stays selected after send', await send.isEnabled() && reloadPosts.length === 1);
	await button('Quest globals').click();
	await panel.waitFor({ state: 'detached' });
	ok('quest globals has no bucket reload panel', await panel.count() === 0);
	page.off('request', collectReload);
	page.off('request', collectPost);
	page.off('request', collect);
	await button('Runtime buckets').click();
	const composite = row('instance_access');
	await composite.getByRole('button', { name: 'Inspect', exact: true }).click();
	await composite.locator('pre').waitFor();
	ok('composite value has no editor', await composite.locator('textarea').count() === 0);

	const gate = row('quest_gate');
	await gate.getByRole('button', { name: 'Inspect', exact: true }).click();
	const editor = gate.locator('textarea');
	await editor.waitFor();
	const groups = gate.locator('details');
	ok('three usage groups', await groups.count() === 3);
	for (const name of ['Merchant (7)', 'Spell (0)', 'Bot spell (1)'])
		ok(name, await gate.getByText(name, { exact: true }).count() === 1);
	const merchant = groups.nth(0);
	ok('six sample cap', await merchant.locator('div').count() === 6);
	ok('literal label and whitespace', await merchant.locator('span').first().textContent() === '<badge>  sample');
	ok('no injected element', await gate.locator('badge').count() === 0);
	ok('known comparison', await merchant.getByText('At least', { exact: true }).count() === 6);
	ok('unknown comparison', await groups.nth(2).getByText('10', { exact: true }).count() === 1);
	ok('no pre or textarea in usage', await gate.locator('details pre, details textarea').count() === 0);
	const save = gate.getByRole('button', { name: 'Save value', exact: true });
	await editor.fill('opened');
	ok('reason is required', await save.isDisabled());
	await gate.getByRole('textbox', { name: 'Reason', exact: true }).fill('walk gate update');
	const [response] = await Promise.all([
		page.waitForResponse(r => new URL(r.url()).pathname === '/api/v1/quest-state/update'),
		save.click(),
	]);
	const sent = response.request().postDataJSON();
	ok('gate update sends the expected body', response.ok() && response.request().method() === 'POST' &&
		sent.mode === 'runtime' && sent.row.id === '54' && sent.before === 'closed' &&
		sent.after === 'opened' && sent.reason === 'walk gate update');
	await editor.waitFor({ state: 'detached' });
	await gate.getByRole('button', { name: 'Inspect', exact: true }).click();
	await gate.locator('pre').waitFor();
	ok('re-inspect shows the new value', await gate.locator('pre').innerText() === 'opened');
	ok('value save omits expiry', !('expires' in sent));
	const why = gate.getByRole('textbox', { name: 'Reason', exact: true });
	const when = gate.locator('input[type="datetime-local"]');
	const saveExpiry = async (text) => {
		await why.fill(text);
		const [res] = await Promise.all([
			page.waitForResponse(r => new URL(r.url()).pathname === '/api/v1/quest-state/update'),
			save.click(),
		]);
		await editor.waitFor({ state: 'detached' });
		await gate.getByRole('button', { name: 'Inspect', exact: true }).click();
		await editor.waitFor();
		return { ok: res.ok(), body: res.request().postDataJSON() };
	};

	const start = Math.floor(Date.now() / 1000);
	await gate.getByRole('button', { name: '+1 day', exact: true }).click();
	const day = await saveExpiry('schedule gate close');
	ok('expiry-only save', day.ok && day.body.before === 'opened' && day.body.after === 'opened' &&
		Number(day.body.expires) >= start + 86400 &&
		Number(day.body.expires) <= Math.floor(Date.now() / 1000) + 86400);
	ok('row is expiring', await gate.getByRole('cell', { name: 'expiring', exact: true }).count() === 1);

	await gate.getByRole('button', { name: 'Permanent', exact: true }).click();
	const forever = await saveExpiry('restore permanent');
	ok('permanent save', forever.ok && forever.body.expires === '0' && forever.body.after === 'opened');
	ok('row is permanent', await gate.locator('td').nth(9).innerText() === 'permanent');

	await why.fill('past check');
	await when.fill('2020-01-01T00:00');
	ok('past expiry is blocked', await save.isDisabled() &&
		await gate.getByText('Expiry must be in the future.').isVisible());
	await gate.getByRole('button', { name: 'Hide', exact: true }).click();
	await gate.getByRole('button', { name: 'Inspect', exact: true }).click();
	await editor.waitFor();
	await why.fill('walk gate delete');
	const del = gate.getByRole('button', { name: 'Delete bucket', exact: true });
	await del.click();
	const consent = gate.getByRole('checkbox', {name: 'Delete referenced key anyway'});
	await consent.waitFor();
	ok('referenced bucket requires separate consent', await del.isDisabled() &&
		await gate.getByText('spell_buckets: 2').count() === 1 && !await consent.isChecked());
	await consent.check();
	const [removed] = await Promise.all([
		page.waitForResponse(r => new URL(r.url()).pathname === '/api/v1/quest-state/update'),
		gate.getByRole('button', { name: 'Delete bucket', exact: true }).click(),
	]);
	const gone = removed.request().postDataJSON();
	ok('delete sends the exact body', removed.ok() &&
		Object.keys(gone).sort().join() === 'allowReferencedKey,before,confirmDelete,mode,reason,row' &&
		gone.mode === 'runtime' && gone.row.id === '54' && gone.before === 'opened' &&
		gone.reason === 'walk gate delete' && gone.confirmDelete === true && gone.allowReferencedKey === true);
	await gate.waitFor({ state: 'detached' });
	ok('deleted row disappeared', await gate.count() === 0);
	{
		const history = main.locator('details').filter({ has: page.locator('summary', { hasText: 'Bucket history' }) });
		if (!await history.evaluate(d => d.open)) await history.locator('summary').click();
		const load = history.getByRole('button', { name: 'Load history', exact: true });
		const older = history.getByRole('button', { name: 'Older changes', exact: true });
		const fetchHistory = async control => {
			const [res] = await Promise.all([
				page.waitForResponse(r => new URL(r.url()).pathname === '/api/v1/quest-state/history'),
				control.click(),
			]);
			return new URL(res.url()).searchParams;
		};
		await history.getByLabel('Bucket ID').fill('54');
		const first = await fetchHistory(load);
		await history.getByText('walk gate delete').waitFor();
		ok('runtime hides Spire button', await history.getByRole('button', { name: 'Load Spire history', exact: true }).count() === 0);
		ok('deleted bucket history found', first.get('mode') === 'runtime' && first.get('id') === '54' && !first.get('before'));
		const second = await fetchHistory(older);
		await history.getByText('synthetic bucket create').waitFor();
		ok('large cursor is exact', second.get('before') === '9007199254740993' && await older.count() === 0);
		await history.getByLabel('Bucket ID').fill('18446744073709551616');
		ok('overflow clears and disables', await load.isDisabled() && await history.locator('p strong').count() === 0);
	}
	const form = main.locator('form').filter({ has: page.getByRole('heading', { name: 'New bucket' }) });
	const submitNew = form.getByRole('button', { name: 'Save', exact: true });
	await button('New bucket').click();
	await form.getByLabel('Bucket key').fill('bad.key');
	await form.getByLabel('Reason').fill('browser check');
	ok('nested key blocked', await submitNew.isDisabled());
	await form.getByLabel('Bucket key').fill('walk_bucket');
	await form.getByLabel('Reason').fill('');
	ok('creation reason required', await submitNew.isDisabled());
	await form.getByLabel('Value').fill('synthetic-new');
	await form.getByLabel('Reason').fill('browser check');
	await submitNew.click();
	await form.waitFor({ state: 'detached' });
	await row('walk_bucket').waitFor();
	ok('created key selected', await field('Key contains').inputValue() === 'walk_bucket');
	await button('Player buckets').click();
	await row('gate%_shared').waitFor();
	await button('Runtime buckets').click();
	await row('walk_bucket').getByRole('button', { name: 'Inspect' }).click();
	const created = row('walk_bucket').locator('textarea');
	await created.waitFor();
	ok('reloaded created bucket value', await created.inputValue() === 'synthetic-new');
}
async function checkCurrencyReplacement(page, preview, requests) {
	const target = preview.getByLabel('Target currency ID', { exact: true });
	const submit = preview.getByRole('button', { name: 'Preview replacement', exact: true });
	await target.fill('91');
	ok('replacement preview rejects the original currency', await submit.isDisabled());
	await target.fill('4294967296');
	ok('out-of-range replacement IDs never trigger requests', await submit.isDisabled() && !requests.length);
	await target.fill('92');
	await submit.click();
	await preview.getByText('4294977295', { exact: true }).waitFor();
	const text = await preview.innerText();
	ok('currency replacement keeps unsigned overflow amounts and overlapping balances distinct',
		text.includes('Target token #505') && text.includes('Overlapping holders · 4') && text.includes('Overflows · 1') &&
		(await preview.locator('tbody tr td').allInnerTexts()).join('|') === '41|10000|4294967295|4294977295' &&
		requests.at(-1).query.get('currency') === '91' && requests.at(-1).query.get('target') === '92');
	await page.screenshot({ path: SHOTS + '/currency-replacement.png', fullPage: true });
	await target.fill('93');
	ok('changing a replacement target clears prior overflow examples', !await preview.locator('table').count() &&
		!(await preview.innerText()).includes('Target token #505'));
	await page.route('**/api/v1/currency-replacement?*', route => route.fulfill({
		json: { currency: '91', target: '92', item: '505', npcs: '2', tasks: '3', balances: '51', held: '29676',
			collisions: '0', overflow: '0', examples: [] },
	}), { times: 1 });
	await submit.click();
	await preview.getByText('Currency selection changed. Preview again.').waitFor();
	ok('a response for another target cannot populate the replacement preview', !(await preview.innerText()).includes('Target token #505'));
	await submit.click();
	await preview.getByText(/Overflows · 0/).waitFor();
	ok('an overflow-free replacement remains a read-only preview', (await preview.innerText()).includes('Target token #506') &&
		!await preview.locator('table').count() && requests.length === 3 &&
		requests.every(req => req.method === 'GET') && requests.at(-1).query.get('target') === '93' &&
		!await preview.getByRole('button', { name: /^(Save|Apply|Replace|Delete)/ }).count());
}
async function checkCurrencyAdjustment(page, dismissNext) {
	const holders = page.getByRole('region', { name: 'Currency holders' });
	const history = page.getByRole('region', { name: 'Adjustment history' });
	const adjustment = page.getByRole('region', { name: 'Balance adjustment' });
	const field = name => adjustment.getByLabel(name, { exact: true });
	const apply = adjustment.getByRole('button', { name: 'Apply adjustment', exact: true });
	const lookup = adjustment.getByRole('button', { name: 'Look up balance' });
	const open = holders.locator('tbody tr').filter({ hasText: 'Finch' }).getByRole('button', { name: 'Adjust balance' });
	const posts = [];
	const collect = req => {
		if (req.method() === 'POST' && new URL(req.url()).pathname === '/api/v1/currency-adjustments') posts.push(req.postDataJSON());
	};
	page.on('request', collect);
	await page.locator('main tbody a[href*="/content/alternate_currency/row"]').click();
	await history.getByText(/Fixture award/).waitFor();
	await open.waitFor();
	ok('deleted and missing holders have no adjustment controls', !await holders.locator('tbody tr')
		.filter({ hasText: /deleted|missing/i }).getByRole('button', { name: 'Adjust balance' }).count());
	await open.click();
	await adjustment.getByText(/10000/).first().waitFor();
	const fill = async (amount, reason, name) => {
		await adjustment.getByRole('combobox', { name: 'Balance operation' }).selectOption('add');
		await field('Amount').fill(amount);
		await field('Reason').fill(reason);
		await field('Confirm character name').fill(name);
	};
	await fill('4294967295', 'Fixture correction', 'Finch');
	ok('balance adjustments cannot overflow', await apply.isDisabled());
	await fill('25', 'Fixture correction', 'finch');
	ok('character confirmation requires exact capitalization', await apply.isDisabled());
	await field('Confirm character name').fill('Finch');
	await field('Reason').fill('x');
	ok('adjustments require a substantive reason', await apply.isDisabled());
	await field('Reason').fill('Fixture correction');
	dismissNext();
	const prompt = page.waitForEvent('dialog');
	await apply.click();
	await prompt;
	ok('canceling the balance confirmation makes no request', !posts.length && await apply.isEnabled());
	await apply.click();
	await adjustment.getByText(/Look up the balance again/).waitFor();
	ok('a stale balance blocks duplicate submission until lookup', await apply.isDisabled() &&
		posts.length === 1 && posts[0].expected === '10000');
	await lookup.click();
	await adjustment.getByText(/10010/).first().waitFor();
	ok('refresh clears the previous confirmation and reason', !await field('Confirm character name').inputValue() &&
		!await field('Reason').inputValue() && await apply.isDisabled());
	await fill('25', 'Reviewed correction', 'Finch');
	await apply.click();
	await adjustment.getByText(/Outcome unknown/).waitFor();
	const retry = adjustment.getByRole('button', { name: 'Retry same request', exact: true });
	ok('an ambiguous currency acknowledgement blocks a fresh lookup or replacement request',
		await apply.isDisabled() && await lookup.isDisabled() && await retry.isEnabled());
	await history.getByText(/Reviewed correction/).waitFor();
	await retry.click();
	await adjustment.getByText('Adjustment #7001 queued.').waitFor();
	await history.getByText(/Reviewed correction/).waitFor();
	const body = posts[1];
	ok('adjustments submit refreshed amount, identity and a new request ID', posts.length === 3 &&
		body.character === '41' && body.name === 'Finch' && body.expected === '10010' && body.currency === '91' &&
		body.item === '503' && body.amount === '25' && body.operation === 'add' && body.reason === 'Reviewed correction' &&
		body.request !== posts[0].request);
	const entry = history.locator('tbody tr').filter({ hasText: 'Reviewed correction' });
	ok('currency retry repeats the original request ID and body without duplicating the history entry',
		require('node:util').isDeepStrictEqual(posts[2], body) && await entry.count() === 1 && !await retry.count());
	const audit = await entry.innerText();
	ok('queued currency history identifies actor, pending state and both amounts', /pending/i.test(audit) &&
		audit.includes('owner1') && audit.includes('10010') && audit.includes('10035') && audit.includes('7001'));
	await page.screenshot({ path: SHOTS + '/currency-adjustment.png', fullPage: true });
	await field('Adjustment character').fill('Finch');
	await lookup.click();
	await adjustment.getByText(/Before · 10010/).waitFor();
	ok('queuing a correction leaves the current balance unchanged until application', posts.length === 3 &&
		!await field('Confirm character name').inputValue() && await apply.isDisabled());
	page.off('request', collect);
}
async function checkCurrencyHolders(page, allowed) {
	const region = page.getByRole('region', { name: 'Currency holders' });
	const preview = page.getByRole('region', { name: 'Currency replacement preview' });
	const replacements = [];
	const adjustments = [];
	const requests = [];
	const collect = req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/currency-balances') requests.push({ method: req.method(), query: url.searchParams });
		if (url.pathname === '/api/v1/currency-replacement') replacements.push({ method: req.method(), query: url.searchParams });
		if (['/api/v1/currency-account', '/api/v1/currency-adjustments'].includes(url.pathname)) adjustments.push(req);
	};
	page.on('request', collect);
	if (!allowed) {
		await page.goto(BASE + '/#/content/alternate_currency/row?key=' + encodeURIComponent('{"id":"91"}'));
		await page.waitForSelector('#f-item_id');
		ok('content access alone cannot read currency balances', !requests.length && !await region.count());
		ok('content access alone cannot preview currency replacement', !replacements.length && !await preview.count());
		ok('content access alone cannot inspect adjustment history', !adjustments.length &&
			!await page.getByRole('region', { name: 'Adjustment history' }).count());
		page.off('request', collect);
		return;
	}
	const button = name => region.getByRole('button', { name, exact: true });
	const search = region.getByRole('searchbox', { name: 'Character name or ID', exact: true });
	const rows = region.locator('tbody tr');
	const finch = region.locator('a[href="#/storage?character=41&mode=currency"]');
	await finch.waitFor();
	ok('currency holder links exclude deleted and missing characters', await rows.count() === 50 &&
		!await rows.filter({ hasText: 'Starling' }).locator('a').count() && await rows.locator('a').count() === 48 &&
		/deleted/i.test(await region.innerText()) && /missing/i.test(await region.innerText()));
	await button('Next holders').click();
	await rows.filter({ hasText: 'Holder48' }).waitFor();
	ok('currency holder pages preserve the selected currency', requests.at(-1).query.get('currency') === '91' &&
		requests.at(-1).query.get('offset') === '50' && await rows.count() === 1 && await button('Next holders').isDisabled());
	await search.fill('inc');
	await button('Search holders').click();
	await finch.waitFor();
	ok('currency name search starts on the first page and keeps the total held amount', await rows.count() === 1 &&
		requests.at(-1).query.get('q') === 'inc' && requests.at(-1).query.get('offset') === '0' &&
		(await region.innerText()).replaceAll(',', '').includes('29676'));
	await page.route('**/api/v1/currency-balances?*', route => route.fulfill({
		json: { currency: '92', total: '0', held: '0', matched: '0', rows: [] },
	}), { times: 1 });
	await search.fill('41');
	await button('Search holders').click();
	await region.getByText(/Currency selection changed/).waitFor();
	ok('stale currency responses remove player links', !await finch.count());
	await button('Search holders').click();
	await finch.waitFor();
	ok('exact character ID search returns a read-only balance', requests.at(-1).query.get('q') === '41' &&
		requests.every(req => req.method === 'GET') && (await rows.first().innerText()).replaceAll(',', '').includes('10000'));
	await page.screenshot({ path: SHOTS + '/currency-holders.png', fullPage: true });
	await checkCurrencyReplacement(page, preview, replacements);
	await finch.click();
	await page.getByRole('heading', { name: /Finch \(#41\).*Alternate currency/ }).waitFor();
	const back = page.locator('main tbody a[href*="/content/alternate_currency/row"]');
	const href = await back.getAttribute('href');
	ok('currency links open the correct player storage and point back to the definition',
		new URLSearchParams(href.split('?')[1]).get('key') === '{"id":"91"}' &&
		(await page.innerText('main tbody')).replaceAll(',', '').includes('10000'));
	page.off('request', collect);
}

async function checkMercenaryHistory(page) {
  const pattern = '**/api/v1/mercenary-history*';
  const queries = [];
  const event = {
    id: '90', at: 'today', actor: 'staff', action: 'mercenary.copy', result: 'ok',
    reason: 'History example', target: '99', before: '{}', after: '{}'
  };
  const handler = async route => {
    const query = new URL(route.request().url()).searchParams;
    queries.push(query);
    let json = { rows: [event], total: '2', next: '90' };
    if (query.get('id') === '999') {
      json = { rows: [], total: '0', next: '' };
    } else if (query.get('before') === '90') {
      json = {
        rows: [{ ...event, id: '80', action: 'mercenary.delete', reason: 'Older deletion' }],
        total: '2', next: ''
      };
    }
    await route.fulfill({ status: 200, json });
  };
  const clickAndAwait = (button, matches) => Promise.all([
    page.waitForResponse(response => {
      const url = new URL(response.url());
      return url.pathname.endsWith('/api/v1/mercenary-history') && matches(url.searchParams);
    }),
    button.click()
  ]);

  await page.route(pattern, handler);
  try {
    await page.locator('summary', { hasText: /^\s*Mercenary history\s*$/ }).click();
    const input = page.getByLabel('Mercenary history ID', { exact: true });
    await input.waitFor();
    ok('Mercenary history ID is 81', await input.inputValue() === '81');

    const load = page.getByRole('button', { name: /^Load history$/ });
    const first = page.getByText(/History example/);
    const older = page.getByText(/Older deletion/);

    await clickAndAwait(load, q => q.get('id') === '81' && !q.get('before'));
    await first.waitFor();
    ok('History example shown', await first.isVisible());

    await clickAndAwait(
      page.getByRole('button', { name: /^Older events$/ }),
      q => q.get('before') === '90'
    );
    await older.waitFor();
    ok('Older deletion shown', await older.isVisible());
    ok('History example retained', await first.isVisible());
    ok('Cursor 90 sent for ID 81', queries.at(-1).get('before') === '90' && queries.at(-1).get('id') === '81');

    await input.fill('01');
    const disabled = await load.and(page.locator(':disabled'))
      .waitFor({ timeout: 2000 }).then(() => true, () => false);
    ok('ID 01 disables Load history', disabled);

    await input.fill('999');
    await clickAndAwait(load, q => q.get('id') === '999');
    const empty = page.getByText(/No mercenary changes/);
    await empty.waitFor();
    ok('Empty history shown', await empty.isVisible());
    ok('Last query ID is 999', queries.at(-1).get('id') === '999');
    ok('Empty query has no old cursor', !queries.at(-1).get('before'));
    ok('No stale rows', await first.count() === 0 && await older.count() === 0);
  } finally {
    await page.unroute(pattern, handler);
  }
}


const { isDeepStrictEqual } = require('node:util');

async function checkMercenaryReferences(page, moving = false) {
  const pattern = '**/api/v1/mercenary-reference?*';
  const requests = [];
  const id = moving ? '42' : '43';
  const handler = async (route) => {
    const request = route.request();
    if (request.method() !== 'GET') return route.fallback();
    const params = new URL(request.url()).searchParams;
    requests.push(params);
    const match = params.get('kind') === 'owner' && params.get('q') === 'Fir';
    await route.fulfill({
      json: {
        rows: match
          ? [{ id, name: 'Fir', merc_count: '0', level: '8', class: '1', race: '1', gender: '0' }]
          : [],
      },
    });
  };

  await page.route(pattern, handler);
  try {
    const search = page.getByLabel(moving ? 'Find destination owner' : 'Find new owner', { exact: true });
    const ownerId = page.getByLabel(moving ? 'Destination character ID' : 'New owner ID', { exact: true });
    await search.fill('Fir');
    await search.locator('..').getByRole('button', { name: 'Search owners', exact: true }).click();
    await page.getByRole('button', { name: new RegExp('Fir.*' + id) }).click({ timeout: 5000 });

    for (let i = 0; i < 50; i++) {
      if ((await ownerId.inputValue()) === id && (await search.inputValue()) === '') break;
      await page.waitForTimeout(100);
    }

    ok('owner search sends kind=owner and q=Fir',
      requests.some((p) => p.get('kind') === 'owner' && p.get('q') === 'Fir'));
    ok(moving ? 'selection sets destination ID' : 'selection sets new owner ID', (await ownerId.inputValue()) === id);
    ok('selecting Fir clears the owner query', (await search.inputValue()) === '');
  } catch (error) {
    ok(`owner reference check completes: ${error.message}`, false);
  } finally {
    await page.unroute(pattern, handler);
  }
}

async function checkBuffReference(page) {
  const pattern = '**/api/v1/mercenary-reference?*';
  const handler = async (route) => {
    const request = route.request();
    if (request.method() !== 'GET') return route.fallback();
    const params = new URL(request.url()).searchParams; const match = params.get('kind') === 'spell' && params.get('q') === 'Ward';
    await route.fulfill({
      json: {
        rows: match
          ? [{
              id: '269', name: 'Ward', duration_formula: '7', duration: '180',
              icon: '1', good_effect: '1', resist_type: '0', target_type: '5',
            }]
          : [],
      },
    });
  };

  await page.route(pattern, handler);
  try {
    const search = page.getByLabel('Find buff spell', { exact: true });
    const spellId = page.getByLabel('SpellId', { exact: true });
    const formula = page.getByLabel('DurationFormula', { exact: true });
    const select = async () => {
      await search.fill('Ward');
      await search.press('Enter');
      await page.getByRole('button', { name: /Ward.*269/ }).click({ timeout: 5000 });
    };
    const settle = async (input, expected) => {
      for (let i = 0; i < 50; i++) {
        if ((await input.inputValue()) === expected) return true;
        await page.waitForTimeout(100);
      }
      return false;
    };

    await select();
    ok('selecting Ward sets SpellId to 269', await settle(spellId, '269'));
    ok('selecting Ward fills DurationFormula with 7', await settle(formula, '7'));

    await formula.fill('9');
    // Change SpellId so that the second selection has an observable effect to wait for.
    await spellId.fill('1');
    await select();
    ok('reselecting Ward restores SpellId 269', await settle(spellId, '269'));
    ok('reselecting Ward preserves DurationFormula 9', (await formula.inputValue()) === '9');
  } catch (error) {
    ok(`buff reference check completes: ${error.message}`, false);
  } finally {
    await page.unroute(pattern, handler);
  }
}

async function checkMercenaryCreate(page) {
  const url = '**/api/v1/mercenary-create';
  const requests = [];
  const preview = {
    targetName: 'Fir',
    target: '43',
    slot: '0',
    fields: { Name: 'Northwatch', TemplateID: '4', StanceID: '5', HP: '1' },
    snapshot: { proof: 'private' },
  };

  const handler = async (route) => {
    const request = route.request();
    if (request.method() !== 'POST') return route.fallback();

    requests.push(request.postDataJSON());
    const response = [preview, { id: '92' }][requests.length - 1];
    await route.fulfill(
      response
        ? { status: 200, json: response }
        : { status: 500, json: { error: 'unexpected extra request' } }
    );
  };

  await page.route(url, handler);
  try {
    const exact = true;
    await page
      .getByRole('region', { name: 'Mercenary directory', exact })
      .getByRole('button', { name: 'New mercenary', exact })
      .click();

    await checkMercenaryReferences(page);
    await page.getByLabel('New slot (zero-based)', { exact }).fill('0');
    await page.getByLabel('New name', { exact }).fill('Northwatch');
    await page.getByLabel('New template ID', { exact }).fill('4');
    await page.getByRole('combobox', { name: 'New stance', exact }).selectOption('5');
    await page.getByRole('button', { name: 'Preview creation', exact }).click();

    const reason = page.getByLabel('Creation reason', { exact });
    const create = page.getByRole('button', { name: 'Create mercenary', exact });

    await reason.fill('ééé1'); // 7 UTF-8 bytes
    ok('create is disabled at 7 bytes', await create.isDisabled());

    await reason.fill('éééé'); // 8 UTF-8 bytes, only 4 characters
    const createHandle = await create.elementHandle();
    await createHandle.waitForElementState('enabled');
    ok('create is enabled at 8 bytes', await create.isEnabled());

    const success = page.getByRole("status").filter({hasText: "Created mercenary with ID 92"});
    ok('ID 92 is not shown before create', (await success.count()) === 0);
    await create.click();
    await success.first().waitFor({ state: 'visible' });
    ok('success shows ID 92', await success.first().isVisible());

    ok('exactly two requests', requests.length === 2);
    const [first, second] = requests;

    for (const [label, body] of [['preview', first], ['create', second]]) {
      ok(`${label}: owner is string "43"`, body?.owner === '43');
      ok(`${label}: slot is string "0"`, body?.slot === '0');
      ok(`${label}: name is correct`, body?.fields?.Name === 'Northwatch');
      ok(`${label}: template ID is string "4"`, body?.fields?.TemplateID === '4');
      ok(`${label}: stance ID is string "5"`, body?.fields?.StanceID === '5');
      ok(
        `${label}: all fields are strings`,
        Object.values(body?.fields ?? {}).every((value) => typeof value === 'string')
      );
    }

    ok('first request is preview (no before or reason)',
      first?.action === "preview" && second?.action === "create" && first.before === undefined && first.reason === undefined);
    ok('create echoes before', isDeepStrictEqual(second?.before, preview));
    ok('create sends the exact reason', second?.reason === 'éééé');
  } finally {
    await page.unroute(url, handler);
  }
}

async function checkMercenaryMove(page) {
  const url = '**/api/v1/mercenary-move';
  const requests = [];
  const preview = { sourceName: 'Alder', ownerName: 'Finch', targetName: 'Cedar', target: '42', slot: '2', buffs: 1, snapshot: { proof: 'hidden' } };
  const handler = async route => {
    if (route.request().method() !== 'POST') return route.fallback();
    requests.push(route.request().postDataJSON());
    await route.fulfill({ status: 200, json: requests.length === 1 ? preview : { id: '81' } });
  };
  await page.route(url, handler);
  try {
    const region = page.getByRole('region', { name: 'Mercenary directory', exact: true });
    const mover = region.locator('section').filter({has: page.getByLabel('Destination character ID', {exact:true})}).last();
    const review = mover.getByRole('button', { name: 'Review move', exact: true });
    const move = mover.getByRole('button', { name: 'Move mercenary', exact: true });
    const info = mover.locator('dl');
    const reason = mover.getByLabel('Move reason', { exact: true });
    const name = mover.getByLabel('Confirm move name', { exact: true });

    // Both fields are required, so fill them before Review move.
    await checkMercenaryReferences(page, true);
    await mover.getByLabel('Destination slot (0-based)', { exact: true }).fill('2');
    await review.click();
    await info.waitFor();

    const infoText = await info.innerText();
    ok('Alder shown', infoText.includes('Alder'));
    ok('Finch shown', infoText.includes('Finch'));
    ok('Cedar destination shown', infoText.includes('Cedar') && infoText.includes('(42)'));
    ok('proof hidden', !(await region.innerText()).includes('hidden'));
    ok('disabled initially', await move.isDisabled());

    await reason.fill('Verify transfer');
    ok('disabled without name', await move.isDisabled());
    await name.fill('alder');
    ok('disabled with wrong-case name', await move.isDisabled());
    await name.fill('Alder');
    ok('enabled with exact name', await move.isEnabled());

    await move.click();
    // Review move is already removed once the preview renders, so it cannot prove success.
    // The whole mover is removed only when the successful move reloads the directory.
    await mover.waitFor({ state: 'detached' });
    await review.waitFor({ state: 'detached' });

    const [first, second] = requests;
    ok('exactly two POSTs', requests.length === 2);
    ok('preview request', first?.action === 'preview' && first?.owner === '41' && first?.id === '81' && first?.target === '42' && first?.slot === '2' && first?.before === undefined);
    ok('move request', second?.action === 'move' && second?.owner === '41' && second?.id === '81' && second?.target === '42' && second?.slot === '2');
    ok('reason saved', second?.reason === 'Verify transfer');
    ok('before intact', JSON.stringify(second?.before) === JSON.stringify(preview));
  } finally {
    await page.unroute(url, handler);
  }
}

async function checkMercenaryBuffs(page) {
  const url = '**/api/v1/mercenary-buff';
  const requests = [];
  const preview = { sourceName: 'Alder', ownerName: 'Finch', limit: 85, defaults: { SpellId: '0', CasterLevel: '1', DurationFormula: '0', TicsRemaining: '0' }, records: [], snapshot: { proof: 'private' } };
  const handler = async route => {
    if (route.request().method() !== 'POST') return route.fallback();
    requests.push(route.request().postDataJSON());
    await route.fulfill({ status: 200, json: requests.length === 1 ? preview : { id: '81', buffId: '99' } });
  };
  await page.route(url, handler);
  try {
    const region = page.getByRole('region', { name: 'Mercenary directory', exact: true });
    const editor = region.locator('.mercenary-buff');
    const manage = editor.getByRole('button', { name: 'Manage saved buffs', exact: true });
    const add = editor.getByRole('button', { name: 'Add saved buff', exact: true });
    const save = editor.getByRole('button', { name: 'Save buff', exact: true });
    const spellId = editor.getByLabel('SpellId', { exact: true });
    const ticsRemaining = editor.getByLabel('TicsRemaining', { exact: true });
    const reason = editor.getByLabel('Buff reason');

    await manage.click();
    await add.waitFor();
    const text = await editor.innerText();
    ok('Alder shown', text.includes('Alder'));
    ok('Finch shown', text.includes('Finch'));
    ok('proof hidden', !(await region.innerText()).includes('private'));

    await add.click();
    await spellId.waitFor();
    await checkBuffReference(page);
    await ticsRemaining.fill('180');
    ok('disabled without reason', await save.isDisabled());
    await reason.fill('Review saved buff');
    ok('enabled with reason', await save.isEnabled());

    // Wait for the add response so a button removed early cannot race the request checks.
    await Promise.all([
      page.waitForResponse(response =>
        response.url().endsWith('/api/v1/mercenary-buff') &&
        response.request().postDataJSON()?.action === 'add'),
      save.click(),
    ]);
    await manage.waitFor({ state: 'detached' });

    const [first, second] = requests;
    ok('exactly two POSTs', requests.length === 2);
    ok('preview target', first?.action === 'preview' && first?.owner === '41' && first?.id === '81' && first?.before === undefined);
    ok('add target', second?.action === 'add' && second?.owner === '41' && second?.id === '81');
    ok('reason saved', second?.reason === 'Review saved buff');
    ok('submitted fields complete and exact',
      Object.keys(second?.fields ?? {}).length === 4 && second?.fields?.DurationFormula === '9' &&
      second?.fields?.SpellId === '269' &&
      second?.fields?.CasterLevel === '1' &&
      second?.fields?.TicsRemaining === '180');
    ok('preview echoed unchanged', JSON.stringify(second?.before) === JSON.stringify(preview));
  } finally {
    await page.unroute(url, handler);
  }
}

async function checkMercenaryEdit(page) {
  const url = '**/api/v1/mercenary-edit';
  const requests = [];
  const preview = { sourceName: 'Alder', ownerName: 'Finch', fields: { HP: '101', Mana: '52', TemplateID: '1', StanceID: '39' }, snapshot: { proof: 'private' } };
  const handler = async route => {
    if (route.request().method() !== 'POST') return route.fallback();
    requests.push(route.request().postDataJSON());
    await route.fulfill({ status: 200, json: requests.length === 1 ? preview : { id: '81' } });
  };
  await page.route(url, handler);
  try {
    const region = page.getByRole('region', { name: 'Mercenary directory', exact: true });
    const editor = region.locator('.mercenary-edit');
    const save = editor.getByRole('button', { name: 'Save changes', exact: true });
    const hp = editor.getByLabel('HP', { exact: true });
    const stance = editor.getByRole('combobox', { name: 'Stance', exact: true });
    const templateId = editor.getByLabel('Template ID', { exact: true });
    const reason = editor.getByLabel('Edit reason');

    await editor.getByRole('button', { name: 'Edit saved fields', exact: true }).click();
    await hp.waitFor();
    const text = await editor.innerText();
    ok('Alder shown', text.includes('Alder'));
    ok('Finch shown', text.includes('Finch'));
    ok('proof hidden', !(await region.innerText()).includes('private'));
    ok('disabled initially', await save.isDisabled());

    const stanceValues = await stance.locator('option').evaluateAll(options => options.map(option => option.value));
    ok('legacy stance 39 preserved', stanceValues.includes('39') && (await stance.inputValue()) === '39');
    ok('normal stances 0-9 present', Array.from({ length: 10 }, (_, i) => String(i)).every(value => stanceValues.includes(value)));

    await stance.selectOption('2');
    await templateId.fill('4');
    await hp.fill('202');
    const diff = editor.locator('.diff');
    await diff.waitFor();
    const diffText = await diff.innerText();
    ok('diff visible', await diff.isVisible() && diffText.includes('101') && diffText.includes('202'));
    ok('disabled without reason', await save.isDisabled());
    await reason.fill('short');
    ok('disabled with short reason', await save.isDisabled());
    await reason.fill('Test saved HP');
    ok('enabled with valid reason', await save.isEnabled());

    await save.click();
    await editor.waitFor({ state: 'detached' });

    const [first, second] = requests;
    ok('exactly two POSTs', requests.length === 2);
    ok('preview target', first?.action === 'preview' && first?.owner === '41' && first?.id === '81' && first?.before === undefined);
    ok('edit target', second?.action === 'edit' && second?.owner === '41' && second?.id === '81');
    ok('reason saved', second?.reason === 'Test saved HP');
    ok('changes only HP, Stance and Template ID',
      Object.keys(second?.changes ?? {}).length === 3 &&
      second?.changes?.HP === '202' &&
      second?.changes?.StanceID === '2' &&
      second?.changes?.TemplateID === '4');
    ok('before intact', JSON.stringify(second?.before) === JSON.stringify(preview));
  } finally {
    await page.unroute(url, handler);
  }
}

async function checkMercenaryDeadline(page) {
  const url = '**/api/v1/mercenary-status';
  const requests = [];
  const preview = { ownerName: 'Finch', sourceName: 'Alder', activeName: 'Birch', suspended: true, deadline: '0', snapshot: { proof: 'private' } };
  const handler = async route => {
    if (route.request().method() !== 'POST') return route.fallback();
    requests.push(route.request().postDataJSON());
    await route.fulfill({ status: 200, json: requests.length === 1 ? preview : { active: true, id: '81' } });
  };
  await page.route(url, handler);
  try {
    const region = page.getByRole('region', { name: 'Mercenary directory', exact: true });
    const review = region.getByRole('button', { name: 'Review active status', exact: true });
    const edit = region.getByRole('checkbox', { name: 'Edit suspension deadline', exact: true });
    const until = region.getByLabel('Suspended until', { exact: true });
    const save = region.getByRole('button', { name: 'Save deadline', exact: true });

    await review.click();
    await edit.waitFor();
    const text = await region.innerText();
    ok('Birch shown', text.includes('Birch'));
    ok('proof hidden', !text.includes('private'));

    await edit.check();
    const localValue = '2035-05-06T12:34:56';
    await until.fill(localValue);
    // Assumes the API takes Unix seconds as a string.
    const expectedDeadline = await page.evaluate(
      value => String(Math.floor(new Date(value).getTime() / 1000)),
      localValue,
    );

    await region.getByLabel('Confirm status name', { exact: true }).fill('Alder');
    await region.getByLabel('Status reason', { exact: true }).fill('Extending suspension for audit');

    await region.getByRole('button', { name: 'Clear deadline', exact: true }).click();
    ok('unchanged deadline disables save', await save.isDisabled());

    await until.fill(localValue);
    await Promise.all([
      page.waitForResponse(response =>
        response.request().method() === 'POST' &&
        response.request().postDataJSON()?.action === 'deadline'),
      save.click(),
    ]);
    await save.waitFor({ state: 'hidden' });

    const [first, second] = requests;
    ok('exactly two POSTs', requests.length === 2);
    ok('preview target', first?.action === 'preview' && first?.owner === '41' && first?.id === '81' && first?.before === undefined);
    ok('deadline target', second?.action === 'deadline' && second?.owner === '41' && second?.id === '81');
    ok('deadline string', second?.deadline === expectedDeadline);
    ok('before unchanged', JSON.stringify(second?.before) === JSON.stringify(preview));
    ok('confirmation and reason', second?.confirmation === 'Alder' && second?.reason === 'Extending suspension for audit');
  } finally {
    await page.unroute(url, handler);
  }
}

async function checkMercenaryStatus(page) {
  const url = '**/api/v1/mercenary-status';
  const requests = [];
  const preview = { ownerName: 'Finch', sourceName: 'Alder', activeName: 'Birch', suspended: true, deadline:'0', snapshot: { proof: 'private' } };
  const handler = async route => {
    if (route.request().method() !== 'POST') return route.fallback();
    requests.push(route.request().postDataJSON());
    await route.fulfill({ status: 200, json: requests.length === 1 ? preview : { active: true, id: '81' } });
  };
  await page.route(url, handler);
  try {
    const region = page.getByRole('region', { name: 'Mercenary directory', exact: true });
    const review = region.getByRole('button', { name: 'Review active status', exact: true });
    const confirm = region.getByLabel('Confirm status name', { exact: true });
    const activate = region.getByRole('button', { name: 'Activate mercenary', exact: true });

    await review.click();
    await confirm.waitFor();
    const text = await region.innerText();
    ok('Birch shown', text.includes('Birch'));
    ok('proof hidden', !text.includes('private'));

    await region.getByLabel('Status reason', { exact: true }).fill('Switch for testing');
    await confirm.fill('alder');
    ok('wrong-case name disables activation', await activate.isDisabled());
    await confirm.fill('Alder');
    await activate.click();

    await activate.waitFor({ state: 'hidden' });
    await review.waitFor({ state: 'hidden' });
    const alder = region.getByRole('button', { name: /Alder #81(?!\d)/ });
    await alder.waitFor();
    ok('Alder #81 visible after refresh', await alder.isVisible());

    const [first, second] = requests;
    ok('exactly two POSTs', requests.length === 2);
    ok('preview target', first?.action === 'preview' && first?.owner === '41' && first?.id === '81' && first?.before === undefined);
    ok('activate target', second?.action === 'activate' && second?.owner === '41' && second?.id === '81');
    ok('snapshot proof intact', second?.before?.snapshot?.proof === 'private');
    ok('confirmation and reason', second?.confirmation === 'Alder' && second?.reason === 'Switch for testing');
  } finally {
    await page.unroute(url, handler);
  }
}

async function checkMercenaryDelete(page, lost = false) {
  const pattern = '**/api/v1/mercenary-delete';
  const preview = { sourceName: 'Alder', ownerName: 'Finch', buffs: 2, snapshot: { proof: 'hidden' } };
  const requests = [];

  const handler = async route => {
    const body = route.request().postDataJSON();
    requests.push(body);
    if (body.action === 'preview') {
      await route.fulfill({ status: 200, json: preview });
    } else if (body.action === 'delete') {
      if (lost) return route.abort('connectionreset');
      await route.fulfill({ status: 200, json: { deleted: true } });
    } else {
      await route.abort();
    }
  };

  await page.route(pattern, handler);
  try {
    const region = page.getByRole('region', { name: 'Mercenary directory', exact: true });
    const review = region.getByRole('button', { name: 'Review deletion', exact: true });
    await review.click();

    const name = region.getByLabel('Exact mercenary name', { exact: true });
    await name.waitFor({ state: 'visible' });
    await name.fill('alder');
    await region.getByLabel('Deletion reason', { exact: true }).fill('Test deletion');

    const remove = region.getByRole('button', { name: 'Delete permanently', exact: true });
    ok('delete disabled for wrong case', await remove.isDisabled());

    await name.fill('Alder');
    await remove.click();
    await remove.waitFor({ state: 'hidden' });
    await review.waitFor({ state: 'hidden' });
    await region.getByRole('button', { name: 'Alder #81', exact: true }).waitFor();
    ok('deletion uncertainty is shown only after a lost response',
      (await region.innerText()).includes('Deletion status is uncertain') === lost);

    ok('exactly two requests', requests.length === 2);
    const [first, second] = requests;
    ok('preview first', first.action === 'preview');
    ok('delete second', second.action === 'delete');
    ok('preview owner', first.owner === '41');
    ok('preview id', first.id === '81');
    ok('delete owner', second.owner === '41');
    ok('delete id', second.id === '81');
    ok('confirmation', second.confirmation === 'Alder');
    ok('reason', second.reason === 'Test deletion');
    ok('snapshot proof', second.before?.snapshot?.proof === 'hidden');
  } finally {
    await page.unroute(pattern, handler);
  }
}

async function checkMercenaryCopy(page) {
  const url = '**/api/v1/mercenary-copy', reqs = [];
  const preview = { slot: 1, name: 'Alder Copy', ownerName: 'Finch', sourceName: 'Alder', buffs: 2, snapshot: { proof: 'private-marker' } };
  const handler = async route => {
    const body = route.request().postDataJSON();
    reqs.push(body);
    if (body.action === 'preview') return route.fulfill({ status: 200, json: preview });
    const first = reqs.filter(r => r.action === 'copy').length === 1;
    await route.fulfill(first
      ? { status: 409, json: { error: { code: 'conflict', message: 'Refresh' } } }
      : { status: 200, json: { id: '99', slot: 1, name: 'Alder Copy' } });
  };
  await page.route(url, handler);
  try {
    const region = page.getByRole('region', { name: 'Mercenary directory' });
    const reason = region.getByRole('textbox', { name: /Reason/ });
    const check = page.getByRole('checkbox', { name: /Create this suspended copy/ });
    const previewBtn = page.getByRole('button', { name: 'Preview Copy', exact: true });
    const confirm = page.getByRole('button', { name: 'Confirm Copy', exact: true });
    const name = region.getByText('Alder Copy').first();
    const send = async button => {
      const response = page.waitForResponse(r => r.url().endsWith('/api/v1/mercenary-copy') && r.request().method() === 'POST');
      await Promise.all([response, button.click()]);
    };
    await send(previewBtn);
    await name.waitFor();
    ok('preview name visible', await name.isVisible());
    ok('proof hidden', !(await page.locator('body').innerText()).includes('private-marker'));
    await reason.fill('Valid reason');
    ok('unchecked disables confirm', await confirm.isDisabled());
    await check.check();
    await reason.fill('é'.repeat(101));
    ok('202 bytes disabled', await confirm.isDisabled());
    await reason.fill('é'.repeat(4));
    await confirm.click({ trial: true });
    ok('8 bytes enabled', await confirm.isEnabled());
    await send(confirm);
    await region.getByText('Refresh (conflict)', { exact: true }).waitFor();
    ok('conflict requires fresh preview', !(await confirm.isVisible()) || await confirm.isDisabled());
    await send(previewBtn);
    await name.waitFor();
    await reason.fill('New reason');
    await check.check();
    await send(confirm);
    // No manual search: the parent must refresh on its own.
    await previewBtn.waitFor({ state: 'hidden' });
    const source = page.getByText('Alder #81').first();
    await source.waitFor();
    ok('source visible after refresh', await source.isVisible());
    ok('preview button hidden', !(await previewBtn.isVisible()));
    const previews = reqs.filter(r => r.action === 'preview');
    const copies = reqs.filter(r => r.action === 'copy');
    ok('two correct previews', previews.length === 2 && previews.every(r => r.owner === '41' && r.id === '81'));
    ok('two copy requests', copies.length === 2);
    ok('copy proofs and reasons', ['é'.repeat(4), 'New reason'].every((text, i) =>
      copies[i]?.before?.snapshot?.proof === 'private-marker' && copies[i]?.reason === text));
  } finally {
    await page.unroute(url, handler);
  }
}

async function checkStorage(page) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const character = main.getByLabel('Character name or ID', { exact: true });
	const row = text => main.locator('tbody tr').filter({ hasText: text });
	const requests = [];
	page.on('request', req => {
		const url = new URL(req.url());
		if (url.pathname === '/api/v1/storage') requests.push({ method: req.method(), query: url.searchParams });
	});
	await page.locator('nav a[href="#/storage"]').click();
	await character.waitFor();
	ok('storage waits for an explicit character selection', requests.length === 0 && await button('Inspect').isDisabled());
	await character.fill('Finch');
	await button('Inspect').click();
	await row('Winter cap').waitFor();
	ok('storage preserves augment positions and missing item IDs', await main.locator('table').first().locator('tbody tr').count() === 50 &&
		(await row('Winter cap').innerText()).includes('301,0,302,0,0,0') && await row('Missing item #9101').count() === 1 &&
		requests[0].query.get('character') === 'Finch');
	await button('Next').click();
	await row('Trail boots').waitFor();
	ok('storage pagination uses the resolved character ID', requests.at(-1).query.get('offset') === '50' &&
		requests.at(-1).query.get('character') === '41' && await button('Next').isDisabled() && !await row('Winter cap').count());
	for (const [label, mode, value, details] of [
		['Completed', 'completed', 'Peak survey', ['2025-12-06 05:46:40']],
		['Progress', 'progress', 'Ore collector', ['9007199254740993', 'Yes']],
		['Rewards', 'rewards', 'Peak survey', ['9007199254740995', 'Delivery failed (2)']],
		['Selections', 'selections', 'Harbor explorer', ['Ambiguous delivery (3)', '2025-12-06 05:46:50']],
		['Pending', 'pending', 'Missing achievement #94', ['9007199254740997', 'Pending (0)']],
	]) {
		await button(label).click();
		await row(value).waitFor();
		const text = await row(value).innerText();
		const query = requests.at(-1).query;
		ok('achievement ' + mode + ' details match the selected character', query.get('mode') === mode &&
			query.get('character') === '41' && query.get('offset') === '0' && details.every(detail => text.includes(detail)) &&
			!await main.getByRole('button', { name: /^(Retry|Grant|Revoke|Reset|Claim|Edit|Delete)/ }).count());
		if (mode === 'selections') await page.screenshot({ path: SHOTS + '/achievement-selections.png', fullPage: true });
	}
	const mercRequest = mode => {
		const query = requests.at(-1).query;
		return query.get('mode') === mode && query.get('character') === '41' && query.get('offset') === '0';
	};
	await button('Roster').click();
	await row('4101').waitFor();
	const roster = await row('Alder').locator('td').allInnerTexts();
	ok('mercenary roster preserves suspension and timer units', mercRequest('mercs') &&
		roster.includes('Yes (1)') && roster.includes('53000') && await main.getByText('Timer (ms)', { exact: true }).isVisible());
	await button('Appearance').click();
	await row('5.5').waitFor();
	const appearance = await row('Alder').locator('td').allInnerTexts();
	ok('mercenary appearance retains tattoo and detail IDs', mercRequest('merc-models') &&
		appearance.includes('81') && appearance.includes('12') && appearance.includes('13'));
	await button('Buffs').click();
	await row('Cedar ward').waitFor();
	const missing = row('Missing spell #6502');
	ok('saved mercenary buffs include unresolved spells and counters', mercRequest('merc-buffs') &&
		(await row('Cedar ward').innerText()).includes('Yes (1)') && await missing.count() === 1 &&
		(await missing.locator('td').allInnerTexts()).slice(-4).join(',') === '7,4,2,1');
	ok('saved mercenary buffs warn about consumption and stay read-only',
		await main.getByText(/Saved buffs may be consumed/).isVisible() &&
		!await main.getByRole('button', { name: /^(Edit|Delete|Dispel|Suspend|Dismiss)/ }).count());
	await page.screenshot({ path: SHOTS + '/mercenary-buffs.png', fullPage: true });
	await button('Alternate currency').click();
	await main.getByRole('heading', { name: /Finch \(#41\).*Alternate currency/ }).waitFor();
	ok('player and log readers can inspect amounts without content links', requests.at(-1).query.get('mode') === 'currency' &&
		(await main.locator('tbody').first().innerText()).replaceAll(',', '').includes('10000') && !await main.locator('tbody a').count());
	for (const [label, mode, value] of [
		['Snapshots', 'snapshots', 'Copper mask'], ['Keyring', 'keyring', 'Garden key'],
		['Parcels', 'parcels', 'Canvas bag'], ['Parcel contents', 'contents', 'Amber bead'], ['Mail', 'mail', '9601'],
	]) {
		await button(label).click();
		await row(value).waitFor();
		const query = requests.at(-1).query;
		ok('storage reads ' + mode + ' for the selected character', query.get('mode') === mode &&
			query.get('character') === '41' && Number(query.get('offset')) === 0 && await main.locator('table').first().locator('tbody tr').count() === 1);
	}
	await page.screenshot({ path: SHOTS + '/storage.png', fullPage: true });
	ok('mail displays only ID, time and status', await row('9601').locator('td').count() === 3 &&
		(await row('9601').innerText()).includes('2025-12-06'));
	await character.fill('42');
	ok('typing another character clears mail immediately', !await row('9601').count() &&
		await button('Keyring').isDisabled() && await button('Rewards').isDisabled() && await button('Buffs').isDisabled());
	await button('Inspect').click();
	await row('Silver chain').waitFor();
	ok('a new selection starts at inventory', requests.at(-1).query.get('character') === '42' &&
		requests.at(-1).query.get('mode') === 'inventory' && !await row('Winter cap').count());
	// Return the previous player's data on a drilldown for Wren.
	await page.route('**/api/v1/storage?*', route => route.fulfill({
		json: { id: '41', name: 'Finch', rows: [{ id: '22', item: '9301', name: 'Garden key' }], more: false },
	}), { times: 1 });
	await button('Keyring').click();
	await main.getByText(/Character selection changed/).waitFor();
	ok('mismatched storage responses invalidate the selection', !await row('Garden key').count() &&
		!await row('Silver chain').count() && await button('Mail').isDisabled());
	await character.fill('Gone');
	await button('Inspect').click();
	await main.getByText(/Character not found/).waitFor();
	ok('failed storage lookup leaves no selected player', await button('Snapshots').isDisabled() && !await row('Silver chain').count());
	await button('Mercenary directory').click();
	const directory = main.getByRole('region', { name: 'Mercenary directory' });
	const find = directory.getByLabel('Search mercenaries');
	await button('Alder #81').waitFor();
	ok('directory totals use the current page for suspension and buff counts',
		(await directory.innerText()).includes('31 records · 29 active on page · 2 buffs on page') &&
		!requests.at(-1).query.has('character'));
	await button('Next mercenaries').click();
	await button('Briar30 #111').click();
	ok('directory preserves missing owners without resolving unrelated records',
		(await directory.innerText()).includes('Missing owner (#71)') && requests.at(-1).query.get('offset') === '30');
	await button('Previous mercenaries').click();
	await button('Briar1 #82').click();
	ok('deleted owner names stay hidden', (await directory.innerText()).includes('Deleted owner (#42)') &&
		(await directory.innerText()).includes('require an active owner'));
	await find.fill('Finch');
	await directory.getByLabel('Mercenary state').selectOption('suspended');
	await button('Search').click();
	await button('Alder #81').waitFor();
	ok('directory combines owner search with suspended state', requests.at(-1).query.get('q') === 'Finch' &&
		requests.at(-1).query.get('state') === 'suspended' && await directory.locator('tbody tr').count() === 1);
	await button('Alder #81').click();
	await directory.getByText(/Missing spell #6502/).waitFor();
	await directory.locator('summary').filter({ hasText: 'Cedar ward' }).click();
	const saved = await directory.innerText();
	ok('directory combines the selected appearance and saved buffs without content access',
		['Male (0)', 'Balanced (2)', '2023-11-14 22:13:20', 'DoT rune', '-7'].every(t => saved.includes(t)) &&
		!await directory.locator('a').count());
	await page.route(url => url.pathname === '/api/v1/storage' && url.searchParams.get('mode') === 'merc-models',
		route => route.fulfill({ json: { id: '42', name: 'Wren', rows: [], more: false } }), { times: 1 });
	await button('Alder #81').click();
	await directory.getByText(/Mercenary records changed/).waitFor();
	ok('a changed owner prevents combining stale storage records', !await directory.locator('summary').count());
	await find.fill('x'.repeat(81));
	ok('directory rejects overlong searches and clears stale data', await button('Search').isDisabled() &&
		!await directory.locator('tbody').count());
	await button('Clear mercenary search').click();
	await button('Alder #81').waitFor();
	await character.fill('Wren');
	ok('typing an owner closes the previous directory', !await directory.count());
	ok('storage readers never submit mutations', requests.every(req => req.method === 'GET') &&
		!await main.getByRole('button', { name: /^(Save|Send|Edit|Delete|Restore)$/ }).count());
}
async function checkChat(page, dismissNext) {
	const main = page.locator('main');
	const button = name => main.getByRole('button', { name, exact: true });
	const field = name => main.getByLabel(name, { exact: true });
	const row = text => main.locator('tbody tr').filter({ hasText: text });
	const action = (text, name) => row(text).getByRole('button', { name, exact: true });
	const filter = main.getByRole('combobox', { name: 'Chat filter' });
	const draft = main.getByRole('region', { name: 'Draft check' });
	const isCheck = r => new URL(r.url()).pathname === '/api/v1/chat/validate';
	const autoValidate = async (trigger, mode, id, name, owner, expected) => {
		let sentAt;
		const sent = page.waitForRequest(r => isCheck(r) && new URL(r.url()).searchParams.get('name') === name)
			.then(request => { sentAt = Date.now(); return request; });
		const started = Date.now();
		const [request] = await Promise.all([sent, trigger()]);
		const q = new URL(request.url()).searchParams;
		await draft.getByText(expected).waitFor();
		ok(mode + ' draft checks only the proposed fields for ' + name, request.method() === 'GET' &&
			q.get('mode') === mode && (q.get('id') || '') === id && q.get('name') === name && (q.get('owner') || '') === owner &&
			[...q.keys()].every(key => ['mode', 'id', 'name', 'owner'].includes(key)));
		ok('automatic check is debounced for ' + name, sentAt - started >= 210);
	};
	const validate = async (mode, id, name, owner, expected) => {
		const response = page.waitForResponse(r => new URL(r.url()).pathname === '/api/v1/chat/validate');
		await button('Check draft').click();
		const request = (await response).request();
		const q = new URL(request.url()).searchParams;
		await draft.getByText(expected).waitFor();
		ok(mode + ' draft checks only the proposed fields for ' + name, request.method() === 'GET' &&
			q.get('mode') === mode && (q.get('id') || '') === id && q.get('name') === name && (q.get('owner') || '') === owner &&
			[...q.keys()].every(key => ['mode', 'id', 'name', 'owner'].includes(key)));
	};
	const search = async (choice, expected, text = '') => {
		await field('Search chat').fill(text);
		await filter.selectOption(choice);
		const response = page.waitForResponse(r => new URL(r.url()).pathname === '/api/v1/chat' && r.request().method() === 'GET');
		await button('Search').click();
		const params = new URL((await response).url()).searchParams;
		const names = main.locator('tbody tr:has(button) td:nth-child(2)');
		await names.first().waitFor();
		await main.locator('.count').filter({ hasText: new RegExp(`^${expected.length} results$`) }).waitFor();
		ok(params.get('mode') + ' search applies ' + (choice || 'all') + ' filter' + (text ? ' with ' + text : ''),
			params.get('offset') === '0' && (params.get('filter') || '') === choice && (params.get('q') || '') === text &&
			(await names.allTextContents()).join('|') === expected.join('|'));
	};
	const submit = async (reason, label = 'Save', status = 200) => {
		await field('Reason').fill(reason);
		const post = page.waitForResponse(r => r.request().method() === 'POST' && r.url().endsWith('/api/v1/chat'));
		await button(label).click();
		const response = await post;
		const body = response.request().postDataJSON();
		ok('chat action and reason submitted for ' + reason, response.status() === status && body.reason === reason);
		return body;
	};
	await page.locator('nav a[href="#/chat"]').click();
	await row('Guides').waitFor();
	{
		const likeSearch = async text => {
			await field('Search chat').fill(text);
			const response = page.waitForResponse(r => {
				const url = new URL(r.url());
				return url.pathname === '/api/v1/chat' && r.request().method() === 'GET' &&
					url.searchParams.get('mode') === 'channels' && (url.searchParams.get('q') || '') === text;
			});
			await button('Search').click();
			return (await (await response).json()).rows;
		};
		for (const text of ['Guid_s', 'Gui%es', '%uid%']) {
			const rows = await likeSearch(text);
			ok('channel LIKE ' + text, rows.map(r => r.name).join('|') === 'Guides');
		}
		const guides = (await likeSearch('Guides')).find(r => r.name === 'Guides');
		if (guides.id.length > 1) {
			const rows = await likeSearch(guides.id.slice(0, -1));
			ok('channel partial ID', rows.some(r => r.id === guides.id));
		}
		await likeSearch('');
		await row('Guides').waitFor();
	}
	{
		const offsets = [];
		const api = '**/api/v1/chat?*';
		await field('Search chat').fill('');
		await filter.selectOption('');
		await page.route(api, async route => {
			const offset = new URL(route.request().url()).searchParams.get('offset');
			offsets.push(offset);
			if (offset === '50') return route.fulfill({ json: { rows: [], more: false, total: '50' } });
			const body = await (await route.fetch()).json();
			await route.fulfill({ json: offsets.length === 1 ? { ...body, more: true, total: '51' } : body });
		});
		await button('Search').click();
		await main.getByText('51 results', { exact: true }).waitFor();
		await button('Next').click();
		await row('Guides').waitFor();
		ok('beyond-end page clamps once', offsets.join() === '0,50,0');
		await page.unroute(api);

		await page.route(api, route => route.fulfill({ status: 500, json: {} }));
		await field('Search chat').fill('zzfail');
		await button('Search').click();
		await page.waitForFunction(() => new URLSearchParams(location.hash.split('?')[1]).get('q') === 'zzfail');
		ok('failed load syncs attempted URL', true);
		await page.unroute(api);
	}
	{
		const posts = [];
		const recordPost = request => {
			if (request.method() === 'POST') posts.push(request.url());
		};
		page.on('request', recordPost);
		const incoming = '#/chat?mode=reserved&q=Announcements';

		await page.evaluate(() => { location.hash = '#/chat?mode=channels&q=Guides&filter=secured&record=2'; });
		await field('Minimum status').waitFor();
		ok('linked Guides record opens a fresh editor without a table',
			await field('Name').inputValue() === 'Guides' &&
			await field('Reason').inputValue() === '' &&
			!await main.locator('table').count());

		const originalStatus = await field('Minimum status').inputValue();
		const dirtyStatus = originalStatus === '0' ? '1' : '0';
		await field('Minimum status').fill(dirtyStatus);
		await field('Reason').fill('navigation guard check');
		const editorHash = await page.evaluate(() => location.hash);

		dismissNext();
		await page.evaluate(hash => { location.hash = hash; }, incoming);
		await page.waitForFunction(hash => location.hash === hash, editorHash);
		ok('declined navigation preserves the URL and draft',
			await field('Name').inputValue() === 'Guides' &&
			await field('Minimum status').inputValue() === dirtyStatus &&
			await field('Reason').inputValue() === 'navigation guard check');

		// The shared handler accepts this one.
		await page.evaluate(hash => { location.hash = hash; }, incoming);
		await field('Search chat').waitFor();
		await page.waitForFunction(() => {
			const input = document.querySelector('main input[type="search"]');
			return input?.value === 'Announcements' && !input.disabled;
		});
		ok('accepted navigation applies the reserved search in the directory',
			await page.evaluate(hash => location.hash === hash, incoming) &&
			!await field('Minimum status').count() &&
			!await main.getByText('Choose Search to apply these filters.', { exact: true }).count());

		await page.locator('nav a[href="#/chat"]').click();
		await page.waitForFunction(() => location.hash === '#/chat');
		await row('Guides').waitFor();
		page.off('request', recordPost);
		ok('directory query restoration sends no POST requests', posts.length === 0);
	}
	{
		const settled = async (key, label) => {
			await page.keyboard.press(key);
			await page.waitForFunction(el => !el.disabled && el === document.activeElement &&
				el.getAttribute('aria-pressed') === 'true', await button(label).elementHandle());
			ok('chat mode ' + key + ' selects and focuses ' + label, true);
		};
		await button('Channels').focus();
		await settled('ArrowLeft', 'Saylinks');
		await settled('ArrowRight', 'Channels');
		await settled('ArrowRight', 'Reserved names');
		await settled('ArrowLeft', 'Channels');
		await settled('End', 'Saylinks');
		await settled('Home', 'Channels');

		const search = main.getByRole('searchbox', { name: 'Search chat', exact: true });
		await page.keyboard.press('/');
		ok('slash focuses chat search without inserting',
			await search.evaluate(el => el === document.activeElement) && await search.inputValue() === '');
		await page.keyboard.press('/');
		ok('slash typed in chat search stays there', await search.inputValue() === '/');
		await search.fill('');
		await row('Guides').waitFor();
	}
	{
		await action('Guides', 'Copy').click();
		const checkbox = main.locator('form').getByRole('checkbox');
		const initialName = await field('Name').inputValue();
		ok('channel copy starts from Guides values', initialName === 'GuidesCopy' &&
			await field('Owner').inputValue() === 'Finch' &&
			await field('Minimum status').inputValue() === '80');
		ok('channel copy fields are editable',
			await field('Name').isEditable() &&
			await field('Owner').isEditable() &&
			await field('Minimum status').isEditable());

		await field('Name').fill('GuidesCopyEdited');
		await field('Reason').fill('Copy check');
		ok('protected copy requires confirmation',
			!(await checkbox.isChecked()) && await button('Save').isDisabled());
		await checkbox.check();
		ok('confirmation enables Save', await button('Save').isEnabled());
		await button('Cancel').click();
		await field('Name').waitFor({ state: 'hidden' });

		await action('Guides', 'Copy').click();
		ok('reopened channel copy is reset',
			await field('Name').inputValue() === initialName &&
			await field('Owner').inputValue() === 'Finch' &&
			await field('Minimum status').inputValue() === '80' &&
			await field('Reason').inputValue() === '' &&
			!(await checkbox.isChecked()) &&
			await button('Save').isDisabled());
		await button('Cancel').click();
		await field('Name').waitFor({ state: 'hidden' });
	}
	const totalsGroup = main.getByRole('group', { name: 'Directory totals' });
	await button('Show totals').click();
	await totalsGroup.waitFor();
	ok('chat summary covers all three tables', /^All channels \d+\|Protected 1\|System owned \d+\|Reserved names \d+\|Saylinks 3$/
		.test((await totalsGroup.getByRole('button').allTextContents()).map(t => t.trim()).join('|')));
	for (const [label, mode, selection] of [
		['Protected', 'channels', 'secured'], ['System owned', 'channels', 'system'],
		['Reserved names', 'reserved', ''], ['Saylinks', 'saylinks', ''], ['All channels', 'channels', ''],
	]) {
		await field('Search chat').fill('stale search');
		await button('Show totals').click();
		await totalsGroup.waitFor();
		const response = page.waitForResponse(r => new URL(r.url()).pathname === '/api/v1/chat' && r.request().method() === 'GET');
		await totalsGroup.getByRole('button', { name: new RegExp(`^${label} \\d+$`) }).click();
		const params = new URL((await response).url()).searchParams;
		ok(label + ' total opens its filtered first page',
			params.get('mode') === mode && (params.get('filter') || '') === selection && params.get('offset') === '0' &&
			!params.get('q') && (await field('Search chat').inputValue()) === '');
	}
	const history = main.locator('summary').filter({ hasText: 'Record history' });
	await history.click();
	await field('History record ID').fill('1');
	await button('Load history').click();
	await main.getByText('Reviewed owner').waitFor();
	ok('audit readers can review channel history', await main.locator('details p').filter({ hasText: 'Reviewed owner' })
		.filter({ hasText: 'Fixture' }).filter({ hasText: 'chat.channels.update' }).count() === 1);
	const panel = main.locator('details').filter({ hasText: 'Record history' });
	const shows = text => panel.getByText(text).count();

	await button('Load Spire history').click();
	await panel.getByText('Spire newer entry').waitFor();
	ok('switching to Spire clears HS Control rows', await shows('Reviewed owner') === 0 && await shows('Source: Spire') === 1);

	await button('Older changes').click();
	await panel.getByText('Spire older entry').waitFor();
	ok('older page stays on Spire', await shows('Spire newer entry') === 0 && await shows('Reviewed owner') === 0
		&& await shows('Source: Spire') === 1 && await button('Older changes').count() === 0);

	await button('Load history').click();
	await panel.getByText('Reviewed owner').waitFor();
	ok('switching back clears Spire rows', await shows('Spire older entry') === 0 && await shows('Source: HS Control') === 1);

	await field('History record ID').fill('2');
	ok('ID change resets rows and source', await shows('Reviewed owner') === 0 && await shows('Source:') === 0);
	await history.click();
	const guides = main.locator('tbody tr').filter({ has: page.locator('td:nth-child(2):text-is("Guides")') });
	const openDelete = () => guides.getByRole('button', { name: 'Delete', exact: true }).click();
	const protectedBox = main.getByRole('checkbox', { name: /confirm deletion of this protected channel/i });
	const isReset = async () => !await protectedBox.isChecked() && await field('Reason').inputValue() === '';
	let deletePosts = 0;
	const countPost = r => { if (r.method() === 'POST' && r.url().endsWith('/api/v1/chat')) deletePosts++; };
	page.on('request', countPost);
	for (const attempt of [1, 2]) {
		await openDelete();
		ok('protected delete opens reset, attempt ' + attempt, await isReset());
		await field('Reason').fill('Remove Guides');
		ok('protected channel needs explicit consent ' + attempt, await button('Delete').isDisabled());
		ok('reason alone cannot delete, attempt ' + attempt, deletePosts === 0);
		await protectedBox.check();
		ok('protected delete is ready ' + attempt, await button('Delete').isEnabled());
		const postsBefore = deletePosts;
		let dialogs = 0;
		const countDialog = () => { dialogs++; };
		page.on('dialog', countDialog);
		for (const key of ['Control+s', 'Meta+s']) {
			await field('Reason').press(key);
			await page.waitForTimeout(500); // bounded window for a delayed POST or dialog
			ok(key + ' sends no delete POST ' + attempt, deletePosts === postsBefore);
			ok(key + ' opens no native dialog ' + attempt, dialogs === 0);
			ok(key + ' keeps confirmation and reason ' + attempt,
				await protectedBox.isChecked() && await field('Reason').inputValue() === 'Remove Guides');
			ok(key + ' leaves form editable and ready ' + attempt,
				await field('Reason').isEditable() && await protectedBox.isEnabled() && await button('Delete').isEnabled());
		}
		page.off('dialog', countDialog);
		await button('Cancel').click();
	}
	await openDelete();
	ok('second cancel resets the confirmation and reason', await isReset());
	await button('Cancel').click();
	page.off('request', countPost);
	await page.screenshot({ path: SHOTS + '/chat.png', fullPage: true });
	await search('secured', ['Guides']);
	await search('open', ['Gathering', 'Birdwatchers', 'Abandoned', 'Echoes', 'ECHOES', 'Townhall']);
	await search('system', ['Gathering', 'Echoes', 'ECHOES', 'Townhall']);
	await search('player', ['Guides', 'Birdwatchers', 'Abandoned']);
	await search('staff', ['Guides'], 'Finch');
	await search('duplicates', ['Echoes', 'ECHOES']);
	await search('conflicts', ['Townhall']);
	await search('missing', ['Abandoned']);
	ok('missing owner is marked on the stored channel', await row('Abandoned').getByText('Lostowner (missing)').count() === 1);
	await action('Abandoned', 'Edit').click();
	await validate('channels', '4', 'Abandoned', 'Lostowner', /Owner must match one active character/);
	const lookup = field('Character search');
	ok('blank character lookup is disabled', await button('Find owner').isDisabled());
	await lookup.fill('Lostowner');
	await button('Find owner').click();
	await main.getByText('No matching characters.').waitFor();
	for (const term of ['Tidepool', '601']) {
		await lookup.fill(term);
		await button('Find owner').click();
		await button('Use Finch #41').waitFor();
		ok(`account search by ${term} shows the account`,
			await button('Use Finch #41').locator('xpath=following-sibling::span[1]').textContent() === 'Tidepool #601');
	}
	await lookup.fill('Gull');
	await button('Find owner').click();
	await button('Use Gullaa #100').waitFor();
	await button('Next owners').click();
	await button('Use Gullby #150').waitFor();
	ok('character matches page independently of chat filters', await button('Next owners').isDisabled() &&
		!await button('Use Gullaa #100').count() && await field('Owner').inputValue() === 'Lostowner');
	await button('Previous owners').click();
	await button('Use Gullaa #100').waitFor();
	await lookup.fill('41');
	ok('editing character search clears prior matches', !await button('Use Gullaa #100').count());
	await button('Find owner').click();
	await autoValidate(async () => {
		await button('Use Finch #41').click();
		ok('selecting an owner clears the previous draft check',
			await draft.getByText(/Owner must match|Matching /).count() === 0);
	}, 'channels', '4', 'Abandoned', 'Finch', /No conflicts found/);
	ok('character ID lookup selects the active owner name', await field('Owner').inputValue() === 'Finch' &&
		!await button('Use Finch #41').count());
	const repair = await submit('Restore channel ownership');
	await main.getByText('No matching rows.').waitFor();
	ok('owner repair removes a missing owner from results without sending display IDs',
		repair.before.owner === 'Lostowner' && repair.after.owner === 'Finch' &&
		!('ownerId' in repair.before) && !('ownerId' in repair.after) && await filter.inputValue() === 'missing');
	await search('', ['Abandoned'], 'Abandoned');
	ok('repaired owner shows active character ID', await row('Abandoned').getByText('Finch #41').count() === 1);
	await search('', ['Guides'], 'Guides');
	ok('list shows number and label',
		await row('Guides').getByRole('cell', { name: '80 (Quest Troupe)', exact: true }).count() === 1);
	await action('Guides', 'Edit').click();
	{
		const input = field('Minimum status');
		const preset = field('Status preset');
		const label = page.getByTestId('status-human-label');
		const writes = [];
		const onRequest = r => { if (!['GET', 'HEAD'].includes(r.method())) writes.push(r.url()); };
		ok('starts at 80', await input.inputValue() === '80');
		page.on('request', onRequest);

		const groups = await preset.locator('optgroup').evaluateAll(els => els.map(el => el.label));
		ok('preset groups', groups.join('|') === 'Restricted|Players|Guides and support|Administration');

		await preset.selectOption('0');
		ok('preset updates input', await input.inputValue() === '0');

		for (const raw of ['-2', '-1', '0', '250']) {
			await input.fill(raw);
			ok(`input ${raw} updates preset`, await preset.inputValue() === raw);
		}
		for (const raw of ['42', '080', '1.5', '']) {
			await input.fill(raw);
			await preset.selectOption('');
			ok(`custom "${raw}" is preserved`, await input.inputValue() === raw &&
				await preset.inputValue() === '' && await label.textContent() === 'Unknown status');
		}

		await input.fill('80');
		await preset.selectOption('');
		ok('restored 80', await input.inputValue() === '80' && await preset.inputValue() === '80');
		ok('label at 80', await label.textContent() === 'Quest Troupe');
		await page.waitForTimeout(250);
		ok('picker sends no writes', writes.length === 0);
		page.off('request', onRequest);
	}
	{
		const writes = [];
		const reloads = [];
		const onRequest = r => {
			const url = new URL(r.url());
			if (!['GET', 'HEAD'].includes(r.method())) writes.push(url.pathname);
			if (url.pathname === '/api/v1/chat' && url.searchParams.has('exactId')) reloads.push(r.method());
		};
		const isExact = url => url.pathname === '/api/v1/chat' && url.searchParams.get('exactId') === '2';
		const status = () => field('Minimum status').inputValue();
		page.on('request', onRequest);

		await field('Minimum status').fill('95');
		dismissNext();
		await button('Reload record').click();
		await page.waitForTimeout(250);
		ok('canceled reload keeps draft', await status() === '95');
		ok('canceled reload sends no GET', reloads.length === 0);

		await page.route(isExact, async route => {
			const response = await route.fetch();
			const body = await response.json();
			body.rows[0].minstatus = '101';
			await route.fulfill({ response, json: body });
		}, { times: 1 });
		const [reload] = await Promise.all([
			page.waitForResponse(r => isExact(new URL(r.url()))),
			button('Reload record').click(),
		]);
		await reload.finished();
		for (let i = 0; i < 50 && await status() !== '101'; i++) await page.waitForTimeout(100);
		ok('accepted reload uses one GET', reload.ok() && reloads.join() === 'GET');
		ok('reload shows external status', await status() === '101');

		await button('Cancel').click();
		await search('staff', ['Guides'], 'Guides');
		const [listed] = await Promise.all([
			page.waitForResponse(r => {
				const url = new URL(r.url());
				return url.pathname === '/api/v1/chat' && url.searchParams.get('mode') === 'channels';
			}),
			button('Refresh directory').click(),
		]);
		const params = new URL(listed.url()).searchParams;
		ok('refresh keeps search and filter',
			params.get('q') === 'Guides' && params.get('filter') === 'staff' && await filter.inputValue() === 'staff');

		await search('', ['Guides'], 'Guides');
		await action('Guides', 'Edit').click();
		ok('clean Guides editor returns to 80', await status() === '80');
		ok('reload flow sends no writes', writes.length === 0);
		page.off('request', onRequest);
	}
	{
		const minStatus = await field('Minimum status').inputValue();
		const writes = [];
		const onRequest = r => { if (!['GET', 'HEAD'].includes(r.method())) writes.push(r.url()); };
		page.on('request', onRequest);
		await field('Minimum status').fill(minStatus === '100' ? '101' : '100');
		await field('Reason').fill('reset-test-reason');
		await button('Change password').click();
		await field('New password').fill('synthetic-' + Date.now().toString(36));
		let dialogs = 0;
		page.once('dialog', d => { dialogs++;  });
		await button('Reset').click();
		ok('reset confirms and restores the draft',
			dialogs === 1 &&
			await field('Reason').inputValue() === '' &&
			await field('Minimum status').inputValue() === minStatus &&
			!await field('New password').count());
		await button('Change password').click();
		ok('reset clears the typed password', await field('New password').inputValue() === '');
		await button('Cancel password change').click();
		page.off('request', onRequest);
		ok('reset writes nothing', writes.length === 0);
	}
	// Stale auto-validation: insert before field('Name').fill('townhall')
	{
		const pattern = '**/api/v1/chat/validate?*';
		const secrets = ['synthetic-stale-password', 'synthetic-stale-reason'];
		const urls = [];
		const track = r => urls.push(r.url());
		const isValidate = url => new URL(url).pathname === '/api/v1/chat/validate';
		const nameOf = url => new URL(url).searchParams.get('name');
		let release, settle;
		const gate = new Promise(resolve => { release = resolve; });
		const settled = new Promise(resolve => { settle = resolve; });
		const handler = async route => {
			if (nameOf(route.request().url()) !== 'Oldcheck') return route.fallback();
			await gate;
			// The app may already have aborted this request.
			await route.fulfill({ json: { channels: 0, reserved: 1, saylinks: 0, ownerValid: true } }).catch(() => {});
			settle();
		};
		const fresh = async () => {
			const text = await draft.getByRole('status').innerText();
			return /No conflicts found/.test(text) && !/Matching/.test(text);
		};
		page.on('request', track);
		await page.route(pattern, handler);
		try {
			const oldRequest = page.waitForRequest(r => isValidate(r.url()) && nameOf(r.url()) === 'Oldcheck', { timeout: 5000 });
			await Promise.all([oldRequest, field('Name').fill('Oldcheck')]);

			const newResponse = page.waitForResponse(r => isValidate(r.url()) && nameOf(r.url()) === 'Newcheck', { timeout: 5000 });
			await Promise.all([newResponse, field('Name').fill('Newcheck')]);
			await draft.getByText(/No conflicts found/).waitFor({ timeout: 5000 });

			release();
			let timer;
			await Promise.race([settled, new Promise((_, reject) => {
				timer = setTimeout(() => reject(new Error('stale response release timed out')), 5000);
			})]).finally(() => clearTimeout(timer));
			await page.waitForTimeout(500);
			ok('stale auto-validation response is ignored', await fresh());

			const count = urls.filter(isValidate).length;
			await button('Change password').click();
			await field('New password').fill(secrets[0]);
			await field('Reason').fill(secrets[1]);
			await page.waitForTimeout(1000);
			ok('password and reason changes do not validate', urls.filter(isValidate).length === count);
			ok('URLs carry no secrets', urls.every(url => secrets.every(secret => !url.includes(secret))) &&
				urls.filter(isValidate).every(url =>
					[...new URL(url).searchParams.keys()].every(key => ['mode', 'id', 'name', 'owner'].includes(key))));

			await button('Cancel password change').click();
			await field('Reason').fill('');
		} finally {
			release();
			await page.unroute(pattern, handler);
			page.off('request', track);
		}
	}
	// Guides and the conflicting reservation both have ID 2 in their own tables.
	await autoValidate(() => field('Name').fill('townhall'),
		'channels', '2', 'townhall', 'Finch', /Matching reserved names: 1/);
	ok('a channel can collide with both namespaces', await draft.getByText(/Matching channels: 1/).count() === 1);

	await field('Reason').fill('collision test');
	ok('known name collision disables Save', await button('Save').isDisabled());

	let rechecks = 0;
	const countCheck = r => { if (isCheck(r)) rechecks++; };
	page.on('request', countCheck);
	await field('Reason').fill('changed reason');
	await page.waitForTimeout(500); // negative assertion: outlast the debounce
	ok('changing reason keeps findings without rechecking', rechecks === 0 &&
		await draft.getByText(/Matching channels: 1/).count() === 1 &&
		await draft.getByText(/Matching reserved names: 1/).count() === 1 &&
		await button('Save').isDisabled());
	page.off('request', countCheck);

	await autoValidate(async () => {
		await field('Name').fill('Guides');
		ok('renaming the draft discards its conflict counts', await draft.getByText(/Matching /).count() === 0);
	}, 'channels', '2', 'Guides', 'Finch', /No conflicts found/);
	await field('Reason').fill('');
	await field('Minimum status').fill('100');
	dismissNext();
	await button('Cancel').click();
	ok('declined Cancel preserves the draft',
		await field('Name').inputValue() === 'Guides' &&
		await field('Minimum status').inputValue() === '100');
	const chatUrl = page.url();
	dismissNext();
	await page.evaluate(() => { location.hash = '#/status'; });
	await page.waitForURL(chatUrl);
	ok('declined navigation preserves the chat URL and draft', page.url() === chatUrl &&
		await field('Minimum status').inputValue() === '100');
	{
		await page.waitForTimeout(100); // let the previous undo's events finish
		const position = () => page.evaluate(() => ({
			native: window
				.navigation?.currentEntry?.index,
			stored: history.state?.navIdx,
			length: history.length
		}));
		const before = await position();
		let prompts = 0;
		const dismissBack = () => {
			prompts++;

		};
		page.on('dialog', dismissBack);
		dismissNext();
		await page.evaluate(() => new Promise(resolve => {
			setTimeout(resolve, 3000);
			let changes = 0;
			const done = () => {
				if (++changes < 2) return; // Back, then the app's undo
				window.removeEventListener('hashchange', done);
				resolve();
			};
			window.addEventListener('hashchange', done);
			history.back();
		}));
		page.off('dialog', dismissBack);
		const after = await position();
		ok('dirty Back prompts once and restores the chat entry and draft',
			prompts === 1 &&
			page.url() === chatUrl &&
			after.native === before.native &&
			after.stored === before.stored &&
			after.length === before.length &&
			await field('Minimum status').inputValue() === '100');
	}
	await validate('channels', '2', 'Guides', 'Finch', /No conflicts found/);
	ok('chat edits require a reason and omit passwords', await button('Save').isDisabled() && !await main.locator('input[type=password]').count());
	await button('Change password').click();
	await field('New password').fill('synthetic-' + Date.now().toString(36));
	{
		await field('Reason').fill('Initial guide status');
		const password = await field('New password').inputValue();
		let dialogs = 0, posts = 0;
		const countDialog = () => { dialogs++; };
		const countPost = r => { if (r.method() === 'POST' && r.url().endsWith('/api/v1/chat')) posts++; };
		page.on('dialog', countDialog);
		page.on('request', countPost);
		dismissNext();
		const prompted = page.waitForEvent('dialog'); // waits only; the shared handler dismisses
		await page.keyboard.press('Control+s');
		await prompted;
		await page.waitForTimeout(250); // allow a wrongly sent POST to appear
		ok('cancelled Ctrl+S prompts once, sends nothing and keeps the draft',
			dialogs === 1 && posts === 0 &&
			await field('Reason').inputValue() === 'Initial guide status' &&
			await field('New password').inputValue() === password);
		page.off('dialog', countDialog);
		page.off('request', countPost);
	}
	await submit('Initial guide status', 'Save', 409);
	await button('Keep draft').waitFor();
	ok('stale chat edits cannot be resubmitted', await button('Save').isDisabled());
	await button('Keep draft').click();
	ok('keep draft preserves the draft and omits passwords',
		await field('Owner').inputValue() === 'Finch' &&
		await field('Minimum status').inputValue() === '100' &&
		await field('Reason').inputValue() === 'Initial guide status' &&
		!await main.locator('input[type=password]').count());
	await field('Owner').fill('Wren');

	await page.route('**/api/v1/chat', route => route.fulfill({
		status: 409,
		contentType: 'application/json',
		body: JSON.stringify({ error: {
			code: 'conflict',
			message: 'Refresh this chat record.',
			details: { current: { id: '2', name: 'Guides', owner: 'Wren', minstatus: '80', protected: true } }
		} })
	}), { times: 1 });
	await submit('Second guide conflict', 'Save', 409);
	await button('Use current').click();
	ok('use current restores the row, clears the reason and disables save',
		await field('Owner').inputValue() === 'Wren' &&
		await field('Minimum status').inputValue() === '80' &&
		await field('Reason').inputValue() === '' &&
		await button('Save').isDisabled());

	await field('Minimum status').fill('100');
	await field('Reason').fill('é'.repeat(120) + 'x');
	ok('a 241-byte reason blocks save', await button('Save').isDisabled());
	await field('Reason').fill('é'.repeat(120));
	ok('a 240-byte reason allows save', await button('Save').isEnabled());
	await field('Reason').fill('');
	const edit = await submit('Reviewed guide status');
	await row('Guides').filter({ hasText: '100' }).waitFor();
	ok('chat edits compare the refreshed owner and preserve password protection',
		edit.mode === 'channels' && edit.before.owner === 'Wren' && edit.before.protected === true &&
		edit.before.minstatus === '80' && edit.after.minstatus === '100' && !('protected' in edit.after) && !('ownerId' in edit.before));
	await field('Search chat').fill('Gathering');
	await button('Search').click();
	await row('Guides').waitFor({ state: 'detached' });
	await row('Gathering').waitFor();
	ok('chat search narrows the list', await main.locator('tbody tr').count() === 1);
	const confirmSystem = main.getByRole('checkbox', { name: /confirm deletion of this system-owned channel/ });
	await action('Gathering', 'Delete').click();
	ok('deletion has no draft check', !await button('Check draft').count());
	await field('Reason').fill('Retire unused system channel');
	ok('a reason alone cannot delete a system channel', await button('Delete').isDisabled() && !await confirmSystem.isChecked());
	await confirmSystem.check();
	await button('Cancel').click();
	await action('Gathering', 'Delete').click();
	ok('reopening a channel resets deletion consent', !await confirmSystem.isChecked());
	await confirmSystem.check();
	const systemDelete = await submit('Retire unused system channel', 'Delete');
	ok('system channel deletion carries explicit consent for the reviewed row', systemDelete.confirmSystemDelete === true &&
		systemDelete.before.owner === '*System*' && systemDelete.before.id === '1' && systemDelete.after === null);
	await field('Search chat').fill('Birdwatchers');
	await button('Search').click();
	await action('Birdwatchers', 'Delete').click();
	ok('player channel deletion has no system confirmation', !await confirmSystem.count());
	const playerDelete = await submit('Retire player channel', 'Delete');
	ok('ordinary channel deletion preserves its prior request shape', !('confirmSystemDelete' in playerDelete) &&
		playerDelete.before.owner === 'Finch' && playerDelete.after === null);
	await button('Reserved names').click();
	await row('Announcements').waitFor();
	await search('duplicates', ['Council', 'COUNCIL']);
	await search('conflicts', ['TOWNHALL']);
	await search('', ['Announcements', 'TOWNHALL', 'Council', 'COUNCIL']);
	await button('New reserved name').click();
	ok('invalid reservation drafts cannot be checked', await button('Check draft').isDisabled());
	{
		const assert = require('node:assert/strict');
		await autoValidate(async () => {
			await field('Name').fill('echoes');
			await field('Reason').fill('keep me');
		}, 'reserved', '', 'echoes', '', /Matching channels: 2/);

		const lists = [], writes = [];
		const watch = request => {
			const url = new URL(request.url());
			if (request.method() !== 'GET') writes.push(request.url());
			else if (url.pathname.endsWith('/chat')) lists.push(url.searchParams);
		};
		page.on('request', watch);

		dismissNext();
		await button('View channels').click();
		assert.equal(await field('Name').inputValue(), 'echoes');
		assert.equal(await field('Reason').inputValue(), 'keep me');
		await page.getByText('Matching channels: 2').waitFor();
		assert.equal(lists.length, 0);

		const loaded = page.waitForResponse(r => new URL(r.url()).pathname.endsWith('/chat'));
		await button('View channels').click();
		await loaded;
		await button('Check draft').waitFor({ state: 'hidden' });
		await page.waitForTimeout(500); // allow a duplicate to appear

		assert.equal(lists.length, 1);
		assert.equal(lists[0].get('mode'), 'channels');
		assert.equal(lists[0].get('q'), 'echoes');
		assert.equal(lists[0].get('offset'), '0');
		assert.equal(lists[0].get('filter') ?? '', '');
		assert.deepEqual(writes, []);
		page.off('request', watch);
	}
	await row('Echoes').first().waitFor();
	ok('reservation conflict opens matching channels without writing', await field('Search chat').inputValue() === 'echoes');
	await button('Reserved names').click();
	await row('Announcements').waitFor();
	await button('New reserved name').click();
	await field('Name').fill('Heralds');
	await validate('reserved', '', 'Heralds', '', /No conflicts found/);
	const create = await submit('Reserve a staff name');
	await row('Heralds').waitFor();
	ok('reserved name creation has no prior row', create.mode === 'reserved' && create.before === null && create.after.name === 'Heralds');
	await action('Heralds', 'Copy').click();
	ok('reservation copy uses a new name', await field('Name').inputValue() === 'HeraldsCopy');
	await button('Cancel').click();
	await field('Name').waitFor({ state: 'hidden' });
	await button('Saylinks').click();
	await search('duplicates', ['Ask the guard', 'Ask the guard']);
	await search('', ['Take the north path'], 'north');
	await action('Take the north path', 'Copy').click();
	ok('saylink copy keeps the phrase',
		await field('Phrase').inputValue() === 'Take the north path');
	await button('Cancel').click();
	await field('Phrase').waitFor({ state: 'hidden' });
	await action('Take the north path', 'Edit').click();
	await validate('saylinks', '1', 'Take the north path', '', /No conflicts found/);
	await field('Phrase').fill('Ask the guard');
	await validate('saylinks', '1', 'Ask the guard', '', /Matching saylinks: 2/);
	await button('Cancel').click();
	ok('cancelled phrase checks leave the original row intact', !await draft.count() && await row('Take the north path').count() === 1);
	await action('Take the north path', 'Delete').click();
	await field('Reason').fill('Retire unused phrase');
	dismissNext();
	const prompt = page.waitForEvent('dialog');
	await button('Delete').click();
	await prompt;
	ok('canceling a saylink deletion keeps the review open', await field('Reason').inputValue() === 'Retire unused phrase');
	const deletion = await submit('Retire unused phrase', 'Delete');
	await main.getByText('No matching rows.').waitFor();
	ok('saylink deletion compares the phrase and ID', deletion.mode === 'saylinks' && deletion.before.id === '1' &&
		deletion.before.phrase === 'Take the north path' && deletion.after === null && !await row('Take the north path').count());
	// Exact match on the name/phrase column, so "Guides" never matches "GuidesCopy".
	const cell = (column, text) => page.locator(`td:nth-child(${column}):text-is("${text}")`);
	const exactRows = text => main.locator('tbody tr').filter({ has: cell(2, text) });
	const protection = (name, state) => exactRows(name)
		.filter({ has: cell(3, 'Wren #42') })
		.filter({ has: cell(4, '100 (GM Admin)') })
		.filter({ has: cell(5, state) });
	const copies = [
		{ tab: 'Channels', mode: 'channels', source: 'Guides', copy: 'GuidesCopy', label: 'Name',
			keys: ['minstatus', 'name', 'owner'], sources: 1 },
		{ tab: 'Reserved names', mode: 'reserved', source: 'Heralds', copy: 'HeraldsCopy', label: 'Name',
			keys: ['name'], sources: 1 },
		{ tab: 'Saylinks', mode: 'saylinks', source: 'Ask the guard', copy: 'Ask another guide', label: 'Phrase',
			keys: ['phrase'], sources: 2 }
	];

	for (const { tab, mode, source, copy, label, keys, sources } of copies) {
		await button(tab).click();
		await exactRows(source).first().waitFor();
		ok(mode + ' source rows exist before copy', await exactRows(source).count() === sources);
		if (mode === 'channels')
			ok('source channel is protected', await protection(source, 'Protected').count() === 1);

		await exactRows(source).first().getByRole('button', { name: 'Copy', exact: true }).click();
		if (mode === 'saylinks') await field(label).fill(copy);
		else ok(mode + ' copy has the default suffix', await field(label).inputValue() === copy);
		if (mode === 'channels') await field('I understand the source password is not copied and this copy will have no password').check();

		const body = await submit('Copy ' + mode + ' entry');
		ok(mode + ' copy creates a new entry without a password',
			body.mode === mode && body.before === null &&
			Object.keys(body.after).sort().join(',') === keys.join(',') &&
			body.after[label.toLowerCase()] === copy &&
			(mode !== 'channels' || (body.after.owner === 'Wren' && body.after.minstatus === '100')));
		await exactRows(copy).waitFor();
	}

	await page.reload();
	for (const { tab, mode, source, copy, sources } of copies) {
		await button(tab).click();
		await exactRows(copy).waitFor();
		ok(mode + ' source and copy persist after refresh',
			await exactRows(source).count() === sources && await exactRows(copy).count() === 1);
		if (mode === 'channels') {
			ok('source channel keeps its protection', await protection(source, 'Protected').count() === 1);
			ok('channel copy is unprotected', await protection(copy, 'None').count() === 1);
		}
	}
	await button('Channels').click();
	await protection('Guides', 'Protected').waitFor();
	const expected = { id: '2', name: 'Guides', owner: 'Wren', minstatus: '100', protected: true };
	await openDelete();
	await main.getByRole('checkbox', { name: /confirm deletion of this protected channel/i }).check();
	const body = await submit('Remove protected Guides', 'Delete');
	ok('protected delete payload is exact',
		isDeepStrictEqual(Object.keys(body).sort(), ['after', 'before', 'confirmProtectedDelete', 'mode', 'reason']) &&
		body.mode === 'channels' && body.after === null && isDeepStrictEqual(body.before, expected) &&
		body.confirmProtectedDelete === true && !/password/i.test(JSON.stringify(body)));
	await exactRows('Guides').waitFor({ state: 'detached' });
	await exactRows('GuidesCopy').waitFor();
	ok('copy remains after protected delete', await exactRows('GuidesCopy').count() === 1);
	{
		const first = 'synthetic-first-7Q';
		const second = 'é'.repeat(32); // exactly 64 bytes
		let postCount = 0;
		const track = r => {
			if (r.method() === 'POST' && r.url().endsWith('/api/v1/chat')) postCount++;
		};
		page.on('request', track);
		const error = main.locator('.error').first();
		const openEdit = async () => {
			await exactRows('GuidesCopy').getByRole('button', { name: 'Edit', exact: true }).click();
			await field('Reason').waitFor();
		};
		const save = async reason => {
			const sent = await submit(reason);
			await field('Reason').waitFor({ state: 'hidden' });
			return sent;
		};
		const blocked = async (reason, label) => {
			const count = postCount;
			await field('Reason').fill(reason);
			if (await button('Save').isEnabled()) await button('Save').click();
			await error.waitFor();
			ok(label, postCount === count);
		};
		const refresh = async () => {
			await page.reload();
			await page.locator('nav a[href="#/chat"]').click();
			await button('Channels').click();
			await exactRows('GuidesCopy').waitFor();
		};
		const secretFree = (sent, secret) => {
			const { newPassword, ...metadata } = sent;
			return !JSON.stringify(metadata).includes(secret);
		};
		const exactPayload = (sent, extra) => isDeepStrictEqual(
			Object.keys(sent).sort(), ['after', 'before', 'mode', 'reason', ...extra].sort());
		const fieldsKept = sent => [sent.before, sent.after].every(r =>
			r.name === 'GuidesCopy' && r.owner === 'Wren' && r.minstatus === '100');

		ok('copy starts unprotected', await protection('GuidesCopy', 'Protected').count() === 0);
		await openEdit();
		ok('unprotected copy offers only Set password',
			await button('Set password').count() === 1 && await button('Remove password').count() === 0 &&
			await main.locator('input[type="password"]').count() === 0);
		await button('Set password').click();
		await field('New password').fill('é'.repeat(33));
		await blocked('Set copy access', 'oversized password is not sent');
		await field('New password').fill(first);
		await error.waitFor({ state: 'detached' });
		await blocked('Contains ' + first, 'reason containing password is not sent');
		const set = await save('Set copy access');
		ok('set payload is exact and secret free in metadata',
			exactPayload(set, ['passwordMode', 'newPassword']) && set.passwordMode === 'replace' &&
			set.newPassword === first && set.before.protected === false && fieldsKept(set) && secretFree(set, first));

		await refresh();
		await protection('GuidesCopy', 'Protected').waitFor();
		await openEdit();
		ok('existing password is not displayed',
			await main.locator('input[type="password"]').count() === 0 && !(await main.innerText()).includes(first));
		await button('Cancel').click();
		await openEdit();
		await button('Change password').click();
		await field('New password').fill('discarded-value');
		await button('Cancel password change').click();
		ok('cancel restores password actions',
			await field('New password').count() === 0 && await button('Change password').count() === 1 &&
			await button('Remove password').count() === 1);
		await button('Change password').click();
		ok('cancel clears the typed password', await field('New password').inputValue() === '');
		await field('New password').fill(second);
		const changed = await save('Rotate copy access');
		ok('replace payload is exact',
			exactPayload(changed, ['passwordMode', 'newPassword']) && changed.passwordMode === 'replace' &&
			changed.newPassword === second && fieldsKept(changed) && secretFree(changed, second));
		await protection('GuidesCopy', 'Protected').waitFor();

		await openEdit();
		await button('Remove password').click();
		const cleared = await save('Remove copy access');
		ok('clear payload is exact',
			exactPayload(cleared, ['passwordMode']) && cleared.passwordMode === 'clear' && fieldsKept(cleared));

		await refresh();
		ok('removal persists after refresh',
			await exactRows('GuidesCopy').count() === 1 && await protection('GuidesCopy', 'Protected').count() === 0);
		page.off('request', track);
	}
}
async function openPetition(page, name) {
	await page.locator('main tr').filter({ hasText: name }).getByRole('button', { name: 'Open petition' }).click();
	await page.getByRole('region', { name: 'Petition details' }).waitFor();
}
async function checkSupport(page, dismissNext) {
	const button = name => page.getByRole('button', { name, exact: true });
	const triage = page.getByRole('region', { name: 'Internal triage' });
	const history = page.getByRole('region', { name: 'Staff history' });
	const query = page.getByLabel('Character or petition ID');
	const queue = page.getByRole('combobox', { name: 'Queue' });
	const submit = async (label, reason) => {
		await triage.getByLabel('Reason').fill(reason);
		const post = page.waitForRequest(req => req.method() === 'POST' && req.url().endsWith('/api/v1/support'));
		await button(label).click();
		const payload = (await post).postDataJSON();
		await history.getByText(reason, { exact: true }).waitFor();
		return payload;
	};
	const assign = async (previous, reason) => {
		const staff = triage.getByLabel('Assignee');
		await staff.selectOption('2');
		ok('assignment requires a reason and excludes the current owner',
			await button('Assign').isDisabled() && await staff.locator('option[value="1"]').count() === (previous ? 0 : 1));
		const payload = await submit('Assign', reason);
		ok('assigning ' + (previous ? 'a self-owned' : 'an unclaimed') + ' petition records the new owner',
			payload.before.owner === previous && payload.action === 'assign' && payload.assignee === '2' && payload.reason === reason &&
			(await history.locator('tbody tr').first().innerText()).includes('dev1') && await button('Take over').isVisible());
	};
	await page.locator('nav a[href="#/support"]').click();
	await page.locator('tr', { has: page.getByRole('button', { name: 'Open petition', exact: true }) }).filter({ hasText: 'Finch' }).waitFor({ state: 'visible' });
	ok('support queue identifies overdue petitions without showing private text',
		(await page.innerText('main')).includes('Overdue') && !(await page.innerText('main')).includes('Missing quest credit'));
	await openPetition(page, 'Wren');
	ok('in-game checkout prevents dashboard changes',
		(await page.innerText('main')).includes('Checked out in game') && !await triage.count());
	await button('Back to queue').click();
	await openPetition(page, 'Linnet');
	await triage.getByLabel('Reason').fill('Review shield report');
	const conflict = page.waitForResponse(r => r.request().method() === 'POST' && r.url().endsWith('/api/v1/support'));
	await button('Claim').click();
	await page.getByText('Refresh this petition before making another change.').waitFor();
	ok('a concurrent claim blocks stale edits until refresh',
		(await conflict).status() === 409 && await button('Claim').isDisabled() && await triage.getByLabel('Reason').isDisabled());
	await button('Refresh petition').click();
	await history.getByText('Investigating shield').waitFor();
	ok('another operator’s claim only permits a reasoned takeover', await button('Take over').isDisabled() &&
		await triage.getByRole('button').count() === 1 && !await triage.getByLabel('Assignee').count() &&
		(await history.innerText()).includes('dev1'));
	const takeoverReason = 'Cover shift for shield review';
	await triage.getByLabel('Reason').fill(takeoverReason);
	dismissNext();
	const prompt = page.waitForEvent('dialog');
	await button('Take over').click();
	const takeoverDialog = await prompt;
	ok('declining takeover preserves the competing claim', takeoverDialog.type() === 'confirm' &&
		takeoverDialog.message().includes('dev1') && takeoverDialog.message().includes('#803') &&
		await button('Take over').isEnabled() && await triage.getByLabel('Reason').inputValue() === takeoverReason);
	const takeover = await submit('Take over', takeoverReason);
	ok('takeover checks the original owner and changes ownership to the acting operator',
		takeover.action === 'takeover' && takeover.before.owner === 'dev1' && takeover.before.revision === '1' &&
		takeover.reason === takeoverReason && !('assignee' in takeover) && await button('Release').isVisible() &&
		await history.locator('tbody tr').first().getByText('owner1', { exact: true }).count() === 2);
	await assign('owner1', 'Return shield review to original staff');
	await button('Back to queue').click();
	await query.fill('801');
	await queue.selectOption('unclaimed');
	await button('Search petitions').click();
	await page.waitForSelector('tr:has-text("Wren")', { state: 'detached' });
	await openPetition(page, 'Finch');
	ok('a claim requires an audit reason', await button('Claim').isDisabled());
	let revision = 0;
	const act = async (label, action, reason) => {
		const payload = await submit(label, reason);
		ok('petition ' + action + ' submits the full current detail and reason',
			payload.action === action && payload.reason === reason && payload.before.dib === '71' &&
			payload.before.petid === '801' && payload.before.revision === String(revision) &&
			payload.before.owner === (revision ? 'owner1' : '') && payload.before.petitiontext === 'Missing quest credit' &&
			payload.before.gmtext === 'Verify the hand-in');
		revision++;
		return payload;
	};
	await act('Claim', 'claim', 'Investigate missed credit');
	await triage.getByLabel('Reason').fill('Review state and category');
	ok('reopening an open petition and saving an empty category stay disabled',
		await button('Reopen').isDisabled() && await button('Set category').isDisabled() && await button('Add note').isEnabled());
	await triage.getByLabel('Category').selectOption('quest');
	const categorized = await act('Set category', 'category', 'Classify quest report');
	const noted = await act('Add note', 'note', 'Check the quest script');
	ok('category is persisted before adding a staff note', categorized.category === 'quest' && noted.before.category === 'quest');
	await act('Wait', 'wait', 'Await hand-in details');
	await button('Back to queue').click();
	await query.fill('Finch');
	await queue.selectOption('waiting');
	const filtered = page.waitForRequest(req => {
		const url = new URL(req.url());
		return url.pathname === '/api/v1/support' && url.searchParams.get('state') === 'waiting';
	});
	await button('Search petitions').click();
	ok('support search combines character and queue filters', new URL((await filtered).url()).searchParams.get('q') === 'Finch');
	await openPetition(page, 'Finch');
	const escalated = await act('Escalate', 'escalate', 'Request senior review');
	const reopened = await act('Reopen', 'reopen', 'Resume investigation');
	await page.screenshot({ path: SHOTS + '/support.png', fullPage: true });
	const released = await act('Release', 'release', 'Hand off to next shift');
	ok('waiting, escalation and reopening update the petition state',
		escalated.before.state === 'waiting' && reopened.before.state === 'escalated' && released.before.state === 'open');
	ok('release returns the claim action and shows newest history first',
		await button('Claim').isVisible() && (await history.locator('tbody tr').first().innerText()).includes('Hand off to next shift'));
	await assign('', 'Assign released ticket to next shift');
}
async function checkQuestApi(page) {
	await page.locator('nav a[href="#/quests"]').click();
	await page.waitForSelector('button:has-text("qeynos")');
	let apiRequests = 0;
	const record = req => {
		const path = new URL(req.url()).pathname;
		if (path.startsWith('/api/v1/') && path !== '/api/v1/auth/ws-ticket') apiRequests++;
	};
	page.on('request', record);
	await page.locator('main a[href="#/quest-api"]').click();
	const search = page.getByLabel('API search');
	const kind = page.getByLabel('API kind');
	const scope = page.getByLabel('API scope');
	const rows = page.getByRole('region', { name: 'Lua API browser' }).locator('tbody tr');
	const next = page.getByRole('button', { name: 'Next', exact: true });
	const previous = page.getByRole('button', { name: 'Previous', exact: true });
	await rows.first().waitFor();
	{
		const cases = [['definitions', 'Definitions repository', 'octocat/Hello-World', 'branch', 'topic/one', 'heads'],
			['examples', 'Examples repository', 'octocat/Spoon-Knife', 'tag', 'v1', 'tags']]
		const box = k => page.locator(`details:has(> summary:text-is("GitHub ${k}"))`)
		const button = (k, name) => box(k).getByRole('button', { name })
		const saved = k => page.evaluate(k => localStorage.getItem(`quest-repository:${k}`), k)
		for (const [kind, title, repo, type, name] of cases) {
			if (!await box(kind).evaluate(e => e.open)) await box(kind).locator(':scope > summary').click()
			await box(kind).locator('select').selectOption(type)
			await box(kind).getByLabel('Name of branch or tag').fill(name)
			await box(kind).getByLabel(title).fill('invalid owner/repo')
			ok(`${kind} invalid has no pre`, await box(kind).locator('pre').count() === 0)
			ok(`${kind} invalid cannot save`, await button(kind, 'Remember selection on this device').isDisabled())
			await box(kind).getByLabel(title).fill(repo)
		}
		for (const [kind, , repo, type, name, dir] of cases) {
			ok(`${kind} exact command`, await box(kind).locator('pre').textContent() === `python3 utils/control/quest_sources.py ${kind} ${repo} refs/${dir}/${name}`)
			await button(kind, 'Remember selection on this device').click()
			ok(`${kind} stored`, await saved(kind) === JSON.stringify({ repo, refType: type, refName: name }))
		}
		await button('definitions', 'Forget').click()
		ok('definitions removed, examples kept', await saved('definitions') === null && await saved('examples') !== null)
		await button('examples', 'Forget').click()
		ok('examples removed', await saved('examples') === null)
		for (const [kind] of cases) await box(kind).locator(':scope > summary').click()
		for (const [kind] of cases) ok(`${kind} closed`, !await box(kind).evaluate(e => e.open))
	}
	await page.locator('#quest-source-file').setInputFiles({ name: 'local.json', mimeType: 'application/json', buffer: Buffer.from(JSON.stringify([{ kind: 'constant', scope: 'Skill', name: '1HTest', signature: 'Skill.1HTest' }])) });
	const uploadedRow = rows.filter({ hasText: '1HTest' });
	await uploadedRow.waitFor();
	ok('quest API accepts a local constant with a leading digit', await rows.count() === 1 && await uploadedRow.isVisible());
	await page.locator('#quest-source-file').setInputFiles({ name: 'local.json', mimeType: 'application/json', buffer: Buffer.from('[]') });
	await page.getByRole('alert').waitFor();
	ok('quest API preserves the existing result after invalid input', await rows.count() === 1 && await uploadedRow.isVisible());
	await page.getByRole('button', { name: 'Use bundled definitions' }).click();
	await rows.nth(49).waitFor();

	const first = await rows.first().innerText();
	ok('quest API starts with a bounded result page', await rows.count() === 50 && await previous.isDisabled());
	await next.click();
	ok('quest API pages forward', await previous.isEnabled() && await rows.first().innerText() !== first);
	await search.fill('event_say');
	await kind.selectOption('event');
	await scope.selectOption('__global__');
	ok('filtering returns to the first page of global quest events',
		await previous.isDisabled() && await rows.locator('code:text-is("event_say(e)")').count() === 1);
	const lookup = async (type, group, name) => {
		await scope.selectOption('');
		await kind.selectOption(type);
		await scope.selectOption(group);
		await search.fill(name);
	};
	await lookup('function', 'quest', 'spawnbotcount');
	const signatures = await rows.locator('code:has-text("quest.spawnbotcount")').allInnerTexts();
	ok('quest function overloads have distinct copyable signatures',
		signatures.includes('quest.spawnbotcount()') && signatures.includes('quest.spawnbotcount(uint8)') &&
		await rows.getByRole('button', { name: 'Copy signature' }).count() >= 2);
	await page.screenshot({ path: SHOTS + '/quest-api.png', fullPage: true });
	await lookup('method', 'Client', 'AccountID');
	ok('quest method lookup shows the client call syntax', await rows.locator('code:text-is("Client:AccountID()")').count() === 1);
	const details = page.getByRole('region', { name: 'Lua entry' });
	const inspect = row => row.getByRole('button', { name: 'Inspect entry' }).click();
	const entity = page.getByRole('combobox', { name: 'Event entity', exact: true });
	const callback = page.getByRole('combobox', { name: 'Event callback', exact: true });
	await search.fill('AccountID uint32');
	await inspect(rows.filter({ hasText: 'Client:AccountID()' }));
	await details.getByText('Returns · uint32').waitFor();
	ok('quest methods expose searchable Lua return types and link the exact signature',
		new URLSearchParams(page.url().split('?')[1]).get('h') === 'Client:AccountID()');
	await page.keyboard.press('Escape');
	await details.waitFor({ state: 'detached' });
	await lookup('rule', 'Rule', 'Character:MaxLevel');
	ok('rule lookup exposes the runtime getter', await rows.locator('code').first().innerText() === 'eq.get_rule("Character:MaxLevel")');
	await lookup('constant', 'Event', 'say');
	ok('quest constants distinguish Event.say from event_say',
		await rows.locator('code:text-is("Event.say")').count() === 1 && !await rows.locator('code:has-text("event_say")').count());
	await entity.selectOption('NPC');
	await callback.selectOption('event_say');
	await search.fill('e.other');
	ok('event filters limit exported fields to the selected entity',
		await rows.count() === 1 && await rows.locator('code:text-is("event_say(e)")').count() === 1);
	await entity.selectOption('Player');
	await rows.getByText(/No matching API entries/).waitFor();
	await entity.selectOption('NPC');
	await inspect(rows.first());
	const handler = details.getByRole('region', { name: 'NPC handler' });
	await handler.getByRole('button', { name: 'Copy handler' }).click();
	await page.getByText(/Copied NPC handler|Clipboard unavailable/).waitFor();
	const lua = await handler.locator('pre').innerText();
	const saved = page.url();
	ok('NPC callback templates preserve the actual field names', lua.startsWith('function event_say(e)') &&
		lua.includes('local message = e.message') && lua.includes('local other = e.other') && lua.endsWith('end'));
	await page.getByRole('button', { name: 'Reset filters', exact: true }).click();
	await page.goto(saved);
	await handler.waitFor();
	ok('quest API links restore filters and selected overload', await entity.inputValue() === 'NPC' &&
		await callback.inputValue() === 'event_say' && await search.inputValue() === 'e.other' &&
		await rows.locator('button[aria-pressed="true"]').count() === 1);
	{
		await page.setInputFiles('#local-lua-files', { name: 'Fixture.lua', mimeType: 'text/plain',
			buffer: Buffer.from('-- <b>literal</b>\nfunction event_say(e) end') });
		await details.getByRole('heading', { name: 'Checkout examples' }).waitFor();
		await details.getByRole('button', { name: 'Find examples' }).click();
		const show = details.getByRole('button', { name: 'Show lines' }).first();
		await show.waitFor();
		await show.click();
		const pre = details.locator('li pre').first();
		await pre.waitFor();
		ok('local preview is literal', (await pre.textContent()).includes('<b>literal</b>') && await pre.locator('b').count() === 0);
		ok('local results have no links', await details.locator('li a').count() === 0);
		await page.getByRole('button', { name: 'Use published quests' }).click();
		await details.getByRole('heading', { name: 'Local quest examples' }).waitFor();
		ok('local mode made no API requests', apiRequests === 0);
	}
	page.off('request', record);
	ok('quest API browsing uses the bundled reference without server API calls', apiRequests === 0);
	const reads = [];
	const track = req => {
		const url = new URL(req.url());
		if (url.pathname.startsWith('/api/v1/') && url.pathname !== '/api/v1/auth/ws-ticket') reads.push({ method: req.method(), url });
	};
	page.on('request', track);
	await details.getByRole('button', { name: 'Find examples' }).click();
	const script = details.locator('li').filter({ hasText: 'qeynos/Captain_Tillin.lua' });
	await script.waitFor();
	ok('quest examples fetch a bounded list only on request', reads.length === 1 && reads[0].url.pathname === '/api/v1/quests' &&
		reads[0].url.searchParams.get('q') === 'event_say' && reads[0].url.searchParams.get('limit') === '50' &&
		!await script.locator('pre').count());
	await script.getByRole('button', { name: 'Show lines' }).click();
	await script.getByText('Line 1', { exact: true }).waitFor();
	ok('local examples show line context with a matching editor link', (await script.locator('pre').innerText()).includes('e.self:Say("Hail")') &&
		(await script.locator('a').getAttribute('href')) === '#/quests/edit?path=qeynos%2FCaptain_Tillin.lua');
	await page.screenshot({ path: SHOTS + '/quest-api-event.png', fullPage: true });
	// The mock returns Captain_Tillin for either path. Never show that content under a different script.
	await details.locator('li').filter({ hasText: 'global/global_player.lua' }).getByRole('button', { name: 'Show lines' }).click();
	await details.getByRole('alert').filter({ hasText: 'Unexpected quest file' }).waitFor();
	ok('mismatched quest paths remove previous lines and cannot trigger writes', !await details.locator('li pre').count() &&
		reads.length === 3 && reads.every(r => r.method === 'GET') && reads.slice(1).every(r => r.url.pathname === '/api/v1/quests/file'));
	page.off('request', track);
	await details.getByRole('button', { name: 'Close entry' }).click();
	{
		const rows = page.locator('table tr');
		const match = rows.filter({ hasText: 'event_probe(e)' });
		const defs = page.locator('details:has(> summary:text-is("GitHub definitions"))');
		const examples = page.locator('details:has(> summary:text-is("GitHub examples"))');

		await defs.locator(':scope > summary').click();
		await defs.getByLabel('Definitions repository').fill('fixture/definitions');
		await defs.getByLabel('Name of branch or tag').fill('main');
		await defs.getByRole('button', { name: 'Refresh from GitHub' }).click();
		await match.first().waitFor();

		const before = await rows.allInnerTexts();
		await defs.getByLabel('Definitions repository').fill('broken/repo');
		await defs.getByRole('button', { name: 'Refresh from GitHub' }).click();
		await page.getByText('Refresh failed. The previous source has been kept.').first().waitFor();
		ok('failed refresh keeps previous rows',
			JSON.stringify(await rows.allInnerTexts()) === JSON.stringify(before));

		await examples.locator(':scope > summary').click();
		await examples.getByLabel('Examples repository').fill('fixture/examples');
		await examples.locator('select').selectOption('branch');
		await examples.getByLabel('Name of branch or tag').fill('main');
		await examples.getByRole('button', { name: 'Refresh from GitHub' }).click();
		await page.getByText('fixture/examples@refs/heads/main', { exact: true }).waitFor();

		await match.getByRole('button', { name: 'Inspect entry' }).click();
		const details = page.getByRole('region', { name: 'Lua entry' });
		await details.getByRole('button', { name: 'Find examples' }).click();
		await details.getByRole('button', { name: 'Show lines' }).click();
		const source = details.locator('li pre').filter({ hasText: 'function event_probe(e) end' });
		await source.first().waitFor();
		ok('remote example shows handler', await source.count() > 0);
		ok('remote example has no links', await details.locator('li a').count() === 0);
	}

}
async function checkTools(page) {
	let writes = 0;
	let countRequests = 0;
	const record = req => {
		const path = new URL(req.url()).pathname;
		if (req.method() !== 'GET' && path.startsWith('/api/v1/') && path !== '/api/v1/auth/ws-ticket') writes++;
		if (path === '/api/v1/expansion-stats') countRequests++;
	};
	page.on('request', record);
	await page.locator('nav a[href="#/tools"]').click();
	await page.getByRole('heading', { name: 'Table relationships' }).waitFor();
	const table = page.getByLabel('Content table');
	await table.selectOption('alternate_currency');
	const currencyRef = page.locator('tr:has(a[href="#/content/alternate_currency"]:text-is("alternate_currency.item_id"))');
	ok('currency relationship links to the item table',
		await currencyRef.locator('a[href="#/content/items"]:text-is("items.id")').count() === 1);
	await table.selectOption('items');
	ok('item relationships identify incoming currency references',
		await currencyRef.count() === 1 && await page.locator('tr:has(a[href="#/content/items_evolving_details"])').count() === 1);
	const explorer = page.getByRole('region', { name: 'Model relationships', exact: true });
	const model = explorer.getByRole('combobox', { name: 'Model with relationships' });
	const paths = explorer.getByLabel('Relationship paths', { exact: true });
	const filter = explorer.getByRole('searchbox', { name: 'Filter paths' });
	const selectPaths = explorer.getByRole('button', { name: 'Select paths' });
	const roots = await model.evaluate(el => Array.from(el.options, option => option.value).filter(Boolean));
	ok('only beta models with published paths are selectable',
		roots.length === 41 && !roots.includes('BotSpellsEntry') && !await paths.count());
	await model.selectOption('Item');
	ok('model paths are read-only and identify the underlying item table',
		(await explorer.innerText()).includes('Table · items') && !await paths.isEditable() &&
		(await paths.inputValue()).split('\n').length === 186);
	await filter.fill('alternateCURRENCIES');
	await selectPaths.click();
	ok('filtering and selecting paths includes the return edge and stops the cycle',
		await paths.inputValue() === 'AlternateCurrencies\nAlternateCurrencies.Item' &&
		await paths.evaluate(el => el.selectionStart === 0 && el.selectionEnd === el.value.length) &&
		await explorer.getByRole('status').innerText() === '2 of 186 paths');
	await filter.fill('no-match');
	ok('no matching paths clears the output and disables selection', !await paths.inputValue() && await selectPaths.isDisabled());
	await model.selectOption('Grid');
	ok('switching models resets the filter and leaves the content table selection intact',
		!await filter.inputValue() && await paths.inputValue() === 'GridEntries\nZone' && await table.inputValue() === 'items');
	await model.selectOption('');
	ok('expansion counts load only on demand', countRequests === 0);
	await page.getByRole('button', { name: 'Load expansion counts' }).click();
	const stats = page.getByRole('table', { name: 'Minimum expansion by table' });
	await stats.waitFor();
	const headers = await stats.locator('thead th').allInnerTexts();
	const zone = await stats.locator('tbody tr:has-text("zone")').locator('th,td').allInnerTexts();
	const spawns = await stats.locator('tbody tr:has-text("spawn2")').locator('th,td').allInnerTexts();
	const classic = headers.findIndex(h => h.includes('Classic'));
	const velious = headers.findIndex(h => h.includes('Velious'));
	ok('expansion counts label each column and fill missing entries with zero',
		zone[classic] === '0' && zone[velious] === '7' && spawns[classic] === '12' && spawns[velious] === '5');
	const mask = name => page.getByRole('region', { name: name + ' bitmask', exact: true });
	for (const [name, label, value] of [
		['Race', 'Drakkin', '32768'], ['Class', 'Berserker', '32768'], ['Deity', 'Veeshan', '65536'],
		['Client version', 'RoF2', '64'], ['Expansion', 'The Outer Brood', '1073741824'],
		['Augment type', 'Type 20 · Ornamentation', '524288'], ['Inventory slot', 'Ammo', '4194304'],
	]) {
		const field = mask(name).getByRole('textbox');
		const bit = mask(name).getByRole('checkbox', { name: label, exact: true });
		await field.fill(value);
		const decoded = await bit.isChecked();
		await bit.uncheck();
		ok(name + ' decodes and clears ' + label, decoded && await field.inputValue() === '0');
	}
	const race = mask('Race').getByRole('textbox');
	const human = mask('Race').getByRole('checkbox', { name: 'Human', exact: true });
	await race.fill('4294967296');
	ok('out-of-range masks disable toggles', await human.isDisabled());
	await race.fill('2147483648');
	await human.check();
	const withHuman = await race.inputValue();
	await mask('Race').getByRole('button', { name: 'Clear known' }).click();
	ok('mask changes preserve unknown high bits without signed wraparound',
		withHuman === '2147483649' && await race.inputValue() === '2147483648');
	const slots = mask('Inventory slot');
	const slotField = slots.getByRole('textbox');
	const slotBit = name => slots.getByRole('checkbox', { name, exact: true });
	for (const [pair, expected] of [['Ear', '18'], ['Wrist', '1536'], ['Finger', '98304']]) {
		const left = slotBit(pair + ' 1'), right = slotBit(pair + ' 2');
		await left.check();
		const linked = await right.isChecked() && await slotField.inputValue() === expected;
		await right.uncheck();
		ok(pair + ' toggles set and clear both linked slots', linked && !await left.isChecked() && await slotField.inputValue() === '0');
	}
	await slotField.fill('2');
	ok('single-slot decimal input does not set its partner', await slotBit('Ear 1').isChecked() && !await slotBit('Ear 2').isChecked());
	await slotBit('Link ear, wrist and finger pairs').uncheck();
	await slotBit('Ear 2').check();
	await slotBit('Ear 1').uncheck();
	ok('unlinked ears retain separate values', await slotField.inputValue() === '16');
	const clients = mask('Client version');
	const clientField = clients.getByRole('textbox');
	const combined = clients.getByRole('checkbox', { name: 'Rain of Fear (RoF and RoF2)', exact: true });
	await clientField.fill('32');
	ok('one Rain of Fear client makes the group partially selected', await combined.evaluate(box => box.indeterminate));
	await combined.click();
	ok('the combined client toggle enables both Rain of Fear versions', await clientField.inputValue() === '96' &&
		await clients.getByRole('checkbox', { name: 'RoF2', exact: true }).isChecked() && await combined.isChecked());
	await combined.uncheck();
	ok('clearing the combined client toggle removes both versions', await clientField.inputValue() === '0');
	for (const [name, label, value] of [
		['Client version', 'Through RoF2', '127'], ['Expansion', 'Through Torment of Velious', '67108863'],
		['Augment type', 'Types 1–30', '1073741823'],
	]) {
		await mask(name).getByRole('button', { name: 'Select all known' }).click();
		await mask(name).getByRole('button', { name: label }).click();
		ok(label + ' replaces known bits with the beta mask', await mask(name).getByRole('textbox').inputValue() === value);
	}
	const source = page.getByLabel('Ability code', { exact: true });
	const output = page.getByLabel('Generated ability code', { exact: true });
	const loadAbilities = page.getByRole('button', { name: 'Load abilities' });
	const code = '1,2,6000,97^4,1,25,-1,100,0,0,0,0,0,17';
	await source.fill(code);
	await loadAbilities.click();
	ok('ability codes round-trip with signed and trailing parameters', await output.inputValue() === code);
	await page.getByLabel('Summon cooldown (ms)').fill('9000');
	const updated = code.replace('6000', '9000');
	ok('editing a summon cooldown preserves unrelated parameters', await output.inputValue() === updated);
	await page.screenshot({ path: SHOTS + '/tools.png', fullPage: true });
	await source.fill('58,1');
	await loadAbilities.click();
	ok('invalid ability IDs preserve the previous generated code',
		(await page.innerText('main')).includes('Unknown ability ID') && await output.inputValue() === updated);
	const clear = page.getByRole('button', { name: 'Clear all', exact: true });
	await clear.click();
	ok('clearing abilities resets the editor and removes the import error', !await source.inputValue() &&
		!await output.inputValue() && !(await page.innerText('main')).includes('Unknown ability ID'));
	await page.getByRole('checkbox', { name: 'Sync ability code while typing' }).check();
	const live = '1,1,6000^12,1^24,1^46,1^47,0';
	await source.fill(live);
	const counts = await page.locator('main details summary').allInnerTexts();
	ok('live ability editing counts active levels by category', await output.inputValue() === live &&
		await loadAbilities.isDisabled() && ['Combat', 'Immunities', 'Behavior', 'Resistances'].every(name =>
			counts.includes(name + ' · 1 active')));
	await source.fill(live + '^');
	ok('incomplete live code keeps the last valid selection', await source.inputValue() === live + '^' && await output.inputValue() === live);
	await source.fill(live + '^7,1');
	await page.getByLabel('Summon cooldown (ms)').fill('8750');
	const synced = live.replace('6000', '8750') + '^7,1';
	ok('correcting live code and editing a field updates both directions', await source.inputValue() === synced && await output.inputValue() === synced);
	await page.getByLabel('Search abilities').fill('Quadruple Attack');
	await page.getByRole('checkbox', { name: '7 · Quadruple Attack', exact: true }).uncheck();
	ok('a filtered ability toggle changes only that entry', await source.inputValue() === live.replace('6000', '8750') &&
		!await page.locator('main summary').filter({ hasText: 'Immunities' }).count());
	await clear.click();
	ok('clear all also resets synchronized code', !await output.inputValue() && !await source.inputValue());
	page.off('request', record);
	ok('content tools work without write requests', writes === 0);
}
(async () => {
	const browser = await chromium.launch({ headless: true, executablePath: process.env.PLAYWRIGHT_EXECUTABLE_PATH || undefined });
	const ctx = await browser.newContext();
	ctx.setDefaultTimeout(30000 * waitScale);
	const page = await ctx.newPage();
	let cancelNext = false;
	page.on('dialog', d => {
		const cancel = cancelNext;
		cancelNext = false;
		if (cancel) return d.dismiss();
		return d.type() === 'prompt' ? d.accept('Synthetic walk response') : d.accept();
	});
	const problems = [];
	page.on('console', (m) => { if (m.type() === 'error' || m.type() === 'warning') problems.push(`${m.type()}: ${m.text()}`); });
	page.on('pageerror', (e) => problems.push('pageerror: ' + e.message));
	const shot = (n) => page.screenshot({ path: `${SHOTS}/${n}.png`, fullPage: true });
	try {
		await page.goto(BASE + '/');
		await page.waitForSelector('main >> text=Log in');
		ok('unauthenticated load shows the login page', page.url().includes('#/login'), page.url());
		await page.fill('input[autocomplete=username]', 'owner1');
		await page.fill('input[type=password]', 'wrong');
		await page.click('button:has-text("Log in")');
		await page.waitForSelector('main >> text=wrong name or password');
		ok('bad password shows the server message', true);
		await page.fill('input[type=password]', 'pw');
		await page.click('button:has-text("Log in")');
		await page.fill('input[autocomplete=one-time-code]', '123456');
		await page.click('button:has-text("Continue")');
		await page.waitForSelector('td:has-text("qeynos")');
		ok('TOTP login lands on Status with zone list', page.url().includes('#/status'));
		if (process.env.WALK_FOCUS === 'stored-crash-archive') {
			await page.goto(BASE + '/#/crashes');
			await page.locator('section:has(> h3:text-is("Stored crash metadata"))').waitFor();
			await checkStoredArchive(page, 'manager');
			console.log(results.join('\n'));
			await browser.close();
			process.exitCode = results.some(r => r.startsWith('FAIL')) ? 1 : 0;
			return;
		}
		const cookies = await ctx.cookies();
		ok('no cookies set', cookies.length === 0, JSON.stringify(cookies));
		const ss = await page.evaluate(() => Object.keys(sessionStorage));
		const ls = await page.evaluate(() => Object.keys(localStorage));
		ok('session in sessionStorage only', ss.includes('hs-control.session') && ls.length === 0, `session=${ss} local=${ls}`);
		await page.waitForTimeout(900);
		await shot('status');
		let log = await (await fetch(BASE + '/__log')).json();
		ok('socket opened with a ticket and subscribed', log.some((l) => l === 'UPGRADE /api/v1/ws ticket=yes') && log.some((l) => l.startsWith('WS {"type":"subscribe"')), log.filter((l) => l.startsWith('UPGRADE') || l.startsWith('WS')).join(' | '));
		ok('no request carried a cookie', log.every((l) => !/cookie=\S/.test(l)));
		const live = await page.textContent('body');
		ok('Status shows the live world event', /world connected, 1 zone servers/.test(live), '');
		ok('Status distinguishes online clients from players in zones',
			await page.getByRole('group', {name:'Online clients', exact:true}).innerText() === 'Online clients\n3' &&
			await page.getByRole('group', {name:'Players in zones', exact:true}).innerText() === 'Players in zones\n2');
		ok('Status reports world uptime independently of connection time', live.includes('1d 01:01:01'));
		const zonesPanel = page.getByRole('region', {name: 'Zone servers', exact: true});
		await zonesPanel.getByLabel('Zone search').fill('South');
		ok('zone search includes the long name', await zonesPanel.getByText('South Qeynos').isVisible());
		await zonesPanel.getByLabel('Zone search').fill('');
		await zonesPanel.getByLabel('Show processes').check();
		await zonesPanel.getByText('Supervised processes').waitFor();
		ok('zone process view joins the current node and PID', (await zonesPanel.locator('table').first().innerText()).includes('13%'));
		ok('process view distinguishes host system metrics', await zonesPanel.getByText('6.12.4', {exact:true}).isVisible() &&
			await zonesPanel.getByText('x86_64', {exact:true}).isVisible());
		await zonesPanel.getByLabel('Show players').check();
		await zonesPanel.getByText(/Zoning or unmatched/).waitFor();
		ok('unmatched roster entries stay separate from the zone instance',
			(await zonesPanel.innerText()).includes('Finch') && !(await zonesPanel.locator('table').first().innerText()).includes('Finch'));
		await zonesPanel.getByRole('button', { name: 'Reset filters' }).click();
		ok('zone reset hides optional snapshots', !await zonesPanel.getByText('Supervised processes').count() &&
			!await zonesPanel.getByText(/Zoning or unmatched/).count());
		const button = name => page.getByRole('button', {name, exact: true}).first();
		const submitAction = async (path, label) => {
			const sent = page.waitForRequest(req => req.method() === 'POST' && req.url().endsWith('/api/v1/' + path));
			await button(label).click();
			return (await sent).postDataJSON();
		};
		const worldLock = page.getByRole('region', { name: 'World lock' });
		await worldLock.getByText('Unlocked', {exact:true}).waitFor();
		ok('world lock requires an operator reason', await button('Lock world').isDisabled());
		await page.fill('#world-lock-reason', 'Fixture maintenance');
		cancelNext = true;
		await button('Lock world').click();
		ok('declining the world lock retains the pending reason', !cancelNext &&
			await page.inputValue('#world-lock-reason') === 'Fixture maintenance');
		const requestLock = await submitAction('world-lock','Lock world');
		await button('Unlock world').waitFor();
		ok('world lock sends the observed and desired state', requestLock.before === false &&
			requestLock.locked === true && requestLock.reason === 'Fixture maintenance');
		await page.fill('#world-lock-reason', 'Fixture ready');
		await page.route('**/api/v1/world-lock', route => route.fulfill({ status: 409, json: {
			error: {code:'conflict', message:'World lock changed.'} } }), {times:1});
		await button('Unlock world').click();
		await worldLock.getByRole('alert').waitFor();
		ok('world lock conflict requires refresh before a further change', !await button('Unlock world').count());
		await button('Refresh world lock').click();
		await page.fill('#world-lock-reason','Fixture ready');
		await submitAction('world-lock','Unlock world');
		await button('Lock world').waitFor();
		await page.click('nav a:has-text("Players")');
		await button('Next').click();
		await page.waitForSelector('td:text-is("5")');
		const roster = page.locator('main tbody tr');
		ok('roster displays world metadata and tolerates older world rows',
			/Warrior.*Human.*Unguilded.*RoF2/s.test(await roster.first().innerText()) &&
			await roster.last().getByText('—', {exact: true}).count() === 4);
		ok('Paged roster with zoning actions disabled', await page.getByRole('button',{name:'Kick'}).count() === 1);
		await button('Kick').click();
		await page.waitForSelector('main:has-text("Applied")');
		ok('Kick carries selected session', true);
		await page.click('nav a:has-text("Game accounts")');
		await button('Ban').click();
		await button('Unban').click();
		await button('Ban').waitFor();
		ok('Account moderation separate from staff', await page.locator('tbody button').count() === 1);
		await page.click('nav a:has-text("Rules")');
		await page.waitForSelector('td:has-text("Zone:Second")');
		await page.getByLabel('Rule name or description').fill('integer setting');
		await page.waitForURL(/search=integer[+]setting/);
		ok('rule descriptions are searchable before editing', await page.locator('tbody tr').count() === 1 &&
			await button('Edit Zone:First').isVisible());
		await button('Reset filters').click();
		await page.waitForSelector('td:has-text("Zone:Second")');
		await page.getByRole('checkbox').check();
		ok('Rule differences exclude inherited values', await page.locator('tbody tr').count() === 1);
		await page.getByRole('checkbox').uncheck();
		await page.waitForSelector('td:has-text("Zone:Other")');
		ok('runtime strings without a supported rule type stay read-only', !await button('Edit Zone:Other').count());
		await button('Edit Zone:First').click();
		await page.fill('#rule-value', '11');
		ok('stored rule edits require an audit reason', await button('Save rule').isDisabled());
		await page.fill('#rule-reason', 'Adjust test integer');
		await page.fill('#rule-value', '1.5');
		ok('integer rules reject fractional values', await button('Save rule').isDisabled());
		await page.fill('#rule-value', '11');
		await shot('rules');
		cancelNext = true;
		await button('Save rule').click();
		ok('declining a rule change preserves the edited value', !cancelNext && await page.inputValue('#rule-value') === '11');
		const ruleRefresh = page.waitForResponse(r => r.request().method() === 'GET' && r.url().endsWith('/api/v1/rules'));
		const ruleWrite = await submitAction('rules', 'Save rule');
		const afterRule = await (await ruleRefresh).json();
		ok('rule write checks the stored value and leaves runtime unchanged until reload',
			ruleWrite.id === 1 && ruleWrite.name === 'Zone:First' && ruleWrite.before === '9' &&
			ruleWrite.value === '11' && ruleWrite.reason === 'Adjust test integer' &&
			afterRule.stored['Zone:First'] === '11' && afterRule.values['Zone:First'] === '1');
		await button('Edit Zone:Toggle').click();
		await page.selectOption('#rule-value', 'false');
		await page.fill('#rule-reason', 'Test an inherited boolean');
		const toggleWrite = await submitAction('rules', 'Save rule');
		await button('Edit Zone:Toggle').waitFor();
		ok('overriding an inherited boolean sends a null baseline', toggleWrite.name === 'Zone:Toggle' &&
			toggleWrite.before === null && toggleWrite.value === 'false');
		const motd = page.getByRole('region', { name: 'Message of the day' });
		await motd.getByText(/World:MOTD overrides the stored message/).waitFor();
		ok('MOTD editor distinguishes the stored greeting from the world rule', await page.inputValue('#motd-value') === 'Stored greeting' &&
			(await motd.innerText()).includes('Welcome from the rule'));
		const greeting = 'Welcome to the test server!\nEnjoy your visit.';
		await page.fill('#motd-value', greeting);
		ok('MOTD requires an audit reason', await button('Save MOTD').isDisabled());
		await page.fill('#motd-reason', 'Update the test greeting');
		await page.fill('#motd-value', 'é'.repeat(257));
		ok('MOTD enforces the 512-byte UTF-8 limit', await button('Save MOTD').isDisabled());
		await page.fill('#motd-value', greeting);
		const motdRefresh = page.waitForResponse(r => r.request().method() === 'GET' && r.url().endsWith('/api/v1/motd'));
		const motdWrite = await submitAction('motd', 'Save MOTD');
		const refreshed = await (await motdRefresh).json();
		ok('MOTD saves a multiline greeting against the original row and leaves the rule effective',
			motdWrite.id === 27 && motdWrite.before === 'Stored greeting' && motdWrite.value === greeting &&
			motdWrite.reason === 'Update the test greeting' && refreshed.stored === greeting && refreshed.effective === refreshed.rule);
		await shot('motd');
		await page.getByText('Stored rules', {exact: true}).click();
		const catalog = page.getByRole('region', {name: 'Stored rule catalog'});
		await catalog.getByText('Active in world', {exact: true}).waitFor();
		await catalog.getByRole('combobox', {name:'Ruleset ID'}).selectOption('2');
		await catalog.getByLabel('Stored rule name or notes').fill('alternate');
		await button('Search stored rules').click();
		await catalog.getByText('Alternate rule fixture').waitFor();
		ok('inactive ruleset notes remain searchable and offer explicit edits', await catalog.locator('tbody tr').count() === 1 &&
			await catalog.getByText('Inactive in world', {exact:true}).isVisible() &&
			await catalog.getByRole('button', {name:'Edit stored value'}).count() === 1);
		await catalog.getByRole('button', {name:'Edit stored value'}).click();
		const storedEditor = catalog.getByRole('form', {name:'Edit stored rule'});
		await storedEditor.getByRole('combobox', {name:'Stored value'}).selectOption('false');
		await storedEditor.getByLabel('Reason').fill('Change inactive test ruleset');
		cancelNext = true;
		await storedEditor.getByRole('button', {name:'Save stored value'}).click();
		ok('declining inactive ruleset confirmation leaves the editor open', !cancelNext && await storedEditor.isVisible());
		const inactiveWrite = page.waitForRequest(req => req.method() === 'POST' && req.url().endsWith('/api/v1/rules'));
		await storedEditor.getByRole('button', {name:'Save stored value'}).click();
		const inactiveBody = (await inactiveWrite).postDataJSON();
		await catalog.getByRole('button', {name:'Edit stored value'}).waitFor();
		ok('inactive ruleset edit sends explicit target, stale baseline, reason and confirmation',
			inactiveBody.id === 2 && inactiveBody.name === 'Zone:Toggle' && inactiveBody.before === 'true' &&
			inactiveBody.value === 'false' && inactiveBody.reason === 'Change inactive test ruleset' && inactiveBody.confirm === true &&
			await catalog.locator('tbody tr').innerText().then(text => text.includes('false')));
		const activeRulesResponse = page.waitForResponse(r => r.request().method() === 'GET' && r.url().endsWith('/api/v1/rules'));
		await page.locator('nav a:has-text("Status")').click();
		await page.locator('nav a:has-text("Rules")').click();
		const activeAfterInactive = await (await activeRulesResponse).json();
		ok('inactive ruleset edit leaves active runtime values unchanged', activeAfterInactive.values['Zone:Toggle'] === 'true');
		await page.click('nav a:has-text("Logs")');
		await page.waitForSelector('td:text-is("restart")');
		ok('Process event log renders', true);
		const categories = page.locator('details:has(summary:has-text("Log categories"))');
		ok('log categories start collapsed', !await categories.evaluate(el => el.open));
		await categories.locator('summary').click();
		await categories.getByText('Quest progress').first().waitFor();
		await categories.getByLabel('Category name').fill('transfers');
		ok('category name search narrows the list', await categories.getByText('Zone transfers').count() === 1 &&
			!await categories.getByText('Quest progress').count());
		await categories.getByRole('button', { name: /Edit category/ }).click();
		await categories.getByLabel('Console').selectOption('0');
		await categories.getByLabel('File').selectOption('2');
		await categories.getByLabel('GM say').selectOption('1');
		ok('log category updates require a reason', await button('Save category').isDisabled());
		await categories.getByLabel('Reason').fill('Trace synthetic transfers');
		await shot('log-categories');
		cancelNext = true;
		await button('Save category').click();
		ok('declining a log change keeps the selected file detail level',
			!cancelNext && await categories.getByLabel('File').inputValue() === '2');
		const categoryResponse = page.waitForResponse(r => r.request().method() === 'POST' && r.url().endsWith('/api/v1/log-settings'));
		const categoryWrite = await submitAction('log-settings', 'Save category');
		ok('log output levels use string values and preserve category identity and webhook routing',
			(await categoryResponse).ok() && categoryWrite.reason === 'Trace synthetic transfers' &&
			categoryWrite.before.log_category_id === '21' && categoryWrite.before.log_to_console === '1' &&
			categoryWrite.row.log_category_description === 'Zone transfers' &&
			categoryWrite.row.log_to_console === '0' && categoryWrite.row.log_to_file === '2' && categoryWrite.row.log_to_gmsay === '1' &&
			categoryWrite.before.log_to_discord === '0' && categoryWrite.before.discord_webhook_id === '0' &&
			categoryWrite.row.log_to_discord === '0' && categoryWrite.row.discord_webhook_id === '0');
		await button('Save category').waitFor({ state: 'hidden' });
		await categories.getByLabel('Category name').fill('Quest');
		await categories.locator('tr:has-text("Quest progress")').getByRole('button', { name: /Edit category/ }).click();
		ok('legacy file detail level is preserved in the editor', await categories.getByLabel('File').inputValue() === '3');
		await categories.getByLabel('Console').selectOption('1');
		await categories.getByLabel('Reason').fill('Enable quest console output');
		const legacyWrite = await submitAction('log-settings', 'Save category');
		await button('Save category').waitFor({ state: 'hidden' });
		ok('changing console output leaves a legacy file setting untouched',
			legacyWrite.before.log_to_file === '3' && legacyWrite.row.log_to_file === '3' && legacyWrite.row.log_to_console === '1');
		await page.getByRole('link', { name: 'Player event logs', exact: true }).click();
		await page.waitForSelector('td:has-text("Zone join")');
		await page.fill('#event-q', 'Loot');
		await page.fill('#event-character_id', '11');
		await page.fill('#event-event_type_id', '9');
		await page.fill('#event-zone_id', '4');
		await page.fill('#event-from', '2026-10-05T12:30');
		await page.fill('#event-to', '2026-10-05T12:40');
		const eventRequest = page.waitForRequest(req => new URL(req.url()).pathname === '/api/v1/player-events');
		await button('Search events').click();
		const eventQuery = new URL((await eventRequest).url()).searchParams;
		await page.waitForSelector('td:has-text("Zone join")', { state: 'detached' });
		await page.waitForSelector('td:has-text("Loot item")');
		ok('event filters preserve numeric IDs and UTC bounds',
			eventQuery.get('q') === 'Loot' && eventQuery.get('character_id') === '11' && eventQuery.get('event_type_id') === '9' &&
			eventQuery.get('zone_id') === '4' && eventQuery.get('from') === '1791203400' && eventQuery.get('to') === '1791204000');
		ok('event results exclude older matching records', await page.locator('main tbody tr').count() === 1);
		await shot('player-events');
		await button('Event settings').click();
		await button('Edit #9').click();
		await page.uncheck('#event-enabled');
		await page.fill('#event-retention', '30');
		await page.waitForSelector('main:has-text("Shortening retention")');
		ok('event settings require an audit reason', await button('Save settings').isDisabled());
		await page.fill('#event-reason', 'Adjust synthetic event retention');
		await page.fill('#event-retention', '3651');
		ok('out-of-range event retention blocks saving', await button('Save settings').isDisabled());
		await page.fill('#event-retention', '30');
		await shot('event-settings');
		cancelNext = true;
		const retentionPrompt = page.waitForEvent('dialog');
		await button('Save settings').click();
		ok('shorter retention requires confirmation and cancellation preserves the edit',
			/retention/i.test((await retentionPrompt).message()) && !cancelNext && await page.inputValue('#event-retention') === '30');
		const waitForSettings = () => page.waitForResponse(r => {
			const url = new URL(r.url());
			return url.pathname === '/api/v1/player-events' && url.searchParams.get('action') === 'settings';
		});
		const settingsRefresh = waitForSettings();
		const settingsWrite = await submitAction('player-events', 'Save settings');
		const savedSetting = (await (await settingsRefresh).json()).rows.find(row => row.id === '9');
		ok('event settings carry the original values, preserve ETL and refresh after save',
			settingsWrite.before.retention_days === '60' && settingsWrite.before.event_enabled === '1' &&
			settingsWrite.reason === 'Adjust synthetic event retention' && settingsWrite.row.etl_enabled === '1' &&
			savedSetting.retention_days === '30' && savedSetting.event_enabled === '0');
		const destination = 'player_event_loot_items';
		await button('Edit #10').click();
		ok('events without a supported ETL route only offer collection and retention edits',
			!await page.locator('#event-etl').count() && (await page.innerText('main')).includes('ETL is read-only') &&
			await page.locator('#event-retention').isEnabled() && await page.locator('#event-enabled').isEnabled());
		await button('Close editor').click();
		for (const enable of [false, true]) {
			const label = enable ? 'Enable ETL' : 'Disable ETL';
			const etl = page.locator('#event-etl');
			await button('Edit #9').click();
			ok(label + ' starts with the stored flag and supported destination',
				await etl.isChecked() === !enable && (await page.innerText('main')).includes(destination));
			await etl.setChecked(enable);
			ok(label + ' alone requires a reason', await button('Save settings').isDisabled());
			const reason = label + ' for synthetic loot events';
			await page.fill('#event-reason', reason);
			if (!enable) {
				ok('disabling ETL warns about existing detail retention',
					(await page.innerText('main')).includes('Disabling ETL pauses retention cleanup'));
				cancelNext = true;
				await button('Save settings').click();
				ok('cancelling ETL preserves the edit', !cancelNext && !await etl.isChecked() &&
					await page.inputValue('#event-reason') === reason);
			}
			const prompt = page.waitForEvent('dialog');
			const refreshed = waitForSettings();
			const change = await submitAction('player-events', 'Save settings');
			const message = (await prompt).message();
			const stored = (await (await refreshed).json()).rows.find(row => row.id === '9');
			ok(label + ' confirms the destination and changes only the supported flag',
				message.includes(label) && message.includes(destination) && change.reason === reason &&
				message.includes('Disabling ETL pauses retention cleanup') === !enable &&
				change.before.etl_enabled === (enable ? '0' : '1') && change.row.etl_enabled === (enable ? '1' : '0') &&
				[change.before, change.row, stored].every(row => Object.keys(row).length === 6 && row.discord_webhook_id === '0' && row.id === '9' &&
					row.event_name === 'Loot item' && row.event_enabled === '0' && row.retention_days === '30') &&
				stored.etl_enabled === change.row.etl_enabled);
		}
		await button('Edit #9').waitFor();
		await page.locator('nav a[href="#/logs"]').click();
		await page.getByRole('link', {name:'Review local logs'}).click();
		const logs = page.getByLabel('Log files', {exact:true});
		await logs.waitFor();
		const fileReads = [];
		const localRequests = r => fileReads.push(r.method());
		page.on('request', localRequests);
		await logs.setInputFiles(['world', 'zone'].map(name => ({ name:name + '.log', mimeType:'text/plain',
			buffer:Buffer.from(name + ' started\nFixture Warning\nready\n') })));
		await page.getByLabel('Search log text').fill('warning');
		await button('Search files').click();
		const resultsTable = page.getByRole('table', {name:'Search results'});
		await resultsTable.waitFor();
		ok('log search spans files and preserves line numbers', await resultsTable.locator('tbody tr').count() === 2 &&
			await resultsTable.getByText('2', {exact:true}).count() === 2);
		await button('View world.log').click();
		await page.getByLabel('Filter lines').fill('warning');
		const logLines = page.getByRole('table', {name:'Log lines'});
		await logLines.getByText('Fixture Warning').waitFor();
		ok('log excerpt stays local and excludes unrelated lines', await logLines.locator('tbody tr').count() === 1 &&
			!page.url().includes('warning'));
		await button('Clear session').click();
		page.off('request', localRequests);
		ok('clear removes local logs without network requests', !await logLines.count() && !await resultsTable.count() && !fileReads.length);
		await page.click('nav a:has-text("Cluster")');
		await button('Drain').click();
		await button('Undrain').click();
		await button('Drain').waitFor();
		await button('isolate').click();
		await button('clear').click();
		await button('isolate').waitFor();
		ok('Cluster drains, undrains, isolates and clears', true);
		await page.getByText('Temporary console level', {exact:true}).click();
		await page.getByLabel('Console category').selectOption('21');
		await page.getByLabel('Temporary level').selectOption('0');
		cancelNext = true;
		await button('Apply to host').click();
		ok('declining the host override keeps the selected level', !cancelNext && await button('Apply to host').isEnabled());
		const hostLog = await submitAction('hosts/1/log_level','Apply to host');
		await page.getByText(/Host accepted Zone transfers/).waitFor();
		ok('temporary logging targets one host and sends numeric level zero', hostLog.category === '21' && hostLog.level === 0);
		await page.selectOption('#reload-type', '18');
		ok('server reload requires an audit reason', await button('Request reload').isDisabled());
		await page.fill('#server-reload-reason', 'Refresh test bot spells');
		let reloadPosts = 0;
		const countReloads = req => { if (req.method() === 'POST' && req.url().endsWith('/api/v1/reloads')) reloadPosts++; };
		page.on('request', countReloads);
		cancelNext = true;
		await button('Request reload').click();
		ok('cancelling a server reload sends nothing', !cancelNext && reloadPosts === 0);
		const reload = await submitAction('reloads', 'Request reload');
		await page.getByText('Reload dispatched by world', { exact: true }).waitFor();
		page.off('request', countReloads);
		ok('server reload sends the selected numeric ID and reason exactly once',
			reloadPosts === 1 && reload.id === 18 && reload.reason === 'Refresh test bot spells');
		const restarts = page.getByRole('region', { name: 'Scheduled restarts' });
		const scheduleField = name => restarts.getByLabel(name, { exact: true });
		await restarts.getByText('Selected processes · world, zonehost-1').waitFor();
		ok('whole-server countdown shows claimed processes', true);
		await button('Cancel countdown').click();
		await restarts.locator('summary').click();
		await restarts.getByText(/Synthetic countdown.*cancelled/).waitFor();
		ok('cancellation addresses the active run and preserves history', true);
		await button('New restart schedule').click();
		ok('new restart schedules start paused', !await scheduleField('Enabled').isChecked());
		await scheduleField('Name').fill('Weekly maintenance');
		await restarts.locator('select').selectOption({ label: 'mock / zonehost-1' });
		await scheduleField('Local time').fill('03:15');
		await scheduleField('IANA time zone').fill('America/Chicago');
		await scheduleField('Mon').check();
		await button('Save schedule').click();
		await restarts.getByText('Paused', { exact: true }).waitFor();
		ok('recurring schedule shows local IANA time', (await restarts.innerText()).includes('Mon · 03:15 America/Chicago'));
		await restarts.getByRole('button', { name: 'Edit', exact: true }).click();
		await scheduleField('One-time restart').check();
		await scheduleField('Local restart date and time').fill('2031-03-09T02:30');
		await scheduleField('Enabled').check();
		let restartWrites = 0;
		const countRestartWrites = req => { if (req.method() === 'POST' && req.url().endsWith('/api/v1/cluster/restarts')) restartWrites++; };
		page.on('request', countRestartWrites);
		await button('Save schedule').click();
		await restarts.getByRole('alert').getByText(/does not exist in the selected time zone/).waitFor();
		ok('one-time spring-forward gap is rejected before save', restartWrites === 0);
		await scheduleField('Local restart date and time').fill('2031-06-02T12:30');
		await scheduleField('Enabled').check();
		cancelNext = true;
		await button('Save schedule').click();
		ok('declining activation leaves the paused schedule unchanged', !cancelNext && await button('Save schedule').isVisible());
		await button('Save schedule').click();
		await restarts.getByText('Once · 2031-06-02 12:30:00 America/Chicago').waitFor();
		ok('one-time schedule keeps the selected local zone and instant', true);
		page.off('request', countRestartWrites);
		await restarts.getByRole('button', { name: 'Edit', exact: true }).click();
		await restarts.locator('select').selectOption({ label: 'mock / Whole game server' });
		await restarts.getByText(/Whole game server · Running now · world, zonehost-1/).waitFor();
		cancelNext = true;
		const prompt = page.waitForEvent('dialog');
		await button('Save schedule').click();
		ok('whole-server activation names the target processes and requires confirmation',
			(await prompt).message().includes('world, zonehost-1') && !cancelNext && await button('Save schedule').isVisible());
		await button('Save schedule').click();
		await restarts.locator('td').filter({ hasText: 'Whole game server' }).waitFor();
		ok('whole-server schedule displays current membership', (await restarts.locator('tbody').innerText()).includes('Running now · world, zonehost-1'));
		await shot('native-restarts');
		await button('Delete schedule').click();
		await restarts.getByText('No restarts scheduled.').waitFor();
		ok('deletion removes the schedule', true);
		await page.click('summary:has-text("Check Spire restart schedules")');
		const snapshot = page.locator('input[aria-label="Restart schedule snapshot"]');
		const marker = 'Synthetic-weekly-restart';
		const due = '2027-05-01T12:00:00Z';
		const pending = { version: 1, schedules: [{ id: 'a', name: marker, revision: 2, enabled: false, once_at: due,
			timezone: 'America/Chicago', warning_minutes: 10 }], history: [],
			active: { id: 'r', schedule_id: 'a', name: marker, restart_at: due, status: 'countdown', cancel_requested: true } };
		let uploaded = false;
		const checkSnapshot = (req) => { if (req.url().includes(marker) || req.postData()?.includes(marker)) uploaded = true; };
		page.on('request', checkSnapshot);
		const choose = (state) => snapshot.setInputFiles({ name: 'spire-restart-schedules.json', mimeType: 'application/json', buffer: Buffer.from(JSON.stringify(state)) });
		await choose(pending);
		await page.waitForSelector('text=/cancellation requested/');
		ok('disabled one-time schedule still shows an active countdown', (await page.textContent('main')).includes('0 enabled of 1'));
		const copyDraft = page.getByRole('button', { name: 'Copy to paused draft' });
		ok('active snapshot prevents copying', await copyDraft.count() === 0);
		await shot('schedules');
		await choose({ ...pending, active: null });
		await copyDraft.click();
		const copied = restarts.locator('form');
		await copied.getByText(/Copied from Spire/).waitFor();
		ok('snapshot draft is paused with no automatic target', await copied.getByLabel('Enabled').isDisabled() &&
			!(await copied.getByLabel('Enabled').isChecked()) && !(await copied.locator('select').inputValue()) &&
			(await copied.getByLabel('Name').inputValue()) === marker &&
			(await copied.getByLabel('Local restart date and time').inputValue()).startsWith('2027-05-01T07:00') &&
			(await copied.getByLabel('IANA time zone').inputValue()) === 'America/Chicago');
		await copied.getByText('Close editor').click();
		await page.click('summary:has-text("Check Spire restart schedules")');
		await page.waitForSelector('button:has-text("Clear snapshot")', { state: 'detached' });
		await page.click('summary:has-text("Check Spire restart schedules")');
		await choose({ ...pending, history: [{}] });
		await page.waitForSelector('text=/contains an active restart record/');
		ok('bad history still raises an active restart warning', true);
		await choose({ version: 2 });
		await page.waitForSelector('text=/Cannot verify file version/');
		ok('an invalid snapshot clears prior results', !(await page.textContent('main')).includes(marker));
		await page.click('button:has-text("Clear snapshot")');
		page.off('request', checkSnapshot);
		ok('snapshot contents stay local', !uploaded && !(await page.evaluate(() => JSON.stringify([localStorage, sessionStorage]))).includes(marker));
		await page.click('summary:has-text("Check Spire restart schedules")');
		await shot('cluster');
		await page.click('nav a:has-text("Deploy")');
		await page.getByLabel('Local branch').selectOption('feature/parity-test');
		const branchDialog = page.waitForEvent('dialog');
		await button('Select local branch').click();
		const branchConfirm = await branchDialog;
		ok('source branch change is confirmed and applies only a listed local branch',
			branchConfirm.message().includes('clean source checkout') && await page.getByText(/Branch feature\/parity-test/).count() === 1);
		await page.locator('fieldset select').last().selectOption('b'.repeat(40));
		const start = button('Start deployment');
		const plan = async () => {
			await button('Plan and verify').click();
			await page.waitForSelector('text=Staging passed');
		};
		await plan();
		await page.getByLabel('Zones only').check();
		ok('changing the scope invalidates the plan', await start.isDisabled());
		await plan();
		await start.click();
		await button('pause').click();
		await button('resume').click();
		await button('commit').waitFor();
		await shot('deploy');
		cancelNext = true;
		await button('rollback').click();
		ok('cancelling rollback leaves the run active', !cancelNext && await button('commit').isEnabled());
		await button('rollback').click();
		await page.waitForSelector('h2:has-text("rolled_back")');
		await plan();
		await start.click();
		await button('commit').click();
		await page.waitForSelector('h2:has-text("committed")');
		ok('Deploy plans, pauses, resumes, rolls back and commits', true);
		const viewer = await ctx.newPage();
		const session = await page.evaluate(() => JSON.parse(sessionStorage.getItem('hs-control.session')));
		await viewer.addInitScript(s => sessionStorage.setItem('hs-control.session', JSON.stringify(s)), {
			...session, admin: {...session.admin, permissions: ['deploy.read', 'cluster.read', 'content.read', 'rules.read']}
		});
		await viewer.goto(BASE + '/#/deploy');
		await viewer.waitForSelector('h2:has-text("committed")');
		ok('deploy.read does not expose source branch mutation controls', await viewer.getByLabel('Local branch').count() === 0);
		const readOnly = await viewer.locator('fieldset').evaluate(el =>
			el.disabled && [...el.querySelectorAll('button, select, input')].every(control => control.matches(':disabled')));
		ok('reading deployments does not grant plan or start', readOnly);
		await viewer.locator('summary:has-text("Operator release notes")').click();
		const noteRange = viewer.getByLabel('Notes through');
		await noteRange.selectOption('b'.repeat(40));
		ok('release reader can select a local notes range without deployment rights',
			(await viewer.locator('details:has(summary:text-is("Operator release notes")) pre').innerText())
				.endsWith('a'.repeat(40) + '..' + 'b'.repeat(40)));
		await viewer.getByLabel('Commit summaries').fill('2026-12-20\tabc1234\t[World] Fix zoning (#123)');
		await viewer.getByRole('button', { name: 'Generate notes' }).click();
		const notes = viewer.getByLabel('Release notes', { exact: true });
		ok('release reader can generate change notes locally', (await notes.inputValue()).includes('Fix zoning (#123)'));
		await viewer.getByLabel('Only categorized changes').check();
		await viewer.getByLabel('Commit summaries').fill('2026-12-20\tabc1234\t[World] Prior fix\n2026-12-20\tabc1235\t[Bug Fix] New fix (#23)');
		await viewer.getByLabel('Previous notes (optional)').fill('Prior fix');
		await viewer.getByRole('button', { name: 'Generate notes' }).click();
		ok('categorized notes group fixes and omit previous changes', (await notes.inputValue()) === 'Fixes\n- New fix (#23) (2026-12-20, abc1235)');
		await viewer.getByLabel('Markdown release format').check();
		await viewer.getByLabel('Load local summaries').setInputFiles({ name: 'fixture.tsv', mimeType: 'text/plain',
			buffer: Buffer.from('2026-12-20\tabcdef0\t[Rule] Change (#42)\t@sample-author') });
		await viewer.waitForFunction(() => Array.from(document.querySelectorAll('textarea')).some(t => t.value.startsWith('### Rules')));
		ok('Markdown import formats pull links and optional public handles locally',
			(await notes.inputValue()).includes('([#42](https://github.com/projecthailstone/hailstone-server/pull/42)) @sample-author'));
		await notes.fill('Edited notes');
		await viewer.getByRole('button', { name: 'Copy notes', exact: true }).click();
		await viewer.getByText(/Notes copied|Notes selected/).waitFor();
		ok('operator can copy edited notes or select for manual copy', await notes.inputValue() === 'Edited notes');
		await viewer.getByRole('button', { name: 'Clear notes' }).click();
		ok('clearing release notes removes generated text', !await notes.count());
		await viewer.goto(BASE + '/#/cluster');
		await viewer.waitForSelector('td:has-text("qeynos")');
		await viewer.waitForSelector('summary:has-text("Restart history")');
		ok('cluster reader can inspect schedules without actions', await viewer.getByRole('region', { name: 'Scheduled restarts' }).locator('button').count() === 0);
		const managementActions = ['Start zone', 'Drain', 'Undrain', 'stop', 'clear', 'isolate', 'isolate now',
			'Keep active', 'Stop empty dynamic zone', 'Restart empty dynamic zone'];
		ok('reading the cluster does not grant drain or isolate',
			(await Promise.all(managementActions.map(name => viewer.getByRole('button', { name, exact: true }).count()))).every(count => count === 0));
		const reloadPanel = viewer.getByRole('region', { name: 'Server reloads' });
		await reloadPanel.locator('#reload-type').waitFor();
		ok('cluster reader cannot request a server reload', await reloadPanel.locator('button, #server-reload-reason').count() === 0);
		await viewer.goto(BASE + '/#/rules');
		await viewer.waitForSelector('#motd-value');
		await viewer.waitForSelector('td:has-text("Zone:First")');
		ok('rules reader cannot edit stored values', !await viewer.getByRole('button', {name: 'Edit Zone:First'}).count());
		ok('rules reader can see the saved greeting without write access',
			await viewer.inputValue('#motd-value') === greeting && await viewer.isDisabled('#motd-value') &&
			await viewer.locator('#motd-reason').count() === 0);
		await viewer.click('nav a:has-text("Live ops")');
		await viewer.waitForSelector('td:has-text("superseded 1")');
		ok('Live ops shows stale reconnect reports and read-only controls',
			await viewer.locator('main').innerText().then(t => t.includes('39 s (stale)') && t.includes('loading 3')) &&
			await viewer.locator('main button').count() === 1);
		await viewer.getByRole('searchbox').fill('@5');
		await viewer.waitForSelector('td:has-text("No matching zones")');
		ok('Live ops filters instances', await viewer.locator('td:has-text("qeynos@5")').count() === 1);
		let playerLookups = 0;
		viewer.on('request', req => {
			if (['characters', 'grants'].includes(new URL(req.url()).searchParams.get('action'))) playerLookups++;
		});
		await checkFlagDirectory(viewer, false);
		await checkTitleDirectory(viewer, false);
		await viewer.getByRole('button', { name: 'Open #41', exact: true }).click();
		await viewer.waitForSelector('#f-prefix');
		ok('content reader sees titles without player lookups or writes', playerLookups === 0 &&
			await viewer.isDisabled('#f-prefix') && await viewer.locator('#grant-character, button:has-text("Save title"):enabled').count() === 0);
		await viewer.goto(BASE + '/#/content/db_str?type=0');
		await viewer.waitForSelector('td:has-text("Winter banner")');
		ok('content readers can filter strings without creating rows', !await viewer.getByRole('button', { name: 'New row' }).count() &&
			await viewer.locator('main tbody tr').count() === 1);
		await viewer.click('main tbody a[href*="/db_str/row"]');
		await viewer.waitForSelector('textarea#f-value');
		ok('content readers cannot save or delete strings', await viewer.isDisabled('#f-value') &&
			!await viewer.getByRole('button', { name: /Save to|Delete in the draft/ }).count());
		ok('content readers cannot apply a local file', !await viewer.getByLabel('Local client file').count());
		await checkTools(viewer);
		await checkCurrencyHolders(viewer, false);
		await checkNpcSearch(viewer, 'reader');
		await checkNpcEditor(viewer, false);
		await checkNpcAssignments(viewer, false);
		await checkMerchants(viewer, 'reader');
		await checkLoot(viewer, 'reader');
		await checkFactions(viewer, 'reader');
		await checkTasks(viewer, 'reader');
		await checkTradeskills(viewer, 'reader');
		await checkEvolutionDirectory(viewer, 'reader');
		await checkAuraDirectory(viewer, 'reader');
		await checkBotSpellLists(viewer, 'reader');
		await checkNpcSpellLists(viewer, 'reader');
		await checkSpawnEditor(viewer, 'reader');
		await checkSpawnStatus(viewer);
		await checkZoneMap(viewer, true);
		await checkItemIcons(viewer, true);
		await checkAssetViewer(viewer, true);
		await checkClientFiles(viewer, false);
		await viewer.close();
		{
			const chatPage = await ctx.newPage();
			try {
				const requests = [];
				chatPage.on('request', request => requests.push({ method: request.method(), url: new URL(request.url()) }));
				await chatPage.addInitScript(s => sessionStorage.setItem('hs-control.session', JSON.stringify(s)), {
					...session, admin: { ...session.admin, permissions: ['players.read', 'logs.read', 'admins.manage'] }
				});
				await chatPage.goto(BASE + '/#/chat');

				const chatMain = chatPage.locator('main');
				await chatMain.locator('tbody tr').filter({ hasText: 'Abandoned' })
					.getByRole('button', { name: 'Edit', exact: true }).click();
				await chatMain.getByLabel('Character search', { exact: true }).fill('Finch');
				await chatMain.getByRole('button', { name: 'Find owner', exact: true }).click();
				const useFinch = chatMain.getByRole('button', { name: 'Use Finch #41', exact: true });
				await useFinch.waitFor();

				ok('owner lookup without accounts.read uses GET chat mode=owners',
					requests.some(({ method, url }) => method === 'GET' && url.pathname.endsWith('/chat') &&
						url.searchParams.get('mode') === 'owners' && url.searchParams.get('q') === 'Finch'));
				ok('account name is hidden without accounts.read',
					!(await chatMain.textContent()).includes('Tidepool'));

				await useFinch.click();
				ok('selecting Finch fills Owner',
					await chatMain.getByLabel('Owner', { exact: true }).inputValue() === 'Finch');
				ok('owner-accounts is never requested',
					!requests.some(({ url }) => url.pathname.endsWith('/chat/owner-accounts')));
				const appOrigin = new URL(BASE).origin;
				const isTicket = ({ method, url }) =>
					method === 'POST' && url.origin === appOrigin && url.pathname === '/api/v1/auth/ws-ticket';
				for (let i = 0; i < 50 && !requests.some(isTicket); i++) await chatPage.waitForTimeout(100);
				ok('owner lookup and selection require the ws-ticket POST and send no other HTTP writes',
					requests.some(isTicket) &&
					requests.every(r => ['GET', 'HEAD', 'OPTIONS'].includes(r.method) || isTicket(r)));
			} finally {
				await chatPage.close();
			}
		}
		const balanceReader = await ctx.newPage();
		await balanceReader.addInitScript(s => sessionStorage.setItem('hs-control.session', JSON.stringify(s)), {
			...session, admin: {...session.admin, permissions: ['content.read', 'logs.read', 'players.read']}
		});
		await balanceReader.goto(BASE + '/#/content/alternate_currency/row?key=' + encodeURIComponent('{"id":"91"}'));
		await balanceReader.getByRole('region', { name: 'Adjustment history' }).getByText('Fixture award').waitFor();
		await balanceReader.getByRole('region', { name: 'Currency holders' }).getByText('Finch', { exact: true }).waitFor();
		ok('currency readers can inspect adjustment history without requesting changes',
			!await balanceReader.getByRole('button', { name: 'Adjust balance' }).count() &&
			!await balanceReader.getByRole('region', { name: 'Balance adjustment' }).count());
		await balanceReader.close();
		const eventReader = await ctx.newPage();
		await eventReader.addInitScript(s => sessionStorage.setItem('hs-control.session', JSON.stringify(s)), {
			...session, admin: {...session.admin, permissions: ['logs.read', 'players.read', 'cluster.read']}
		});
		await eventReader.goto(BASE + '/#/player-events');
		await eventReader.getByRole('button', { name: 'Event settings', exact: true }).click();
		await eventReader.waitForSelector('td:has-text("Loot item")');
		ok('event readers can inspect settings without editor actions',
			!await eventReader.locator('button:has-text("Edit #"), #event-enabled, #event-retention, #event-etl').count() &&
			(await eventReader.innerText('main')).includes('player_event_loot_items'));
		let staffRequests = 0;
		eventReader.on('request', req => {
			const url = new URL(req.url());
			if (url.pathname === '/api/v1/support' && url.searchParams.has('staff')) staffRequests++;
		});
		await eventReader.goto(BASE + '/#/support');
		await openPetition(eventReader, 'Finch');
		ok('support readers can inspect petition details without triage controls',
			(await eventReader.innerText('main')).includes('Missing quest credit') && staffRequests === 0 &&
			!await eventReader.getByRole('region', { name: 'Internal triage' }).count());
		await eventReader.goto(BASE + '/#/chat');
		await eventReader.waitForSelector('td:has-text("Guides")');
		ok('chat readers have no write controls or audit history',
			!await eventReader.locator('main').getByRole('button', { name: /^(New channel|Edit|Delete)$/ }).count() &&
			!await eventReader.locator('main summary').filter({ hasText: 'Record history' }).count());
		{
			await eventReader.goto(BASE + '/#/chat?q=Guides&filter=secured&record=2');
			const readerMain = eventReader.locator('main');
			const linked = readerMain.locator('tbody tr[aria-current="true"]').filter({ hasText: 'Guides' });
			await linked.waitFor();
			ok('chat readers see the linked row without management controls',
				await linked.count() === 1 &&
				!await readerMain.getByRole('button', { name: /^(New channel|Edit|Delete)$/ }).count() &&
				!await readerMain.getByRole('columnheader', { name: 'Actions', exact: true }).count() &&
				!await readerMain.getByLabel('Minimum status', { exact: true }).count() &&
				!await readerMain.locator('summary').filter({ hasText: 'Record history' }).count());
		}
		await checkStorage(eventReader);
		await page.goto(BASE + '/#/storage');
		await page.getByRole('button', { name: 'Mercenary directory', exact: true }).click();
		await page.getByRole('button', { name: 'Alder #81', exact: true }).click();
		await page.locator('main summary').filter({ hasText: 'Cedar ward' }).click();
		const spellLink = page.getByRole('link', { name: 'Open spell #6501', exact: true });
		ok('mercenary directory links resolved spells for content readers',
			await spellLink.getAttribute('href') === '#/content/spells_new/row?key=' + encodeURIComponent(JSON.stringify({ id: '6501' })));
		await checkMercenaryHistory(page);
		await checkMercenaryCreate(page);
		await page.getByRole('button', { name: 'Alder #81', exact: true }).click();
		await checkMercenaryMove(page);
		await page.getByRole('button', { name: 'Alder #81', exact: true }).click();
		await checkMercenaryBuffs(page);
		await page.getByRole('button', { name: 'Alder #81', exact: true }).click();
		await checkMercenaryEdit(page);
		await page.getByRole('button', { name: 'Alder #81', exact: true }).click();
		await checkMercenaryCopy(page);
		await page.getByRole('button', { name: 'Alder #81', exact: true }).click();
		await checkMercenaryDeadline(page);
		await page.getByRole('button', { name: 'Alder #81', exact: true }).click();
		await checkMercenaryStatus(page);
		await page.getByRole('button', { name: 'Alder #81', exact: true }).click();
		await checkMercenaryDelete(page, true);
		await page.getByRole('button', { name: 'Alder #81', exact: true }).click();
		await checkMercenaryDelete(page);
		let stateRequests = 0;
		eventReader.on('request', req => { if (req.url().includes('/api/v1/quest-state')) stateRequests++; });
		await eventReader.goto(BASE + '/#/quest-state');
		await eventReader.waitForSelector('main:has-text("requires quests.edit, logs.read and players.read")');
		ok('player and log readers need quest edit permission before viewing quest state',
			!stateRequests && !await eventReader.locator('nav a[href="#/quest-state"]').count());
		let configurationRequests = 0;
		eventReader.on('request', req => {
			if (['/api/v1/configuration', '/api/v1/webhooks'].includes(new URL(req.url()).pathname)) configurationRequests++;
		});
		await eventReader.goto(BASE + '/#/configuration');
		await eventReader.waitForSelector('main:has-text("requires admins.manage and logs.read")');
		ok('log readers need admin management permission to inspect configuration and webhooks',
			!configurationRequests && !await eventReader.locator('nav a[href="#/configuration"]').count());
		await checkCrashes(eventReader, 'reader');
		await eventReader.close();
		const limited = await ctx.newPage();
		await limited.addInitScript(s => sessionStorage.setItem('hs-control.session', JSON.stringify(s)), {
			...session, admin: {...session.admin, permissions: ['status.read', 'logs.read']}
		});
		let clusterRequests = 0;
		limited.on('request', req => { if (req.url().includes('/api/v1/cluster')) clusterRequests++; });
		await limited.goto(BASE + '/#/status');
		await limited.getByRole('region', { name: 'Zone servers' }).waitFor();
		await limited.getByRole('region', {name:'World lock'}).getByText('Unlocked',{exact:true}).waitFor();
		ok('status reader cannot change world admission', !await limited.locator('#world-lock-reason').count());
		ok('status reader cannot request optional players or process data',
			!await limited.getByLabel('Show players').count() && !await limited.getByLabel('Show processes').count());
		await limited.goto(BASE + '/#/live');
		await limited.waitForSelector('main:has-text("Live ops requires cluster.read")');
		ok('Live ops direct links respect cluster.read', !clusterRequests && !await limited.locator('nav a:has-text("Live ops")').count());
		let flagRequests = 0;
		limited.on('request', req => { if (req.url().includes('/api/v1/flags')) flagRequests++; });
		await limited.goto(BASE + '/#/flags');
		await limited.waitForSelector('main:has-text("requires content.read")');
		ok('content flag direct link requires content read access', !flagRequests);
		let toolRequests = 0;
		limited.on('request', req => {
			if (/\/api\/v1\/(content\/tables|expansion-stats)/.test(req.url())) toolRequests++;
		});
		await limited.goto(BASE + '/#/tools');
		await limited.waitForSelector('main:has-text("requires content.read")');
		ok('tools direct link without content.read makes no schema or count requests',
			!toolRequests && !await limited.locator('nav a[href="#/tools"]').count());
		let eventRequests = 0;
		limited.on('request', req => { if (req.url().includes('/api/v1/player-events')) eventRequests++; });
		await limited.goto(BASE + '/#/logs');
		await limited.waitForSelector('td:text-is("restart")');
		ok('process log access alone hides player event navigation', !await limited.locator('a[href="#/player-events"]').count());
		await limited.click('summary:has-text("Log categories")');
		const savedCategory = limited.locator('details tr:has-text("Zone transfers")');
		await savedCategory.waitFor();
		const levels = await savedCategory.innerText();
		ok('logs.read can inspect saved category levels without changing them',
			['Off', 'Detail', 'General'].every(level => levels.includes(level)) &&
			!await limited.getByRole('button', { name: /Edit category|Save category/ }).count());
		await limited.goto(BASE + '/#/player-events');
		await limited.waitForSelector('main:has-text("requires logs.read and players.read")');
		ok('direct link without player permission never reads player events', !eventRequests);
		let supportRequests = 0;
		limited.on('request', req => { if (req.url().includes('/api/v1/support')) supportRequests++; });
		await limited.goto(BASE + '/#/support');
		await limited.waitForSelector('main:has-text("requires logs.read and players.read")');
		ok('support requires player and log permissions before reading petitions',
			!supportRequests && !await limited.locator('nav a[href="#/support"]').count());
		let chatRequests = 0;
		limited.on('request', req => { if (req.url().includes('/api/v1/chat')) chatRequests++; });
		await limited.goto(BASE + '/#/chat');
		await limited.waitForSelector('main:has-text("requires logs.read and players.read")');
		ok('chat requires player and log permissions before reading channels',
			!chatRequests && !await limited.locator('nav a[href="#/chat"]').count());
		let storageRequests = 0;
		limited.on('request', req => { if (req.url().includes('/api/v1/storage')) storageRequests++; });
		await limited.goto(BASE + '/#/storage');
		await limited.waitForSelector('main:has-text("requires logs.read and players.read")');
		ok('storage requires player and log permissions before lookup',
			!storageRequests && !await limited.locator('nav a[href="#/storage"]').count() && !await limited.getByLabel('Character name or ID').count());
		await limited.goto(BASE + '/#/quest-api');
		await limited.waitForSelector('main:has-text("requires quests.read")');
		ok('quest API requires quest read access', !await limited.locator('nav a[href="#/quest-api"]').count() &&
			!await limited.getByLabel('API search').count());
		await checkNpcSearch(limited, 'denied');
		await checkMerchants(limited, 'denied');
		await checkLoot(limited, 'denied');
		await checkFactions(limited, 'denied');
		await checkTasks(limited, 'denied');
		await checkTradeskills(limited, 'denied');
		await checkEvolutionDirectory(limited, 'denied');
		await checkAuraDirectory(limited, 'denied');
		await checkBotSpellLists(limited, 'denied');
		await checkNpcSpellLists(limited, 'denied');
		await checkSpawnEditor(limited, 'denied');
		await checkZoneMap(limited, false);
		await checkItemIcons(limited, false);
		await checkAssetViewer(limited, false);
		await checkCrashes(limited, 'denied');
		await limited.close();
		await checkSupport(page, () => { cancelNext = true; });
		await checkChat(page, () => { cancelNext = true; });
		// Playwright's clock affects every page in its browser context.
		const timed = await browser.newContext();
		try {
			await checkQuestLifetime(timed, session);
		} finally {
			await timed.close();
		}
		await checkQuestState(page);
		await checkConfiguration(page);
		await checkCrashes(page, 'manager');
		await checkClientFiles(page, true);
		await checkNpcSearch(page, 'editor');
		await checkQuestApi(page);
		// Quests
		await page.click('nav a:has-text("Quests")');
		await page.click('button:has-text("qeynos")'); await page.waitForSelector('main >> text=Captain_Tillin.lua');
		await shot('quests');
		ok('Quests list renders', true);
		await page.goto(BASE + '/#/quests/edit?path=' + encodeURIComponent('qeynos/Captain_Tillin.lua'));
		await page.waitForSelector('.cm-editor');
		ok('CodeMirror editor mounts under CSP', await page.locator('.cm-content').count() === 1);
		const styled = await page.locator('.cm-editor').first().evaluate((e) => getComputedStyle(e).display);
		ok('CodeMirror styles applied (style-mod under CSP)', styled === 'flex', `display=${styled}`);
		await page.click('.cm-content');
		await page.keyboard.press('Control+End');
		await page.keyboard.type('bad stuff\n');
		await page.waitForSelector('main >> text=unexpected symbol', { timeout: 4000 * waitScale });
		ok('debounced check shows a problem', true);
		await shot('quest-problem');
		await page.keyboard.press('Control+z');
		await page.keyboard.press('Control+z');
		await page.keyboard.press('Control+End');
		await page.keyboard.type('-- edited\n');
		await page.waitForTimeout(900);
		await page.click('button:has-text("Save to draft")');
		await page.waitForSelector('main >> text=Use my side', { timeout: 5000 * waitScale });
		ok('409 opens the merge view', await page.locator('.cm-mergeView, .cm-merge-a, .cm-merge-b').count() > 0);
		await shot('merge');
		await page.click('button:has-text("Use my side")');
		await page.click('button:has-text("Save to draft")');
		await page.waitForSelector('main >> text=Saved to draft change set #10');
		ok('save after merge goes to draft', true);
		await page.click('button:has-text("Test")');
		await page.waitForSelector('main >> text=test output line', { timeout: 5000 * waitScale });
		ok('test job output streams over the socket', true);
		await page.click('button:has-text("History")');
		await page.waitForSelector('main >> text=Restore this version');
		ok('history lists versions with restore', true);
		await shot('quest-history');
		// Change sets
		await page.click('nav a:has-text("Change sets")');
		await page.waitForSelector('a:has-text("#9")'); ok('change set list renders', true);
		await page.goto(BASE + '/#/changesets/9');
		await page.waitForSelector('button:has-text("Approve and publish")');
		ok('submitted set offers approve / approve and publish / reject to an owner', await page.locator('button:has-text("Reject")').count() === 1);
		await page.fill('input[placeholder^="note"]', 'needs a check');
		await page.click('button:has-text("Reject")');
		await page.waitForSelector('main >> text=Rejected.');
		ok('reject with a note', true);
		await shot('changeset');
		// Content (slice M8)
		await page.click('nav a:has-text("Content")');
		await page.waitForSelector('a:has-text("npc_types")');
		const contentText = await page.textContent('main');
		ok('Content lists the tables by section, spells flagged', /NPCs/.test(contentText) && /affects running buffs/.test(contentText));
		await page.click('a:has-text("npc_types")');
		await page.fill('input[aria-label=search]', 'guard');
		await page.click('button:has-text("Search")');
		await page.click('a:has-text("id=7")');
		await page.waitForSelector('#f-level');
		const legends = await page.locator('legend').allTextContents();
		ok('the row form is grouped by the descriptor', ['Key', 'Name and search', 'References', 'Columns', 'Kept by the server'].every((l) => legends.includes(l)), legends.join(','));
		ok('a reference is a link to its row', (await page.getAttribute('a.ref', 'href')) === '#/content/loottable/row?key=%7B%22id%22%3A%2255%22%7D');
		ok('rows referring to it are listed', /spawnentry\.npcID = 7/.test(await page.textContent('main')));
		ok('the key and server columns are read-only', (await page.isDisabled('#f-id')) && (await page.isDisabled('#f-updated')));
		await page.fill('#f-level', '300');
		await page.waitForSelector('main >> text=300 is above 255');
		ok('a column is checked as you type and Save waits', await page.isDisabled('button:has-text("Save to a new draft")'));
		await page.fill('#f-level', '12');
		await page.click('button:has-text("Save to a new draft")');
		await page.waitForSelector('main >> text=(a new draft)');
		// The header fetches the new draft independently after the editor saves.
		await page.locator('select[aria-label="current draft"] option[value="11"]').waitFor({ state: 'attached' });
		const draft = await page.$eval('select[aria-label="current draft"]', (e) => e.value);
		ok('the new draft becomes the current one in the header', draft === '11', `draft=${draft}`);
		await shot('row');
		const publishedNpc = page.waitForResponse(r => r.url().endsWith('/api/v1/changesets/11') && r.request().method() === 'GET');
		await page.goto(BASE + '/#/changesets/11');
		await page.waitForSelector('[data-testid=row-diff]');
		const npcColumnCount = Object.keys((await (await publishedNpc).json()).rows.find(row => row.table === 'npc_types').before).length;
		const diffText = await page.textContent('[data-testid=cs-row]');
		ok('the diff view shows the changed column', /level/.test(diffText) && /12/.test(diffText) && diffText.includes('1 of ' + npcColumnCount + ' columns changed'), diffText.replace(/\s+/g, ' ').slice(0, 120));
		await page.click('button:has-text("Validate")');
		await page.waitForSelector('button:has-text("Compare with the row now")');
		ok('a conflict at validate marks the row', await page.locator('.panel.conflict').count() === 1);
		await page.click('button:has-text("Compare with the row now")');
		await page.waitForSelector('button:has-text("Take theirs, reapply mine")');
		ok('the conflict shows theirs beside mine', /a_guard_v2/.test(await page.textContent('[data-testid=conflict]')));
		await shot('conflict');
		await page.click('button:has-text("Take theirs, reapply mine")');
		await page.waitForSelector('main >> text=Rebased on the row as it is now');
		log = await (await fetch(BASE + '/__log')).json();
		const reb = log.find((l) => l.startsWith('REBASE '));
		const rebBody = reb ? JSON.parse(reb.slice(7)) : {};
		ok('the rebase put keeps mine and takes theirs', rebBody.rebase === true && rebBody.row?.level === '12' && rebBody.row?.name === 'a_guard_v2' && rebBody.row?.runspeed === '1.5' && !('updated' in (rebBody.row ?? {})), reb ?? 'no rebase put');
		await page.click('button:has-text("Validate")');
		await page.waitForSelector('main >> text=Validation (passed)');
		await page.click('button.primary:has-text("Publish")');
		await page.waitForSelector('[data-testid=cs-state]:has-text("published")');
		ok('the owner publishes their own change set directly', true);
		// Policy
		await page.click('nav a:has-text("Policy")');
		await page.waitForSelector('main >> text=[qol]');
		await page.fill('input[aria-label="value of qol.npc_level"]', 'off');
		await page.locator('tr:has-text("npc_level") button:has-text("Save")').click();
		await page.waitForSelector('main >> text=qol.npc_level saved to change set #12');
		await page.waitForFunction(() => document.querySelector('main')?.textContent.includes('+ npc_level = off'));
		const polText = await page.textContent('main');
		ok('a policy edit goes into a new draft and shows after', /With the draft/.test(polText) && /\+ npc_level = off/.test(polText), '');
		await page.fill('input[aria-label="new key section"]', 'qol');
		await page.fill('input[aria-label="new key name"]', 'extra_thing');
		await page.fill('input[aria-label="new key value"]', 'x');
		await page.click('button:has-text("Add to the draft")');
		await page.waitForSelector('main >> text=is not a key Hailstone knows');
		ok('an unknown key is saved with a warning', true);
		await shot('policy');
		// spells: running buffs
		await page.goto(BASE + '/#/content/spells_new/row?key=' + encodeURIComponent('{"id":"3"}'));
		await page.waitForSelector('[data-testid=buff-note]');
		ok('a spell row says it affects running buffs', true);
		await checkClientImport(page, true);
		// Admins
		await page.click('nav a:has-text("Admins")');
		await page.waitForSelector('td:has-text("dev1")');
		await page.fill('input[aria-label="new account name"]', 'walk_dev');
		await page.click('button:has-text("New account")');
		await page.waitForSelector('main >> text=Tmp-walk-123');
		ok('a new account shows its temporary password once', true);
		await page.selectOption('select[aria-label="role of dev1"]', 'read_only');
		await page.waitForSelector('main >> text=dev1 is now read_only');
		ok('an owner changes a role', true);
		ok('your own account is not managed here', /your own account/.test(await page.textContent('tr:has-text("owner1")')));
		await shot('admins');
		// Quest data (slice M9)
		await page.click('nav a:has-text("Quest data")');
		await page.waitForSelector('a:has-text("qeynos/Captain_Tillin")');
		const qcells = await page.locator('tr:has-text("Captain_Tillin") td').allTextContents();
		ok('Quest data lists the quests with their rule counts', qcells[2] === '1' && qcells[3] === '2', qcells.join('|'));
		await page.fill('input[aria-label="new quest name"]', 'Bad Name');
		ok('a bad new quest name is refused before the editor', await page.isDisabled('button:has-text("New quest")'));
		await page.click('a:has-text("qeynos/Captain_Tillin")');
		await page.waitForSelector('legend:has-text("Say rule 1")');
		await shot('questdata-open');
		const reply = page.locator('#say-rule-0 textarea[aria-label=reply]');
		await reply.fill('Hail, {name}! (GUI M9) Ask me about the {link:m9 topic}.');
		await page.waitForSelector('#say-rule-0 >> text=[m9 topic] matches no say rule (a dead link)');
		ok('a link no rule answers is a dead link', true);
		const counter = await page.textContent('#say-rule-0 [data-testid=byte-counter]');
		ok('the byte counter counts tokens at their longest', /^\d+ \/ 999 bytes \(tokens at their longest; \d+ as written\)/.test(counter.trim()), counter.trim());
		ok('the preview shows the saylink', (await page.textContent('#say-rule-0 .preview .saylink')) === '[m9 topic]');
		await page.click('button:has-text("Add say rule")');
		await page.waitForSelector('#say-rule-1');
		await page.fill('#say-rule-1 input[aria-label="add keyword"]', 'm9 topic');
		await page.press('#say-rule-1 input[aria-label="add keyword"]', 'Enter');
		await page.locator('#say-rule-1 select[aria-label="action kind"]').selectOption('say');
		await page.locator('#say-rule-1 button:has-text("Add action")').click();
		await page.locator('#say-rule-1 textarea[aria-label=reply]').fill('GUI M9 topic answer.');
		await page.waitForFunction(() => !/dead link/.test(document.querySelector('#say-rule-0')?.textContent ?? ''));
		ok('the new rule answers the link: no dead link left', /Linked from: rule 1/.test(await page.textContent('#say-rule-1')));
		await page.click('nav.tabs button:has-text("Links")');
		ok('the Links tab shows rule 1 leading to rule 2', /rule 2/.test(await page.textContent('main')));
		await page.click('nav.tabs button:has-text("JSON")');
		const jt = await page.inputValue('textarea[aria-label="quest JSON"]');
		ok('the JSON tab holds the canonical document', jt.includes('\t\t\t"keywords": [{"match": "contains", "text": "m9 topic"}],') && jt.includes('{"kind": "say", "form": "quest_say", "text": "GUI M9 topic answer."}'), jt.split('\n').filter((l) => /m9|M9/.test(l)).join(' / '));
		await page.click('nav.tabs button:has-text("Conversation")');
		await page.waitForSelector('[data-testid=server-check]');
		await shot('questdata-edit');
		await page.click('button:has-text("Save to draft")');
		await page.waitForSelector('button:has-text("Keep mine, based on theirs")');
		ok('a save on a stale base shows theirs against mine', /changed meanwhile by dev1/.test(await page.textContent('.panel.conflict')));
		await shot('questdata-conflict');
		await page.click('button:has-text("Keep mine, based on theirs")');
		await page.waitForSelector('main >> text=Saved to change set');
		log = await (await fetch(BASE + '/__log')).json();
		const qput = log.filter((l) => l.startsWith('PUTROW ') && l.includes(' hs_quest ')).pop() ?? '';
		ok('the quest is put as one hs_quest row with its document', /"document":"\{\\n\\t\\"format\\": 1/.test(qput) && /GUI M9 topic answer/.test(qput) && log.some((l) => l.startsWith('PUT409 ')), qput.slice(0, 120));
		await page.click('button.primary:has-text("Save and publish")');
		await page.waitForSelector('main >> text=Published as content version');
		const published = await (await fetch(BASE + '/__log')).json();
		ok('the owner saves and publishes the quest', published.some((l) => /^POST \/api\/v1\/changesets\/\d+\/publish/.test(l)));
		ok('the page reads the published quest back', /GUI M9/.test(await page.inputValue('#say-rule-0 textarea[aria-label=reply]')));
		await shot('questdata-published');
		// Shared emotes and zero-valued delivery filters.
		await checkEmoteGroups(page);
		await page.selectOption('#f-event_', '8');
		await page.selectOption('#f-type', '3');
		await page.fill('#f-text', 'é'.repeat(258));
		ok('emote byte limit blocks oversized text', await page.isDisabled('button:has-text("Save to")'));
		await page.fill('#f-text', '100% ready, $name');
		const savedEmote = page.waitForRequest((req) => req.method() === 'PUT' && req.url().endsWith('/rows'));
		await page.click('button:has-text("Save to")');
		const emoteBody = (await savedEmote).postDataJSON();
		ok('emote edit goes into a draft with numeric codes', emoteBody.table === 'npc_emotes' && emoteBody.row.event_ === '8' && emoteBody.row.type === '3' && emoteBody.row.text === '100% ready, $name');
		await page.waitForSelector('main >> text=/Saved|added to/i');
		await shot('emote');
		await checkEmoteIds(page);
		await page.goto(BASE + '/#/content/bot_spells_entries?npc_spells_id=3002&type=1');
		await page.waitForSelector('td:has-text("Regular Heal")');
		ok('class list shows spell name and levels', (await page.textContent('main tbody')).includes('Control Test Spell') && (await page.textContent('main tbody')).includes('1–255'));
		await page.click('a:has-text("Open list header")');
		await page.waitForSelector('a:has-text("View bot spells")');
		ok('class header can be edited', await page.inputValue('#f-name') === 'Cleric');
		await page.click('a:has-text("View bot spells")');
		await page.waitForSelector('td:has-text("Regular Heal")');
		await page.selectOption('[aria-label="Spell type"]', '0');
		await page.click('button:has-text("Search")');
		await page.waitForSelector('td:has-text("No rows")');
		await page.click('button:has-text("New row")');
		await page.waitForSelector('#f-npc_spells_id');
		ok('new entry preserves list and nuke type zero', await page.inputValue('#f-npc_spells_id') === '3002' && await page.inputValue('#f-type') === '0');
		await page.fill('#f-id', '12');
		await page.fill('[aria-label="Spell name or ID"]', 'Control');
		await page.click('button:has-text("Find spell")');
		await page.click('button:has-text("Control Test Spell (#3)")');
		await page.fill('#f-minlevel', '10');
		await page.fill('#f-maxlevel', '9');
		ok('invalid level range blocks bot draft', await page.isDisabled('button:has-text("Save to")'));
		await page.fill('#f-maxlevel', '50');
		ok('depart and discipline commands are selectable', await page.locator('#f-type option[value="100"], #f-type option[value="201"], #f-type option[value="202"]').count() === 3);
		await page.selectOption('#f-type', '101');
		const saveBot = page.waitForRequest((req) => req.method() === 'PUT' && req.url().endsWith('/rows'));
		await page.click('button:has-text("Save to")');
		const bot = (await saveBot).postDataJSON();
		ok('spell picker and commanded type save numeric values', bot.table === 'bot_spells_entries' && bot.row.spell_id === '3' && bot.row.type === '101');
		await page.waitForSelector('main >> text=/inserts this row/');
		await page.click('a:has-text("Open list header")');
		await page.click('summary:has-text("Preview bot spells")');
		await page.waitForSelector('td:has-text("Inherited")');
		ok('class preview overlays the draft and keeps inherited spells', (await page.textContent('main details')).includes('Lull') && (await page.textContent('main details')).includes('Regular Heal'));
		await shot('bot');
		await checkBotSpellLists(page, 'editor');
		await checkNpcSpellLists(page, 'editor');
		await checkSpawnEditor(page, 'editor');
		await checkSpawnStatus(page, () => { cancelNext = true; });
		await checkNpcBatch(page);
		await checkNpcEditor(page, true);
		await checkNpcAssignments(page, true);
		await checkMerchants(page, 'editor', () => { cancelNext = true; });
		await checkLoot(page, 'editor', () => { cancelNext = true; });
		await checkFactions(page, 'editor', () => { cancelNext = true; });
		await checkTasks(page, 'editor', () => { cancelNext = true; });
		await page.goto(BASE + '/#/content/tradeskill_recipe?tradeskill=60');
		await page.waitForSelector('a:has-text("id=8")');
		ok('recipes display the named skill', (await page.textContent('main tbody')).includes('Baking'));
		await page.click('a:has-text("id=8")');
		await page.waitForSelector('td:has-text("Type 15")');
		ok('recipe lists the world container and ingredients', (await page.textContent('main')).includes('Component × 2'));
		await page.selectOption('#f-quest', '1');
		ok('unsaved recipe edits block navigation to new entries', await page.locator('a:has-text("Add salvage")').count() === 0);
		await page.selectOption('#f-quest', '0');
		await page.click('a:has-text("Add salvage")');
		await page.waitForSelector('#f-recipe_id');
		ok('role shortcut carries the recipe ID and quantity', await page.inputValue('#f-recipe_id') === '8' && await page.inputValue('#f-salvagecount') === '1');
		await page.fill('#f-id', '4');
		await page.fill('input[aria-label="Item name or ID"]', 'Flour');
		await page.click('button:has-text("Find item")');
		await page.click('button:has-text("Flour (#501)")');
		ok('selecting a recipe item fills its ID', await page.inputValue('#f-item_id') === '501');
		await page.click('button:has-text("Save to")');
		await page.waitForSelector('main >> text=/inserts this row/');
		await page.click('a:has-text("Open recipe #8")');
		await page.waitForSelector('td:has-text("Salvage × 1")');
		ok('recipe preview includes draft salvage and keeps published ingredients', (await page.textContent('main')).includes('Component × 2'));
		await shot('recipe');
		await checkTradeskills(page, 'editor', () => { cancelNext = true; });
		await page.goto(BASE + '/#/content/alternate_currency?q=Token');
		await page.waitForSelector('td:has-text("Token")');
		await page.click('a:has-text("id=91")');
		await page.waitForSelector('#f-item_id');
		ok('currency definitions are read-only and show NPC and task usage links',
			await page.isDisabled('#f-item_id') && await page.locator('button:has-text("Save to")').count() === 0 &&
			await page.locator('a[href*="alt_currency_id=91"],a[href*="reward_point_type=91"]').count() === 2);
		await checkCurrencyHolders(page, true);
		await checkCurrencyAdjustment(page, () => { cancelNext = true; });
		// Stage IDs are independent of level, evolution ID and item ID.
		const evolutionURL = BASE + '/#/content/items_evolving_details';
		const chain = page.getByRole('region', { name: 'Evolution chain' });
		const stageWrite = async (label = 'Save to') => {
			const write = page.waitForRequest(req => req.method() === 'PUT' && req.url().endsWith('/rows'));
			await page.click('button:has-text("' + label + '")');
			return (await write).postDataJSON();
		};
		await page.goto(BASE + '/#/content/items?q=Ash');
		await page.click('a:has-text("id=601")');
		await chain.getByText(/Ember Ring/).first().waitFor();
		const stages = await chain.innerText();
		ok('item preview orders the selected chain by level, excluding unrelated stages',
			stages.includes('Ash Ring') && stages.indexOf('Ash Ring') < stages.indexOf('Ember Ring') && !stages.includes('Ice Band'));
		await page.locator('details:has(#f-evomax) > summary').click();
		await page.fill('#f-evomax', '3');
		const mismatch = chain.getByText(/Maximum level 3 differs from the (draft|published) chain \(2\)/);
		await mismatch.waitFor();
		ok('item preview warns about a mismatched maximum level', await mismatch.isVisible());
		await page.fill('#f-evomax', '2');
		await mismatch.waitFor({state: 'hidden'});
		await chain.getByRole('link', { name: 'Browse chain #61' }).click();
		await page.waitForSelector('a:has-text("id=82")');
		ok('item links to the matching evolution', await page.inputValue('[aria-label="Evolution ID"]') === '61' &&
			!await page.locator('a:has-text("id=83")').count());
		await page.fill('[aria-label="Evolution ID"]', '');
		await button('Search').click();
		await page.waitForSelector('a:has-text("id=83")');
		await page.fill('[aria-label="Evolution ID"]', '61');
		await page.selectOption('[aria-label="Evolution type"]', '1');
		await button('Search').click();
		await page.waitForSelector('a:has-text("id=83")', { state: 'detached' });
		await page.waitForSelector('a:has-text("id=82")');
		const stageList = await page.innerText('main tbody');
		ok('evolution ID and type filters select the matching item',
			stageList.includes('Ash Ring') && !stageList.includes('Ember Ring') && !stageList.includes('Ice Band'));
		await page.click('a:has-text("id=82")');
		await chain.getByText(/Ember Ring/).first().waitFor();
		ok('stage editor reads the experience subtype', await page.inputValue('#f-sub_type') === '2');
		await page.selectOption('#f-sub_type', '3');
		await page.fill('#f-required_amount', '20000');
		const stageEdit = await stageWrite();
		ok('stage update uses the original detail key and version', stageEdit.table === 'items_evolving_details' &&
			stageEdit.op === 'update' && stageEdit.key.id === '82' && !!stageEdit.base_hash &&
			stageEdit.row.sub_type === '3' && stageEdit.row.required_amount === '20000');
		await page.waitForSelector('main >> text=/changes this row/');
		await shot('evolving-items');
		await page.getByRole('link', { name: 'Add stage', exact: true }).click();
		await page.waitForSelector('#f-id:enabled');
		ok('add stage carries the evolution ID and advances the level',
			await page.inputValue('#f-item_evo_id') === '61' && await page.inputValue('#f-item_evolve_level') === '3');
		await page.fill('#f-id', '84');
		await page.fill('[aria-label="Item name or ID"]', 'Flame');
		await button('Find item').click();
		await button('Flame Ring (#603)').click();
		await page.selectOption('#f-type', '4');
		await page.fill('#f-required_amount', '40');
		await page.fill('#f-sub_type', '1.1');
		ok('duplicate zone IDs block a stage draft', await page.isDisabled('button:has-text("Save to")'));
		await page.selectOption('#f-type', '3');
		await page.fill('#f-sub_type', '65535');
		await page.fill('[aria-label="Search races"]', 'Human');
		await page.getByTestId('race-1').check();
		ok('named race selection preserves unlisted IDs', (await page.inputValue('#f-sub_type')).split('.').includes('65535') &&
			await page.getByTestId('evolution-selection').innerText().then(text => text.includes('Human')));
		await page.selectOption('#f-type', '4');
		await page.fill('#f-sub_type', '1');
		await page.fill('[aria-label="Search zones"]', 'North');
		await page.getByTestId('zone-2').check();
		ok('zone selection appends the chosen ID', await page.inputValue('#f-sub_type') === '1.2');
		const stageAdd = await stageWrite();
		ok('stage insertion preserves item selection and zone list', stageAdd.op === 'insert' && stageAdd.key.id === '84' &&
			stageAdd.row.item_id === '603' && stageAdd.row.type === '4' && stageAdd.row.sub_type === '1.2' &&
			stageAdd.row.item_evo_id === '61' && stageAdd.row.item_evolve_level === '3');
		await page.waitForSelector('main >> text=/inserts this row/');
		await chain.getByRole('link', { name: 'Level 3' }).waitFor();
		ok('chain preview combines new and edited stages with existing levels',
			await chain.locator('tbody tr').count() === 3 && await chain.locator('tbody tr:has-text("(draft)")').count() === 2);
		await page.goto(evolutionURL + '?q=Ice');
		await page.click('a:has-text("id=83")');
		const stageDelete = await stageWrite('Delete in the draft');
		ok('deleting a stage drafts a versioned detail removal without deleting its item',
			stageDelete.table === 'items_evolving_details' && stageDelete.op === 'delete' && stageDelete.key.id === '83' && !!stageDelete.base_hash);
		await page.waitForSelector('main >> text=/deletes this row/');
		await page.goto(evolutionURL + '?item_evo_id=63');
		await button('New row').click();
		await page.fill('#f-id', '85');
		await page.fill('#f-item_id', '605');
		await page.fill('#f-required_amount', '100');
		const firstStage = await stageWrite();
		ok('new chain begins at level one under the chosen evolution ID', firstStage.op === 'insert' &&
			firstStage.row.item_evo_id === '63' && firstStage.row.item_evolve_level === '1' && firstStage.row.item_id === '605');
		await page.waitForSelector('main >> text=/inserts this row/');
		await checkEvolutionDirectory(page, 'editor');
		await checkContentStrings(page);
		// The aura spell is the row key. Its effect spell and NPC are independent references.
		await page.goto(BASE + '/#/content/auras');
		await page.waitForSelector('a:has-text("type=21")');
		await page.selectOption('[aria-label="Aura type filter"]', '0');
		await page.click('button:has-text("Search")');
		await page.waitForSelector('a:has-text("type=21")', { state: 'detached' });
		await page.waitForSelector('a:has-text("type=20")');
		ok('aura filter preserves zero and excludes the trap', await page.locator('main tbody tr').count() === 1);
		const auraList = await page.locator('main tbody').innerText();
		ok('aura list resolves effect and NPC names', auraList.includes('Hidden trap (#21)') && auraList.includes('a_guard_v2 (#7)'), auraList);
		await page.click('a:has-text("type=20")');
		await page.waitForSelector('#f-aura_type');
		await checkAuraIcons(page);
		await page.selectOption('#f-aura_type', '3');
		await page.selectOption('#f-spawn_type', '1');
		await page.selectOption('#f-movement', '1');
		const auraPreview = await page.textContent('[aria-label="Aura preview"]');
		ok('aura preview reflects behavior, units and icon fallback',
			['Totem', 'Radius 25 units', 'Lifetime 60 s', 'Cast interval 5 s', 'Effect spell icon'].every((text) => auraPreview.includes(text)));
		await page.fill('#f-cast_time', '-2');
		ok('invalid aura cast interval blocks draft edits', await page.isDisabled('button:has-text("Save to")'));
		await page.fill('#f-cast_time', '5');
		await page.fill('[aria-label="Effect spell name or ID"]', 'Control');
		await page.click('button:has-text("Find effect spell")');
		await page.click('button:has-text("Control Test Spell (#3)")');
		await page.locator('main').getByText(/Effect spell icon #703/).first().waitFor();
		ok('effect picker preserves the aura key', await page.inputValue('#f-spell_id') === '3' &&
			await page.inputValue('#f-type') === '20' && await page.isDisabled('#f-type'));
		await shot('aura');
		const saveAura = page.waitForRequest((req) => req.method() === 'PUT' && req.url().endsWith('/rows'));
		await page.click('button:has-text("Save to")');
		const aura = (await saveAura).postDataJSON();
		ok('aura draft uses the type key and numeric behavior codes', aura.table === 'auras' && aura.key.type === '20' &&
			aura.row.aura_type === '3' && aura.row.spawn_type === '1' && aura.row.movement === '1' && aura.row.spell_id === '3');
		await page.waitForSelector('main >> text=/Saved|added to/i');
		await page.goto(BASE + '/#/content/auras/row?new=1&aura_type=0');
		await page.fill('[aria-label="Aura spell name or ID"]', 'New aura');
		await page.click('button:has-text("Find aura spell")');
		await page.click('button:has-text("New aura (#22)")');
		await page.fill('[aria-label="NPC name or ID"]', 'guard');
		await page.click('button:has-text("Find npc")');
		await page.click('button:has-text("guard"):has-text("(#7)")');
		ok('new aura picks separate casting spell and NPC IDs and keeps zero type',
			await page.inputValue('#f-type') === '22' && await page.inputValue('#f-npc_type') === '7' && await page.inputValue('#f-aura_type') === '0');
		// Titles and flags write immediately. Check original values and reasons on the wire.
		await checkTitleDirectory(page, true, () => { cancelNext = true; });
		await button('Open #41').click();
		await button('Revoke #11').waitFor();
		ok('title preview includes the prefix, character and suffix', /Scout\s+Player\s+of Frost/.test(await page.innerText('main')));
		await page.fill('[aria-label="Find character"]', 'Wren');
		await button('Search characters').click();
		await button('Use Wren (#12) for grant').click();
		ok('title grant picker needs an audit reason', await page.inputValue('#grant-character') === '12' && await button('Grant set').isDisabled());
		await page.fill('#grant-reason', 'Test title award');
		const grant = await submitAction('titles', 'Grant set');
		await button('Revoke #12').waitFor();
		ok('grant uses the selected character and set', grant.action === 'grant' && grant.set === 6 && grant.char_id === 12 && grant.reason === 'Test title award');
		await shot('titles');
		await page.fill('#grant-reason', 'Test title removal');
		const revoke = await submitAction('titles', 'Revoke #12');
		await button('Revoke #12').waitFor({ state: 'hidden' });
		ok('revoke only removes the chosen assignment', revoke.action === 'revoke' && revoke.set === 6 && revoke.char_id === 12 && await button('Revoke #11').isVisible());
		await page.fill('#f-prefix', 'Ranger');
		ok('title edits require their own reason', await button('Save title').isDisabled());
		await page.fill('#definition-reason', 'Rename test title');
		const titleEdit = await submitAction('titles', 'Save title');
		await page.waitForSelector('td:has-text("Ranger")');
		ok('title save supplies the original row', titleEdit.action === 'save' && titleEdit.before.prefix === 'Scout' &&
			titleEdit.row.id === '41' && titleEdit.row.prefix === 'Ranger' && titleEdit.reason === 'Rename test title');
		await page.fill('#reload-reason', 'Refresh test titles');
		const reloadTitles = await submitAction('titles', 'Reload titles');
		await page.getByText('Reload requested', { exact: true }).waitFor();
		ok('title reload sends a separate reason', reloadTitles.action === 'reload' && reloadTitles.reason === 'Refresh test titles');
		await page.goto(BASE + '/#/flags');
		await button('Open #51').click();
		await page.waitForSelector('main:has-text("spawn2.content_flags")');
		await page.fill('#definition-reason', 'Test flag protection');
		ok('referenced flag resists renaming and deletion', await page.isDisabled('#f-flag_name') && await button('Delete flag').isDisabled());
		await shot('flags');
		await button('Close editor').click();
		await button('New flag').click();
		await page.fill('#definition-reason', 'Test flag creation');
		await page.fill('#f-flag_name', 'invalid flag!');
		ok('invalid flag syntax blocks saving', await button('Save flag').isDisabled());
		await page.fill('#f-flag_name', 'test_gate');
		await page.check('#f-enabled');
		const flagCreate = await submitAction('flags', 'Save flag');
		await button('Open #53').waitFor();
		ok('flag create requests an automatic ID', flagCreate.before === null && flagCreate.row.id === '0' &&
			flagCreate.row.enabled === '1' && flagCreate.row.flag_name === 'test_gate');
		await button('Open #53').click();
		await page.fill('#definition-reason', 'Remove test flag');
		cancelNext = true;
		await button('Delete flag').click();
		ok('declining deletion keeps the flag editor open', !cancelNext && await page.inputValue('#f-flag_name') === 'test_gate');
		const flagDelete = await submitAction('flags', 'Delete flag');
		await button('Open #51').waitFor();
		await button('Open #53').waitFor({ state: 'hidden' });
		ok('flag delete checks the saved identity', flagDelete.action === 'delete' && flagDelete.before.id === '53' && flagDelete.row.id === '53');
		await page.fill('#reload-reason', 'Refresh test flags');
		const reloadFlags = await submitAction('flags', 'Reload content flags');
		await page.getByText('Reload requested', { exact: true }).waitFor();
		ok('content flag reload sends a separate reason', reloadFlags.action === 'reload' && reloadFlags.reason === 'Refresh test flags');
		await checkFlagDirectory(page, true, () => { cancelNext = true; });
		// Audit
		await page.click('nav a:has-text("Audit")');
		await page.waitForSelector('main >> text=changeset.publish');
		await page.click('button:has-text("Verify the chain")');
		await page.waitForTimeout(500);
		await shot('audit');
		ok('audit renders and verify runs', /ok|intact|3/.test(await page.textContent('body')));
		// Tokens
		await page.click('nav a:has-text("Tokens")');
		await page.waitForSelector('td >> text="ci"');
		await page.fill('input[placeholder=name]', 'walk');
		await page.click('button:has-text("New token")');
		await page.waitForSelector('main >> text=hst_secretshownonce');
		ok('new token shown once', true);
		await shot('tokens');
		await page.locator('nav a[href="#/guide"]').click();
		const guide = page.getByRole('article');
		await guide.getByRole('heading', { name: 'Scheduled restarts' }).waitFor();
		const topicSearch = page.getByLabel('Search topics');
		await topicSearch.fill('waypoints');
		await guide.getByRole('heading', { name: 'Zone map' }).waitFor();
		ok('guide searches bundled operator text', (await guide.innerText()).includes('grid:number'));
		await topicSearch.fill('');
		await page.locator('aside a[href="#/guide?topic=client-files"]').click();
		await guide.getByRole('heading', { name: 'Client files' }).waitFor();
		ok('guide deep links and tables work offline', (await guide.locator('table').first().innerText()).includes('SkillCaps.txt'));
		await topicSearch.fill('not-a-real-topic-000');
		await page.getByText('No matching topics.').waitFor();
		ok('guide has an empty search state', !await guide.count());
		// Account
		await page.click('nav a:has-text("Account")');
		await page.waitForSelector('h1:has-text("Account"), h2');
		await shot('account');
		ok('account page renders', true);
		// Logout
		await page.click('button:has-text("Log out")');
		await page.waitForSelector('main >> text=Log in');
		await page.waitForTimeout(300);
		const ss2 = await page.evaluate(() => Object.keys(sessionStorage));
		log = await (await fetch(BASE + '/__log')).json();
		ok('logout clears the session and closes the socket', !ss2.includes('hs-control.session') && log.includes('WS closed'), `session=${ss2}`);
	} catch (e) {
		results.push('FAIL exception: ' + e.message.slice(0, 450));
		await shot('failure');
	}
	const csp = problems.filter((p) => /Content Security Policy|Refused/.test(p));
	ok('no CSP violations', csp.length === 0, csp.join(' | '));
	results.push('console: ' + (problems.length ? problems.join(' | ') : 'none'));
	console.log(results.join('\n'));
	await browser.close();
	process.exitCode = results.some((r) => r.startsWith('FAIL')) ? 1 : 0;
})();
