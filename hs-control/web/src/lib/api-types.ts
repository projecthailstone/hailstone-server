// hs-control's API v1 as the GUI sees it (docs/server/management.md, "The API (version 1)"). Written by hand.
//
// ROUTES lists every route hs-control registers. tests/hs_control_routes_test.h compares it with the server's
// route table (`hs-control routes:dump`) in both directions, so a route added on one side fails the unit tests until
// the other knows it. api.ts only calls routes named here (its RouteKey type).

// ROUTES BEGIN
export const ROUTES = [
	'GET health',
	'POST auth/login',
	'POST auth/totp',
	'POST auth/logout',
	'GET auth/me',
	'POST auth/ws-ticket',
	'POST auth/password',
	'POST auth/totp/enroll',
	'POST auth/totp/confirm',
	'GET admins',
	'POST admins',
	'PATCH admins/{id}',
	'POST admins/{id}/reset',
	'GET tokens',
	'POST tokens',
	'DELETE tokens/{id}',
	'GET audit',
	'GET audit/verify',
	'GET status',
	'POST content/apply',
	'POST content/published',
	'POST quests/reload',
	'GET changesets',
	'POST changesets',
	'GET changesets/{id}',
	'PUT changesets/{id}/rows',
	'DELETE changesets/{id}/rows',
	'POST changesets/{id}/validate',
	'POST changesets/{id}/publish',
	'POST changesets/{id}/submit',
	'POST changesets/{id}/approve',
	'POST changesets/{id}/reject',
	'POST changesets/{id}/abandon',
	'POST changesets/{id}/revert',
	'GET quests',
	'GET quests/file',
	'POST quests/check',
	'GET quests/history',
	'GET quests/history/{sha}',
	'POST quests/restore',
	'GET quest-data',
	'GET quest-data/schema',
	'POST quest-data/check',
	'POST quests/tests',
	'GET jobs/{id}',
	'GET content/tables',
	'GET content/{table}',
	'GET content/{table}/row',
	'GET content/{table}/refs',
	'GET policy',
	'POST resume/rotate',
	'GET cluster/resume',
	'GET players',
	'POST players/action',
	'GET rules',
	'GET logs',
	'GET accounts',
	'POST accounts/moderate',
	'GET processes',
	'POST processes/{name}/start',
	'POST processes/{name}/stop',
	'POST processes/{name}/restart',
	'POST cluster/cold-start',
	'GET cluster',
	'GET cluster/incidents',
	'POST zones/{zone}/{instance}/pin',
	'POST zones/{zone}/{instance}/unpin',
	'POST hosts/{name}/drain',
	'POST hosts/{name}/undrain',
	'POST hosts/{name}/shutdown',
	'POST hosts/{name}/log_level',
	'POST zones/{zone}/{instance}/stop',
	'POST zones/{zone}/{instance}/isolate',
	'POST zones/{zone}/{instance}/clear',
	'POST zones/{zone}/{instance}/move',
	'POST hosts/roll',
	'GET hosts/roll',
	'POST hosts/roll/abort',
	'POST world/handover',
	'GET releases',
	'GET releases/{sha}',
	'POST releases/{sha}/verify',
	'POST deploys',
	'GET deploys',
	'GET deploys/{id}',
	'POST deploys/{id}/pause',
	'POST deploys/{id}/resume',
	'POST deploys/{id}/rollback',
	'POST deploys/{id}/commit',
	'POST deploys/{id}/abort',
	'GET backups',
	'POST backups/run',
	'GET ws',
] as const;
// ROUTES END

export type RouteKey = (typeof ROUTES)[number];

export type Role = 'owner' | 'admin' | 'gm' | 'content_developer' | 'read_only';

export type Permission =
	| 'status.read'
	| 'quests.read'
	| 'content.read'
	| 'changes.read'
	| 'quests.test'
	| 'quests.reload'
	| 'changes.edit'
	| 'changes.submit'
	| 'changes.publish'
	| 'changes.approve'
	| 'quests.edit'
	| 'content.apply'
	| 'audit.read'
	| 'audit.verify'
	| 'admins.manage'
	// step 5 (step5-plan.md 1.10)
	| 'cluster.read'
	| 'cluster.manage'
	| 'deploy.read'
	| 'deploy.run'
	| 'deploy.rollback'
	| 'backups.read'
	| 'backups.run'
	| 'players.read'
	| 'players.manage'
	| 'rules.read'
	| 'logs.read'
	| 'accounts.read'
	| 'accounts.manage';

/** {"error": {"code", "message", "details"?}} */
export interface ErrorBody {
	error: { code: string; message: string; details?: unknown[]; ticket_void?: boolean };
}

