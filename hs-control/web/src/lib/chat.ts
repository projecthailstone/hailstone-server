import type { ChatRow } from './api-types';
import { utf8Bytes } from './columns';

export function validChatReason(text: string) {
	return !!text.trim() && utf8Bytes(text.trim()) <= 240 && !/[\x00-\x1f\x7f]/.test(text.trim());
}

const conflictKeys: Record<ChatMode, readonly string[]> = {
	channels: ['id', 'name', 'owner', 'minstatus', 'protected'],
	reserved: ['id', 'name'],
	saylinks: ['id', 'phrase'],
};

function hasExactKeys(value: unknown, keys: readonly string[]): value is Record<string, unknown> {
	if (typeof value !== 'object' || value === null || Array.isArray(value)) return false;
	return Object.keys(value).length === keys.length
		&& keys.every(key => Object.prototype.hasOwnProperty.call(value, key));
}

export function chatConflict(mode: ChatMode, original: ChatRow | null, details: unknown): ChatRow | null {
	if (!original || !hasExactKeys(details, ['current'])) return null;
	const current = details.current;
	if (!hasExactKeys(current, conflictKeys[mode])) return null;
	if (typeof current.id !== 'string' || !/^[1-9]\d*$/.test(current.id) || current.id !== original.id) return null;
	// Types only: legacy values need not pass current write validation.
	if (!conflictKeys[mode].every(key => typeof current[key] === (key === 'protected' ? 'boolean' : 'string'))) return null;
	return { ...current } as unknown as ChatRow;
}

export const chatModes = [
	{ mode: 'channels', label: 'Channels', noun: 'channel' },
	{ mode: 'reserved', label: 'Reserved names', noun: 'reserved name' },
	{ mode: 'saylinks', label: 'Saylinks', noun: 'saylink' },
] as const;
export type ChatMode = typeof chatModes[number]['mode'];

export const chatFilters = {
	channels: {
		secured: 'Password protected', open: 'No password', system: 'System owned', player: 'Player owned',
		staff: 'Staff (minimum status above 0)', missing: 'Missing owner', duplicates: 'Duplicate names', conflicts: 'Reserved name conflicts',
	},
	reserved: { duplicates: 'Duplicate names', conflicts: 'Channel name conflicts' },
	saylinks: { duplicates: 'Duplicate phrases' },
} satisfies Record<ChatMode, Record<string, string>>;

export function ownerLabel(row: ChatRow) {
	if (row.owner === '*System*' || row.ownerId === undefined) return row.owner;
	return row.ownerId ? row.owner + ' #' + row.ownerId : (row.owner || 'Unknown') + ' (missing)';
}

export function validOwnerSearch(value: string) {
	return !!value.trim() && utf8Bytes(value.trim()) <= 64 && !/[\x00-\x1f\x7f]/.test(value);
}

export function chatFields(row: ChatRow | null) {
	return { name: row?.name ?? '', owner: row?.owner ?? '*System*', minstatus: row?.minstatus ?? '0', phrase: row?.phrase ?? '' };
}
type Fields = ReturnType<typeof chatFields>;

export function chatProblem(mode: ChatMode, fields: Fields) {
	if (mode === 'saylinks') {
		if (!fields.phrase || fields.phrase.trim() !== fields.phrase || /[\x00-\x1f\x7f]/.test(fields.phrase) || utf8Bytes(fields.phrase) > 64)
			return 'Enter 1–64 UTF-8 bytes without control characters or surrounding whitespace.';
		return '';
	}
	if (!/^[A-Za-z][A-Za-z0-9_]{0,63}$/.test(fields.name))
		return 'Start the name with a letter. Use up to 64 ASCII letters, digits or underscores.';
	if (mode === 'channels') {
		if (fields.owner !== '*System*' && !/^[A-Za-z]{1,64}$/.test(fields.owner))
			return 'Enter *System* or the exact name of an active character using 1–64 ASCII letters.';
		const status = Number(fields.minstatus);
		if (!Number.isInteger(status) || status < -2 || status > 250 || String(status) !== fields.minstatus)
			return 'Minimum status must be an integer from -2 to 250 without leading zeros.';
	}
	return '';
}

function writable(mode: ChatMode, fields: Fields) {
	if (mode === 'saylinks') return { phrase: fields.phrase };
	if (mode === 'reserved') return { name: fields.name };
	return { name: fields.name, owner: fields.owner, minstatus: fields.minstatus };
}

export function chatChanged(mode: ChatMode, row: ChatRow | null, fields: Fields) {
	if (!row) return true;
	return Object.entries(writable(mode, fields)).some(([key, value]) => row[key as keyof ChatRow] !== value);
}

