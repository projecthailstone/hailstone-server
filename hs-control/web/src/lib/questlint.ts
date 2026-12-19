// What the quest data editors check as you type (management.md slice M9; quest-data.md 3.6 and 6). Copies of the
// compiler's rules (common/quest_data_compile.cpp), so the page can show them before the server is asked; the
// server's check (POST quest-data/check) and the publish still decide.
//
//   - reply templates (3.6): ParseTemplate's tokens and errors, and the byte counter against the form's limit
//     (each token counted at its maximum: 999 bytes for say, emote, shout and the quest forms, 4,095 for message);
//   - dead links: a [phrase] or {link:...} in a reply that no say rule's keywords answer (only when the say handler
//     is data, as the compiler warns);
//   - unreachable entries: a say rule that can never fire (an earlier stopping rule without conditions matches all
//     of its keywords), and topics no reply links to (players must know to say them);
//   - the conversation graph: which reply links to which say rule;
//   - hooks the rules use and those the script's quest.data(..., {name = function ...}) defines.
import type { QuestDoc, SayRule, Step, TradeRule } from './questdoc';
import { utf8Bytes } from './questdoc';

export const MAX_SAY_BYTES = 999;
export const MAX_MESSAGE_BYTES = 4095;
export const TOKEN_NAME_BYTES = 64;
export const TOKEN_RACE_BYTES = 32;
export const LINK_OVERHEAD = 64;
export const MAX_LINK_PHRASE_CHARS = 64;
export const MAX_LINK_LABEL_BYTES = 256;

export interface Piece {
	token: '' | 'name' | 'cleanname' | 'race' | 'class' | 'npc' | 'link' | 'silent';
	text: string; // literal text, or the link's TEXT
	label: string;
	hasLabel: boolean;
}

export interface Template {
	pieces: Piece[];
	error: string;
}

const SIMPLE = ['name', 'cleanname', 'race', 'class', 'npc'];

/** ParseTemplate: the pieces of a reply, or the first error (byte positions are 1-based, in UTF-8). */
export function parseTemplate(text: string): Template {
	const pieces: Piece[] = [];
	let literal = '';
	const byteAt = (i: number) => utf8Bytes(text.slice(0, i)) + 1;
	const fail = (error: string): Template => ({ pieces: [], error });
	const flush = () => {
		if (literal) pieces.push({ token: '', text: literal, label: '', hasLabel: false });
		literal = '';
	};
	let i = 0;
	while (i < text.length) {
		const c = text[i];
		if (c === '}') {
			if (text[i + 1] === '}') {
				literal += '}';
				i += 2;
				continue;
			}
			return fail(`a lone } at byte ${byteAt(i)} (write }} for a brace)`);
		}
		if (c !== '{') {
			literal += c;
			i++;
			continue;
		}
		if (text[i + 1] === '{') {
			literal += '{';
			i += 2;
			continue;
		}
		const start = i;
		let j = i + 1;
		let name = '';
		while (j < text.length && text[j] !== '}' && text[j] !== ':' && text[j] !== '{') name += text[j++];
		if (j >= text.length) return fail(`an unclosed { at byte ${byteAt(start)}`);
		if (text[j] === '}') {
			if (!SIMPLE.includes(name)) return fail(`unknown token {${name}}`);
			flush();
			pieces.push({ token: name as Piece['token'], text: '', label: '', hasLabel: false });
			i = j + 1;
			continue;
		}
		if (text[j] === '{' || (name !== 'link' && name !== 'silent')) return fail(`unknown token {${name}${text[j] === ':' ? ':' : ''}...}`);
		j++;
		const parts = ['', ''];
		let part = 0;
		let closed = false;
		while (j < text.length) {
			const d = text[j];
			const doubled = text[j + 1] === d;
			if ((d === '}' || d === '|' || d === '{') && doubled) {
				parts[part] += d;
				j += 2;
				continue;
			}
			if (d === '}') {
				closed = true;
				j++;
				break;
			}
			if (d === '{') return fail(`a { inside {${name}:...} at byte ${byteAt(j)} (write {{)`);
			if (d === '|') {
				if (part === 1) return fail(`a second | inside {${name}:...} at byte ${byteAt(j)} (write ||)`);
				part = 1;
				j++;
				continue;
			}
			parts[part] += d;
			j++;
		}
		if (!closed) return fail(`an unclosed {${name}: at byte ${byteAt(start)}`);
		if (!parts[0]) return fail(`{${name}:} has no text`);
		if (part === 1 && !parts[1]) return fail(`{${name}:${parts[0]}|} has an empty label`);
		const chars = [...parts[0]].length;
		if (chars > MAX_LINK_PHRASE_CHARS)
			return fail(`{${name}:...} at byte ${byteAt(start)}: the link text is ${chars} characters, more than the ${MAX_LINK_PHRASE_CHARS} a saylink phrase holds`);
		const shown = utf8Bytes(part === 1 ? parts[1] : parts[0]);
		if (shown > MAX_LINK_LABEL_BYTES)
			return fail(`{${name}:...} at byte ${byteAt(start)}: the link label is ${shown} bytes, more than ${MAX_LINK_LABEL_BYTES}`);
		flush();
		pieces.push({ token: name as Piece['token'], text: parts[0], label: parts[1], hasLabel: part === 1 });
		i = j;
	}
	flush();
	return { pieces, error: '' };
}

