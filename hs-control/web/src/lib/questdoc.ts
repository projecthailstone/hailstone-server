// The quest data form model (docs/server/quest-data.md 3.2 and 9; management.md slice M9): one quest is one form,
// and the form is the quest's canonical JSON document. parseQuest reads a document into the editors' model and
// canonical() writes it back byte for byte as the server does (common/quest_data_store.cpp Canonical): keys in a fixed
// order, tab indent, one condition or action per line with its arguments in ArgKeyOrder, hand-in items sorted by
// id, defaults written out. A document read and written again is byte-identical (vitest, and the C++ test
// HsControlQuestDataTest checks the same fixtures against the server's Canonicalize).
//
// No imports: utils/control/smoke/gui_quest_data_live.mjs runs this file with Node's type stripping, so the live test
// edits a quest with the GUI's own code.

export type Match = 'contains' | 'pattern' | 'regex';

export interface Keyword {
	match: Match;
	text: string;
}

export interface HandinItem {
	item: number;
	count: number;
}

export interface Money {
	platinum: number;
	gold: number;
	silver: number;
	copper: number;
}

/** A condition or action: its kind and its arguments (kept as they are, unknown ones too). */
export type Step = { kind: string } & Record<string, unknown>;

export interface SayRule {
	keywords: Keyword[];
	stop: boolean;
	note: string;
	conditions: Step[];
	actions: Step[];
}

export interface TradeRule {
	items: HandinItem[];
	money: Money;
	stop: boolean;
	conditions_when: 'before' | 'after';
	note: string;
	conditions: Step[];
	actions: Step[];
}

export interface QuestDoc {
	format: 1;
	name: string;
	title: string;
	return_items: 'rule' | 'always';
	enabled: boolean;
	notes: string;
	say: SayRule[];
	trade: TradeRule[];
}

/** The order of condition and action arguments (quest_data_store.cpp ArgKeyOrder); other keys after, by byte order. */
export const ARG_KEY_ORDER = [
	'not', 'form', 'name', 'key', 'op', 'level', 'class', 'race', 'deity', 'task', 'activity', 'count', 'spell',
	'npc_type', 'signal', 'grid', 'x', 'y', 'z', 'heading', 'delay', 'item', 'items', 'charges', 'faction',
	'value', 'temp', 'options', 'duration', 'expires', 'npc', 'char', 'zone', 'amount', 'copper', 'silver',
	'gold', 'platinum', 'exp', 'seconds', 'color', 'text',
];

const RANK = new Map(ARG_KEY_ORDER.map((k, i) => [k, i] as [string, number]));

export class QuestDocError extends Error {
	constructor(path: string, what: string) {
		super(path ? `${path}: ${what}` : what);
		this.name = 'QuestDocError';
	}
}

// ---- reading ----

type Obj = Record<string, unknown>;

function isObj(v: unknown): v is Obj {
	return typeof v === 'object' && v !== null && !Array.isArray(v);
}

function keys(v: unknown, path: string, allowed: string[]): Obj {
	if (!isObj(v)) throw new QuestDocError(path, 'must be an object');
	for (const k of Object.keys(v)) if (!allowed.includes(k)) throw new QuestDocError(path, `unknown key "${k}"`);
	return v;
}

function at(path: string, key: string): string {
	return path ? `${path}.${key}` : key;
}

function text(o: Obj, key: string, path: string, def: string, required = false): string {
	if (!(key in o)) {
		if (required) throw new QuestDocError(path, `"${key}" is missing`);
		return def;
	}
	if (typeof o[key] !== 'string') throw new QuestDocError(at(path, key), 'must be a string');
	return o[key] as string;
}

function oneOf<T extends string>(o: Obj, key: string, path: string, def: T, values: readonly T[]): T {
	const v = text(o, key, path, def);
	if (!values.includes(v as T)) throw new QuestDocError(at(path, key), `"${v}" is not one of ${[...values].sort().join(', ')}`);
	return v as T;
}

function bool(o: Obj, key: string, path: string, def: boolean): boolean {
	if (!(key in o)) return def;
	if (typeof o[key] !== 'boolean') throw new QuestDocError(at(path, key), 'must be true or false');
	return o[key] as boolean;
}

