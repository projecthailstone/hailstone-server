import type { RestartSchedule } from './api-types';

export const installation = '@installation';

export function targetLabel(process: string) {
	return process === installation ? 'Whole game server' : process;
}

export function activationPrompt(s: Omit<RestartSchedule, 'next_run'>, members?: string[]) {
	const scope = s.node + ' / ' + targetLabel(s.process);
	const when = timing({ ...s, next_run: null });
	if (s.process === installation) {
		if (!members?.length) throw new Error('No running game processes available.');
		return 'Enable automatic restarts for ' + scope + '? ' + when +
			'. All players will be disconnected. Current game processes include ' + members.join(', ') +
			'. The running processes may change before the restart.';
	}
	return 'Enable automatic restarts for ' + scope + '? ' + when + '. Players on this host will be disconnected.';
}

export const weekdays = ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'];

export function utcTime(seconds: number) {
	return new Date(seconds * 1000).toISOString().slice(0, 19);
}

function formatter(timezone: string) {
	return new Intl.DateTimeFormat('en-CA', {
		timeZone: timezone, year: 'numeric', month: '2-digit', day: '2-digit',
		hour: '2-digit', minute: '2-digit', second: '2-digit', hourCycle: 'h23',
	});
}

function fromParts(date: Date, zone: Intl.DateTimeFormat) {
	const parts = Object.fromEntries(zone.formatToParts(date).map(({ type, value }) => [type, value]));
	return `${parts.year}-${parts.month}-${parts.day}T${parts.hour}:${parts.minute}:${parts.second}`;
}

export function localDateTime(seconds: number, timezone: string) {
	return fromParts(new Date(seconds * 1000), formatter(timezone));
}

function normalizeDateTime(value: string) {
	if (!/^\d{4}-\d\d-\d\dT\d\d:\d\d(?::\d\d)?$/.test(value)) return '';
	return value.length === 16 ? value + ':00' : value;
}

export function resolveLocalDateTime(value: string, timezone: string) {
	const wall = normalizeDateTime(value);
	if (!wall) throw new Error('Choose a valid local date and time.');
	let zone: Intl.DateTimeFormat;
	try {
		zone = formatter(timezone);
	} catch {
		throw new Error('Choose a valid IANA time zone.');
	}
	const target = Date.parse(wall + 'Z');
	if (!Number.isFinite(target)) throw new Error('Choose a valid local date and time.');
	let instant = target;
	for (let i = 0; i < 3; i++) {
		const actual = Date.parse(fromParts(new Date(instant), zone) + 'Z');
		if (!Number.isFinite(actual)) throw new Error('Choose a valid local date and time.');
		const adjustment = target - actual;
		if (!adjustment) break;
		instant += adjustment;
	}
	if (fromParts(new Date(instant), zone) !== wall) {
		throw new Error('This local time does not exist in the selected time zone.');
	}
	const seconds = instant / 1000;
	if (!Number.isSafeInteger(seconds) || seconds < 1 || seconds > 253402300799) {
		throw new Error('Choose a local date and time within the supported range.');
	}
	return seconds;
}

export function timing(s: RestartSchedule) {
	if (s.once_at !== null) return 'Once · ' + localDateTime(s.once_at, s.timezone).replace('T', ' ') + ' ' + s.timezone;
	const days = s.days.length === 7 ? 'Daily' : s.days.map((day) => weekdays[day]).join(', ');
	return days + ' · ' + s.time + ' ' + s.timezone;
}

export function scheduleDraft(schedule?: RestartSchedule) {
	const s = schedule ?? {
		id: 0, name: '', node: '', process: '', enabled: false, timezone: 'UTC',
		time: '', days: [], once_at: null, warning_minutes: 5,
	};
	return {
		id: s.id, name: s.name, node: s.node, process: s.process, enabled: s.enabled,
		timezone: s.timezone, time: s.time, days: [...s.days], warning_minutes: s.warning_minutes,
		once: s.once_at !== null, deadline: s.once_at !== null ? localDateTime(s.once_at, s.timezone) : '',
		sourceOnceAt: s.once_at, sourceTimezone: s.timezone,
	};
}

export function scheduleBody(draft: ReturnType<typeof scheduleDraft>, now: number): Omit<RestartSchedule, 'next_run'> {
	const { once, deadline, sourceOnceAt, sourceTimezone, ...body } = draft;
	if (!body.node || !body.process) throw new Error('Choose a restart target.');
	body.name = body.name.trim();
	if (!body.name) throw new Error('Enter a schedule name.');
	if (once) {
		// Preserve an unchanged instant when editing an ambiguous fall-back time.
		const sameSource = sourceOnceAt !== null && sourceOnceAt !== undefined &&
			sourceTimezone === body.timezone && localDateTime(sourceOnceAt, body.timezone) === normalizeDateTime(deadline);
		const seconds = sameSource ? sourceOnceAt : resolveLocalDateTime(deadline, body.timezone);
		if (body.enabled && seconds <= now) throw new Error('Choose a future restart time.');
		return { ...body, once_at: seconds, time: '', days: [] };
	}
	body.timezone = body.timezone.trim();
	if (!body.timezone || !body.time) throw new Error('Enter a time and IANA time zone.');
	if (!body.days.length) throw new Error('Select at least one day.');
	return { ...body, days: [...body.days].sort((a, b) => a - b), once_at: null };
}
