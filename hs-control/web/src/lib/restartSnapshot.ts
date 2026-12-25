// Read a Valorith Spire v6.0.0 restart snapshot locally. Do not retain IDs,
// free-form diagnostic messages or the source document in the report.
import { localDateTime, scheduleDraft, weekdays } from './restartSchedules';

function requireField(ok: unknown, field: string): asserts ok {
	if (!ok) throw new Error('Cannot verify ' + field + '. Check the version 1 schedule file.');
}

function record(value: unknown): Record<string, unknown> {
	requireField(value && typeof value === 'object' && !Array.isArray(value), 'record');
	return value as Record<string, unknown>;
}

function label(value: unknown) {
	requireField(typeof value === 'string' && value.trim() && [...value.trim()].length <= 80, 'schedule name');
	return value.trim();
}

function instant(value: unknown) {
	requireField(typeof value === 'string' && /^\d{4}-\d\d-\d\dT([01]\d|2[0-3]):[0-5]\d:[0-5]\d(\.\d{1,9})?(Z|[+-]\d\d:\d\d)$/.test(value), 'timestamp');
	// Go emits RFC3339Nano. Normalize to the browser's millisecond precision.
	const ms = Date.parse(value.replace(/\.(\d{1,9})/, (_, fraction: string) => '.' + fraction.padEnd(3, '0').slice(0, 3)));
	const date = value.slice(0, 10);
	requireField(Number.isFinite(ms) && new Date(date).toISOString().startsWith(date) && !date.startsWith('0001-'), 'calendar date');
	return ms;
}

function schedule(input: unknown, ids: Set<string>) {
	const s = record(input);
	requireField(typeof s.id === 'string' && s.id && !ids.has(s.id), 'unique schedule ID');
	ids.add(s.id);
	requireField(typeof s.revision === 'number' && Number.isSafeInteger(s.revision) && s.revision > 0, 'revision');
	requireField(typeof s.enabled === 'boolean' && s.enabled === (s.next_run != null), 'enabled state and next occurrence');
	requireField(typeof s.warning_minutes === 'number' && Number.isInteger(s.warning_minutes) && s.warning_minutes >= 0 && s.warning_minutes <= 60, 'warning minutes');
	requireField(typeof s.timezone === 'string' && s.timezone && s.timezone !== 'Local', 'time zone');
	try {
		new Intl.DateTimeFormat('en', { timeZone: s.timezone });
	} catch {
		throw new Error('This browser cannot verify the schedule time zone.');
	}
	const next = s.enabled ? instant(s.next_run) : null;
	const draft = scheduleDraft();
	draft.name = label(s.name);
	draft.warning_minutes = s.warning_minutes;
	let timing: string;
	if (s.once_at != null) {
		const once = instant(s.once_at);
		draft.once = true;
		// HS Control stores seconds. Never schedule earlier than the source.
		const fractional = /\.\d*[1-9]/.test(String(s.once_at));
		draft.timezone = s.timezone;
		draft.sourceOnceAt = Math.floor(once / 1000) + Number(fractional);
		draft.sourceTimezone = s.timezone;
		draft.deadline = localDateTime(draft.sourceOnceAt, s.timezone);
		requireField(next === null || next === once, 'one-time deadline');
		timing = 'Once · ' + draft.deadline;
	} else {
		requireField(typeof s.time === 'string' && /^([01]\d|2[0-3]):[0-5]\d$/.test(s.time), 'local time');
		const days = s.days;
		requireField(Array.isArray(days) && days.length && days.length <= 7 && new Set(days).size === days.length &&
			days.every((d) => Number.isInteger(d) && d >= 0 && d <= 6), 'weekdays');
		draft.timezone = s.timezone;
		draft.time = s.time;
		draft.days = [...days];
		timing = (days.length === 7 ? 'Daily' : days.map((d) => weekdays[d]).join(', ')) + ' · ' + s.time;
	}
	return { draft, name: draft.name, timing, timezone: s.timezone, warning: s.warning_minutes, next };
}

function run(input: unknown, activeIds?: Set<string>) {
	const r = record(input);
	const statuses = activeIds ? ['countdown', 'restarting'] : ['cancelled', 'skipped', 'interrupted', 'failed', 'succeeded'];
	requireField(typeof r.status === 'string' && statuses.includes(r.status), 'restart status');
	if (activeIds) {
		requireField(typeof r.id === 'string' && r.id && typeof r.schedule_id === 'string' && activeIds.has(r.schedule_id), 'active restart');
		requireField(r.cancel_requested === undefined || typeof r.cancel_requested === 'boolean', 'cancellation state');
	}
	return { name: label(r.name), status: r.status, at: instant(r.restart_at), cancelling: r.cancel_requested === true };
}

export function restartSnapshot(text: string) {
	let value: unknown;
	try { value = JSON.parse(text); }
	catch { throw new Error('Cannot read the schedule file as JSON.'); }
	const state = record(value);
	try {
		return inspectState(state);
	} catch (error) {
		if (state.active != null) {
			throw new Error('Snapshot contains an active restart record but could not be verified. Keep Spire running and check its status.');
		}
		throw error;
	}
}

function inspectState(state: Record<string, unknown>) {
	requireField(state.version === 1, 'file version');
	requireField(Array.isArray(state.schedules) && state.schedules.length <= 32, 'schedule list');
	requireField(Array.isArray(state.history) && state.history.length <= 100, 'result history');
	const ids = new Set<string>();
	const schedules = state.schedules.map((s) => schedule(s, ids));
	const active = state.active == null ? null : run(state.active, ids);
	const history = state.history.map((r) => run(r));
	const enabled = schedules.filter((s) => s.next !== null).length;
	return { schedules, active, history, enabled };
}