/** TemplateMaxLength: bytes with every token at its maximum. */
export function templateMaxBytes(pieces: Piece[]): number {
	let n = 0;
	for (const p of pieces) {
		if (!p.token) n += utf8Bytes(p.text);
		else if (p.token === 'name' || p.token === 'cleanname' || p.token === 'npc') n += TOKEN_NAME_BYTES;
		else if (p.token === 'race' || p.token === 'class') n += TOKEN_RACE_BYTES;
		else if (p.hasLabel) n += utf8Bytes(p.text) + utf8Bytes(p.label) + LINK_OVERHEAD;
		else n += 2 * utf8Bytes(p.text) + LINK_OVERHEAD;
	}
	return n;
}

/** The byte limit of a say action's form. */
export function replyLimit(form: string | undefined): number {
	return form === 'message' ? MAX_MESSAGE_BYTES : MAX_SAY_BYTES;
}

export interface ReplyCount {
	bytes: number; // with tokens at their maximum (0 when the template does not parse)
	literal: number; // the text's own bytes
	limit: number;
	over: boolean;
	error: string; // a template error, or "is empty"
}

/** The byte counter of a reply: its template's maximum length against its form's limit. */
export function countReply(text: string, form: string | undefined): ReplyCount {
	const limit = replyLimit(form);
	const t = parseTemplate(text);
	const literal = utf8Bytes(text);
	if (t.error) return { bytes: 0, literal, limit, over: false, error: t.error };
	if (!t.pieces.length) return { bytes: 0, literal, limit, over: false, error: 'the reply is empty' };
	const bytes = templateMaxBytes(t.pieces);
	return { bytes, literal, limit, over: bytes > limit, error: '' };
}

/** The reply text of a step, when it has one (a say action's text). */
export function replyOf(s: Step): string | null {
	return typeof s.text === 'string' && s.kind === 'say' ? s.text : null;
}

// ---- links and keywords ----

/** [phrase] in literal text and link tokens' text: what a player can click or is told to say (CollectLinks). */
export function linksOf(pieces: Piece[]): string[] {
	const out: string[] = [];
	for (const p of pieces) {
		if (p.token === 'link' || p.token === 'silent') {
			out.push(p.text);
			continue;
		}
		if (p.token) continue;
		let pos = 0;
		for (;;) {
			pos = p.text.indexOf('[', pos);
			if (pos < 0) break;
			const close = p.text.indexOf(']', pos + 1);
			if (close < 0) break;
			const open = p.text.lastIndexOf('[', close);
			const phrase = p.text.slice(open + 1, close);
			if (phrase) out.push(phrase);
			pos = close + 1;
		}
	}
	return out;
}

/** ASCII lower case, as the compiler's Lower. */
export function asciiLower(s: string): string {
	return s.replace(/[A-Z]/g, (c) => c.toLowerCase());
}

/** Perl's spellings JavaScript lacks, made JavaScript's; null when the expression cannot be judged here. */
function jsRegex(rx: string): RegExp | null {
	try {
		return new RegExp(rx.replace(/\\[AZz]/g, (m) => (m === '\\A' ? '^' : '$')), 'i');
	} catch {
		return null;
	}
}

/** Whether a keyword answers a phrase (KeywordMatches): a Lua pattern, or a regex this page cannot run, may match. */
export function keywordMatches(k: { match: string; text: string }, phrase: string): boolean {
	if (k.match === 'contains') return asciiLower(phrase).includes(asciiLower(k.text));
	if (k.match === 'regex') {
		const re = jsRegex(k.text);
		return re ? re.test(phrase) : true;
	}
	return true;
}

