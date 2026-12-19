// hs-control's API client (management.md, "The API (version 1)"). Every call carries the session token as
// `Authorization: Bearer` and never a cookie (credentials: 'omit'). A 401 ends the session and sends the GUI back
// to the login page; a 409 is a ConflictError the editors handle (a newer publish, a busy publish lock).
import type {
	Account,
	AuditFilter,
	AuditRow,
	AuditVerify,
	BackupRequested,
	BackupsAnswer,
	ClusterAnswer,
	ClusterResume,
	ChangeSet,
	ContentPage,
	ContentRow,
	Enrollment,
	History,
	HistoryVersion,
	Job,
	LoginDone,
	LoginStage,
	Me,
	NewAccount,
	Page,
	PolicyAnswer,
	PublishAnswer,
	PutRow,
	PutRowAnswer,
	QuestCheck,
	QuestDataCheck,
	QuestDataItem,
	QuestFile,
	QuestItem,
	Role,
	RouteKey,
	RowRefs,
	RowValues,
	Status,
	TableDesc,
	TestJob,
	Token,
	Validation,
} from './api-types';
import { ROUTES } from './api-types';
import type { SessionStore } from './session';

export class ApiError extends Error {
	status: number;
	code: string;
	details: unknown;
	body: unknown;
	constructor(status: number, code: string, message: string, details: unknown = null, body: unknown = null) {
		super(message);
		this.name = 'ApiError';
		this.status = status;
		this.code = code;
		this.details = details;
		this.body = body;
	}
}

/** 409: the row or script changed since it was read, or the publish lock is busy (code "busy"). */
export class ConflictError extends ApiError {
	constructor(code: string, message: string, details: unknown, body: unknown) {
		super(409, code, message, details, body);
		this.name = 'ConflictError';
	}
}

export interface ApiOptions {
	session: SessionStore;
	/** Called after a 401 cleared the session (the GUI goes to the login page). */
	onUnauthorized?: () => void;
	fetch?: typeof fetch;
	base?: string;
}

type Query = Record<string, string | number | boolean | null | undefined>;

/** "changesets/{id}/rows" + {id: 7} -> "changesets/7/rows" (each value percent-encoded). */
export function fillPath(pattern: string, params: Record<string, string | number> = {}): string {
	return pattern.replace(/\{(\w+)\}/g, (_, name: string) => {
		if (!(name in params)) throw new Error(`missing path parameter ${name} for ${pattern}`);
		return encodeURIComponent(String(params[name]));
	});
}

export function queryString(q: Query = {}): string {
	const parts: string[] = [];
	for (const [k, v] of Object.entries(q)) {
		if (v === undefined || v === null || v === '') continue;
		parts.push(`${encodeURIComponent(k)}=${encodeURIComponent(String(v))}`);
	}
	return parts.length ? `?${parts.join('&')}` : '';
}

export class Api {
	private opts: ApiOptions;
	private doFetch: typeof fetch;

	constructor(opts: ApiOptions) {
		this.opts = opts;
		this.doFetch = opts.fetch ?? globalThis.fetch.bind(globalThis);
	}

	/** One call to a route of ROUTES. */
	async call<T>(
		route: RouteKey,
		args: { params?: Record<string, string | number>; query?: Query; body?: unknown; auth?: boolean } = {},
	): Promise<T> {
		if (!(ROUTES as readonly string[]).includes(route)) throw new Error(`unknown route ${route}`);
		const space = route.indexOf(' ');
		const method = route.slice(0, space);
		const path = fillPath(route.slice(space + 1), args.params);
		const headers: Record<string, string> = { Accept: 'application/json' };
		const token = args.auth === false ? null : this.opts.session.token();
		if (token) headers.Authorization = `Bearer ${token}`;
		let body: string | undefined;
		if (args.body !== undefined) {
			headers['Content-Type'] = 'application/json';
			body = JSON.stringify(args.body);
		}
		let res: Response;
		try {
			res = await this.doFetch(`${this.opts.base ?? ''}/api/v1/${path}${queryString(args.query)}`, {
				method,
				headers,
				body,
				credentials: 'omit',
				cache: 'no-store',
				redirect: 'error',
			});
		} catch (e) {
			throw new ApiError(0, 'unreachable', `hs-control cannot be reached (${(e as Error).message})`);
		}
		const text = await res.text();
		let json: unknown = null;
		if (text) {
			try {
				json = JSON.parse(text);
			} catch {
				json = null;
			}
		}
		if (res.ok) return json as T;
		const err = (json as { error?: { code?: string; message?: string; details?: unknown } } | null)?.error;
		const code = err?.code ?? `http_${res.status}`;
		const message = err?.message ?? (res.statusText || `HTTP ${res.status}`);
		const details = err?.details ?? null;
		if (res.status === 401 && token) {
			this.opts.session.clear();
			this.opts.onUnauthorized?.();
		}
		if (res.status === 409) throw new ConflictError(code, message, details, json);
		throw new ApiError(res.status, code, message, details, json);
	}