export interface Page<T> {
	items: T[];
	next: string | null;
}

// --- auth ---

export interface Me {
	id: number;
	name: string;
	role: Role;
	permissions: Permission[];
	kind: 'web' | 'cli' | 'token';
	via_token: boolean;
	must_change_password: boolean;
	account?: Account;
	recovery_codes_left?: number;
}

export interface Account {
	id: number;
	name: string;
	role: Role;
	grants: string[];
	disabled: boolean;
	must_change_password: boolean;
	totp_enrolled: boolean;
	locked_until: number | null;
	created_at: number | null;
	created_by: string;
	last_login_at: number | null;
}

/** POST auth/login: a TOTP code next, or (first login, reset) enrollment with the new secret. */
export interface LoginStage {
	stage: 'totp' | 'enroll';
	ticket: string;
	otpauth?: string;
	secret?: string;
}

/** POST auth/totp */
export interface LoginDone {
	token: string;
	expires: number;
	admin: Me;
	role: Role;
	must_change_password: boolean;
	recovery_codes?: string[];
}

export interface Enrollment {
	secret: string;
	otpauth: string;
}

export interface Token {
	id: number;
	admin_id: number;
	name: string;
	role: Role;
	created_at: number | null;
	last_used_at: number | null;
	expires_at: number | null;
	revoked_at: number | null;
	token?: string; // only in the answer that made it
}

// --- status ---

export interface ZoneServer {
	id: number;
	short_name: string;
	zone_id: number;
	instance: number;
	players: number;
	port: number;
	booting: boolean;
}

export interface Status {
	build: string;
	spire_running: boolean;
	world: { connected: boolean; since?: number | null; build?: string };
	zones?: ZoneServer[];
	feed?: {
		set: string;
		version: number;
		on: boolean;
		loaded?: boolean;
		applying?: boolean;
		text?: string;
		last_by?: string;
		current: boolean;
		error?: string;
	};
}

// --- audit ---

export interface AuditRow {
	id: number;
	at: string | null;
	source: string | null;
	admin_id: number | null;
	admin_name: string | null;
	role: string | null;
	request_id: string | null;
	action: string | null;
	result: string | null;
	target_type: string | null;
	target_key: string | null;
	changeset_id: number | null;
	content_version: number | null;
	before: string | null;
	after: string | null;
	message: string | null;
	seal_seq: number | null;
}

export interface AuditFilter {
	actor?: string;
	action?: string;
	target?: string;
	since?: string;
	until?: string;
	limit?: number;
	after?: string;
}

export interface AuditVerify {
	ok: boolean;
	checked: number;
	head_seq: number;
	break: { seal_seq: number; id: number } | null;
	problem: string;
	old_unsealed: number[];
}

// --- quests ---

export interface QuestItem {
	path: string;
	checksum: string | null;
	attach: string | null;
	bytes: number;
	updated_at: number | null;
	updated_by: string | null;
}

export interface QuestFile {
	path: string;
	body: string;
	bytes: number;
	base_hash: string;
	attach: string;
	checksum?: string | null;
	updated_at?: number | null;
	updated_by?: string | null;
}

export interface Problem {
	path: string;
	line: number;
	kind: string;
	message: string;
	error: boolean;
}

export interface QuestCheck {
	path: string;
	ok: boolean;
	attach: string;
	problems: Problem[];
}

export interface HistoryEntry {
	sha: string;
	author: string;
	date: string;
	subject: string;
	changeset: number | null;
}

export interface History {
	path: string;
	items: HistoryEntry[];
	repository: boolean;
	reason?: string;
}

export interface HistoryVersion extends HistoryEntry {
	path: string;
	body: string | null;
	diff: string;
}

// --- change sets ---

export type ChangeSetState = 'draft' | 'submitted' | 'approved' | 'rejected' | 'published' | 'abandoned' | 'failed';

export interface Validation {
	problems: Problem[];
	warnings: Problem[];
	conflicts: { table: string; key: Record<string, string | null>; op: string; why: string }[];
	direct_edit_keys?: unknown[];
	spawn_zones?: string[];
}

export interface ChangeSet {
	id: number;
	title: string;
	description: string | null;
	state: ChangeSetState;
	created_by: string;
	created_by_id: number;
	created_at: number | null;
	updated_at: number | null;
	submitted_at: number | null;
	reviewed_by: string | null;
	reviewed_at: number | null;
	review_note: string | null;
	published_by: string | null;
	published_at: number | null;
	content_version: number | null;
	live_state: 'none' | 'pending' | 'live';
	live_at: number | null;
	effects: unknown;
	reverts_id: number | null;
	git_commit: string | null;
	validation: Validation | null;
	approved_direct_edits: string | null;
	rows?: ChangeSetRow[];
}

