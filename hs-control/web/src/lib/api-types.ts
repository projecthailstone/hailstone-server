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
	'GET world-lock',
	'POST world-lock',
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
	'POST quests/source',
	'GET quests/source',
	'GET quests/history',
	'GET quests/history/{sha}',
	'POST quests/restore',
	'GET quest-data',
	'GET quest-data/schema',
	'POST quest-data/check',
	'POST quests/tests',
	'GET jobs/{id}',
	'POST jobs/{id}/cancel',
	'GET content/tables',
	'GET emote-groups',
	'GET emote-ids',
	'GET expansion-stats',
	'GET next-string-id',
	'GET evolution-options',
	'GET titles',
	'POST titles',
	'POST repair/parcel',
	'POST repair/mail',
	'GET repair/keys',
	'POST repair/keys',
	'POST repair/item/remove',
	'POST repair/item/add',
	'GET repair/character',
	'POST repair/character/move',
	'POST repair/character/restore',
	'GET repair/petitions',
	'POST repair/petitions/answer',
	'POST repair/petitions/close',
	'GET repair/achievements',
	'POST repair/achievements/grant',
	'POST repair/achievements/reward',
	'POST repair/achievements/selection',
	'GET flags',
	'POST flags',
	'GET content/{table}',
	'GET content/{table}/row',
	'GET content/{table}/refs',
	'GET policy',
	'POST resume/rotate',
	'GET cluster/resume',
	'GET chat',
	'GET chat/history',
	'GET chat/spire-history',
	'GET chat/owner-accounts',
	'GET chat/validate',
	'GET storage',
	'POST mercenary-copy',
	'POST mercenary-delete',
	'POST mercenary-create',
	'POST mercenary-move',
	'POST mercenary-buff',
	'POST mercenary-edit',
	'POST mercenary-status',
	'GET mercenary-reference',
	'GET mercenary-history',
	'GET currency-balances',
	'GET currency-replacement',
	'GET currency-account',
	'GET currency-adjustments',
	'POST currency-adjustments',
	'GET zone-map',
	'GET npc-search',
	'GET npc-choices',
	'GET merchants',
	'GET merchant',
	'GET loot-tables',
	'GET loot-table',
	'GET loot-choices',
	'GET factions',
	'GET faction',
	'GET tasks',
	'GET task',
	'GET task-choices',
	'GET recipes',
	'GET recipe',
	'GET npc-loot',
	'GET npc-spell-lists',
	'GET bot-spell-lists',
	'GET aura-directory',
	'GET npc-spell-users',
	'GET spawn-npcs',
	'GET spawn-groups',
	'GET spawn-status',
	'POST spawn-status',
	'GET zone-paths',
	'GET item-models',
	'GET item-icons',
	'GET item-icon-index',
	'GET client-file-columns',
	'GET client-files',
	'GET configuration',
	'PUT configuration/crash-webhook',
	'DELETE configuration/crash-webhook',
	'GET webhooks',
	'POST webhooks',
	'PUT webhooks/{id}',
	'DELETE webhooks/{id}',
	'POST quest-state/create',
	'POST quest-state/update',
	'POST quest-state/value',
	'GET quest-state/spire-history',
	'GET quest-state/history',
	'GET quest-state',
	'POST chat',
	'GET crashes',
	'POST crashes',
	'GET crash-archive',
	'POST crash-archive',
	'GET support',
	'POST support',
	'GET players',
	'POST players/action',
	'POST players/heal',
	'POST players/teleport',
	'POST players/summon',
	'POST players/kill',
	'POST players/ban',
	'POST players/inventory/move',
	'POST players/inventory/remove',
	'POST players/inventory/item',
	'POST players/inventory/coin',
	'POST players/inspect',
	'GET rules',
	'GET rule-zones',
	'GET rule-catalog',
	'POST rules',
	'GET motd',
	'POST motd',
	'GET reloads',
	'GET reloads/status',
	'POST reloads',
	'GET logs',
	'GET log-settings',
	'POST log-settings',
	'GET player-events',
	'POST player-events',
	'GET accounts',
	'POST accounts/moderate',
	'GET processes',
	'POST processes/{name}/start',
	'POST processes/{name}/stop',
	'POST processes/{name}/restart',
	'POST cluster/cold-start',
	'GET live/positions',
	'GET live/map-geometry',
	'POST live/map-pick',
	'GET live/inspect',
	'POST live/action',
	'POST live/loot',
	'GET cluster',
	'GET cluster/restarts',
	'POST cluster/restarts',
	'GET cluster/incidents',
	'POST zones/{zone}/{instance}/pin',
	'POST zones/{zone}/{instance}/unpin',
	'POST hosts/{name}/drain',
	'POST hosts/{name}/undrain',
	'POST hosts/{name}/shutdown',
	'POST hosts/{name}/log_level',
	'POST zones/{zone}/start',
	'GET zones/control/status',
	'POST zones/control/keep',
	'POST zones/control/stop',
	'POST zones/control/restart',
	'POST zones/{zone}/{instance}/stop',
	'POST zones/{zone}/{instance}/isolate',
	'POST zones/{zone}/{instance}/clear',
	'POST zones/{zone}/{instance}/move',
	'POST hosts/roll',
	'GET hosts/roll',
	'POST hosts/roll/abort',
	'POST world/handover',
	'GET releases',
	'GET source/status',
	'GET source/branches',
	'POST source/branch',
	'POST source/build',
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
	'POST backups/export',
	'GET backups/export/{id}/chunk',
	'POST backups/export/{id}/cancel',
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
	| 'accounts.manage'
	| 'live.positions.read'
	| 'live.actions.manage'
	| 'players.inspect'
	| 'live.inspect.read';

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
	long_name?: string;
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
	online_clients?: number;
	world_uptime_s?: number;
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

