// A stand-in for hs-control's API, for walk.cjs: serves a built GUI (OUT of the build, bin/hs-control-web) with
// hs-control's security headers (the same CSP as http/router.cpp) and answers the routes the walk uses with fixed
// data, including a 409 on the first row put and a hand-made WebSocket (ticket, subscribe, a world event, a job's
// output, close 4401 on logout). GET /__log lists what it saw (cookies included, which must be none).
// Slice M8 adds the content routes (tables, search, a row and its references), change sets that hold the rows the
// walk puts (a conflict at the first validate, a rebase put), GET policy over the draft, and the admins routes.
// Slice M9 adds quest data: the list, the kind schema (the unit test fixture, the server's exact output), a check that
// echoes the document with the scripts naming it, Captain_Tillin's hs_quest row (the fixture), and a 409 on the first
// hs_quest put, when "someone else" changes the stored quest meanwhile.
//
//   node hs-control/web/walk/mock.mjs <built GUI dir> [port, default 3105]
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
const ROOT = process.argv[2];
const PORT = Number(process.argv[3] || 3105);
const log = [];
const HDR = {
	'Content-Security-Policy': "default-src 'self'; script-src 'self'; connect-src 'self'; frame-ancestors 'none'",
	'X-Content-Type-Options': 'nosniff',
	'Referrer-Policy': 'no-referrer',
	'X-Frame-Options': 'DENY',
	'Cache-Control': 'no-store',
};
const PERMS = ['players.read','players.manage','rules.read','logs.read','accounts.read','accounts.manage','deploy.read','deploy.run','deploy.rollback','cluster.read','cluster.manage','status.read','quests.read','content.read','changes.read','quests.test','quests.reload','changes.edit','changes.submit','changes.publish','changes.approve','quests.edit','content.apply','audit.read','audit.verify','admins.manage'];
const me = { id: 1, name: 'owner1', role: 'owner', permissions: PERMS, kind: 'web', via_token: false, must_change_password: false };
let conflictOnce = true;
const quest = { path: 'qeynos/Captain_Tillin.lua', body: 'function event_say(e)\n  e.self:Say("Hail")\nend\n', bytes: 40, base_hash: 'h1', attach: 'npc', checksum: 'c1', updated_at: 1765600000, updated_by: 'owner1' };
const cs = (id, state) => ({ id, title: 'edit ' + quest.path, description: null, state, created_by: 'dev1', created_by_id: 2, created_at: 1765600000, updated_at: 1765600000, submitted_at: state === 'submitted' ? 1765600100 : null, reviewed_by: null, reviewed_at: null, review_note: null, published_by: null, published_at: null, content_version: null, live_state: 'none', live_at: null, effects: null, reverts_id: null, git_commit: null, validation: null, approved_direct_edits: null,
	rows: [{ table: 'quest_scripts', key: { path: quest.path }, op: 'update', base_hash: 'h1', before: { path: quest.path, body: quest.body }, after: { path: quest.path, body: quest.body.replace('Hail', 'Hail, citizen') }, seq: 1 }] });
