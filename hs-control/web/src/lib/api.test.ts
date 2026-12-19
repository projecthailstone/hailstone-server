import { describe, expect, it } from 'vitest';
import { Api, ApiError, ConflictError, fillPath, queryString } from './api';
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