export interface LiveLootSnapshot {
	status: 'ok';
	kind: number;
	editable: boolean;
	/** SHA-256 compare token from newer zone hosts; absent on older compatible hosts. */
	revision?: string;
	coin: { platinum: number; gold: number; silver: number; copper: number };
	/** Snapshot order on hosts that provide `revision`; older hosts may return their legacy loot slot. */
	items: Array<{ index: number; item_id: number; name: string; icon: number; charges: number }>;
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
	list_separator?: string;
}

export type LiveKind = 'zone_boot' | 'scripts' | 'feed' | 'npc_types' | 'npc_tint' | 'spawn_groups' | 'spawn2' | 'reload' | 'on_demand' | 'document';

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
	item_evo_id?: string | null;
	item_evolve_level?: string | null;
	item_id?: string | null;
	sub_type?: string | null;
	required_amount?: string | null;
	aura_type?: string | null;
	spawn_type?: string | null;
	movement?: string | null;
	spell_id?: string | null;
	npc_type?: string | null;
	distance?: string | null;
	duration?: string | null;
	cast_time?: string | null;
	icon?: string | null;
	spell_name?: string;
	spell_mana?: string | null;
	spell_recast?: string | null;
	bucket_name?: string | null;
	bucket_value?: string | null;
	bucket_comparison?: string | null;
	casting_name?: string;
	npc_name?: string;
	npc_spells_id?: string | null;
	spellid?: string | null;
	manacost?: string | null;
	recast_delay?: string | null;
	resist_adjust?: string | null;
	min_hp?: string | null;
	max_hp?: string | null;
	min_expansion?: string | null;
	max_expansion?: string | null;
	content_flags?: string | null;
	content_flags_disabled?: string | null;
	minlevel?: string | null;
	maxlevel?: string | null;
	priority?: string | null;
	item_name?: string;
	tradeskill?: string | null;
	trivial?: string | null;
	enabled?: string | null;
	quest?: string | null;
	recipe_id?: string | null;
	iscontainer?: string | null;
	componentcount?: string | null;
	successcount?: string | null;
	failcount?: string | null;
	salvagecount?: string | null;
	draft?: boolean;
	emoteid?: string | null;
	event_?: string | null;
	type?: string | null;
	key: RowValues;
	label?: string | null;
	zone?: string | null;
}