export function chatWrite(mode: ChatMode, original: ChatRow | null, fields: Fields | null, reason: string, confirmSystemDelete = false, confirmProtectedDelete = false) {
	if (!validChatReason(reason)) throw new Error('Provide a reason of 1–240 UTF-8 bytes.');
	if (!fields && (!original || (original.protected && mode !== 'channels')))
		throw new Error('This row cannot be deleted.');
	if (confirmSystemDelete !== (mode === 'channels' && !fields && original?.owner === '*System*'))
		throw new Error('Check the system channel deletion confirmation.');
	if (confirmProtectedDelete !== (mode === 'channels' && !fields && !!original?.protected))
		throw new Error('Check the protected channel deletion confirmation.');
	if (fields) {
		const problem = chatProblem(mode, fields);
		if (problem) throw new Error(problem);
	}
	const before = original ? {
		id: original.id, ...writable(mode, chatFields(original)),
		...(mode === 'channels' ? { protected: original.protected } : {}),
	} : null;
	return { mode, before, after: fields ? writable(mode, fields) : null, reason: reason.trim(),
		...(confirmSystemDelete ? { confirmSystemDelete: true } : {}),
		...(confirmProtectedDelete ? { confirmProtectedDelete: true } : {}) };
}

export interface ChatQuery {
	mode: ChatMode;
	q: string;
	filter: string;
	offset: number;
	record: string;
}

const PAGE_SIZE = 50;
const MAX_PAGE = Math.floor(4294967295 / PAGE_SIZE) + 1;

export function parseChatQuery(raw: Record<string, string>): ChatQuery | null {
	const modeStr = raw.mode ?? 'channels';
	if (!chatModes.some(m => m.mode === modeStr)) return null;
	const mode = modeStr as ChatMode;

	const rawQ = raw.q ?? '';
	// Controls and lone surrogates, checked before trim can remove any
	if (/[\p{Cc}\p{Cs}]/u.test(rawQ)) return null;
	const q = rawQ.trim();
	if (utf8Bytes(q) > 64) return null;

	const filter = raw.filter ?? '';
	if (filter && !Object.prototype.hasOwnProperty.call(chatFilters[mode], filter)) return null;

	const pageStr = raw.page ?? '1';
	if (!/^[1-9]\d*$/.test(pageStr)) return null;
	const page = Number(pageStr);
	if (page > MAX_PAGE) return null;

	const record = raw.record ?? '';
	if (record && !/^[1-9]\d*$/.test(record)) return null;

	return { mode, q, filter, offset: (page - 1) * PAGE_SIZE, record };
}

export function serializeChatQuery(c: ChatQuery): Record<string, string> {
	const out: Record<string, string> = {};
	if (c.mode !== 'channels') out.mode = c.mode;
	if (c.q) out.q = c.q;
	if (c.filter) out.filter = c.filter;
	if (c.offset !== 0) out.page = String(Math.floor(c.offset / PAGE_SIZE) + 1);
	if (c.record) out.record = c.record;
	return out;
}

export interface StatusEntry {
	value: number;
	label: string;
}

export interface StatusGroupDef {
	label: string;
	options: StatusEntry[];
}

export const STATUSES: readonly StatusEntry[] = [
	{ value: -2,  label: 'Banned' },
	{ value: -1,  label: 'Suspended' },
	{ value: 0,   label: 'Normal player' },
	{ value: 10,  label: 'Steward' },
	{ value: 20,  label: 'Apprentice Guide' },
	{ value: 50,  label: 'Guide' },
	{ value: 80,  label: 'Quest Troupe' },
	{ value: 81,  label: 'Senior Guide' },
	{ value: 85,  label: 'GM Tester' },
	{ value: 90,  label: 'EQ Support' },
	{ value: 95,  label: 'GM Staff' },
	{ value: 100, label: 'GM Admin' },
	{ value: 150, label: 'GM Lead Admin' },
	{ value: 160, label: 'Quest Master' },
	{ value: 170, label: 'GM Areas' },
	{ value: 180, label: 'GM Coder' },
	{ value: 200, label: 'GM Management' },
	{ value: 250, label: 'GM Impossible' }
] as const;

export function statusGroups(): StatusGroupDef[] {
	return [
		{ label: 'Restricted',          options: STATUSES.filter(s => s.value < 0) },
		{ label: 'Players',             options: STATUSES.filter(s => s.value === 0) },
		{ label: 'Guides and support',  options: STATUSES.filter(s => s.value > 0 && s.value < 100) },
		{ label: 'Administration',      options: STATUSES.filter(s => s.value >= 100) }
	];
}

export function statusLabel(value: number | string): string | null {
	return STATUSES.find(s => String(s.value) === String(value))?.label ?? null;
}

export function presetValue(raw: string): string {
	return statusLabel(raw) === null ? '' : raw;
}