export type RowValues = Record<string, string | null>;

export interface ChangeSetRow {
	table: string;
	key: RowValues;
	op: 'insert' | 'update' | 'delete';
	base_hash: string | null;
	before: RowValues | null;
	after: RowValues | null;
	seq: number;
}

export interface PutRow {
	table: string;
	key: RowValues;
	op: 'insert' | 'update' | 'delete' | '';
	base_hash?: string | null;
	row?: RowValues | null;
	partial?: boolean;
	/** Move a drafted update or delete onto base_hash, the row as it is now (slice M8: take theirs, reapply mine); with op update, a drafted insert whose key now exists becomes an update of it. */
	rebase?: boolean;
}

export interface PutRowAnswer {
	changeset: number;
	table: string;
	key: RowValues;
	op: string;
	base_hash: string | null;
	problems: Problem[];
	warnings: Problem[];
}

export interface PublishAnswer {
	id: number;
	state: ChangeSetState;
	live_state?: string;
	version?: number;
	rows?: number;
	direct_edits?: number;
	scripts?: boolean;
	warnings?: Problem[];
	message?: string;
}

export interface TestJob {
	job: number;
	state: string;
}

export interface Job {
	id: number;
	kind: string;
	owner: string;
	owner_id: number;
	state: 'queued' | 'running' | 'passed' | 'failed' | 'error';
	finished: boolean;
	output: string;
	next: number;
	truncated: boolean;
	result: unknown;
}

/** A jobs/<id> event over the WebSocket (hs-control/ws_hub.h). */
export interface JobEvent {
	state: string;
	finished: boolean;
	offset: number;
	output: string;
	next: number;
	truncated: boolean;
	result?: unknown;
}

// --- content (slices M6, M6b; the GUI's pages are slice M8) ---

/** One column of a table descriptor, from information_schema (GET content/tables). */
export interface ColumnDesc {
	name: string;
	type?: string; // COLUMN_TYPE: "int(11) unsigned", "varchar(64)", "enum('a','b')"
	data_type?: string; // lower case: "int", "varchar", "float", "enum", ...
	nullable?: boolean;
	writable: boolean; // false: server-maintained (generated, ON UPDATE, a type the checks do not know)
	hashed: boolean;
	has_default?: boolean;
	default?: string | null;
	auto_increment?: boolean;
	max_length?: number; // characters (char, varchar) or bytes (text, blob)
	octet_length?: number; // bytes
	values?: string[]; // enum and set members
	unsigned?: boolean;
	utf8?: boolean;
	precision?: number;
	scale?: number;
}

export interface TableRef {
	column: string;
	table: string;
	target: string;
	zero_is_none: boolean;
}

export type LiveKind = 'scripts' | 'feed' | 'npc_types' | 'npc_tint' | 'spawn_groups' | 'spawn2' | 'reload' | 'document';

export interface TableDesc {
	name: string;
	section: string;
	key: string[];
	label: string | null;
	search: string[];
	refs: TableRef[];
	live: LiveKind;
	editable: boolean;
	loaded: boolean;
	document: boolean;
	columns: ColumnDesc[];
	reload?: string;
	zone_column?: string;
	read_only_why?: string;
}

export interface ContentItem {
	key: RowValues;
	label?: string | null;
	zone?: string | null;
}

export interface ContentPage {
	table: string;
	items: ContentItem[];
	next: string | null;
}

export interface ContentRow {
	table: string;
	key: RowValues;
	row: RowValues;
	base_hash: string;
	editable: boolean;
}

export interface RefGroup {
	table: string;
	column: string;
	value: string;
	count: number;
	at_least: boolean;
	items: ContentItem[];
}

export interface RowRefs {
	table: string;
	key: RowValues;
	refs: RefGroup[];
}

// --- client policy (GET policy, slice M6b) ---

export interface PolicyEntry {
	section: string;
	name: string;
	value: string;
	kind: string; // "" for a key Hailstone does not know
	server: boolean;
}

export interface PolicyJudged {
	entries: PolicyEntry[];
	ok: boolean;
	errors: string[];
	warnings: string[];
	client: string;
	client_bytes: number;
	server: string;
}

export interface PolicySchema {
	sections: { name: string; keys: { name: string; kind: string; server: boolean }[] }[];
	max_client_bytes: number;
	max_value_bytes: number;
}

export interface PolicyAnswer {
	schema: PolicySchema;
	current: PolicyJudged;
	after?: PolicyJudged;
	changeset?: { id: number; state: ChangeSetState; rows: ChangeSetRow[] };
}

