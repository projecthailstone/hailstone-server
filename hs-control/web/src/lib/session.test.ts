import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import { SESSION_KEY, SessionStore, can, type Session } from './session';
import { MemoryStorage } from './testing';

const session: Session = {
	token: 'tok-1',
	expires: 2000000000,
	role: 'admin',
	must_change_password: false,
	admin: {
		id: 3,
		name: 'ada',
		role: 'admin',
		permissions: ['status.read', 'quests.read'],
		kind: 'web',
		via_token: false,
		must_change_password: false,
	},
};

describe('session.ts', () => {
	let cookieWrites = 0;
	let local: MemoryStorage;
	const g = globalThis as Record<string, unknown>;

	beforeEach(() => {
		cookieWrites = 0;
		local = new MemoryStorage();
		// a document whose cookie jar counts writes, and a localStorage that must stay untouched
		g.document = {
			get cookie() {
				return '';
			},
			set cookie(_v: string) {
				cookieWrites++;
			},
		};
		g.localStorage = local;
	});
	afterEach(() => {
		delete g.document;
		delete g.localStorage;
		delete g.sessionStorage;
	});

	it('keeps the token in the given sessionStorage only: no cookie, no localStorage', () => {
		const storage = new MemoryStorage();
		const s = new SessionStore(storage);
		s.set(session);
		expect(storage.getItem(SESSION_KEY)).toContain('tok-1');
		expect(s.token()).toBe('tok-1');
		expect(cookieWrites).toBe(0);
		expect(local.writes).toEqual([]);
		expect(local.length).toBe(0);
	});

	it('uses globalThis.sessionStorage by default', () => {
		const storage = new MemoryStorage();
		g.sessionStorage = storage;
		const s = new SessionStore();
		s.set(session);
		expect(storage.writes).toEqual([SESSION_KEY]);
		expect(local.writes).toEqual([]);
	});

	it('clears, and tells listeners', () => {
		const s = new SessionStore(new MemoryStorage());
		const seen: (Session | null)[] = [];
		const off = s.subscribe((x) => seen.push(x));
		s.set(session);
		s.update({ must_change_password: true });
		s.clear();
		s.clear(); // nothing stored: no second event
		off();
		s.set(session);
		expect(seen.map((x) => x?.must_change_password ?? null)).toEqual([false, true, null]);
		expect(s.get()?.token).toBe('tok-1');
	});

	it('drops what is not a session', () => {
		const storage = new MemoryStorage();
		const s = new SessionStore(storage);
		storage.setItem(SESSION_KEY, '{not json');
		expect(s.get()).toBeNull();
		expect(storage.getItem(SESSION_KEY)).toBeNull();
		storage.setItem(SESSION_KEY, JSON.stringify({ token: '' }));
		expect(s.get()).toBeNull();
	});

	it('answers permissions', () => {
		expect(can(session, 'quests.read')).toBe(true);
		expect(can(session, 'quests.edit')).toBe(false);
		expect(can(null, 'quests.read')).toBe(false);
	});
});
