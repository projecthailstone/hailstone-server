import type { QuestEntry } from './questApi';

type EventExport = NonNullable<QuestEntry['events']>[number];

const MAX_ENTRIES = 20000;
const MAX_FILE_SIZE = 4 * 1024 * 1024;
const ERROR_MESSAGE = 'Invalid quest source';

const KINDS: ReadonlySet<string> = new Set([
	'method',
	'function',
	'property',
	'constant',
	'rule',
	'event',
]);

const IDENTIFIER_RE = /^[A-Za-z_]\w*$/;
const FIELD_RE = /^(?:trade\.)?[A-Za-z_]\w*$/;
const EVENT_NAME_RE = /^event_\w+$/;
const CONTROL_RE = /\p{Cc}/u;

function fail(): never {
	throw new Error(ERROR_MESSAGE);
}

function toObject(value: unknown): Record<string, unknown> {
	if (typeof value !== 'object' || value === null || Array.isArray(value)) fail();
	return value as Record<string, unknown>;
}

function toArray(value: unknown, max: number): unknown[] {
	if (!Array.isArray(value) || value.length > max) fail();
	return value;
}

function toMatch(value: unknown, pattern: RegExp): string {
	if (typeof value !== 'string' || !pattern.test(value)) fail();
	return value;
}

function toText(value: unknown, min: number, max: number): string {
	if (typeof value !== 'string' || value.length < min || value.length > max) fail();
	if (CONTROL_RE.test(value)) fail();
	return value;
}

function toEvent(value: unknown): EventExport {
	const raw = toObject(value);
	return {
		entity: toMatch(raw['entity'], IDENTIFIER_RE),
		event: toMatch(raw['event'], IDENTIFIER_RE),
		fields: toArray(raw['fields'], 128).map((field) => toMatch(field, FIELD_RE)),
	};
}

function toEntry(value: unknown): QuestEntry {
	const raw = toObject(value);
	const kind = raw['kind'];
	if (typeof kind !== 'string' || !KINDS.has(kind)) fail();

	const scope = raw['scope'] === '' ? '' : toMatch(raw['scope'], IDENTIFIER_RE);
	const name = toMatch(raw['name'], kind === 'event' ? EVENT_NAME_RE : kind === 'constant' ? /^\w+$/ : IDENTIFIER_RE);
	const signature = toText(raw['signature'], 1, 512);
	const entry: QuestEntry = { kind, scope, name, signature };

	if (raw['returnType'] !== undefined) {
		entry.returnType = toText(raw['returnType'], 0, 128);
	}
	if (raw['events'] !== undefined) {
		entry.events = toArray(raw['events'], 32).map(toEvent);
	}
	return entry;
}

export function parseQuestSource(text: string): QuestEntry[] {
	let parsed: unknown;
	try {
		parsed = JSON.parse(text);
	} catch {
		fail();
	}

	const items = toArray(parsed, MAX_ENTRIES);
	if (items.length === 0) fail();

	const seen = new Set<string>();
	return items.map((item) => {
		const entry = toEntry(item);
		if (seen.has(entry.signature)) fail();
		seen.add(entry.signature);
		return entry;
	});
}

export async function readQuestSource(file: File): Promise<QuestEntry[]> {
	if (file.size === 0 || file.size > MAX_FILE_SIZE) fail();

	let text: string;
	try {
		text = new TextDecoder('utf-8', { fatal: true }).decode(await file.arrayBuffer());
	} catch {
		fail();
	}
	return parseQuestSource(text);
}