function whole(o: Obj, key: string, path: string, def: number, min: number, max: number, required = false): number {
	if (!(key in o)) {
		if (required) throw new QuestDocError(path, `"${key}" is missing`);
		return def;
	}
	const v = o[key];
	if (typeof v !== 'number' || !Number.isInteger(v) || v < min || v > max)
		throw new QuestDocError(at(path, key), `must be a whole number from ${min} to ${max}`);
	return v;
}

function list(o: Obj, key: string, path: string): unknown[] {
	if (!(key in o)) return [];
	if (!Array.isArray(o[key])) throw new QuestDocError(at(path, key), 'must be an array');
	return o[key] as unknown[];
}

function steps(o: Obj, key: string, path: string): Step[] {
	return list(o, key, path).map((v, i) => {
		const p = `${path}.${key}[${i}]`;
		if (!isObj(v)) throw new QuestDocError(p, 'must be an object');
		if (typeof v.kind !== 'string') throw new QuestDocError(p, v.kind === undefined ? '"kind" is missing' : 'kind: must be a string');
		if (!/^[a-z][a-z0-9_]{0,23}$/.test(v.kind)) throw new QuestDocError(`${p}.kind`, `"${v.kind}" is not a kind name ([a-z][a-z0-9_]*, at most 24)`);
		return { ...v } as Step;
	});
}

const SAY_KEYS = ['keywords', 'stop', 'note', 'conditions', 'actions'];
const TRADE_KEYS = ['items', 'money', 'stop', 'conditions_when', 'note', 'conditions', 'actions'];
const UINT32 = 0xffffffff;

function sayRule(v: unknown, path: string): SayRule {
	const o = keys(v, path, SAY_KEYS);
	const keywords = list(o, 'keywords', path).map((k, i) => {
		const p = `${path}.keywords[${i}]`;
		const ko = keys(k, p, ['match', 'text']);
		const kw: Keyword = { match: oneOf<Match>(ko, 'match', p, 'contains', ['contains', 'pattern', 'regex']), text: text(ko, 'text', p, '', true) };
		if (kw.text === '') throw new QuestDocError(`${p}.text`, 'is empty');
		return kw;
	});
	return {
		keywords,
		stop: bool(o, 'stop', path, true),
		note: text(o, 'note', path, ''),
		conditions: steps(o, 'conditions', path),
		actions: steps(o, 'actions', path),
	};
}

function tradeRule(v: unknown, path: string): TradeRule {
	const o = keys(v, path, TRADE_KEYS);
	const items: HandinItem[] = [];
	list(o, 'items', path).forEach((h, i) => {
		const p = `${path}.items[${i}]`;
		const ho = keys(h, p, ['item', 'count']);
		const it = { item: whole(ho, 'item', p, 0, 1, UINT32, true), count: whole(ho, 'count', p, 1, 1, 65535) };
		if (items.some((x) => x.item === it.item)) throw new QuestDocError(p, `item ${it.item} is listed twice (give one entry its count)`);
		items.push(it);
	});
	items.sort((a, b) => a.item - b.item);
	const money: Money = { platinum: 0, gold: 0, silver: 0, copper: 0 };
	if ('money' in o) {
		const p = `${path}.money`;
		const mo = keys(o.money, p, ['platinum', 'gold', 'silver', 'copper']);
		for (const c of ['platinum', 'gold', 'silver', 'copper'] as const) money[c] = whole(mo, c, p, 0, 0, UINT32);
	}
	return {
		items,
		money,
		stop: bool(o, 'stop', path, true),
		conditions_when: oneOf(o, 'conditions_when', path, 'before', ['before', 'after'] as const),
		note: text(o, 'note', path, ''),
		conditions: steps(o, 'conditions', path),
		actions: steps(o, 'actions', path),
	};
}

/** A quest document (any layout) as the form model; throws QuestDocError where the server's structure check would. */
export function parseQuest(json: string): QuestDoc {
	let root: unknown;
	try {
		root = JSON.parse(json);
	} catch (e) {
		throw new QuestDocError('', `not valid JSON: ${(e as Error).message}`);
	}
	return questFrom(root);
}

