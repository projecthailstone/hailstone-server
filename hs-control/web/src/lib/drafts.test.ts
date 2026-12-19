import { describe, expect, it } from 'vitest';
import { Api } from './api';
import type { ChangeSet } from './api-types';
import { DRAFT_KEY, openDrafts, putIntoDraft, readDraft, reloadForDraft, writeDraft } from './drafts';
import { whoFrom } from './review';
import { SessionStore } from './session';
import { MemoryStorage, fakeFetch } from './testing';

const cs = (id: number, state: ChangeSet['state'], by: number) => ({ id, state, created_by_id: by, title: `#${id}` }) as ChangeSet;

describe('drafts.ts (the current draft)', () => {
	it('reloads the selector once per draft not in its list (no loop when the load fails)', () => {
		const list = [cs(1, 'draft', 2)];
		expect(reloadForDraft(false, 5, list, null)).toBe(false); // the first load is still running
		expect(reloadForDraft(true, null, list, null)).toBe(false);
		expect(reloadForDraft(true, 1, list, null)).toBe(false); // already listed
		expect(reloadForDraft(true, 5, list, null)).toBe(true); // a draft a page just made
		expect(reloadForDraft(true, 5, list, 5)).toBe(false); // asked once already: a failed load does not loop
		expect(reloadForDraft(true, 5, [], 5)).toBe(false);
		expect(reloadForDraft(true, 6, list, 5)).toBe(true); // another new draft
	});

	it('lists the change sets the caller can add rows to', () => {
		const items = [cs(1, 'draft', 2), cs(2, 'submitted', 2), cs(3, 'rejected', 2), cs(4, 'draft', 9), cs(5, 'failed', 2), cs(6, 'published', 2)];
		const dev = whoFrom({ id: 2, permissions: ['changes.edit', 'changes.submit'] });
		expect(openDrafts(items, dev).map((c) => c.id)).toEqual([1, 3, 5]);
		const owner = whoFrom({ id: 1, permissions: ['changes.edit', 'changes.approve'] });
		expect(openDrafts(items, owner).map((c) => c.id)).toEqual([1, 3, 4, 5]); // an approver edits others' drafts
		expect(openDrafts(items, whoFrom({ id: 2, permissions: [] }))).toEqual([]);
	});

	it('keeps the choice in sessionStorage', () => {
		const s = new MemoryStorage();
		expect(readDraft(s)).toBeNull();
		writeDraft(12, s);
		expect(s.getItem(DRAFT_KEY)).toBe('12');
		expect(readDraft(s)).toBe(12);
		writeDraft(null, s);
		expect(readDraft(s)).toBeNull();
		s.setItem(DRAFT_KEY, 'junk');
		expect(readDraft(s)).toBeNull();
	});

	it('puts a row into the current draft, or a new one', async () => {
		const answer = { changeset: 7, table: 'npc_types', key: { id: '1' }, op: 'update', base_hash: null, problems: [], warnings: [] };
		let f = fakeFetch([{ status: 200, body: answer }]);
		let api = new Api({ session: new SessionStore(new MemoryStorage()), fetch: f.fetch });
		const made: number[] = [];
		const put = { table: 'npc_types', key: { id: '1' }, op: 'update' as const, row: { level: '2' }, partial: true };
		let r = await putIntoDraft(api, 7, put, 'edit', (id) => made.push(id));
		expect(r).toMatchObject({ id: 7, created: false });
		expect(f.calls.map((c) => `${c.init.method} ${c.url}`)).toEqual(['PUT /api/v1/changesets/7/rows']);
		expect(JSON.parse(String(f.calls[0].init.body))).toEqual(put);

		f = fakeFetch([{ status: 201, body: { id: 9 } }, { status: 200, body: { ...answer, changeset: 9 } }]);
		api = new Api({ session: new SessionStore(new MemoryStorage()), fetch: f.fetch });
		r = await putIntoDraft(api, null, put, 'edit npc_types id=1', (id) => made.push(id));
		expect(r).toMatchObject({ id: 9, created: true });
		expect(made).toEqual([9]);
		expect(f.calls.map((c) => `${c.init.method} ${c.url}`)).toEqual(['POST /api/v1/changesets', 'PUT /api/v1/changesets/9/rows']);
		expect(JSON.parse(String(f.calls[0].init.body)).title).toBe('edit npc_types id=1');
	});
});