// --- quest data (slice M9: the conversation and turn-in editors) ---

export interface QuestDataItem {
	name: string;
	title: string;
	enabled: boolean;
	say: number; // say rules
	trade: number; // trade rules
	updated_at: number | null;
	updated_by: string | null;
}

/** POST quest-data/check: quest-data:check of one document (structure, compile, references) and the scripts naming it. */
export interface QuestDataCheck {
	name: string | null;
	ok: boolean;
	canonical: string | null; // null when the structure is refused
	base_hash: string | null;
	errors: string[];
	warnings: string[];
	has_say: boolean;
	has_trade: boolean;
	hooks: string[];
	compiled_bytes: number;
	references: boolean;
	scripts: string[];
}

// --- admins ---

export interface NewAccount {
	id: number;
	name: string;
	role: Role;
	temporary_password: string;
}

// --- backups (slice D5-10; docs/server/hot-patch-ops.md 12.3.1) ---

export type BackupKind = 'stream' | 'dump' | 'archive' | 'restore_test';

/** One hs_backup_runs row. Times are unix seconds. */
export interface BackupRun {
	id: number;
	kind: BackupKind;
	state: 'requested' | 'running' | 'done';
	requested_by: string;
	requested_at: number | null;
	started_at: number | null;
	ended_at: number | null;
	updated_at: number | null;
	ok: boolean | null;
	detail: unknown;
}

export interface BackupAlert {
	code:
		| 'stream_down'
		| 'stream_stale'
		| 'stream_lag'
		| 'stream_gap'
		| 'no_dump'
		| 'dump_old'
		| 'dump_failed'
		| 'no_lan_copy'
		| 'archive_old'
		| 'archive_failed'
		| 'no_restore_test'
		| 'restore_old'
		| 'restore_failed'
		| 'restore_inconclusive'
		| 'request_waiting';
	severity: 'error' | 'warn';
	message: string;
}

/** One zone's resume counters (slice C5-8; common/hailstone/resume_metrics.h Metrics::ToJson). Each group has a total. */
export interface ResumeCounters {
	format: number;
	offers: Record<string, number>;
	hellos: { total: number; dropped: number; flags: Record<string, number> };
	accepted: Record<string, number>;
	refused: Record<string, number>;
	resyncs: Record<string, number>;
	holds: { started: number; ran_out: number };
	buffer: { overflows: number; trims: number };
	silence_to_resync_end: {
		count: number;
		min_ms: number;
		max_ms: number;
		mean_ms: number;
		p50_ms: number;
		p99_ms: number;
	};
}

/** GET cluster/resume (cluster.read, slice C5-8) */
export interface ClusterResume {
	at: number;
	zones: {
		zone_server_id: number;
		zone: string;
		zone_id: number;
		instance_id: number;
		since: number;
		at: number;
		/** when world received the report (world's clock) */
		received: number;
		/** seconds since world received it; a zone reports at least every 30 s, so past ~35 s its reports stopped */
		age_s: number;
		counters: ResumeCounters;
	}[];
	total: ResumeCounters;
	skipped: number;
}

/** GET backups */
export interface BackupsAnswer {
	summary: {
		stream: {
			state: 'running' | 'stale' | 'down' | 'never';
			run?: number;
			since?: number | null;
			file?: string;
			lag_bytes?: number;
			heartbeat_age_s?: number;
			error?: string;
		};
		last_dump: BackupRun | null;
		last_good_dump: BackupRun | null;
		last_archive: BackupRun | null;
		last_good_archive: BackupRun | null;
		/** slice D5-11: the restore test (detail: restore_test.sh's result: ok, from, target_time, steps, error) */
		last_restore_test: BackupRun | null;
		last_good_restore_test: BackupRun | null;
		pending: BackupRun[];
		alerts: BackupAlert[];
	};
	items: BackupRun[];
	next: string | null;
}

/** POST cluster/cold-start: 200 when it restarted (or aborted), 202 when only the request was written, 409
 * "unreachable" when a node that may run zones is not connected (send force: true to go on anyway) */
export interface ColdStartResult {
	requested: boolean;
	restarted: boolean;
	aborted?: boolean;
	zones_stopped?: number;
	worlds_restarted?: number;
	zones_started?: number;
	errors?: string[];
	message?: string;
}

/** POST zones/{zone}/{instance}/move (slice S5-17): 200 committed ("on": "target"), 502 aborted ("on": "source": the
 * zone runs where it was), 409 refused, 404 no such zone or host. Timings are the steps' milliseconds. */
