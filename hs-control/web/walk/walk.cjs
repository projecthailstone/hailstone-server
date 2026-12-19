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
(async () => {
	const browser = await chromium.launch({ headless: true });
	const ctx = await browser.newContext();
	ctx.setDefaultTimeout(30000 * waitScale);
	const page = await ctx.newPage();
	let cancelNext = false;
	page.on('dialog', d => {
		const cancel = cancelNext;
		cancelNext = false;
		return cancel ? d.dismiss() : d.accept();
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
		const button = name => page.getByRole('button', {name, exact: true}).first();
		await page.click('nav a:has-text("Players")');
		await button('Next').click();
		await page.waitForSelector('td:text-is("5")');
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
		await page.getByRole('checkbox').check();
		ok('Rule differences exclude inherited values', await page.locator('tbody tr').count() === 1);
		await page.click('nav a:has-text("Logs")');
		await page.waitForSelector('td:text-is("restart")');
		ok('Process event log renders', true);
		await page.click('nav a:has-text("Cluster")');
		await button('Drain').click();
		await button('Undrain').click();
		await button('Drain').waitFor();
		await button('isolate').click();
		await button('clear').click();
		await button('isolate').waitFor();
		ok('Cluster drains, undrains, isolates and clears', true);
		await shot('cluster');
		await page.click('nav a:has-text("Deploy")');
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
			...session, admin: {...session.admin, permissions: ['deploy.read', 'cluster.read']}
		});
		await viewer.goto(BASE + '/#/deploy');
		await viewer.waitForSelector('h2:has-text("committed")');
		const readOnly = await viewer.locator('fieldset').evaluate(el =>
			el.disabled && [...el.querySelectorAll('button, select, input')].every(control => control.matches(':disabled')));
		ok('reading deployments does not grant plan or start', readOnly);
		await viewer.goto(BASE + '/#/cluster');
		await viewer.waitForSelector('td:has-text("qeynos")');
		ok('reading the cluster does not grant drain or isolate', await viewer.locator('main button').count() === 1);
		await viewer.click('nav a:has-text("Live ops")');
		await viewer.waitForSelector('td:has-text("superseded 1")');
		ok('Live ops shows stale reconnect reports and read-only controls',
			await viewer.locator('main').innerText().then(t => t.includes('39 s (stale)') && t.includes('loading 3')) &&
			await viewer.locator('main button').count() === 1);
		await viewer.getByRole('searchbox').fill('@5');
		await viewer.waitForSelector('td:has-text("No matching zones")');
		ok('Live ops filters instances', await viewer.locator('td:has-text("qeynos@5")').count() === 1);
		await viewer.close();
		const limited = await ctx.newPage();
		await limited.addInitScript(s => sessionStorage.setItem('hs-control.session', JSON.stringify(s)), {
			...session, admin: {...session.admin, permissions: ['status.read']}
		});
		let clusterRequests = 0;
		limited.on('request', req => { if (req.url().includes('/api/v1/cluster')) clusterRequests++; });
		await limited.goto(BASE + '/#/live');
		await limited.waitForSelector('main:has-text("Live ops requires cluster.read")');
		ok('Live ops direct links respect cluster.read', !clusterRequests && !await limited.locator('nav a:has-text("Live ops")').count());
		await limited.close();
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
		await page.goto(BASE + '/#/changesets/11');
		await page.waitForSelector('[data-testid=row-diff]');
		const diffText = await page.textContent('[data-testid=cs-row]');
		ok('the diff view shows the changed column', /level/.test(diffText) && /12/.test(diffText) && /1 of 6 columns changed/.test(diffText), diffText.replace(/\s+/g, ' ').slice(0, 120));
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