export interface ContentPage {
	total?: number;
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

export interface BackupExportOptions {
	source?: 'database' | 'quests' | 'maps';
	all_tables?: boolean;
	content?: boolean;
	player?: boolean;
	bots?: boolean;
	state?: boolean;
	system?: boolean;
	login?: boolean;
	compress?: boolean;
}

/** A one-time schedule uses an absolute Unix second. Recurring schedules use local time and Sunday = 0. */
export interface RestartSchedule {
	id: number;
	name: string;
	enabled: boolean;
	node: string;
	process: string;
	timezone: string;
	time: string;
	days: number[];
	once_at: number | null;
	warning_minutes: number;
	next_run: number | null;
}

export interface RestartRun {
	members?: { name: string; pid: number; started_at: number; role: string }[];
	id: number;
	schedule_id: number;
	name: string;
	node: string;
	process: string;
	restart_at: number;
	status: string;
	message: string;
}

export interface RestartState {
	revision: number;
	now: number;
	targets: { node: string; name: string; members?: string[] }[];
	schedules: RestartSchedule[];
	active: RestartRun | null;
	history: RestartRun[];
}

export type RestartChange =
	| { action: 'save'; schedule: Omit<RestartSchedule, 'next_run'> }
	| { action: 'cancel' | 'delete'; id: number };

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

export type DefinitionKind = 'titles' | 'flags';
export type Definition = Record<string, string>;
export interface DefinitionPage<T = Definition> {
	rows: T[];
	more: boolean;
}
export interface DefinitionChange {
	action: 'save' | 'delete';
	row: Definition;
	before: Definition | null;
	reason: string;
}
export interface TitleGrant {
	char_id: string;
	name: string;
	title_set: string;
}
export interface FlagUsage {
	table: string;
	column: string;
	count: number;
}

export interface MotdState {
	id: number;
	stored: string;
	available: boolean;
	rule: string;
	variable: string;
	effective: string;
}

export interface ReloadOptions {
	types: { id: number; name: string }[];
	available: boolean;
}

export interface ReloadStatus {
	found: boolean;
	world_epoch?: number;
	generation: number;
	type?: number;
	world_outcome?: 'succeeded' | 'failed';
	timeout_ms?: number;
	outcome: 'pending' | 'succeeded' | 'failed' | 'unknown';
	settled?: boolean;
	zones?: { zone_server_id: number; outcome: 'pending' | 'succeeded' | 'failed' | 'unknown' }[];
}

export interface PlayerEvent {
	id: string;
	character_id: string;
	event_type_id: string;
	event_type_name: string;
	zone_id: string;
	instance_id: string;
	created_at: string;
}

export interface EventSetting {
	id: string;
	event_name: string;
	event_enabled: string;
	retention_days: string;
	etl_enabled: string;
}

export type RuleType = 'int' | 'real' | 'bool' | 'string';
export interface RuntimeRules {
	id: number;
	name: string;
	values: Record<string, string>;
	stored: Record<string, string>;
	types?: Record<string, RuleType>;
	notes?: Record<string, string>;
}

export interface LogCategory {
	log_category_id: string;
	log_category_description: string;
	log_to_console: string;
	log_to_file: string;
	log_to_gmsay: string;
	log_to_discord: string;
	discord_webhook_id: string;
}

export interface ChatRow {
	id: string;
	name?: string;
	owner?: string;
	ownerId?: string;
	minstatus?: string;
	protected?: boolean;
	phrase?: string;
}

export interface ZoneSummary {
	id: string;
	number: string;
	version: string;
	short: string;
	long: string;
	expansion: string;
	bind: string;
	combat: string;
	min: string;
	max: string;
	type: string;
	outdoor: string;
	hotzone: string;
	levitate: string;
	x: string;
	y: string;
	z: string;
}

export interface ZonePoint {
	kind: 'spawn' | 'door' | 'trap' | 'exit';
	id: string;
	version: string;
	x: string;
	y: string;
	z: string;
	heading: string;
	label: string;
}

export interface Waypoint {
	grid: string;
	number: string;
	x: string;
	y: string;
	z: string;
	heading: string;
	pause: string;
	center: string;
}

export interface ZonePaths {
	zone: ZoneSummary;
	paths: Waypoint[];
	more: boolean;
}

export interface ZonePage {
	rows: ZoneSummary[];
	more: boolean;
}

export interface ZoneDetail {
	zone: ZoneSummary;
	points: ZonePoint[];
	more: boolean;
}

export interface IconRow {
	id: string;
	name: string;
	icon: string;
	slots: string;
	type: string;
}

export interface IconPage {
	rows: IconRow[];
	more: boolean;
}

export interface StartupConfig {
	worldAddressSet?: boolean;
	localAddressSet?: boolean;
	locked: boolean;
	maxClients: number;
	telnet: boolean;
	worldHttp: boolean;
	zoneLow: number;
	zoneHigh: number;
	defaultStatus: number;
	autoUpdates: boolean;
	migrateAtBoot: boolean;
	migrationBatch: number;
	reloadHistory: number;
	crashWebhookConfigured: boolean;
	crashWebhookManagementEnabled: boolean;
}

export interface WebhookRow {
	id: string;
	name: string;
	fingerprint: string;
	configured: boolean;
	deleted: boolean;
	missing: boolean;
	inRange: boolean;
	categories: string[];
	events: string[];
}

export interface WebhookInventory {
	rows: WebhookRow[];
}

export interface QuestStateRow {
	id: string;
	key: string;
	account: string;
	character: string;
	npc: string;
	bot: string;
	zone: string;
	instance: string;
	scope: string;
	state: string;
	expires: string;
	bytes: string;
}

export interface QuestStatePage {
	summary: { total: string; global: string; active: string; expired: string; expiring: string };
	rows: QuestStateRow[];
	more: boolean;
}

export interface StoragePage {
	id: string;
	name: string;
	rows: Record<string, string>[];
	more: boolean;
}

export interface ChatPage {
	total?: string;
	rows: ChatRow[];
	more: boolean;
}

export interface Petition {
	dib: string;
	petid: string;
	charname: string;
	senttime: string;
	zone: string;
	urgency: string;
	ischeckedout: string;
	checkouts: string;
	revision: string;
	owner: string;
	state: 'open' | 'waiting' | 'escalated';
	category: string;
}

export interface PetitionDetail extends Petition {
	petitiontext: string;
	gmtext: string;
}

export interface CrashRow {
	id: string;
	at: string;
	node: string;
	process: string;
	kind: string;
	pid: string;
	exitCode: string;
	signal: string;
	zone: string;
	release: string;
	revision: string;
	state: 'open' | 'resolved';
	actor: string;
	reason: string;
	changedAt: string;
}

export interface CrashPage {
	rows: CrashRow[];
	more: boolean;
}

export interface SupportStaff {
	id: string;
	name: string;
}

export interface SupportHistory {
	owner: string;
	revision: string;
	actor: string;
	action: string;
	reason: string;
	at: string;
}

// --- source checkout (Deploy) ---

export interface SourceBranchRequest {
	branch: string;
}

export interface SourceBranchResult {
	branch: string;
	selected: boolean;
}

/** POST source/build: 40-character lowercase hex commit SHA shown by GET source/status.
 *  jobs: optional integer 1..64 (parallel build jobs; server default when omitted).
 *  clean: optional boolean (default false; do not reuse the compiler/vcpkg cache for this build). */
export interface SourceBuildRequest {
	sha: string;
	jobs?: number;
	clean?: boolean;
}

export interface SourceBuildStarted {
	job: number;
	state: string;
}

// --- player support repairs: parcel and mail delivery (POST repair/parcel, POST repair/mail) ---

/** POST repair/parcel: send money by `platinum` alone, or an item by `item_id` and `quantity` (copper when the item is 99990). */
export interface RepairParcelRequest {
	character: number;
	item_id?: number;
	quantity?: number;
	platinum?: number;
	from: string;
	note: string;
	reason: string;
}

export interface RepairParcelAnswer {
	message: string;
	character: number;
	item_id: number;
	quantity: number;
	slot_id: number;
	parcel_id: number;
}

/** POST repair/mail */
export interface RepairMailRequest {
	character: number;
	from: string;
	subject: string;
	body: string;
	reason: string;
}

export interface RepairMailAnswer {
	message: string;
	character: number;
	mail_id: number;
	to: string;
}

// --- player support repairs: petitions (GET repair/petitions, POST repair/petitions/answer, POST repair/petitions/close) ---

export interface RepairPetitionRow {
	dib: string;
	petid: string;
	text: string;
	zone: string;
	senttime: string;
	checkouts: string;
}

export interface RepairPetitionsListAnswer {
	rows: RepairPetitionRow[];
}

export interface RepairPetitionAnswerRequest {
	character: number;
	petid: number;
	senttime: number;
	message: string;
	reason: string;
}

export interface RepairPetitionCloseRequest {
	character: number;
	petid: number;
	senttime: number;
	reason: string;
}

export interface RepairPetitionActionAnswer {
	message: string;
	mail_id?: number;
}

// --- player support repairs: character move and restore (GET repair/character, POST repair/character/move, POST repair/character/restore) ---

export interface RepairCharacterInfo {
	id: number;
	name: string;
	account_id: number;
	level: number;
	zone_id: number;
	zone_short_name: string;
	x: number;
	y: number;
	z: number;
	deleted: boolean;
	original_name: string;
}

export interface RepairCharacterMoveRequest {
	character: number;
	zone: string;
	reason: string;
}

export interface RepairCharacterMoveAnswer {
	message: string;
	character: number;
	zone_id: number;
	zone: string;
	zone_instance: number;
	x: number;
	y: number;
	z: number;
	heading: number;
}

export interface RepairCharacterRestoreRequest {
	character: number;
	name?: string;
	reason: string;
}

export interface RepairCharacterRestoreAnswer {
	message: string;
	character: number;
	name: string;
	previous_name: string;
}

// --- player support repairs: keyring and offline inventory (GET/POST repair/keys, POST repair/item/remove, POST repair/item/add) ---

export interface RepairKeyRow {
	id: number;
	item_id: number;
	name: string;
}

export interface RepairKeysList {
	character: number;
	keys: RepairKeyRow[];
}

export interface RepairKeysRequest {
	character: number;
	action: 'add' | 'remove';
	item_id: number;
	reason: string;
}

export interface RepairKeysAnswer {
	message: string;
	character: number;
	action: 'add' | 'remove';
	item_id: number;
}

export interface RepairItemRemoveRequest {
	character: number;
	slot: number;
	expected_item_id: number;
	reason: string;
}

export interface RepairItemRemoveAnswer {
	message: string;
	character: number;
	slot: number;
	item_id: number;
}

export interface RepairItemAddRequest {
	character: number;
	item_id: number;
	charges: number;
	reason: string;
}

export interface RepairItemAddAnswer {
	message: string;
	character: number;
	slot: number;
	item_id: number;
	charges: number;
}

// --- player support repairs: achievements (GET repair/achievements, POST repair/achievements/grant, reward, selection) ---

export interface RepairAchievementRewardRow {
	achievement_id: number;
	name: string;
	reward_id: number;
	status: number;
	attempt_count: number;
	last_attempt_at: number;
	last_error: string;
}

export interface RepairAchievementSelectionRow {
	achievement_id: number;
	name: string;
	reward_set_id: number;
	selected_option_id: number;
	status: number;
	attempt_count: number;
	last_error: string;
}

export interface RepairAchievementQueuedRow {
	update_id: number;
	achievement_id: number;
	name: string;
	operation: number;
	component_type: number;
	component_id: number;
	requested_value: number;
	status: number;
	attempt_count: number;
	last_error: string;
}

export interface RepairAchievementCompletedRow {
	achievement_id: number;
	name: string;
	completed_at: number;
}

export interface RepairAchievementsList {
	character: number;
	rewards: RepairAchievementRewardRow[];
	selections: RepairAchievementSelectionRow[];
	queued: RepairAchievementQueuedRow[];
	completed: RepairAchievementCompletedRow[];
}

export interface RepairAchievementGrantRequest {
	character: number;
	achievement_id: number;
	reason: string;
	component_type?: number;
	component_id?: number;
	amount?: number;
}

export interface RepairAchievementGrantAnswer {
	message: string;
	character: number;
	achievement_id: number;
	update_id: number;
	operation: number;
}

export interface RepairAchievementRewardRequest {
	character: number;
	achievement_id: number;
	reward_id: number;
	outcome: 'resend' | 'delivered';
	reason: string;
}

export interface RepairAchievementRewardAnswer {
	message: string;
	character: number;
	achievement_id: number;
	reward_id: number;
	outcome: 'resend' | 'delivered';
	reopened_selections: number[];
}

export interface RepairAchievementSelectionRequest {
	character: number;
	achievement_id: number;
	reward_set_id: number;
	reason: string;
}

export interface RepairAchievementSelectionAnswer {
	message: string;
	character: number;
	achievement_id: number;
	reward_set_id: number;
}
