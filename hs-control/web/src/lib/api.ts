// hs-control's API client (management.md, "The API (version 1)"). Every call carries the session token as
// `Authorization: Bearer` and never a cookie (credentials: 'omit'). A 401 ends the session and sends the GUI back
// to the login page; a 409 is a ConflictError the editors handle (a newer publish, a busy publish lock).
import type {
	Account,
	AuditFilter,
	AuditRow,
	AuditVerify,
	BackupRequested,
	BackupExportOptions,
	BackupsAnswer,
	ClusterAnswer,
	ClusterResume,
	RestartState,
	RestartChange,
	ChangeSet,
	ContentPage,
	ContentRow,
	DefinitionChange,
	DefinitionKind,
	DefinitionPage,
	FlagUsage,
	TitleGrant,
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

/** Parse the HTTP Retry-After forms; malformed or absent values use the server's one-second guidance. */
export function retryAfterDelayMs(header: string | null, now = Date.now()): number {
	const value = header?.replace(/^[\t ]+|[\t ]+$/g, '') ?? '';
	if (/^\d+$/.test(value)) {
		const seconds = Number(value);
		return Number.isFinite(seconds) ? Math.min(Math.max(seconds * 1000, 250), 60_000) : 60_000;
	}
	const shortDays = ['sun', 'mon', 'tue', 'wed', 'thu', 'fri', 'sat'];
	const months = ['jan', 'feb', 'mar', 'apr', 'may', 'jun', 'jul', 'aug', 'sep', 'oct', 'nov', 'dec'];
	const imf = /^(Mon|Tue|Wed|Thu|Fri|Sat|Sun), (\d{2}) ([A-Z][a-z]{2}) (\d{4}) (\d{2}):(\d{2}):(\d{2}) GMT$/i.exec(value);
	const rfc850 = /^(Monday|Tuesday|Wednesday|Thursday|Friday|Saturday|Sunday), (\d{2})-([A-Z][a-z]{2})-(\d{2}) (\d{2}):(\d{2}):(\d{2}) GMT$/i.exec(value);
	const asctime = /^(Mon|Tue|Wed|Thu|Fri|Sat|Sun) ([A-Z][a-z]{2}) (\d{2}| \d) (\d{2}):(\d{2}):(\d{2}) (\d{4})$/i.exec(value);
	if (!imf && !rfc850 && !asctime) return 1000;
	const weekday = (imf?.[1] ?? rfc850?.[1] ?? asctime?.[1] ?? '').slice(0, 3).toLowerCase();
	const monthText = (imf?.[3] ?? rfc850?.[3] ?? asctime?.[2] ?? '').toLowerCase();
	const month = months.indexOf(monthText);
	const day = Number(imf?.[2] ?? rfc850?.[2] ?? asctime?.[3]);
	const hour = Number(imf?.[5] ?? rfc850?.[5] ?? asctime?.[4]);
	const minute = Number(imf?.[6] ?? rfc850?.[6] ?? asctime?.[5]);
	const second = Number(imf?.[7] ?? rfc850?.[7] ?? asctime?.[6]);
	let year = Number(imf?.[4] ?? asctime?.[7] ?? rfc850?.[4]);
	if (month < 0 || day < 1 || hour > 23 || minute > 59 || second > 60) return 1000;
	const checkedSecond = Math.min(second, 59);
	if (rfc850) {
		const currentYear = new Date(now).getUTCFullYear();
		year += Math.floor(currentYear / 100) * 100;
		const limit = new Date(now);
		limit.setUTCFullYear(currentYear + 50);
		const candidate = new Date(0);
		candidate.setUTCFullYear(year, month, day);
		candidate.setUTCHours(hour, minute, checkedSecond + (second === 60 ? 1 : 0), 0);
		if (candidate.getTime() > limit.getTime()) year -= 100;
	}
	const date = new Date(0);
	date.setUTCFullYear(year, month, day);
	date.setUTCHours(hour, minute, checkedSecond, 0);
	if (date.getUTCFullYear() !== year || date.getUTCMonth() !== month || date.getUTCDate() !== day ||
	    date.getUTCHours() !== hour || date.getUTCMinutes() !== minute || date.getUTCSeconds() !== checkedSecond ||
	    shortDays[date.getUTCDay()] !== weekday) return 1000;
	return Math.min(Math.max(date.getTime() + (second === 60 ? 1000 : 0) - now, 250), 60_000);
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
		const download = route === 'GET client-files';
		const headers: Record<string, string> = { Accept: download ? 'text/plain' : 'application/json' };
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
		if (res.ok && download) {
			if (!/^text\/plain(?:;|$)/i.test(res.headers.get('Content-Type') ?? ''))
				throw new ApiError(502, 'invalid_file', 'Unexpected client file format.');
			return await res.blob() as T;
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
	startZone(zone: string) {
		return this.call<{ status: string; boot?: number }>('POST zones/{zone}/start', { params: { zone }, body: { confirm: true } });
	}
	stopDynamicZone(host: string, zone: string, token: string) {
		return this.call<{ zone: string; status: string }>('POST zones/control/stop', {
			body: { host, zone, token, confirm: true },
		});
	}
	restartDynamicZone(host: string, zone: string, token: string) {
		return this.call<{ zone: string; status: 'starting' | 'running' | 'unknown' | 'unavailable' | 'stale'; previous_stopped?: true; message?: string }>('POST zones/control/restart', {
			body: { host, zone, token, confirm: true },
		});
	}
	keepDynamicZone(host: string, zone: string, token: string) {
		return this.call<{ status: string; retained: boolean; remaining_ms: number }>('POST zones/control/keep', {
			body: { host, zone, token },
		});
	}
	zoneControlStatus(host: string, zone: string) {
		return this.call<{ status: string; active?: boolean; occupied?: boolean; static?: boolean; token?: string; retained?: boolean; remaining_ms?: number }>(
			'GET zones/control/status', { query: { host, zone } },
		);
	}
	restarts() {
		return this.call<RestartState>('GET cluster/restarts');
	}
	changeRestart(revision: number, change: RestartChange) {
		return this.call<RestartState>('POST cluster/restarts', { body: { ...change, revision } });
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
	backupExport(options: BackupExportOptions) {
		return this.call<{ id: number; state: 'queued' }>('POST backups/export', { body: options });
	}
	backupExportCancel(id: number) {
		return this.call<{ cancelled: boolean }>('POST backups/export/{id}/cancel', { params: { id }, body: {} });
	}
	async backupExportChunk(id: number, offset: number): Promise<{ blob: Blob; size: number; next: number; filename: string }> {
		const route: RouteKey = 'GET backups/export/{id}/chunk';
		const token = this.opts.session.token();
		let res: Response;
		for (let attempt = 0; ; attempt++) {
			if (this.opts.session.token() !== token)
				throw new ApiError(0, 'session_changed', 'The session changed during the export download.');
			try {
				res = await this.doFetch(`${this.opts.base ?? ''}/api/v1/${fillPath(route.slice(route.indexOf(' ') + 1), { id })}${queryString({ offset })}`, {
					method: 'GET', headers: token ? { Authorization: `Bearer ${token}` } : {}, credentials: 'omit', cache: 'no-store', redirect: 'error',
				});
			} catch (e) {
				throw new ApiError(0, 'unreachable', `hs-control cannot be reached (${(e as Error).message})`);
			}
			if (this.opts.session.token() !== token) {
				try { await res.body?.cancel(); } catch {}
				throw new ApiError(0, 'session_changed', 'The session changed during the export download.');
			}
			if (res.status !== 429 || attempt >= 5) break;
			const serverNow = Date.parse(res.headers.get('Date') ?? '');
			const delay = retryAfterDelayMs(res.headers.get('Retry-After'), Number.isFinite(serverNow) ? serverNow : Date.now());
			try { await res.body?.cancel(); } catch {}
			await new Promise((resolve) => setTimeout(resolve, delay));
		}
		if (!res.ok) {
			// The status remains authoritative even if an interrupted connection
			// prevents the structured error body from being read.
			const text = await res.text().catch(() => '');
			if (this.opts.session.token() !== token)
				throw new ApiError(0, 'session_changed', 'The session changed during the export download.');
			let body: unknown = null;
			try { body = text ? JSON.parse(text) : null; } catch { body = null; }
			const error = (body as { error?: { code?: string; message?: string; details?: unknown } } | null)?.error;
			if (res.status === 401 && token && this.opts.session.token() === token) {
				this.opts.session.clear();
				this.opts.onUnauthorized?.();
			}
			throw new ApiError(res.status, error?.code ?? `http_${res.status}`, error?.message ?? `Export download failed (HTTP ${res.status}).`, error?.details ?? null, body);
		}
		const size = Number(res.headers.get('X-Export-Size'));
		const next = Number(res.headers.get('X-Export-Next'));
		if (!Number.isSafeInteger(size) || !Number.isSafeInteger(next) || size <= 0 || offset < 0 || next <= offset || next > size || next - offset > 1_048_576)
			throw new ApiError(502, 'invalid_file', 'Unexpected database export chunk metadata.');
		let blob: Blob;
		try {
			blob = await res.blob();
		} catch (e) {
			throw new ApiError(0, 'unreachable', `Export download was interrupted (${(e as Error).message})`);
		}
		if (this.opts.session.token() !== token)
			throw new ApiError(0, 'session_changed', 'The session changed during the export download.');
		if (blob.size !== next - offset)
			throw new ApiError(502, 'invalid_file', 'Export chunk length does not match its metadata.');
		return { blob, size, next,
			filename: res.headers.get('Content-Disposition')?.match(/filename="([^"]+)"/)?.[1] ?? `hailstone-export-${id}.bin` };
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
	definitions(kind: DefinitionKind, q: string, offset: number) {
		return this.call<DefinitionPage>(kind === 'titles' ? 'GET titles' : 'GET flags', { query: { q, offset } });
	}
	changeDefinition(kind: DefinitionKind, body: DefinitionChange | { action: 'reload'; reason: string }) {
		return this.call<{ message: string }>(kind === 'titles' ? 'POST titles' : 'POST flags', { body });
	}
	flagUsage(id: string) {
		return this.call<DefinitionPage<FlagUsage>>('GET flags', { query: { action: 'usage', id } });
	}
	titleCharacters(q: string, offset: number) {
		return this.call<DefinitionPage<Pick<TitleGrant, 'char_id' | 'name'>>>('GET titles', { query: { action: 'characters', q, offset } });
	}
	titleGrants(set: number, q: string, offset: number) {
		return this.call<DefinitionPage<TitleGrant>>('GET titles', { query: { action: 'grants', set, q, offset } });
	}
	changeGrant(action: 'grant' | 'revoke', set: number, char_id: number, reason: string) {
		return this.call<{ message: string }>('POST titles', { body: { action, set, char_id, reason } });
	}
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
