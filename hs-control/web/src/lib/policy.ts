// The Policy page's model (slice M8 over M6b's GET policy): every section and key of the schema with its value now
// and after the draft, keys Hailstone does not know included, and the change set row an edit makes.
import type { ChangeSetRow, PolicyAnswer, PutRow } from './api-types';
import { utf8Bytes } from './columns';

export const POLICY_TABLE = 'hs_client_policy';

export interface PolicyLine {
	section: string;
	name: string;
	kind: string; // "" unknown
	server: boolean;
	known: boolean;
	now: string | null; // null: not set
	after: string | null; // with the draft (same as now without one)
	drafted: ChangeSetRow | null; // the draft's row for it
}

export interface PolicySection {
	name: string;
	known: boolean;
	lines: PolicyLine[];
}

/** Sections in the schema's order, then unknown ones by name; keys by name. */
export function policyModel(p: PolicyAnswer): PolicySection[] {
	const now = new Map(p.current.entries.map((e) => [`${e.section}.${e.name}`, e]));
	const after = new Map((p.after ?? p.current).entries.map((e) => [`${e.section}.${e.name}`, e]));
	const drafted = new Map<string, ChangeSetRow>();
	for (const r of p.changeset?.rows ?? []) drafted.set(`${r.key.section}.${r.key.name}`, r);
	const sections = new Map<string, PolicySection>();
	const lines = new Map<string, PolicyLine>();
	const add = (section: string, name: string, kind: string, server: boolean, known: boolean) => {
		const id = `${section}.${name}`;
		if (lines.has(id)) return;
		let s = sections.get(section);
		if (!s) {
			s = { name: section, known, lines: [] };
			sections.set(section, s);
		}
		const line: PolicyLine = {
			section,
			name,
			kind,
			server,
			known,
			now: now.get(id)?.value ?? null,
			after: after.get(id)?.value ?? null,
			drafted: drafted.get(id) ?? null,
		};
		lines.set(id, line);
		s.lines.push(line);
	};
	for (const s of p.schema.sections) for (const k of s.keys) add(s.name, k.name, k.kind, k.server, true);
	const known = new Set(p.schema.sections.map((s) => s.name));
	for (const e of [...p.current.entries, ...(p.after?.entries ?? [])]) add(e.section, e.name, e.kind, e.server, false);
	for (const r of p.changeset?.rows ?? []) if (r.key.section && r.key.name) add(r.key.section, r.key.name, '', false, false);
	const order = [...p.schema.sections.map((s) => s.name), ...[...sections.keys()].filter((n) => !known.has(n)).sort()];
	return order
		.map((n) => sections.get(n))
		.filter((s): s is PolicySection => !!s)
		.map((s) => {
			s.known = known.has(s.name);
			s.lines.sort((a, b) => a.name.localeCompare(b.name));
			return s;
		});
}

/** Why a value cannot be saved as it is (the server's checks of a known key's value follow at the put). */
export function valueProblem(value: string, maxBytes: number): string {
	if (/[\r\n]/.test(value)) return 'a value is one line';
	const n = utf8Bytes(value);
	if (n > maxBytes) return `is ${n} bytes, longer than ${maxBytes}`;
	return '';
}

/** A section or key name as hs_client_policy holds it: lower case a-z, 0-9 and _ (the server checks it too). */
export function nameProblem(name: string): string {
	return /^[a-z0-9_]{1,48}$/.test(name) ? '' : 'lower case a-z, 0-9 and _ (1 to 48)';
}

/** The change set row setting `value` for a key (an insert when it is not set now). */
export function policyPut(line: Pick<PolicyLine, 'section' | 'name' | 'now'>, value: string): PutRow {
	return {
		table: POLICY_TABLE,
		key: { section: line.section, name: line.name },
		op: line.now === null ? 'insert' : 'update',
		row: { value },
		partial: true,
	};
}

/** The change set row removing a key that is set now. */
export function policyDelete(line: Pick<PolicyLine, 'section' | 'name'>): PutRow {
	return { table: POLICY_TABLE, key: { section: line.section, name: line.name }, op: 'delete' };
}