export function questFrom(root: unknown): QuestDoc {
	const o = keys(root, '', ['format', 'name', 'title', 'return_items', 'enabled', 'notes', 'say', 'trade']);
	const format = whole(o, 'format', '', 0, 0, UINT32, true);
	if (format !== 1) throw new QuestDocError('format', `${format} is not a known format (this server reads 1)`);
	const name = text(o, 'name', '', '', true);
	return {
		format: 1,
		name,
		title: text(o, 'title', '', ''),
		return_items: oneOf(o, 'return_items', '', 'rule', ['rule', 'always'] as const),
		enabled: bool(o, 'enabled', '', true),
		notes: text(o, 'notes', '', ''),
		say: list(o, 'say', '').map((r, i) => sayRule(r, `say[${i}]`)),
		trade: list(o, 'trade', '').map((r, i) => tradeRule(r, `trade[${i}]`)),
	};
}

// ---- writing ----

/** A JSON string as the server writes it: \" \\ \b \f \n \r \t, other control characters \u00xx, the rest as is. */
export function str(s: string): string {
	let o = '"';
	for (const ch of s) {
		const c = ch.codePointAt(0)!;
		if (ch === '"') o += '\\"';
		else if (ch === '\\') o += '\\\\';
		else if (c === 8) o += '\\b';
		else if (c === 12) o += '\\f';
		else if (c === 10) o += '\\n';
		else if (c === 13) o += '\\r';
		else if (c === 9) o += '\\t';
		else if (c < 0x20) o += '\\u' + c.toString(16).padStart(4, '0');
		else o += ch;
	}
	return o + '"';
}

/** A number as the server writes it: a whole number below 2^53 as an integer, else fmt's shortest form. */
export function num(d: number): string {
	if (!Number.isFinite(d)) throw new QuestDocError('', 'a number out of range');
	if (Number.isInteger(d) && Math.abs(d) < 9007199254740992) return String(d === 0 ? 0 : d);
	// shortest round-trip digits, then fmt's general layout: exponent form below 1e-4 and from 1e16
	const [mant, e] = Math.abs(d).toExponential().split('e');
	const exp = Number(e);
	const digits = mant.replace('.', '');
	const sign = d < 0 ? '-' : '';
	if (exp < -4 || exp >= 16) {
		const m = digits.length > 1 ? `${digits[0]}.${digits.slice(1)}` : digits;
		return `${sign}${m}e${exp < 0 ? '-' : '+'}${String(Math.abs(exp)).padStart(2, '0')}`;
	}
	if (exp < 0) return `${sign}0.${'0'.repeat(-exp - 1)}${digits}`;
	if (digits.length <= exp + 1) return `${sign}${digits}${'0'.repeat(exp + 1 - digits.length)}`;
	return `${sign}${digits.slice(0, exp + 1)}.${digits.slice(exp + 1)}`;
}

function rank(k: string): number {
	return RANK.get(k) ?? ARG_KEY_ORDER.length;
}

/** Byte order of UTF-8 strings (std::string's <). */
function byteLess(a: string, b: string): number {
	const ea = new TextEncoder().encode(a);
	const eb = new TextEncoder().encode(b);
	for (let i = 0; i < Math.min(ea.length, eb.length); i++) if (ea[i] !== eb[i]) return ea[i] - eb[i];
	return ea.length - eb.length;
}

export function sortedKeys(o: Obj): string[] {
	return Object.keys(o).sort((a, b) => rank(a) - rank(b) || byteLess(a, b));
}

/** One value on one line (the git file's spacing: ", " and ": "). */
export function value(v: unknown): string {
	if (v === null || v === undefined) return 'null';
	if (typeof v === 'boolean') return v ? 'true' : 'false';
	if (typeof v === 'number') return num(v);
	if (typeof v === 'string') return str(v);
	if (Array.isArray(v)) return '[' + v.map(value).join(', ') + ']';
	if (isObj(v)) return '{' + sortedKeys(v).map((k) => `${str(k)}: ${value(v[k])}`).join(', ') + '}';
	throw new QuestDocError('', `a value of type ${typeof v}`);
}

export function stepLine(s: Step): string {
	let o = `{"kind": ${str(s.kind)}`;
	const args: Obj = {};
	for (const [k, v] of Object.entries(s)) if (k !== 'kind' && v !== undefined) args[k] = v;
	for (const k of sortedKeys(args)) o += `, ${str(k)}: ${value(args[k])}`;
	return o + '}';
}