/** Whether a say rule answers a phrase by its keywords (conditions aside): no keywords answers anything. */
export function ruleAnswers(r: SayRule, phrase: string): boolean {
	return r.keywords.length === 0 || r.keywords.some((k) => keywordMatches(k, phrase));
}

export interface LinkUse {
	where: string; // "say rule 2 action 1", "trade rule 1 action 3"
	event: 'say' | 'trade';
	rule: number; // 0-based
	action: number;
	phrase: string;
	targets: number[]; // the say rules (0-based) that answer it, in order up to the first stopping rule without conditions
}

function linkUses(q: QuestDoc): LinkUse[] {
	const out: LinkUse[] = [];
	const walk = (rules: (SayRule | TradeRule)[], event: 'say' | 'trade') =>
		rules.forEach((r, ri) =>
			r.actions.forEach((a, ai) => {
				const text = replyOf(a);
				if (text === null) return;
				const t = parseTemplate(text);
				if (t.error) return;
				const seen = new Set<string>();
				for (const phrase of linksOf(t.pieces)) {
					if (seen.has(phrase)) continue;
					seen.add(phrase);
					const targets: number[] = [];
					for (let i = 0; i < q.say.length; i++) {
						if (!ruleAnswers(q.say[i], phrase)) continue;
						targets.push(i);
						if (q.say[i].stop && q.say[i].conditions.length === 0) break;
					}
					out.push({ where: `${event} rule ${ri + 1} action ${ai + 1}`, event, rule: ri, action: ai, phrase, targets });
				}
			}),
		);
	walk(q.say, 'say');
	walk(q.trade, 'trade');
	return out;
}

export interface Finding {
	where: string;
	message: string;
	kind: 'dead-link' | 'never-fires' | 'unlinked' | 'template' | 'too-long' | 'hook';
	error: boolean;
	event?: 'say' | 'trade';
	rule?: number;
	action?: number;
}

/** Dead links: phrases no say rule answers (the compiler's warning; none when the say handler is not data). */
export function deadLinks(q: QuestDoc): Finding[] {
	if (!q.say.length) return [];
	return linkUses(q)
		.filter((l) => l.targets.length === 0)
		.map((l) => ({
			where: l.where,
			message: `[${l.phrase}] matches no say rule (a dead link)`,
			kind: 'dead-link' as const,
			error: false,
			event: l.event,
			rule: l.rule,
			action: l.action,
		}));
}

/** Say rules that can never fire: an earlier stopping rule without conditions has the same keywords, or none. */
export function neverFires(q: QuestDoc): Finding[] {
	const out: Finding[] = [];
	const rules = q.say;
	for (let j = 0; j < rules.length; j++) {
		for (let i = 0; i < j; i++) {
			const a = rules[i];
			if (!a.stop || a.conditions.length) continue;
			let covered = a.keywords.length === 0;
			if (!covered && rules[j].keywords.length) {
				covered = rules[j].keywords.every((k) => a.keywords.some((x) => x.match === k.match && x.text === k.text));
			}
			if (covered) {
				out.push({
					where: `say rule ${j + 1}`,
					message: `can never fire: say rule ${i + 1} matches the same text first and stops`,
					kind: 'never-fires',
					error: false,
					event: 'say',
					rule: j,
				});
				break;
			}
		}
	}
	return out;
}

/** A say rule that answers a hail (or anything). */
export function isGreeting(r: SayRule): boolean {
	return r.keywords.length === 0 || r.keywords.some((k) => keywordMatches(k, 'hail') && k.match === 'contains');
}

/** Topics no reply links to: say rules with keywords, not a greeting, that no link of the quest reaches. */
export function unlinked(q: QuestDoc): Finding[] {
	const reached = new Set<number>();
	for (const l of linkUses(q)) for (const t of l.targets) reached.add(t);
	const out: Finding[] = [];
	q.say.forEach((r, i) => {
		if (isGreeting(r) || reached.has(i)) return;
		const kw = r.keywords.map((k) => k.text).join(', ');
		out.push({
			where: `say rule ${i + 1}`,
			message: `no reply links to it (${kw}): players must know to say it`,
			kind: 'unlinked',
			error: false,
			event: 'say',
			rule: i,
		});
	});
	return out;
}

