// The login session (management.md, "Security on every request"): the session token lives in sessionStorage only,
// per tab and gone when the tab closes. Never a cookie (a cookie would be sent to every localhost service the
// tunnel reaches, Spire included) and never localStorage (it would outlive the tab and be shared between tabs).
import type { Me, Role } from './api-types';

export interface Session {
	token: string;
	expires: number; // unix seconds
	admin: Me;
	role: Role;
	must_change_password: boolean;
}

export const SESSION_KEY = 'hs-control.session';

type Listener = (s: Session | null) => void;

export class SessionStore {
	private storage: Storage;
	private listeners = new Set<Listener>();

	constructor(storage: Storage = globalThis.sessionStorage) {
		this.storage = storage;
	}

	get(): Session | null {
		const text = this.storage.getItem(SESSION_KEY);
		if (!text) return null;
		try {
			const s = JSON.parse(text) as Session;
			if (typeof s?.token !== 'string' || !s.token || !s.admin) {
				this.storage.removeItem(SESSION_KEY);
				return null;
			}
			return s;
		} catch {
			this.storage.removeItem(SESSION_KEY);
			return null;
		}
	}

	token(): string | null {
		return this.get()?.token ?? null;
	}

	set(s: Session): void {
		this.storage.setItem(SESSION_KEY, JSON.stringify(s));
		this.emit(s);
	}

	/** Changes the stored session (who the server says we are now); nothing without one. */
	update(change: Partial<Omit<Session, 'token'>>): void {
		const s = this.get();
		if (!s) return;
		const next = { ...s, ...change };
		this.storage.setItem(SESSION_KEY, JSON.stringify(next));
		this.emit(next);
	}

	clear(): void {
		const had = this.storage.getItem(SESSION_KEY) !== null;
		this.storage.removeItem(SESSION_KEY);
		if (had) this.emit(null);
	}

	subscribe(fn: Listener): () => void {
		this.listeners.add(fn);
		return () => this.listeners.delete(fn);
	}

	private emit(s: Session | null) {
		for (const fn of this.listeners) fn(s);
	}
}

/** Whether the session's permissions include `p`. */
export function can(s: Session | null, p: string): boolean {
	return !!s && s.admin.permissions.includes(p as never);
}