	// --- auth ---
	health() {
		return this.call<{ ok: boolean; build: string }>('GET health', { auth: false });
	}
	login(name: string, password: string) {
		return this.call<LoginStage>('POST auth/login', { body: { name, password, kind: 'web' }, auth: false });
	}
	totp(ticket: string, code: string) {
		return this.call<LoginDone>('POST auth/totp', { body: { ticket, code }, auth: false });
	}
	async logout() {
		try {
			await this.call<{ ok: boolean }>('POST auth/logout');
		} finally {
			this.opts.session.clear();
		}
	}
	me() {
		return this.call<Me>('GET auth/me');
	}
	wsTicket() {
		return this.call<{ ticket: string; expires_in: number }>('POST auth/ws-ticket');
	}
	changePassword(old: string, next: string) {
		return this.call<{ ok: boolean }>('POST auth/password', { body: { old, new: next } });
	}
	totpEnroll() {
		return this.call<Enrollment>('POST auth/totp/enroll', { body: {} });
	}
	totpConfirm(code: string) {
		return this.call<{ ok: boolean; recovery_codes: string[] }>('POST auth/totp/confirm', { body: { code } });
	}

	// --- tokens ---
	tokens() {
		return this.call<Page<Token>>('GET tokens');
	}
	createToken(name: string, expires: string, role?: string) {
		return this.call<Token>('POST tokens', { body: { name, expires, role: role ?? '' } });
	}
	revokeToken(id: number) {
		return this.call<{ ok: boolean }>('DELETE tokens/{id}', { params: { id } });
	}

	// --- status, audit ---
	status() {
		return this.call<Status>('GET status');
	}
	audit(f: AuditFilter) {
		return this.call<Page<AuditRow>>('GET audit', { query: { ...f } });
	}
	auditVerify() {
		return this.call<AuditVerify>('GET audit/verify');
	}

	// --- resume metrics (slice C5-8) ---
	clusterResume(zone?: string) {
		return this.call<ClusterResume>('GET cluster/resume', { query: zone ? { zone } : {} });
	}

	// --- the zone hosts and placement (slice H5-7) ---
	cluster() {
		return this.call<ClusterAnswer>('GET cluster');
	}
	hostDrain(name: string, deadline_s?: number) {
		return this.call<{ host: string; draining: boolean; deadline_s: number; deadline_at: number }>(
			'POST hosts/{name}/drain',
			{ params: { name }, body: deadline_s ? { deadline_s } : {} },
		);
	}
	hostAction(name: string, action: 'undrain' | 'shutdown') {
		const route = `POST hosts/{name}/${action}` as RouteKey;
		return this.call<{ host: string; how?: string }>(route, { params: { name }, body: {} });
	}
	zoneAction(zone: string, instance: number, action: 'stop' | 'isolate' | 'clear', body: Record<string, unknown> = {}) {
		const route = `POST zones/{zone}/{instance}/${action}` as RouteKey;
		return this.call<{ zone: string; host?: string; note?: string }>(route, { params: { zone, instance }, body });
	}

	// --- backups (slices D5-10, D5-11) ---
	backups(q: { kind?: string; limit?: number; after?: string } = {}) {
		return this.call<BackupsAnswer>('GET backups', { query: { ...q } });
	}
	backupRun(kind: 'dump' | 'archive' | 'restore_test', from?: 'disk' | 'lan') {
		return this.call<BackupRequested>('POST backups/run', { body: from ? { kind, from } : { kind } });
	}
	questsReload(zones: '*' | string[], reset_timers = false) {
		return this.call<{ sent: number; zones: unknown; not_running: string[] }>('POST quests/reload', {
			body: { zones, reset_timers },
		});
	}

