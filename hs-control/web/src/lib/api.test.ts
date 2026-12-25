import { describe, expect, it } from 'vitest';
import { Api, ApiError, ConflictError, fillPath, queryString, retryAfterDelayMs } from './api';
import { ROUTES } from './api-types';
import { SessionStore, type Session } from './session';
import { MemoryStorage, fakeFetch } from './testing';

function logged(): SessionStore {
	const s = new SessionStore(new MemoryStorage());
	s.set({
		token: 'secret-token',
		expires: 0,
		role: 'owner',
		must_change_password: false,
		admin: { id: 1, name: 'boss', role: 'owner', permissions: [], kind: 'web', via_token: false, must_change_password: false },
	} as Session);
	return s;
}

describe('api.ts', () => {
	it('parses only valid Retry-After values and falls back for malformed headers', () => {
		const now = Date.parse('Sun, 06 Nov 1994 08:49:37 GMT');
		expect(retryAfterDelayMs(null, now)).toBe(1000);
		expect(retryAfterDelayMs('', now)).toBe(1000);
		expect(retryAfterDelayMs('-5', now)).toBe(1000);
		expect(retryAfterDelayMs('1, 1', now)).toBe(1000);
		expect(retryAfterDelayMs('0', now)).toBe(250);
		expect(retryAfterDelayMs('5', now)).toBe(5000);
		expect(retryAfterDelayMs('999', now)).toBe(60_000);
		expect(retryAfterDelayMs('Sun, 06 Nov 1994 08:49:37 GMT', now)).toBe(250);
		expect(retryAfterDelayMs('Sun, 06 Nov 1994 08:49:42 GMT', now)).toBe(5000);
		expect(retryAfterDelayMs('Sunday, 06-Nov-94 08:49:42 GMT', now)).toBe(5000);
		expect(retryAfterDelayMs('Sun Nov  6 08:49:42 1994', now)).toBe(5000);
		const current = Date.UTC(2026, 11, 23);
		expect(retryAfterDelayMs('Wednesday, 01-Jan-70 00:00:00 GMT', current)).toBe(60_000);
		expect(retryAfterDelayMs('Friday, 31-Dec-76 00:00:00 GMT', current)).toBe(250);
		expect(retryAfterDelayMs('Thursday, 31-Dec-76 00:00:00 GMT', current)).toBe(1000);
		expect(retryAfterDelayMs('Sun, 31 Feb 2027 00:00:00 GMT', current)).toBe(1000);
		expect(retryAfterDelayMs('Thu, 31 Dec 2026 23:59:60 GMT', Date.UTC(2026, 11, 31, 23, 59, 30))).toBe(30_000);
	});

	it('preserves binary client file bytes and refuses unexpected successful responses', async () => {
		const bytes = new Uint8Array([0x31, 0x5e, 0xc3, 0xa9, 0x0a, 0xff]);
		const responses = [
			new Response(bytes, { headers: { 'Content-Type': 'text/plain; charset=utf-8' } }),
			new Response('<html>unavailable</html>', { headers: { 'Content-Type': 'text/html' } }),
		];
		const api = new Api({ session: logged(), fetch: async () => responses.shift()! });
		const file = await api.call<Blob>('GET client-files', { query: { type: 'dbstring' } });
		expect(new Uint8Array(await file.arrayBuffer())).toEqual(bytes);
		await expect(api.call('GET client-files')).rejects.toMatchObject({ status: 502 });
	});

	it('sends the session token as a bearer header, never cookies', async () => {
		const session = logged();
		const f = fakeFetch([{ status: 200, body: { build: 'b1', spire_running: false, world: { connected: false } } }]);
		const api = new Api({ session, fetch: f.fetch });
		const st = await api.status();
		expect(st.build).toBe('b1');
		expect(f.calls).toHaveLength(1);
		const { url, init } = f.calls[0];
		expect(url).toBe('/api/v1/status');
		expect(init.method).toBe('GET');
		expect((init.headers as Record<string, string>).Authorization).toBe('Bearer secret-token');
		expect(init.credentials).toBe('omit');
		expect(init.cache).toBe('no-store');
	});

	it('asks for a restore test with its source (slice D5-11)', async () => {
		const f = fakeFetch([
			{ status: 202, body: { id: 9, kind: 'restore_test', state: 'requested' } },
			{ status: 202, body: { id: 10, kind: 'dump', state: 'requested' } },
		]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		const r = await api.backupRun('restore_test', 'lan');
		expect(r.id).toBe(9);
		expect(f.calls[0].url).toBe('/api/v1/backups/run');
		expect(f.calls[0].init.method).toBe('POST');
		expect(JSON.parse(String(f.calls[0].init.body))).toEqual({ kind: 'restore_test', from: 'lan' });
		await api.backupRun('dump');
		expect(JSON.parse(String(f.calls[1].init.body))).toEqual({ kind: 'dump' });
	});

	it('starts and cancels an owner-bound database export job', async () => {
		const f = fakeFetch([
			{ status: 202, body: { id: 23, state: 'queued' } },
			{ status: 200, body: { cancelled: true } },
		]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		await expect(api.backupExport({ player: true, compress: true })).resolves.toEqual({ id: 23, state: 'queued' });
		await expect(api.backupExportCancel(23)).resolves.toEqual({ cancelled: true });
		expect(f.calls.map((call) => call.url)).toEqual(['/api/v1/backups/export', '/api/v1/backups/export/23/cancel']);
		expect(JSON.parse(String(f.calls[0].init.body))).toEqual({ player: true, compress: true });
	});

	it('downloads bounded export chunks with bearer auth and clears a stale session', async () => {
		const session = logged();
		let sentBack = 0;
		const responses = [
			new Response(new Uint8Array([1, 2, 3]), { headers: { 'X-Export-Size': '5', 'X-Export-Next': '3', 'Content-Disposition': 'attachment; filename="export.tar.gz"' } }),
			new Response(JSON.stringify({ error: { code: 'not_logged_in', message: 'log in' } }), { status: 401, headers: { 'Content-Type': 'application/json' } }),
		];
		const calls: Array<{ url: string; init: RequestInit | undefined }> = [];
		const api = new Api({ session, onUnauthorized: () => sentBack++, fetch: (async (input, init) => {
			calls.push({ url: String(input), init });
			return responses.shift()!;
		}) as typeof fetch });
		const chunk = await api.backupExportChunk(9, 0);
		expect(chunk.size).toBe(5);
		expect(chunk.next).toBe(3);
		expect(chunk.filename).toBe('export.tar.gz');
		expect(new Uint8Array(await chunk.blob.arrayBuffer())).toEqual(new Uint8Array([1, 2, 3]));
		expect(calls[0].url).toBe('/api/v1/backups/export/9/chunk?offset=0');
		expect((calls[0].init?.headers as Record<string, string>).Authorization).toBe('Bearer secret-token');
		await expect(api.backupExportChunk(9, 3)).rejects.toMatchObject({ status: 401, code: 'not_logged_in' });
		expect(sentBack).toBe(1);
		expect(session.get()).toBeNull();
	});

	it('retries a rate-limited export chunk after Retry-After', async () => {
		const responses = [
			new Response(JSON.stringify({ error: { code: 'rate_limited' } }), { status: 429, headers: { 'Retry-After': '0' } }),
			new Response(new Uint8Array([1, 2, 3]), { headers: { 'X-Export-Size': '3', 'X-Export-Next': '3' } }),
		];
		let calls = 0;
		const api = new Api({ session: logged(), fetch: (async () => { calls++; return responses.shift()!; }) as typeof fetch });
		await expect(api.backupExportChunk(9, 0)).resolves.toMatchObject({ size: 3, next: 3 });
		expect(calls).toBe(2);
	});

	it('uses the one-second fallback when Retry-After is missing', async () => {
		const responses = [
			new Response(null, { status: 429 }),
			new Response(new Uint8Array([1]), { headers: { 'X-Export-Size': '1', 'X-Export-Next': '1' } }),
		];
		const api = new Api({ session: logged(), fetch: (async () => responses.shift()!) as typeof fetch });
		const started = Date.now();
		await expect(api.backupExportChunk(9, 0)).resolves.toMatchObject({ size: 1, next: 1 });
		expect(Date.now() - started).toBeGreaterThanOrEqual(900);
	});

	it('rejects export chunks whose body length differs from the advertised offset', async () => {
		const api = new Api({ session: logged(), fetch: (async () => new Response(new Uint8Array([1, 2]), {
			headers: { 'X-Export-Size': '5', 'X-Export-Next': '3' },
		})) as typeof fetch });
		await expect(api.backupExportChunk(9, 0)).rejects.toMatchObject({ status: 502, code: 'invalid_file' });
	});

	it('clears an expired session even when the unauthorized response body is interrupted', async () => {
		const session = logged();
		let sentBack = 0;
		const brokenBody = () => new ReadableStream<Uint8Array>({ start: controller => controller.error(new Error('terminated')) });
		const api = new Api({ session, onUnauthorized: () => sentBack++, fetch: (async () =>
			new Response(brokenBody(), { status: 401 })) as typeof fetch });
		await expect(api.backupExportChunk(9, 0)).rejects.toMatchObject({ status: 401 });
		expect(session.get()).toBeNull();
		expect(sentBack).toBe(1);
	});

	it('does not clear a replacement session when an export response belongs to an old token', async () => {
		const session = logged();
		let sentBack = 0;
		const api = new Api({ session, onUnauthorized: () => sentBack++, fetch: (async () => {
			session.set({ ...session.get()!, token: 'replacement-token' });
			return new Response(JSON.stringify({ error: { code: 'not_logged_in' } }), { status: 401 });
		}) as typeof fetch });
		await expect(api.backupExportChunk(9, 0)).rejects.toMatchObject({ status: 0, code: 'session_changed' });
		expect(session.token()).toBe('replacement-token');
		expect(sentBack).toBe(0);
	});

	it('wraps an interrupted successful export body as a download error', async () => {
		const api = new Api({ session: logged(), fetch: (async () => new Response(new ReadableStream<Uint8Array>({
			start: controller => controller.error(new Error('terminated')),
		}), { headers: { 'X-Export-Size': '5', 'X-Export-Next': '3' } })) as typeof fetch });
		await expect(api.backupExportChunk(9, 0)).rejects.toMatchObject({ status: 0, code: 'unreachable' });
	});

	it('reads the resume metrics, of one zone when asked (slice C5-8)', async () => {
		const f = fakeFetch([
			{ status: 200, body: { at: 1, zones: [], total: {}, skipped: 0 } },
			{ status: 200, body: { at: 2, zones: [], total: {}, skipped: 0 } },
		]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		expect((await api.clusterResume()).at).toBe(1);
		expect(f.calls[0].url).toBe('/api/v1/cluster/resume');
		expect(f.calls[0].init.method).toBe('GET');
		await api.clusterResume('qrg');
		expect(f.calls[1].url).toBe('/api/v1/cluster/resume?zone=qrg');
	});

	it('does not send the token to the open login routes', async () => {
		const f = fakeFetch([{ status: 200, body: { stage: 'totp', ticket: 't' } }]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		await api.login('boss', 'pw');
		const h = f.calls[0].init.headers as Record<string, string>;
		expect(h.Authorization).toBeUndefined();
		expect(JSON.parse(String(f.calls[0].init.body))).toEqual({ name: 'boss', password: 'pw', kind: 'web' });
		expect(h['Content-Type']).toBe('application/json');
	});

	it('goes back to the login page on 401 and forgets the session', async () => {
		const session = logged();
		let sentBack = 0;
		const f = fakeFetch([{ status: 401, body: { error: { code: 'not_logged_in', message: 'log in' } } }]);
		const api = new Api({ session, fetch: f.fetch, onUnauthorized: () => sentBack++ });
		const err = await api.me().catch((e) => e);
		expect(err).toBeInstanceOf(ApiError);
		expect(err.status).toBe(401);
		expect(err.code).toBe('not_logged_in');
		expect(sentBack).toBe(1);
		expect(session.get()).toBeNull();
	});

	it('a 401 without a session (a wrong password) is only an error', async () => {
		const session = new SessionStore(new MemoryStorage());
		let sentBack = 0;
		const f = fakeFetch([{ status: 401, body: { error: { code: 'login_failed', message: 'wrong' } } }]);
		const api = new Api({ session, fetch: f.fetch, onUnauthorized: () => sentBack++ });
		await expect(api.login('x', 'y')).rejects.toMatchObject({ status: 401, code: 'login_failed' });
		expect(sentBack).toBe(0);
	});

	it('submits the reviewed schedule revision once and exposes stale edits', async () => {
		const f = fakeFetch([
			{ status: 200, body: { revision: 7, schedules: [], history: [], active: null, targets: [], now: 1 } },
			{ status: 409, body: { error: { code: 'stale', message: 'Schedule changed' } } },
		]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		const state = await api.restarts();
		await expect(api.changeRestart(state.revision, { action: 'cancel', id: 12 })).rejects.toBeInstanceOf(ConflictError);
		expect(f.calls).toHaveLength(2);
		expect(f.calls[1].url).toBe('/api/v1/cluster/restarts');
		expect(JSON.parse(String(f.calls[1].init.body))).toEqual({ revision: 7, action: 'cancel', id: 12 });
	});

	it('sends token-bound dynamic base retention requests once', async () => {
		const f = fakeFetch([{ status: 200, body: { status: 'ok', retained: true, remaining_ms: 20000 } }]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		await expect(api.keepDynamicZone('zonehost-a', 'qeynos', '33333333-3333-4333-8333-333333333333'))
			.resolves.toEqual({ status: 'ok', retained: true, remaining_ms: 20000 });
		expect(f.calls).toHaveLength(1);
		expect(f.calls[0].url).toBe('/api/v1/zones/control/keep');
		expect(JSON.parse(String(f.calls[0].init.body))).toEqual({
			host: 'zonehost-a', zone: 'qeynos', token: '33333333-3333-4333-8333-333333333333',
		});
	});

	it('restarts a token-bound dynamic base once and preserves stop history', async () => {
		const result = { zone: 'qeynos', status: 'starting' as const };
		const f = fakeFetch([{ status: 200, body: result }]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		await expect(api.restartDynamicZone('zonehost-a', 'qeynos', '33333333-3333-4333-8333-333333333333')).resolves.toEqual(result);
		expect(f.calls).toHaveLength(1);
		expect(f.calls[0].url).toBe('/api/v1/zones/control/restart');
		expect(f.calls[0].init.method).toBe('POST');
		expect(JSON.parse(String(f.calls[0].init.body))).toEqual({
			host: 'zonehost-a', zone: 'qeynos', token: '33333333-3333-4333-8333-333333333333', confirm: true,
		});
	});

	it('sends a compare-and-swap live inventory move once', async () => {
		const f = fakeFetch([{ status: 200, body: { message: 'Applied' } }]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		await expect(api.call('POST players/inventory/move', { body: {
			id: 42, selection: '0123456789abcdef0123456789abcdef', action: 'move_item', from_slot: 22, to_slot: 23,
			expected_from_item_id: 1001, expected_to_item_id: 0,
		} })).resolves.toEqual({ message: 'Applied' });
		expect(f.calls).toHaveLength(1);
		expect(f.calls[0].url).toBe('/api/v1/players/inventory/move');
		expect(JSON.parse(String(f.calls[0].init.body))).toEqual({
			id: 42, selection: '0123456789abcdef0123456789abcdef', action: 'move_item', from_slot: 22, to_slot: 23,
			expected_from_item_id: 1001, expected_to_item_id: 0,
		});
	});

	it('sends an audited same-zone summon with explicit coordinates', async () => {
		const f = fakeFetch([{ status: 200, body: { message: 'Applied' } }]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		await expect(api.call('POST players/summon', { body: {
			id: 42, selection: '0123456789abcdef0123456789abcdef', action: 'summon', position: { x: 1, y: -2, z: 3 },
		} })).resolves.toEqual({ message: 'Applied' });
		expect(f.calls).toHaveLength(1);
		expect(f.calls[0].url).toBe('/api/v1/players/summon');
		expect(JSON.parse(String(f.calls[0].init.body))).toEqual({
			id: 42, selection: '0123456789abcdef0123456789abcdef', action: 'summon', position: { x: 1, y: -2, z: 3 },
		});
	});

	it('sends a compare-and-swap live inventory removal once', async () => {
		const f = fakeFetch([{ status: 200, body: { message: 'Inventory item removed.' } }]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		await expect(api.call('POST players/inventory/remove', { body: {
			id: 42, selection: '0123456789abcdef0123456789abcdef', action: 'remove_item', slot: 22, expected_item_id: 1001, force_empty: false,
		} })).resolves.toEqual({ message: 'Inventory item removed.' });
		expect(f.calls).toHaveLength(1);
		expect(f.calls[0].url).toBe('/api/v1/players/inventory/remove');
		expect(JSON.parse(String(f.calls[0].init.body))).toEqual({
			id: 42, selection: '0123456789abcdef0123456789abcdef', action: 'remove_item', slot: 22, expected_item_id: 1001, force_empty: false,
		});
	});

	it('sends explicit force-empty confirmation for a bag removal', async () => {
		const f = fakeFetch([{ status: 200, body: { message: 'Inventory item removed.' } }]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		await expect(api.call('POST players/inventory/remove', { body: {
			id: 42, selection: '0123456789abcdef0123456789abcdef', action: 'remove_item', slot: 22, expected_item_id: 1001, force_empty: true,
		} })).resolves.toEqual({ message: 'Inventory item removed.' });
		expect(JSON.parse(String(f.calls[0].init.body)).force_empty).toBe(true);
	});

	it('sends bounded player coin edits through the dedicated live inventory route', async () => {
		const f = fakeFetch([{ status: 200, body: { message: 'Player coin updated.' } }]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		await expect(api.call('POST players/inventory/coin', { body: {
			id: 42, selection: '0123456789abcdef0123456789abcdef', action: 'set_coin',
			platinum: 50, gold: 10, silver: 0, copper: 0,
		} })).resolves.toEqual({ message: 'Player coin updated.' });
		expect(f.calls[0].url).toBe('/api/v1/players/inventory/coin');
		expect(JSON.parse(String(f.calls[0].init.body))).toEqual({
			id: 42, selection: '0123456789abcdef0123456789abcdef', action: 'set_coin',
			platinum: 50, gold: 10, silver: 0, copper: 0,
		});
	});

	it('turns 409 into a ConflictError with the details', async () => {
		const details = { problems: [], warnings: [], conflicts: [{ table: 'quest_scripts', key: { path: 'a.lua' }, op: 'update', why: 'changed' }] };
		const f = fakeFetch([
			{ status: 409, body: { error: { code: 'conflict', message: 'the row changed', details } } },
			{ status: 409, body: { error: { code: 'busy', message: 'being published' } } },
		]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		const e1 = await api.publish(7).catch((e) => e);
		expect(e1).toBeInstanceOf(ConflictError);
		expect(e1.code).toBe('conflict');
		expect(e1.details).toEqual(details);
		const e2 = await api.putRow(7, { table: 'quest_scripts', key: { path: 'a.lua' }, op: 'update', base_hash: 'ab', row: { path: 'a.lua', body: 'x' } }).catch((e) => e);
		expect(e2).toBeInstanceOf(ConflictError);
		expect(e2.code).toBe('busy');
		expect(f.calls[0].url).toBe('/api/v1/changesets/7/publish');
		expect(f.calls[1].init.method).toBe('PUT');
	});

	it('reports an unreachable server and bodies that are not JSON', async () => {
		const api = new Api({
			session: logged(),
			fetch: (async () => {
				throw new TypeError('Failed to fetch');
			}) as typeof fetch,
		});
		await expect(api.status()).rejects.toMatchObject({ status: 0, code: 'unreachable' });
		const api2 = new Api({
			session: logged(),
			fetch: (async () => new Response('<html>oops</html>', { status: 502, statusText: 'Bad Gateway' })) as typeof fetch,
		});
		await expect(api2.status()).rejects.toMatchObject({ status: 502, code: 'http_502' });
	});

	it('builds paths and queries', async () => {
		expect(fillPath('changesets/{id}/rows', { id: 12 })).toBe('changesets/12/rows');
		expect(fillPath('quests/history/{sha}', { sha: 'a/b' })).toBe('quests/history/a%2Fb');
		expect(() => fillPath('jobs/{id}')).toThrow();
		expect(queryString({ path: 'qeynos2/Guard Bob.lua', empty: '', n: 0 })).toBe('?path=qeynos2%2FGuard%20Bob.lua&n=0');
		const f = fakeFetch([{ status: 200, body: { path: 'a', items: [], repository: true } }, { status: 200, body: {} }]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		await api.questHistory('qeynos2/x.lua', 5);
		expect(f.calls[0].url).toBe('/api/v1/quests/history?path=qeynos2%2Fx.lua&limit=5');
		await api.deleteRow(4, 'quest_scripts', { path: 'q/a.lua' });
		expect(f.calls[1].url).toBe('/api/v1/changesets/4/rows?table=quest_scripts&key=%7B%22path%22%3A%22q%2Fa.lua%22%7D');
		expect(f.calls[1].init.method).toBe('DELETE');
	});

	it('calls the review routes', async () => {
		const f = fakeFetch([{ status: 200, body: { id: 3 } }, { status: 200, body: { id: 3 } }, { status: 200, body: { id: 3 } }]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		await api.transition(3, 'submit');
		await api.transition(3, 'approve', 'looks fine');
		await api.transition(3, 'reject', 'no');
		expect(f.calls.map((c) => c.url)).toEqual([
			'/api/v1/changesets/3/submit',
			'/api/v1/changesets/3/approve',
			'/api/v1/changesets/3/reject',
		]);
		expect(JSON.parse(String(f.calls[1].init.body))).toEqual({ note: 'looks fine' });
	});

	it('logout forgets the session even when the server is gone', async () => {
		const session = logged();
		const api = new Api({
			session,
			fetch: (async () => {
				throw new Error('down');
			}) as typeof fetch,
		});
		await expect(api.logout()).rejects.toBeInstanceOf(ApiError);
		expect(session.get()).toBeNull();
	});

	it('refuses a route the server does not have', async () => {
		const api = new Api({ session: logged(), fetch: fakeFetch([]).fetch });
		// @ts-expect-error: not a RouteKey
		await expect(api.call('GET nothing')).rejects.toThrow('unknown route');
		expect(new Set(ROUTES).size).toBe(ROUTES.length);
	});
	it('calls the content, policy and admins routes (slice M8)', async () => {
		const f = fakeFetch([
			{ status: 200, body: { table: 'npc_types', items: [], next: null } },
			{ status: 200, body: { table: 'npc_types', key: { id: '7' }, row: {}, base_hash: 'h', editable: true } },
			{ status: 200, body: { table: 'npc_types', key: { id: '7' }, refs: [] } },
			{ status: 200, body: { schema: { sections: [] }, current: {} } },
			{ status: 200, body: { id: 3, name: 'dev', role: 'content_developer', temporary_password: 'tmp' } },
			{ status: 200, body: { id: 3 } },
			{ status: 200, body: { id: 3, temporary_password: 'tmp2' } },
		]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		await api.contentSearch('npc_types', { q: 'guard', zone: '', filters: { level: '10' }, after: '100' });
		await api.contentRow('npc_types', { id: '7' });
		await api.contentRefs('npc_types', { id: '7' });
		await api.policy(12);
		const made = await api.createAdmin('dev', 'content_developer');
		await api.changeAdmin(3, { role: 'read_only' });
		await api.resetAdmin(3);
		expect(made.temporary_password).toBe('tmp');
		expect(f.calls.map((c) => `${c.init.method} ${c.url}`)).toEqual([
			'GET /api/v1/content/npc_types?level=10&q=guard&after=100',
			'GET /api/v1/content/npc_types/row?key=%7B%22id%22%3A%227%22%7D',
			'GET /api/v1/content/npc_types/refs?key=%7B%22id%22%3A%227%22%7D',
			'GET /api/v1/policy?changeset=12',
			'POST /api/v1/admins',
			'PATCH /api/v1/admins/3',
			'POST /api/v1/admins/3/reset',
		]);
		expect(JSON.parse(String(f.calls[5].init.body))).toEqual({ role: 'read_only' });
	});

	it('sends a rebase put as the server reads it', async () => {
		const f = fakeFetch([{ status: 409, body: { error: { code: 'conflict', message: 'npc_types {"id":"7"} changed since it was read (base_hash differs)' } } }]);
		const api = new Api({ session: logged(), fetch: f.fetch });
		const put = { table: 'npc_types', key: { id: '7' }, op: 'update' as const, base_hash: 'c'.repeat(64), row: { level: '2' }, partial: true, rebase: true };
		await expect(api.putRow(4, put)).rejects.toBeInstanceOf(ConflictError);
		expect(JSON.parse(String(f.calls[0].init.body))).toEqual(put);
	});
});
