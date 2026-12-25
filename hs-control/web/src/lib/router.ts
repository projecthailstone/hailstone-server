// The hash router (management.md, "Web GUI": hs-control serves only index.html and assets/, so every page is a
// #/ path): "#/quests/edit?path=qeynos2%2FGuard.lua" -> {name: "quest", params: {}, query: {path: "qeynos2/Guard.lua"}}.
// Content (slice M8): "#/content", "#/content/npc_types?q=guard", "#/content/npc_types/row?key=%7B%22id%22%3A%221%22%7D"
// (new=1 for a new row, like=<key> to copy one), "#/policy", "#/admins".
// Quest data (slice M9): "#/questdata", "#/questdata/edit?name=qeynos%2FCaptain_Tillin" (new=1 for a new quest).
// Cluster (slice H5-7): "#/cluster", the zone hosts and placement.

export type RouteName =
	| 'login'
	| 'status'
	| 'quest-api'
	| 'quests'
	| 'quest'
	| 'changesets'
	| 'changeset'
	| 'audit'
	| 'account'
	| 'tokens'
	| 'tools'
	| 'guide'
	| 'content'
	| 'titles'
	| 'flags'
	| 'table'
	| 'row'
	| 'policy'
	| 'admins'
	| 'questdata'
	| 'questdataedit'
	| 'chat'
	| 'storage'
	| 'zone-map'
	| 'npc-search'
	| 'npc-spell-lists'
	| 'bot-spell-lists'
	| 'evolving-items'
	| 'merchants'
	| 'loot'
	| 'factions'
	| 'tasks'
	| 'tradeskills'
	| 'spawn-editor'
	| 'item-icons'
	| 'asset-viewer'
	| 'client-files'
	| 'configuration'
	| 'quest-state'
	| 'support'
	| 'crashes'
	| 'players'
	| 'rules'
	| 'logs'
	| 'local-logs'
	| 'player-events'
	| 'accounts'
	| 'live'
	| 'cluster'
	| 'deploy'
	| 'notfound';

export interface Route {
	name: RouteName;
	params: Record<string, string>;
	query: Record<string, string>;
}

const TABLE: [RegExp, RouteName, string[]][] = [
	[/^\/?$/, 'status', []],
	[/^\/status$/, 'status', []],
	[/^\/login$/, 'login', []],
	[/^\/quest-api$/, 'quest-api', []],
	[/^\/quests$/, 'quests', []],
	[/^\/quests\/edit$/, 'quest', []],
	[/^\/changesets$/, 'changesets', []],
	[/^\/changesets\/([1-9][0-9]*)$/, 'changeset', ['id']],
	[/^\/audit$/, 'audit', []],
	[/^\/account$/, 'account', []],
	[/^\/tokens$/, 'tokens', []],
	[/^\/tools$/, 'tools', []],
	[/^\/guide$/, 'guide', []],
	[/^\/content$/, 'content', []],
	[/^\/titles$/, 'titles', []],
	[/^\/flags$/, 'flags', []],
	[/^\/content\/([A-Za-z0-9_]+)$/, 'table', ['table']],
	[/^\/content\/([A-Za-z0-9_]+)\/row$/, 'row', ['table']],
	[/^\/policy$/, 'policy', []],
	[/^\/admins$/, 'admins', []],
	[/^\/questdata$/, 'questdata', []],
	[/^\/questdata\/edit$/, 'questdataedit', []],
	[/^\/chat$/, 'chat', []],
	[/^\/storage$/, 'storage', []],
	[/^\/zone-map$/, 'zone-map', []],
	[/^\/npc-search$/, 'npc-search', []],
	[/^\/npc-spell-lists$/, 'npc-spell-lists', []],
	[/^\/bot-spell-lists$/, 'bot-spell-lists', []],
	[/^\/evolving-items$/, 'evolving-items', []],
	[/^\/merchants$/, 'merchants', []],
	[/^\/loot$/, 'loot', []],
	[/^\/factions$/, 'factions', []],
	[/^\/tasks$/, 'tasks', []],
	[/^\/tradeskills$/, 'tradeskills', []],
	[/^\/spawn-editor$/, 'spawn-editor', []],
	[/^\/item-icons$/, 'item-icons', []],
	[/^\/asset-viewer$/, 'asset-viewer', []],
	[/^\/client-files$/, 'client-files', []],
	[/^\/configuration$/, 'configuration', []],
	[/^\/quest-state$/, 'quest-state', []],
	[/^\/support$/, 'support', []],
	[/^\/crashes$/, 'crashes', []],
	[/^\/players$/, 'players', []],
	[/^\/rules$/, 'rules', []],
	[/^\/logs$/, 'logs', []],
	[/^\/local-logs$/, 'local-logs', []],
	[/^\/player-events$/, 'player-events', []],
	[/^\/accounts$/, 'accounts', []],
	[/^\/live$/, 'live', []],
	[/^\/cluster$/, 'cluster', []],
	[/^\/deploy$/, 'deploy', []],
];

export function parseHash(hash: string): Route {
	const h = hash.replace(/^#/, '');
	const q = h.indexOf('?');
	const path = q < 0 ? h : h.slice(0, q);
	const query: Record<string, string> = {};
	if (q >= 0) {
		for (const [k, v] of new URLSearchParams(h.slice(q + 1))) query[k] = v;
	}
	for (const [re, name, names] of TABLE) {
		const m = re.exec(path);
		if (m) {
			const params: Record<string, string> = {};
			names.forEach((n, i) => (params[n] = decodeURIComponent(m[i + 1])));
			return { name, params, query };
		}
	}
	return { name: 'notfound', params: {}, query };
}

/** "#/quests/edit?path=a%2Fb.lua" from a path and a query. */
export function href(path: string, query: Record<string, string | number | undefined | null> = {}): string {
	const qs = new URLSearchParams();
	for (const [k, v] of Object.entries(query)) if (v !== undefined && v !== null && v !== '') qs.set(k, String(v));
	const s = qs.toString();
	return `#${path}${s ? `?${s}` : ''}`;
}

export function go(path: string, query: Record<string, string | number | undefined | null> = {}): void {
	globalThis.location.hash = href(path, query);
}

/** The address bar to `path` without a navigation (no hashchange, the page stays as it is). */
export function replace(path: string, query: Record<string, string | number | undefined | null> = {}): void {
	globalThis.history.replaceState(globalThis.history.state, '', href(path, query));
}

type LeaveGuard = (newHash: string) => boolean;
let leaveGuard: LeaveGuard | null = null;

export function setLeaveGuard(fn: LeaveGuard) {
	leaveGuard = fn;
	return () => { if (leaveGuard === fn) leaveGuard = null; };
}

export const checkLeave = (newHash: string) => leaveGuard?.(newHash) ?? true;
