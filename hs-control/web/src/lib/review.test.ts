import { describe, expect, it } from 'vitest';
import type { ChangeSetState } from './api-types';
import { decide, offers, whoFrom, type Action, type SetInfo } from './review';

// hs-control's roles (hs-control/auth/roles.cpp) as permission lists
const PERMS: Record<string, string[]> = {
	owner: ['changes.edit', 'changes.submit', 'changes.publish', 'changes.approve', 'quests.edit'],
	admin: ['changes.edit', 'changes.submit', 'changes.publish', 'changes.approve', 'quests.edit'],
	gm: [],
	content_developer: ['changes.edit', 'changes.submit'],
	read_only: [],
};
const as = (role: string, id: number) => whoFrom({ id, permissions: PERMS[role] });
const dev = as('content_developer', 2);
const dev2 = as('content_developer', 4);
const owner = as('owner', 1);
const admin = as('admin', 3);
const set = (state: ChangeSetState, created_by = 2, scripts = false): SetInfo => ({ state, created_by, scripts });
const ids = (s: SetInfo, w = dev) => offers(s, w).buttons.map((b) => b.id);

describe('review.ts (change set states and the review rule)', () => {
	it('a content developer submits instead of publishing', () => {
		const d = decide('publish', set('draft'), dev);
		expect(d).toMatchObject({ allowed: true, next: 'submitted', review: true });
		expect(ids(set('draft'))).toEqual(['validate', 'submit-review', 'abandon']);
		expect(offers(set('draft'), dev).buttons.find((b) => b.id === 'submit-review')?.label).toBe('Submit for review');
		// failed and rejected sets are edited and submitted again
		expect(ids(set('rejected'))).toEqual(['validate', 'submit-review', 'abandon']);
		expect(ids(set('failed'))).toEqual(['validate', 'submit-review', 'abandon']);
		// once submitted, it waits
		expect(ids(set('submitted'))).toEqual(['validate', 'abandon']);
		expect(offers(set('submitted'), dev).waiting).toContain('Waiting for an admin or owner');
		expect(decide('publish', set('submitted'), dev)).toMatchObject({ allowed: false, status: 409 });
		expect(decide('approve', set('submitted'), dev)).toMatchObject({ allowed: false, status: 403 });
		// an approved set is published by an admin or owner
		expect(ids(set('approved'))).toEqual(['validate', 'abandon']);
		expect(offers(set('approved'), dev).waiting).toContain('an admin or owner publishes it');
	});

	it('another content developer cannot touch it', () => {
		expect(decide('edit', set('draft'), dev2)).toMatchObject({ allowed: false, status: 403 });
		expect(decide('publish', set('draft'), dev2)).toMatchObject({ allowed: false, status: 403 });
		expect(ids(set('draft'), dev2)).toEqual(['validate']);
	});

	it('an owner or admin publishes their own directly, and may still ask for review', () => {
		const mine = set('draft', 1);
		expect(decide('publish', mine, owner)).toMatchObject({ allowed: true, next: 'published', review: false });
		expect(ids(mine, owner)).toEqual(['validate', 'publish', 'submit', 'abandon']);
		// their own submitted set is reviewed by someone else
		expect(decide('approve', set('submitted', 1), owner)).toMatchObject({ allowed: false, status: 403 });
		expect(ids(set('submitted', 1), owner)).toEqual(['validate', 'abandon']);
		expect(offers(set('submitted', 1), owner).waiting).toContain('other than its author');
	});

	it('an approver reviews a submitted set', () => {
		const s = set('submitted');
		expect(ids(s, owner)).toEqual(['validate', 'approve-publish', 'approve', 'reject', 'abandon']);
		expect(offers(s, owner).waiting).toBe('');
		expect(decide('approve', s, admin).next).toBe('approved');
		expect(decide('reject', s, admin).next).toBe('rejected');
		// approved: published by any approver (the author too), or rejected by another
		expect(ids(set('approved'), admin)).toEqual(['validate', 'publish-approved', 'reject', 'abandon']);
		expect(ids(set('approved', 3), admin)).toEqual(['validate', 'publish-approved', 'abandon']);
		// a draft of someone else is theirs to publish
		expect(decide('publish', set('draft'), owner)).toMatchObject({ allowed: false, status: 403 });
	});

	it('scripts need quests.edit at every step', () => {
		const s = set('draft', 2, true);
		expect(decide('edit', s, dev)).toMatchObject({ allowed: false, status: 403 });
		expect(decide('publish', s, dev).allowed).toBe(false);
		const sub = set('submitted', 2, true);
		expect(decide('approve', sub, owner).allowed).toBe(true);
		const noScripts = whoFrom({ id: 9, permissions: ['changes.edit', 'changes.submit', 'changes.publish', 'changes.approve'] });
		expect(decide('approve', sub, noScripts)).toMatchObject({ allowed: false, status: 403 });
		expect(offers(sub, noScripts).waiting).toContain('quests.edit');
	});

	it('published and abandoned sets are done: only a revert', () => {
		expect(ids(set('published', 1), owner)).toEqual(['revert']);
		expect(ids(set('published'), dev)).toEqual(['revert']);
		expect(ids(set('abandoned', 1), owner)).toEqual([]);
		expect(decide('revert', set('draft'), owner)).toMatchObject({ allowed: false, status: 409 });
		const readOnly = whoFrom({ id: 5, permissions: [] });
		expect(ids(set('published'), readOnly)).toEqual([]);
		expect(ids(set('draft'), readOnly)).toEqual([]);
	});

	it('agrees with every action and state combination it is asked about', () => {
		const actions: Action[] = ['edit', 'submit', 'approve', 'reject', 'publish', 'abandon', 'revert'];
		const states: ChangeSetState[] = ['draft', 'submitted', 'approved', 'rejected', 'published', 'abandoned', 'failed'];
		for (const a of actions) {
			for (const st of states) {
				const d = decide(a, set(st, 1), owner);
				// an allowed action names the state it leads to; a refused one says why with 403 or 409
				if (d.allowed) expect(d.next).toBeTruthy();
				else expect([403, 409]).toContain(d.status);
				expect(d.allowed || d.message.length > 0).toBe(true);
			}
		}
	});
});