	// --- quests ---
	quests(q: { q?: string; prefix?: string; after?: string; limit?: number } = {}) {
		return this.call<Page<QuestItem>>('GET quests', { query: q });
	}
	questFile(path: string) {
		return this.call<QuestFile>('GET quests/file', { query: { path } });
	}
	questCheck(path: string, body: string) {
		return this.call<QuestCheck>('POST quests/check', { body: { path, body } });
	}
	questHistory(path: string, limit = 100) {
		return this.call<History>('GET quests/history', { query: { path, limit } });
	}
	questVersion(path: string, sha: string) {
		return this.call<HistoryVersion>('GET quests/history/{sha}', { params: { sha }, query: { path } });
	}
	questRestore(path: string, sha: string, changeset?: number) {
		return this.call<PutRowAnswer & { restored: unknown }>('POST quests/restore', {
			body: { path, sha, changeset: changeset ?? null },
		});
	}
	questTests(paths: string[], changeset?: number) {
		return this.call<TestJob>('POST quests/tests', { body: { paths, changeset: changeset ?? null } });
	}
	job(id: number, after = 0) {
		return this.call<Job>('GET jobs/{id}', { params: { id }, query: { after } });
	}

	// --- quest data (slice M9) ---
	questData(q: { q?: string; after?: string; limit?: number } = {}) {
		return this.call<Page<QuestDataItem>>('GET quest-data', { query: q });
	}
	questDataSchema() {
		return this.call<unknown>('GET quest-data/schema');
	}
	questDataCheck(document: string) {
		return this.call<QuestDataCheck>('POST quest-data/check', { body: { document } });
	}

	// --- change sets ---
	changesets(state = '', after = '') {
		return this.call<Page<ChangeSet>>('GET changesets', { query: { state, after } });
	}
	changeset(id: number) {
		return this.call<ChangeSet>('GET changesets/{id}', { params: { id } });
	}
	createChangeset(title: string, description = '') {
		return this.call<ChangeSet>('POST changesets', { body: { title, description } });
	}
	putRow(id: number, row: PutRow) {
		return this.call<PutRowAnswer>('PUT changesets/{id}/rows', { params: { id }, body: row });
	}
	deleteRow(id: number, table: string, key: RowValues) {
		return this.call<{ changeset: number; removed: boolean }>('DELETE changesets/{id}/rows', {
			params: { id },
			query: { table, key: JSON.stringify(key) },
		});
	}
	validate(id: number) {
		return this.call<Validation & { ok: boolean; message?: string }>('POST changesets/{id}/validate', { params: { id }, body: {} });
	}
	/** 200 published; 202 submitted for review (a content developer's publish). */
	publish(id: number, opts: { spawns?: 'next_boot' | 'repop'; reset_quest_timers?: boolean } = {}) {
		return this.call<PublishAnswer>('POST changesets/{id}/publish', { params: { id }, body: opts });
	}
	transition(id: number, action: 'submit' | 'approve' | 'reject' | 'abandon', note = '') {
		const route = `POST changesets/{id}/${action}` as RouteKey;
		return this.call<ChangeSet>(route, { params: { id }, body: { note } });
	}
	revert(id: number) {
		return this.call<ChangeSet>('POST changesets/{id}/revert', { params: { id }, body: {} });
	}

	// --- content (slice M8 pages over M6's endpoints) ---
	contentTables() {
		return this.call<{ tables: TableDesc[] }>('GET content/tables');
	}
	/** `filters`: descriptor columns (?<column>=value); `after` is the offset `next` gave. */
	contentSearch(table: string, q: { q?: string; zone?: string; after?: string; limit?: number; filters?: Record<string, string> } = {}) {
		const { filters, ...rest } = q;
		return this.call<ContentPage>('GET content/{table}', { params: { table }, query: { ...(filters ?? {}), ...rest } });
	}
	contentRow(table: string, key: RowValues) {
		return this.call<ContentRow>('GET content/{table}/row', { params: { table }, query: { key: JSON.stringify(key) } });
	}
	contentRefs(table: string, key: RowValues) {
		return this.call<RowRefs>('GET content/{table}/refs', { params: { table }, query: { key: JSON.stringify(key) } });
	}
	policy(changeset?: number | null) {
		return this.call<PolicyAnswer>('GET policy', { query: { changeset: changeset ?? undefined } });
	}

	// --- admins (admins.manage) ---
	admins() {
		return this.call<Page<Account>>('GET admins');
	}
	createAdmin(name: string, role: Role) {
		return this.call<NewAccount>('POST admins', { body: { name, role } });
	}
	changeAdmin(id: number, change: { role?: Role; disabled?: boolean; grants?: string[] }) {
		return this.call<Account>('PATCH admins/{id}', { params: { id }, body: change });
	}
	resetAdmin(id: number) {
		return this.call<{ id: number; temporary_password: string }>('POST admins/{id}/reset', { params: { id }, body: {} });
	}
}
