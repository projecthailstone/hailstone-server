import { describe, expect, it } from 'vitest';
import { href, parseHash } from './router';

describe('router.ts', () => {
	it('parses the pages', () => {
		expect(parseHash('').name).toBe('status');
		expect(parseHash('#/').name).toBe('status');
		expect(parseHash('#/login').name).toBe('login');
		expect(parseHash('#/changesets/42')).toEqual({ name: 'changeset', params: { id: '42' }, query: {} });
		expect(parseHash('#/changesets/042').name).toBe('notfound');
		const q = parseHash('#/quests/edit?path=qeynos2%2FGuard%20Bob.lua&changeset=3');
		expect(q.name).toBe('quest');
		expect(q.query).toEqual({ path: 'qeynos2/Guard Bob.lua', changeset: '3' });
		expect(parseHash('#/nowhere').name).toBe('notfound');
	});

	it('parses the content pages (slice M8)', () => {
		expect(parseHash('#/content').name).toBe('content');
		expect(parseHash('#/content/npc_types?q=guard')).toEqual({ name: 'table', params: { table: 'npc_types' }, query: { q: 'guard' } });
		const row = parseHash(href('/content/spells_new/row', { key: JSON.stringify({ id: '3' }) }));
		expect(row.name).toBe('row');
		expect(row.params).toEqual({ table: 'spells_new' });
		expect(JSON.parse(row.query.key)).toEqual({ id: '3' });
		expect(parseHash('#/content/bad-name').name).toBe('notfound');
		expect(parseHash('#/policy?changeset=4').query).toEqual({ changeset: '4' });
		expect(parseHash('#/admins').name).toBe('admins');
	});

	it('parses the quest data pages (slice M9)', () => {
		expect(parseHash('#/questdata?q=tillin')).toEqual({ name: 'questdata', params: {}, query: { q: 'tillin' } });
		const e = parseHash(href('/questdata/edit', { name: 'qeynos/Captain_Tillin', new: 1 }));
		expect(e.name).toBe('questdataedit');
		expect(e.query).toEqual({ name: 'qeynos/Captain_Tillin', new: '1' });
	});

	it('builds links that parse back', () => {
		const h = href('/quests/edit', { path: 'a/b c.lua', changeset: 5, empty: '' });
		expect(h).toBe('#/quests/edit?path=a%2Fb+c.lua&changeset=5');
		expect(parseHash(h).query).toEqual({ path: 'a/b c.lua', changeset: '5' });
	});
	it('parses the cluster page', () => {
		expect(parseHash('#/cluster').name).toBe('cluster');
		expect(parseHash('#/cluster/x').name).toBe('notfound');
	});
});