/** Template errors and replies over their limit, per action. */
export function replyFindings(q: QuestDoc): Finding[] {
	const out: Finding[] = [];
	const walk = (rules: (SayRule | TradeRule)[], event: 'say' | 'trade') =>
		rules.forEach((r, ri) =>
			r.actions.forEach((a, ai) => {
				const text = replyOf(a);
				if (text === null) return;
				const c = countReply(text, a.form as string | undefined);
				const where = `${event} rule ${ri + 1} action ${ai + 1}`;
				if (c.error) out.push({ where, message: c.error, kind: 'template', error: true, event, rule: ri, action: ai });
				else if (c.over)
					out.push({
						where,
						message: `the reply is up to ${c.bytes} bytes with its tokens, more than ${c.limit} for form ${String(a.form ?? 'quest_say')}`,
						kind: 'too-long',
						error: true,
						event,
						rule: ri,
						action: ai,
					});
			}),
		);
	walk(q.say, 'say');
	walk(q.trade, 'trade');
	return out;
}

/** Every finding of the page, errors first. */
export function lint(q: QuestDoc, scriptHookNames: string[] | null = null): Finding[] {
	const all = [...replyFindings(q), ...neverFires(q), ...deadLinks(q), ...unlinked(q)];
	if (scriptHookNames) {
		for (const h of hooksUsed(q)) {
			if (!scriptHookNames.includes(h))
				all.push({ where: 'hooks', message: `hook ${h} is not defined in the script's quest.data(..., {...}) table`, kind: 'hook', error: false });
		}
	}
	return all.sort((a, b) => Number(b.error) - Number(a.error));
}

// ---- the conversation graph ----

export interface GraphNode {
	rule: number; // 0-based say rule
	label: string; // its keywords, or "(anything)"
	greeting: boolean;
	links: { phrase: string; targets: number[] }[]; // what its replies link to
	from: number[]; // say rules whose replies link here
}

export function conversationGraph(q: QuestDoc): GraphNode[] {
	const nodes: GraphNode[] = q.say.map((r, i) => ({
		rule: i,
		label: r.keywords.length ? r.keywords.map((k) => (k.match === 'contains' ? k.text : `${k.match}:${k.text}`)).join(' | ') : '(anything)',
		greeting: isGreeting(r),
		links: [],
		from: [],
	}));
	for (const l of linkUses(q)) {
		if (l.event !== 'say') continue;
		nodes[l.rule].links.push({ phrase: l.phrase, targets: l.targets });
		for (const t of l.targets) if (!nodes[t].from.includes(l.rule)) nodes[t].from.push(l.rule);
	}
	return nodes;
}

// ---- hooks ----

/** Hook names the rules call (conditions and actions of kind hook). */
export function hooksUsed(q: QuestDoc): string[] {
	const out = new Set<string>();
	for (const r of [...q.say, ...q.trade])
		for (const s of [...r.conditions, ...r.actions]) if (s.kind === 'hook' && typeof s.name === 'string' && s.name) out.add(s.name);
	return [...out].sort();
}

/**
 * The hook names a script defines for its quest data: `NAME = function` (or `["NAME"] = function`) inside the
 * arguments of its quest.data(...) call (quest-data.md 3.8: the editor reads those literals). null when the script
 * has no quest.data call.
 */
export function scriptHooks(body: string): string[] | null {
	const start = body.search(/(^|\n)[ \t]*quest\.data\s*\(?/);
	if (start < 0) return null;
	const open = body.indexOf('(', start);
	let end = body.length;
	if (open >= 0) {
		let depth = 0;
		let quote = '';
		for (let i = open; i < body.length; i++) {
			const c = body[i];
			if (quote) {
				if (c === '\\') i++;
				else if (c === quote) quote = '';
				continue;
			}
			if (c === '-' && body[i + 1] === '-') {
				const nl = body.indexOf('\n', i);
				i = nl < 0 ? body.length : nl;
				continue;
			}
			if (c === '"' || c === "'") quote = c;
			else if (c === '(') depth++;
			else if (c === ')' && --depth === 0) {
				end = i;
				break;
			}
		}
	}
	const args = body.slice(start, end);
	const out = new Set<string>();
	for (const m of args.matchAll(/(?:\[\s*["']([A-Za-z_][A-Za-z0-9_]*)["']\s*\]|\b([A-Za-z_][A-Za-z0-9_]*))\s*=\s*function\b/g)) out.add(m[1] ?? m[2]);
	return [...out].sort();
}