let wsClients = [];
// --- slice M8 ---
const C = (name, type, x = {}) => ({ name, type, data_type: type.replace(/[^a-z].*$/, ''), nullable: false, writable: true, hashed: true, has_default: false, default: null, auto_increment: false, unsigned: /unsigned/.test(type), utf8: true, ...x });
const TABLES = [
	{ name: 'npc_types', section: 'npcs', key: ['id'], label: 'name', search: ['name', 'id'], refs: [{ column: 'loottable_id', table: 'loottable', target: 'id', zero_is_none: true }], live: 'npc_types', editable: true, loaded: true, document: false,
		columns: [C('id', 'int(11)', { auto_increment: true }), C('name', 'varchar(64)', { max_length: 64 }), C('level', 'tinyint(2) unsigned', { has_default: true, default: '0' }), C('loottable_id', 'int(11) unsigned', { has_default: true, default: '0' }), C('runspeed', 'float', { has_default: true, default: '0' }), C('lastname', 'varchar(32)', { nullable: true, has_default: true, max_length: 32 }), C('updated', 'timestamp', { writable: false, hashed: false })] },
	{ name: 'loottable', section: 'loot', key: ['id'], label: 'name', search: ['name', 'id'], refs: [], live: 'reload', reload: 'loot', editable: true, loaded: true, document: false, columns: [C('id', 'int(11) unsigned'), C('name', 'varchar(255)', { max_length: 255 })] },
	{ name: 'spawnentry', section: 'spawns', key: ['spawngroupID', 'npcID'], label: null, search: ['spawngroupID', 'npcID'], refs: [{ column: 'npcID', table: 'npc_types', target: 'id', zero_is_none: false }], live: 'spawn_groups', editable: true, loaded: true, document: false, columns: [C('spawngroupID', 'int(11)'), C('npcID', 'int(11)'), C('chance', 'smallint(4)')] },
	{ name: 'spells_new', section: 'spells', key: ['id'], label: 'name', search: ['name', 'id'], refs: [], live: 'feed', editable: true, loaded: true, document: false, columns: [C('id', 'int(11)'), C('name', 'varchar(64)', { max_length: 64 }), C('buffduration', 'int(11)')] },
	{ name: 'hs_client_policy', section: 'policy', key: ['section', 'name'], label: 'name', search: ['name', 'section', 'value'], refs: [], live: 'feed', editable: true, loaded: true, document: false, columns: [C('section', 'varchar(32)'), C('name', 'varchar(48)'), C('value', 'text'), C('note', 'varchar(255)')] },
	{ name: 'hs_quest', section: 'quests', key: ['name'], label: null, search: [], refs: [], live: 'document', editable: true, loaded: true, document: true, columns: [{ name: 'document', writable: true, hashed: true }] },
];
const ROWS = {
	npc_types: { 7: { id: '7', name: 'a_guard', level: '10', loottable_id: '55', runspeed: '1.25', lastname: null, updated: '2026-12-01 00:00:00' } },
	loottable: { 55: { id: '55', name: 'guard loot' } },
	spells_new: { 3: { id: '3', name: 'Control Test Spell', buffduration: '10' } },
};
// --- slice M9 ---
const FIX = new URL('../src/lib/fixtures/', import.meta.url);
const QUEST_SCHEMA = JSON.parse(fs.readFileSync(new URL('quest-schema.json', FIX), 'utf8'));
ROWS.hs_quest = { 'qeynos/Captain_Tillin': { name: 'qeynos/Captain_Tillin', document: fs.readFileSync(new URL('quests/tillin.json', FIX), 'utf8') } };
let questConflictOnce = true;
const questItems = () => Object.values(ROWS.hs_quest).map((r) => { const d = JSON.parse(r.document); return { name: r.name, title: d.title, enabled: d.enabled, say: d.say.length, trade: d.trade.length, updated_at: 1765600000, updated_by: 'owner1' }; });
const hashOf = (row) => crypto.createHash('sha256').update(JSON.stringify(row)).digest('hex');
let conflictAtValidate = true;
const sets = {};
let nextSet = 10;
const admins = [
	{ id: 1, name: 'owner1', role: 'owner', grants: [], disabled: false, must_change_password: false, totp_enrolled: true, locked_until: null, created_at: 1765000000, created_by: 'cli', last_login_at: 1765600000 },
	{ id: 2, name: 'dev1', role: 'content_developer', grants: [], disabled: false, must_change_password: false, totp_enrolled: true, locked_until: null, created_at: 1765000000, created_by: 'owner1', last_login_at: null },
];
const policy = [{ section: 'qol', name: 'npc_level', value: 'on', kind: 'boolean', server: false }, { section: 'client', name: 'min_build', value: '1.0.0', kind: 'version', server: true }];
const judged = (entries) => ({ entries, ok: true, errors: [], warnings: [], client: entries.filter((e) => !e.server).map((e) => `[${e.section}]\n${e.name} = ${e.value}`).join('\n\n') + '\n', client_bytes: 20, server: entries.filter((e) => e.server).map((e) => `${e.section}.${e.name} = ${e.value}`).join('\n') });
function newSet(title) {
	if (/\.lua$/.test(title) && sets[10]) return sets[10]; // the quest editor's walk saves into #10 each time
	const id = nextSet++;
	sets[id] = { ...cs(id, 'draft'), title, created_by: 'owner1', created_by_id: 1, rows: id === 10 ? cs(10, 'draft').rows : [] };
	return sets[id];
}
function putContent(id, b) {
	const set = sets[id];
	const t = TABLES.find((x) => x.name === b.table);
	if (!set || !t) return [404, { error: { code: 'not_found', message: 'no such change set or table' } }];
	const k = JSON.stringify(b.key);
	const stored = b.table === 'hs_client_policy' ? (policy.find((e) => e.section === b.key.section && e.name === b.key.name) ? { ...b.key, value: policy.find((e) => e.section === b.key.section && e.name === b.key.name).value, note: '' } : null) : ROWS[b.table]?.[Object.values(b.key)[0]] ?? null;
	const prev = set.rows.find((r) => r.table === b.table && JSON.stringify(r.key) === k);
	if (b.table === 'hs_quest' && b.op !== 'delete' && questConflictOnce && ROWS.hs_quest[b.key.name]) {
		// someone published a newer Tillin meanwhile: the walk's first save is on a stale base
		questConflictOnce = false;
		const d = JSON.parse(ROWS.hs_quest[b.key.name].document);
		d.notes = 'changed meanwhile by dev1';
		ROWS.hs_quest[b.key.name] = { ...ROWS.hs_quest[b.key.name], document: JSON.stringify(d, null, '\t') + '\n' };
		log.push(`PUT409 ${id} hs_quest ${b.key.name}`);
		return [409, { error: { code: 'stale_base', message: 'the row changed since it was read' } }];
	}
	if (b.rebase) log.push('REBASE ' + JSON.stringify(b));
	if (b.table) log.push(`PUTROW ${id} ${b.table} ${JSON.stringify(b.key)} ${b.op} ${JSON.stringify(b.row ?? null)}`);
	const before = prev && !b.rebase ? prev.before : stored ? Object.fromEntries(Object.entries(stored).filter(([c]) => c !== 'updated')) : null;
	const after = b.op === 'delete' ? null : { ...(prev?.after ?? before ?? {}), ...(b.row ?? {}) };
	const row = { table: b.table, key: b.key, op: b.op || (stored ? 'update' : 'insert'), base_hash: stored ? hashOf(stored) : null, before, after, seq: set.rows.length + 1 };
	set.rows = [...set.rows.filter((r) => r !== prev), row];
	return [200, { changeset: id, table: b.table, key: b.key, op: row.op, base_hash: row.base_hash, problems: [], warnings: b.table === 'hs_client_policy' && !['npc_level', 'min_build'].includes(b.key.name) ? [{ path: '', line: 0, kind: 'column', message: `hs_client_policy: ${b.key.section}.${b.key.name} is not a key Hailstone knows (kept)`, error: false }] : [] }];
}
function json(res, code, body) { res.writeHead(code, { ...HDR, 'Content-Type': 'application/json' }); res.end(JSON.stringify(body)); }
function err(res, code, c, m, details) { json(res, code, { error: { code: c, message: m, details } }); }
let banned = false;
let draining = false;
const zone = {zone: 'qeynos', zone_id: 1, instance_id: 0, port: 7000, players: 2, weight: 1, backup: '2'};
const releases = ['a'.repeat(40), 'b'.repeat(40)];
let run;
function route(m, p, q, body, auth, res) {
	if (!['POST auth/login', 'POST auth/totp', 'GET health'].includes(`${m} ${p}`) && auth !== 'Bearer tok1') return err(res, 401, 'not_logged_in', 'log in');
	switch (`${m} ${p}`) {
	case 'GET health': return json(res, 200, { ok: true, build: 'walk1' });
	case 'POST auth/login': return body.password === 'pw' ? json(res, 200, { stage: 'totp', ticket: 't1' }) : err(res, 401, 'bad_login', 'wrong name or password');
	case 'POST auth/totp': return body.code === '123456' ? json(res, 200, { token: 'tok1', expires: 1765690000, admin: me, role: 'owner', must_change_password: false }) : err(res, 401, 'bad_code', 'wrong code');
	case 'GET auth/me': return json(res, 200, { ...me, account: { id: 1, name: 'owner1', role: 'owner', grants: [], disabled: false, must_change_password: false, totp_enrolled: true, locked_until: null, created_at: 1765000000, created_by: 'cli', last_login_at: 1765600000 }, recovery_codes_left: 8 });
	case 'POST auth/logout': setTimeout(() => wsClients.forEach((c) => c.close(4401)), 0); return json(res, 200, { ok: true });
	case 'POST auth/ws-ticket': return json(res, 200, { ticket: 'w' + Date.now(), expires: 30 });
	case 'GET players': return json(res, 200, {total: 51, rows: [
		{id: 11, name: 'Finch', zone: 4, instance: q.get('offset') === '50' ? 5 : 3, level: 15, state: 'in zone', selection:'10'},
		{id: 12, name: 'Wren', zone: 4, instance: 2, level: 7, state: 'zoning', selection:''}
	]});
	case 'POST players/action': return body.selection === '10' && body.id === 11 && body.action === 'kick'
		? json(res, 200, {message:'Applied'}) : err(res, 409, 'stale', 'Refresh the roster');
	case 'GET rules': return json(res, 200, {id:1, name:'default',values:{'Zone:First':'1','Zone:Second':'2'},stored:{'Zone:First':'9'}});
	case 'GET logs': return json(res, 200, {rows:[{id:'7',at:'1765600000',node:'test',process:'zonehost-1',pid:'123',kind:'restart'}],more:false});
	case 'GET accounts': return json(res, 200, {rows:[{id:21,name:'TestPlayer',status:banned?'-2':'0',action:banned?'unban':'ban'},
		{id:22,name:'Staff',status:'250',action:''}],more:false});
	case 'POST accounts/moderate':
		banned = body.action === 'ban';
		return json(res, 200, {message:'Updated'});
	case 'GET cluster/resume': {
		const counters = {accepted: {total: 12}, refused: {total: 4, loading: 3, superseded: 1}};
		return json(res, 200, {at: 1765600000, skipped: 1, total: counters, zones: [{
			zone_server_id: 3, zone: 'qeynos', zone_id: 1, instance_id: 5, since: 1765599800,
			at: 1765599960, received: 1765599961, age_s: 39, counters
		}]});
	}
	case 'GET cluster': return json(res, 200, {
		at: 1765600000, loaded: true, isolation_hosts: [], placement: [zone], rebalance: {move: null},
		hosts: [{host: '1', process: 'zonehost-1', connected: true, accepting: !draining, load: 1,
			max_zones: 20, state: draining ? 'draining' : 'up', drain_left_s: 900, zones: [zone]}]
	});
	case 'POST hosts/1/drain':
	case 'POST hosts/1/undrain':
		draining = p.endsWith('/drain');
		return json(res, 200, {host: '1', draining});
	case 'POST zones/qeynos/0/isolate':
	case 'POST zones/qeynos/0/clear':
		zone.isolated = p.endsWith('/isolate');
		return json(res, 200, {zone: zone.zone});
	case 'GET releases': return json(res, 200, {
		current: releases[0], releases: releases.map(release => ({release, local: true}))
	});
	case 'GET deploys': return json(res, 200, {deploys: run ? [run] : []});
	case 'GET deploys/1': return json(res, 200, run);
	case 'POST deploys': {
		const plan = {from: body.from, to: body.sha, startable: true, verdict: 'ok', rows: []};
		if (body.dry_run) return json(res, 200, {plan, stage: {ok: true}});
		const current = {phase: 'observe', target: '', state: 'running'};
		run = {id: 1, from: plan.from, to: plan.to, state: 'running', active: true, dry_run: false,
			live: {state: 'running', active: true, paused: false, current, steps: [current]}};
		return json(res, 200, run);
	}
	case 'POST deploys/1/pause':
	case 'POST deploys/1/resume':
		run.live.paused = p.endsWith('/pause');
		return json(res, 200, run.live);
	case 'POST deploys/1/rollback':
	case 'POST deploys/1/commit':
		run.state = run.live.state = p.endsWith('/commit') ? 'committed' : 'rolled_back';
		run.active = run.live.active = false;
		return json(res, 200, run.live);
	case 'GET status': return json(res, 200, { build: 'walk1', spire_running: false, world: { connected: true, since: 1765600000, build: 'walk1' }, zones: [{ id: 1, short_name: 'qeynos', zone_id: 1, instance: 0, players: 2, port: 7000, booting: false }], feed: { set: 'live', version: 42, on: true, current: true } });
	case 'GET quests': return json(res, 200, { items: [quest, { ...quest, path: 'global/global_player.lua' }], next: null });
	case 'GET quests/file': return json(res, 200, quest);
	case 'POST quests/check': return json(res, 200, { path: q.get('path') ?? body.path, ok: !/bad/.test(body.body), attach: 'npc', problems: /bad/.test(body.body) ? [{ path: quest.path, line: 2, kind: 'syntax', message: "unexpected symbol near 'bad'", error: true }] : [] });
	case 'GET quests/history': return json(res, 200, { path: quest.path, repository: true, items: [{ sha: 'abc1234', author: 'owner1', date: '2026-12-12', subject: 'content v41', changeset: 7 }] });
	case 'GET quests/history/abc1234': return json(res, 200, { sha: 'abc1234', author: 'owner1', date: '2026-12-12', subject: 'content v41', changeset: 7, path: quest.path, body: 'old body\n', diff: '-old\n+new\n' });
	case 'GET changesets': { const all = [cs(9, 'submitted'), cs(8, 'draft'), ...Object.values(sets)]; const st = q.get('state'); return json(res, 200, { items: all.filter((c) => !st || c.state === st).sort((a, b) => b.id - a.id), next: null }); }
	case 'POST changesets': return json(res, 201, newSet(body.title));
	case 'GET changesets/9': return json(res, 200, cs(9, 'submitted'));
	case 'GET changesets/8': return json(res, 200, cs(8, 'draft'));
	case 'PUT changesets/10/rows': if (conflictOnce) { conflictOnce = false; return err(res, 409, 'stale_base', 'stale base'); } return json(res, 200, { ok: true });
	case 'GET content/tables': return json(res, 200, { tables: TABLES });
	case 'GET policy': {
		const set = sets[Number(q.get('changeset'))];
		const ans = { schema: { sections: [{ name: 'qol', keys: [{ name: 'npc_level', kind: 'boolean', server: false }, { name: 'auto_loot', kind: 'boolean', server: false }] }, { name: 'client', keys: [{ name: 'min_build', kind: 'version', server: true }] }], max_client_bytes: 16384, max_value_bytes: 8192 }, current: judged(policy) };
		if (set) {
			const rows = set.rows.filter((r) => r.table === 'hs_client_policy');
			const after = policy.map((e) => ({ ...e })).filter((e) => !rows.some((r) => r.op === 'delete' && r.key.section === e.section && r.key.name === e.name));
			for (const r of rows) if (r.after) { const e = after.find((x) => x.section === r.key.section && x.name === r.key.name); if (e) e.value = r.after.value; else after.push({ section: r.key.section, name: r.key.name, value: r.after.value, kind: '', server: false }); }
			Object.assign(ans, { after: judged(after), changeset: { id: set.id, state: set.state, rows } });
		}
		return json(res, 200, ans);
	}
	case 'GET quest-data': { const qq = (q.get('q') ?? '').toLowerCase(); return json(res, 200, { items: questItems().filter((i) => !qq || i.name.toLowerCase().includes(qq) || i.title.toLowerCase().includes(qq)), next: null }); }
	case 'GET quest-data/schema': return json(res, 200, QUEST_SCHEMA);
	case 'POST quest-data/check': {
		if (!body.document) return err(res, 400, 'bad_request', 'document is missing');
		let d; try { d = JSON.parse(body.document); } catch (e) { return json(res, 200, { name: null, ok: false, canonical: null, base_hash: null, errors: ['structure: ' + e.message], warnings: [], has_say: false, has_trade: false, hooks: [], compiled_bytes: 0, references: false, scripts: [] }); }
		return json(res, 200, { name: d.name, ok: true, canonical: body.document, base_hash: crypto.createHash('sha256').update(body.document).digest('hex'), errors: [], warnings: [], has_say: d.say.length > 0, has_trade: d.trade.length > 0, hooks: [], compiled_bytes: body.document.length, references: true, scripts: ['qeynos/Captain_Tillin.lua'] });
	}
	case 'GET admins': return json(res, 200, { items: admins, next: null });
	case 'POST admins': { const a = { ...admins[1], id: admins.length + 1, name: body.name, role: body.role, must_change_password: true, totp_enrolled: false }; admins.push(a); return json(res, 200, { id: a.id, name: a.name, role: a.role, temporary_password: 'Tmp-walk-123' }); }
	case 'POST changesets/9/reject': return json(res, 200, { ...cs(9, 'rejected'), review_note: body.note });
	case 'POST quests/tests': setTimeout(() => wsClients.forEach((c) => c.event('jobs/5', { state: 'finished', finished: true, offset: 0, output: 'test output line\n', next: 17, truncated: false, result: { ok: true } })), 300); return json(res, 202, { job: 5, state: 'queued' });
	case 'GET jobs/5': return json(res, 200, { id: 5, state: 'finished', output: 'test output line\n', next: 17, finished: true, truncated: false, result: { ok: true } });
	case 'GET audit': return json(res, 200, { items: [{ id: 3, at: '2026-12-13 10:00:00', source: 'control', admin_id: 1, admin_name: 'owner1', role: 'owner', request_id: 'r1', action: 'changeset.publish', result: 'ok', target_type: 'changeset', target_key: '7', changeset_id: 7, content_version: 41, before: '{}', after: '{"state":"published"}', message: null, seal_seq: 3 }], next: null });
	case 'GET audit/verify': return json(res, 200, { ok: true, checked: 3, head_seq: 3, break: null, problem: '', old_unsealed: [] });
	case 'GET tokens': return json(res, 200, { items: [{ id: 1, admin_id: 1, name: 'ci', role: 'owner', created_at: 1765000000, last_used_at: null, expires_at: Math.floor(Date.now()/1000)+86400, revoked_at: null }], next: null });
	case 'POST tokens': return json(res, 201, { id: 2, admin_id: 1, name: body.name, role: 'owner', created_at: 1765600000, last_used_at: null, expires_at: null, revoked_at: null, token: 'hst_secretshownonce', expires_at: Math.floor(Date.now()/1000)+86400 });
	}
	let mm;
	if ((mm = /^changesets\/(\d+)$/.exec(p)) && m === 'GET' && sets[mm[1]]) return json(res, 200, sets[mm[1]]);
	if ((mm = /^changesets\/(\d+)\/rows$/.exec(p)) && m === 'PUT') { const [code, b] = putContent(Number(mm[1]), body); return json(res, code, b); }
	if ((mm = /^changesets\/(\d+)\/rows$/.exec(p)) && m === 'DELETE' && sets[mm[1]]) { const k = q.get('key'); sets[mm[1]].rows = sets[mm[1]].rows.filter((r) => !(r.table === q.get('table') && JSON.stringify(r.key) === k)); return json(res, 200, { changeset: Number(mm[1]), removed: true }); }
	if ((mm = /^changesets\/(\d+)\/validate$/.exec(p)) && sets[mm[1]]) {
		const set = sets[mm[1]];
		const npc = set.rows.find((r) => r.table === 'npc_types');
		if (npc && conflictAtValidate) {
			// someone published a newer npc_types 7 meanwhile: the walk's draft conflicts
			conflictAtValidate = false;
			ROWS.npc_types[7] = { ...ROWS.npc_types[7], name: 'a_guard_v2', runspeed: '1.5' };
			const v = { problems: [], warnings: [], conflicts: [{ table: 'npc_types', key: npc.key, op: npc.op, why: 'changed since it was drafted' }], message: 'rows changed since they were drafted' };
			set.validation = v;
			return err(res, 409, 'conflict', 'rows changed since they were drafted', v);
		}
		set.validation = { problems: [], warnings: [], conflicts: [] };
		return json(res, 200, { ok: true, ...set.validation });
	}
	if ((mm = /^changesets\/(\d+)\/publish$/.exec(p)) && sets[mm[1]]) { const set = sets[mm[1]]; Object.assign(set, { state: 'published', published_by: 'owner1', published_at: 1765600200, content_version: 43, live_state: 'pending' }); for (const r of set.rows) if (r.table === 'npc_types' && r.after) ROWS.npc_types[r.key.id] = { ...ROWS.npc_types[r.key.id], ...r.after }; else if (r.table === 'hs_quest') { if (r.after) ROWS.hs_quest[r.key.name] = { name: r.key.name, document: r.after.document }; else delete ROWS.hs_quest[r.key.name]; } setTimeout(() => wsClients.forEach((c) => c.event('changesets', { action: 'publish', id: set.id, state: 'published' })), 50); return json(res, 200, { id: set.id, state: 'published', live_state: 'pending', version: 43, rows: set.rows.length, warnings: [] }); }
	if ((mm = /^content\/([a-z_0-9]+)$/.exec(p)) && m === 'GET') { const rows = Object.values(ROWS[mm[1]] ?? {}); const qq = q.get('q') ?? ''; const t = TABLES.find((x) => x.name === mm[1]); return json(res, 200, { table: mm[1], items: rows.filter((r) => !qq || Object.values(r).some((v) => String(v).includes(qq))).map((r) => ({ key: Object.fromEntries(t.key.map((k) => [k, r[k]])), label: t.label ? r[t.label] : null })), next: null }); }
	if ((mm = /^content\/([a-z_0-9]+)\/row$/.exec(p)) && m === 'GET') { const k = JSON.parse(q.get('key') ?? '{}'); const r = ROWS[mm[1]]?.[Object.values(k)[0]]; return r ? json(res, 200, { table: mm[1], key: k, row: r, base_hash: hashOf(r), editable: true }) : err(res, 404, 'not_found', `no ${mm[1]} ${q.get('key')}`); }
	if ((mm = /^content\/([a-z_0-9]+)\/refs$/.exec(p)) && m === 'GET') { const k = JSON.parse(q.get('key') ?? '{}'); return json(res, 200, { table: mm[1], key: k, refs: mm[1] === 'npc_types' ? [{ table: 'spawnentry', column: 'npcID', value: k.id, count: 1, at_least: false, items: [{ key: { spawngroupID: '900', npcID: k.id }, label: null }] }] : [] }); }
	if ((mm = /^admins\/(\d+)$/.exec(p)) && m === 'PATCH') { const a = admins.find((x) => x.id === Number(mm[1])); Object.assign(a, body); return json(res, 200, a); }
	if ((mm = /^admins\/(\d+)\/reset$/.exec(p)) && m === 'POST') return json(res, 200, { id: Number(mm[1]), temporary_password: 'Tmp-reset-456' });
	err(res, 404, 'not_found', `no mock for ${m} ${p}`);
}
const MIME = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.json': 'application/json' };
const srv = http.createServer((req, res) => {
	const u = new URL(req.url, 'http://x');
	if (u.pathname.startsWith('/api/v1/')) {
		let b = ''; req.on('data', (d) => (b += d)); req.on('end', () => {
			log.push(`${req.method} ${u.pathname}${u.search} cookie=${req.headers.cookie ?? ''}`);
			let body = {}; try { body = b ? JSON.parse(b) : {}; } catch {}
			route(req.method, u.pathname.slice(8), u.searchParams, body, req.headers.authorization, res);
		});
		return;
	}
	if (u.pathname === '/__log') return json(res, 200, log);
	const f = path.join(ROOT, u.pathname === '/' ? 'index.html' : path.normalize(u.pathname));
	if (!f.startsWith(ROOT) || !fs.existsSync(f) || fs.statSync(f).isDirectory()) { res.writeHead(404, HDR); return res.end(); }
	res.writeHead(200, { ...HDR, 'Content-Type': MIME[path.extname(f)] ?? 'application/octet-stream' });
	res.end(fs.readFileSync(f));
});
srv.on('upgrade', (req, sock) => {
	const u = new URL(req.url, 'http://x');
	log.push(`UPGRADE ${u.pathname} ticket=${u.searchParams.get('ticket') ? 'yes' : 'no'}`);
	const acc = crypto.createHash('sha1').update(req.headers['sec-websocket-key'] + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest('base64');
	sock.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${acc}\r\n\r\n`);
	const frame = (op, payload) => { const p = Buffer.from(payload); const h = p.length < 126 ? Buffer.from([0x80 | op, p.length]) : Buffer.from([0x80 | op, 126, p.length >> 8, p.length & 255]); sock.write(Buffer.concat([h, p])); };
	const c = { event: (topic, data) => frame(1, JSON.stringify({ type: 'event', topic, data })), close: (code) => { const b = Buffer.alloc(2); b.writeUInt16BE(code); frame(8, b); sock.end(); } };
	wsClients.push(c);
	let buf = Buffer.alloc(0);
	sock.on('data', (d) => {
		buf = Buffer.concat([buf, d]);
		while (buf.length >= 6) {
			const op = buf[0] & 15; let len = buf[1] & 127, off = 2;
			if (len === 126) { len = buf.readUInt16BE(2); off = 4; }
			if (buf.length < off + 4 + len) return;
			const mask = buf.subarray(off, off + 4); const pl = Buffer.from(buf.subarray(off + 4, off + 4 + len)).map((x, i) => x ^ mask[i % 4]);
			buf = buf.subarray(off + 4 + len);
			if (op === 8) { sock.end(); return; }
			if (op === 1) { const m = JSON.parse(pl.toString()); log.push(`WS ${pl.toString()}`); if (m.type === 'subscribe') frame(1, JSON.stringify({ type: 'subscribed', topics: m.topics })); }
		}
	});
	sock.on('close', () => { wsClients = wsClients.filter((x) => x !== c); log.push('WS closed'); });
	sock.on('error', () => {});
	setTimeout(() => c.event('world', { connected: true, zones: 1, event: 'zones.changed' }), 500);
});
srv.listen(PORT, '127.0.0.1', () => console.log('mock on', PORT));