export interface ZoneMoveRequest {
	target: string;
	mode?: 'shadow' | 'bytes';
	budget_ms?: number;
	fault?: 'refuse_format' | 'digest_mismatch';
	inject?: boolean;
	fidelity_strict?: boolean;
}
export interface ZoneMoveResult {
	ok: boolean;
	on: 'source' | 'target';
	move_id?: number;
	zone?: string;
	instance?: number;
	source?: string;
	target?: string;
	mode?: 'shadow' | 'bytes';
	budget_ms?: number;
	epoch?: number;
	freeze_ms?: number;
	players?: number;
	forwarded?: number;
	reason?: string;
	timings?: Record<string, number>;
	target_ready?: { digest: number; apply_ms: number; fidelity_ok: boolean; fidelity: string };
}

/** POST world/handover's body (D5-5), every field optional. `standby`: that entry leads next (other standbys are
 * stopped); `any_build`: without `release`, a standby of another build than the leader's may lead. */
export interface WorldHandoverRequest {
	force?: boolean;
	standby?: string;
	node?: string;
	release?: string;
	any_build?: boolean;
	restart_ucs?: boolean;
	restart_login?: boolean;
	standby_wait_s?: number;
	leader_wait_s?: number;
	serving_wait_s?: number;
}

/** POST world/handover (D5-5): 200 when another world leads, 409 refused (or "busy"), 502 when a step failed.
 * The times are from the handover's send (standby_ready_ms from the standby's start); the target is under 5 s. */
export interface WorldHandoverResult {
	result: 'done' | 'refused' | 'failed';
	stage: 'read' | 'standby' | 'handover' | 'leader' | 'serving' | 'restart' | 'done';
	message: string;
	old_leader: string;
	new_leader: string | null;
	new_build: string | null;
	standby_started: string | null;
	standbys_stopped: string[];
	standby_ready_ms: number | null;
	handover_reply_ms: number | null;
	leader_ms: number | null;
	serving_ms: number | null;
	target_ms: number;
	within_target: boolean;
	hosts: number | null;
	restarted: string[];
	errors: string[];
	steps: string[];
}

/** POST backups/run (202). A restore test takes `from`: 'disk' (the default) or 'lan'. */
export interface BackupRequested {
	id: number;
	kind: 'dump' | 'archive' | 'restore_test';
	state: 'requested';
}

/** One zone on a zone host in GET cluster (slice H5-7, zone-hosts.md 6.3) */
export interface ClusterZone {
	zone: string;
	zone_id: number;
	instance_id: number;
	players: number;
	/** the 5-minute average of 1 + players / 10 + npcs / 200 + tick_p95_ms / 5 */
	weight: number;
	busy: boolean;
	static: boolean;
	backup?: string;
	pinned?: boolean;
	isolated?: boolean;
	port?: number;
	state?: string;
}

/** One zone host in GET cluster */
export interface ClusterHost {
	host: string;
	process: string;
	node: string;
	machine: string;
	connected: boolean;
	state: 'up' | 'draining' | 'down' | 'starting' | 'failed';
	isolation: boolean;
	accepting: boolean;
	max_zones: number;
	max_busy_zones: number;
	zones: ClusterZone[];
	load: number;
	free_slots: number;
	busy_zones: number;
	/** seconds to the drain's deadline (0: none or passed) */
	drain_left_s: number;
	drain_deadline_at?: number;
	build: string;
	pid: number;
	ports: { low: number; high: number } | null;
	resume_port: number;
	rss_kb: number;
	threads: number;
	metrics_at: number | null;
	metrics_age_s: number | null;
	since: number;
	/** hs-node's state of the host's process */
	process_state?: string;
}

/** A row of hs_zone_placement */
export interface PlacementRow {
	zone: string;
	zone_id: number;
	instance_id: number;
	primary: string;
	backup: string;
	pinned: boolean;
	static: boolean;
	weight: number;
	moved_at: number | null;
	isolated: boolean;
}

/** GET cluster (cluster.read, slice H5-7) */
export interface ClusterAnswer {
	at: number;
	loaded: boolean;
	hosts: ClusterHost[];
	placement: PlacementRow[];
	isolation_hosts: { host: string; process: string; machine: string; connected: boolean; starting: boolean }[];
	/** isolates whose stop waits for their isolation host's hello */
	pending_stops?: { zone: string; zone_id: number; instance_id: number; host: string; asked_at: number }[];
	rebalance: {
		move: { zone: string; zone_id: number; instance_id: number; from: string; to: string; weight: number; reason: string } | null;
		note: string;
	};
	rules: Record<string, number | boolean>;
}