function stepList(key: string, list: Step[]): string {
	if (!list.length) return `\t\t\t"${key}": []`;
	return `\t\t\t"${key}": [\n` + list.map((s) => `\t\t\t\t${stepLine(s)}`).join(',\n') + '\n\t\t\t]';
}

function ruleBlock(r: SayRule | TradeRule, trade: boolean): string {
	let o = '\t\t{\n';
	if (!trade) {
		const s = r as SayRule;
		o += '\t\t\t"keywords": [' + s.keywords.map((k) => `{"match": ${str(k.match)}, "text": ${str(k.text)}}`).join(', ') + '],\n';
	} else {
		const t = r as TradeRule;
		const items = [...t.items].sort((a, b) => a.item - b.item);
		o += '\t\t\t"items": [' + items.map((i) => `{"item": ${num(i.item)}, "count": ${num(i.count)}}`).join(', ') + '],\n';
		o += `\t\t\t"money": {"platinum": ${num(t.money.platinum)}, "gold": ${num(t.money.gold)}, "silver": ${num(t.money.silver)}, "copper": ${num(t.money.copper)}},\n`;
	}
	o += `\t\t\t"stop": ${r.stop ? 'true' : 'false'},\n`;
	if (trade) o += `\t\t\t"conditions_when": ${str((r as TradeRule).conditions_when)},\n`;
	if (r.note) o += `\t\t\t"note": ${str(r.note)},\n`;
	o += stepList('conditions', r.conditions) + ',\n' + stepList('actions', r.actions) + '\n\t\t}';
	return o;
}

function ruleList(key: string, rules: (SayRule | TradeRule)[], trade: boolean): string {
	if (!rules.length) return `\t"${key}": []`;
	return `\t"${key}": [\n` + rules.map((r) => ruleBlock(r, trade)).join(',\n') + '\n\t]';
}

/** The canonical JSON of a quest (quest_data_store.cpp Canonical). */
export function canonical(q: QuestDoc): string {
	return (
		'{\n' +
		'\t"format": 1,\n' +
		`\t"name": ${str(q.name)},\n` +
		`\t"title": ${str(q.title)},\n` +
		`\t"return_items": ${str(q.return_items)},\n` +
		`\t"enabled": ${q.enabled ? 'true' : 'false'},\n` +
		`\t"notes": ${str(q.notes)},\n` +
		ruleList('say', q.say, false) +
		',\n' +
		ruleList('trade', q.trade, true) +
		'\n}\n'
	);
}

/** A document in any layout, canonical (what the server's Canonicalize gives). */
export function canonicalize(json: string): string {
	return canonical(parseQuest(json));
}

// ---- new parts ----

export function newQuest(name: string): QuestDoc {
	return { format: 1, name, title: '', return_items: 'rule', enabled: true, notes: '', say: [], trade: [] };
}

export function newSayRule(keyword = ''): SayRule {
	return { keywords: keyword ? [{ match: 'contains', text: keyword }] : [], stop: true, note: '', conditions: [], actions: [] };
}

export function newTradeRule(): TradeRule {
	return {
		items: [],
		money: { platinum: 0, gold: 0, silver: 0, copper: 0 },
		stop: true,
		conditions_when: 'before',
		note: '',
		conditions: [],
		actions: [],
	};
}

/** UTF-8 length in bytes. */
export function utf8Bytes(s: string): number {
	return new TextEncoder().encode(s).length;
}

/** The quest name rule (quest_data_store.cpp ValidName): "" when valid, else why. */
export function nameProblem(name: string): string {
	if (!name) return 'a quest needs a name';
	if (name.length > 64) return 'a quest name is at most 64 characters';
	if (!/^[A-Za-z0-9_#./-]+$/.test(name)) return 'a quest name uses A-Z a-z 0-9 _ # . / - only';
	const parts = name.split('/');
	for (let i = 0; i < parts.length; i++) {
		if (!parts[i] || parts[i].startsWith('.')) return 'no part of a quest name is empty or starts with "."';
		if (i + 1 < parts.length && parts[i].endsWith('.json')) return 'no folder of a quest name ends in .json';
	}
	return '';
}
