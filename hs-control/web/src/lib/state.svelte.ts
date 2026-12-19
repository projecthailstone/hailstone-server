// The GUI's shared state: the session (sessionStorage), the API client and the one WebSocket.
import { Api } from './api';
import type { TableDesc } from './api-types';
import { readDraft, writeDraft } from './drafts';
import { whoFrom, type Who } from './review';
import { go, parseHash, type Route } from './router';
import { type Session, SessionStore } from './session';
import { LiveSocket, type SocketState } from './ws';

export const sessions = new SessionStore();

export const app = $state<{ session: Session | null; route: Route; socket: SocketState; notice: string; draft: number | null }>({
	session: sessions.get(),
	route: parseHash(globalThis.location?.hash ?? ''),
	socket: 'idle',
	notice: '',
	draft: readDraft(globalThis.sessionStorage),
});

sessions.subscribe((s) => {
	app.session = s;
	if (!s) setDraft(null);
});

/** The change set the Content and Policy pages add rows to (per tab). */
export function setDraft(id: number | null): void {
	app.draft = id;
	writeDraft(id, globalThis.sessionStorage);
}

export const api = new Api({
	session: sessions,
	onUnauthorized: () => {
		socket.stop();
		app.notice = 'Your session ended: log in again.';
		go('/login');
	},
});

export const socket = new LiveSocket({
	ticket: async () => (await api.wsTicket()).ticket,
	onSessionEnded: () => {
		sessions.clear();
		app.notice = 'Your session ended: log in again.';
		go('/login');
	},
	onState: (s) => {
		app.socket = s;
	},
});

/** Whether the logged-in caller has a permission. */
export function can(p: string): boolean {
	return !!app.session && app.session.admin.permissions.includes(p as never);
}

/** The caller as the review rule sees it (review.ts). */
export function who(): Who {
	return whoFrom(app.session?.admin);
}

// The table descriptors, read once per page load (hs-control reads them at its start; a restart changes them).
let tables: Promise<TableDesc[]> | null = null;
export function contentTables(): Promise<TableDesc[]> {
	if (!tables) {
		tables = api.contentTables().then(
			(r) => r.tables,
			(e) => {
				tables = null;
				throw e;
			},
		);
	}
	return tables;
}
