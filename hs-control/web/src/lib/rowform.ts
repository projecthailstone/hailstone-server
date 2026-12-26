import { dbStringProblems } from './dbStrings';
import { evolutionTable, stageProblems } from './evolving';
import { auraProblems } from './auras';
import { botSpellProblems } from './botSpells';
import { recipeProblems } from './recipes';
import { emoteProblems } from './emotes';
import { npcSpellProblems } from './npcSpells';
import { merchantProblems } from './merchants';
import { lootProblems, lootTables } from './loot';
// The Content pages' row form (management.md, "The GUI's Content pages"; slice M8): one generic form per table,
// grouped by the descriptor, checked as you type (columns.ts), and turned into one change set row
// (PUT changesets/{id}/rows with partial: an update sends only the columns it changed, so the server fills the rest
// from the draft's row or the row now).
import type { ColumnDesc, PutRow, RowValues, TableDesc, TableRef } from './api-types';
import { checkValue } from './columns';
import { layouts } from './layouts';

export type Mode = 'insert' | 'update';

/**
 * Whether a save's 409 means the row was published again since the form read it (the put's base_hash is stale), the
 * one case "Rebase my edits" helps. Other 409 conflicts ("already exists: update it" for an insert, a draft no longer
 * editable, "does not exist") are plain errors.
 */
export function staleBase(mode: Mode, code: string, message: string): boolean {
	return mode === 'update' && code === 'conflict' && /base_hash differs/.test(message);
}

/** Columns a change set row holds: hashed and writable (the rest the server keeps: never sent). */
export function editableColumns(t: TableDesc): ColumnDesc[] {
	return t.columns.filter((c) => c.hashed && c.writable);
}

export interface Group {
	title: string;
	columns: ColumnDesc[];
	readOnly?: boolean;
	collapsed?: boolean;
}

/** The form's groups: the key, the name and search columns, references, the other columns, and what the server keeps. */
export function groupColumns(t: TableDesc): Group[] {
	const kept = t.columns.filter((c) => !(c.hashed && c.writable));
	const used = new Set<string>(kept.map((c) => c.name));
	const take = (names: string[]): ColumnDesc[] => {
		const out: ColumnDesc[] = [];
		for (const n of names) {
			const c = t.columns.find((x) => x.name === n);
			if (c && !used.has(n)) {
				used.add(n);
				out.push(c);
			}
		}
		return out;
	};
	const groups: Group[] = [];
	const add = (title: string, columns: ColumnDesc[], readOnly = false) => {
		if (columns.length) groups.push(readOnly ? { title, columns, readOnly } : { title, columns });
	};
	add('Key', take(t.key));
	const layout = layouts[t.name];
	if (layout) {
		for (const s of layout.sections) {
			const before = groups.length;
			add(s.title, take(s.columns));
			if (s.collapsed && groups.length > before) groups[before].collapsed = true;
		}
		add('Other columns', take(t.columns.map((c) => c.name)));
	} else {
		add('Name and search', take([...(t.label ? [t.label] : []), ...(t.zone_column ? [t.zone_column] : []), ...t.search]));
		add('References', take(t.refs.map((r) => r.column)));
		add('Columns', take(t.columns.map((c) => c.name)));
	}
	add('Kept by the server', kept, true);
	return groups;
}

/** The values a new row starts with: the columns' literal defaults ("" where there is none). */
export function defaultsOf(t: TableDesc): RowValues {
	const v: RowValues = {};
	for (const c of editableColumns(t)) {
		if (t.key.includes(c.name)) v[c.name] = '';
		else if (c.has_default) v[c.name] = c.default ?? null;
		else v[c.name] = c.nullable ? null : '';
	}
	return v;
}

/** The form's values from a row: editable columns only. */
export function valuesOf(t: TableDesc, row: RowValues): RowValues {
	const v: RowValues = {};
	for (const c of editableColumns(t)) v[c.name] = c.name in row ? row[c.name] : null;
	return v;
}

/** A copy of a row as a new one: the key's columns empty (auto increment ones too), the rest as they are. */
export function copyAsNew(t: TableDesc, row: RowValues): RowValues {
	const v = valuesOf(t, row);
	for (const k of t.key) v[k] = '';
	return v;
}

export function keyOf(t: TableDesc, values: RowValues): RowValues {
	const k: RowValues = {};
	for (const n of t.key) k[n] = values[n] ?? null;
	return k;
}

/** Problems by column: the type checks, and an empty key. Empty when the form can be saved. */
export function fieldProblems(t: TableDesc, values: RowValues, mode: Mode): Record<string, string> {
	const out: Record<string, string> = t.name === 'auras' ? auraProblems(values)
		: t.name === 'db_str' ? dbStringProblems(values)
		: t.name === evolutionTable ? stageProblems(values)
		: t.name === 'bot_spells_entries' ? botSpellProblems(values)
		: t.name === 'npc_emotes' ? emoteProblems(values)
		: t.name === 'npc_spells_entries' ? npcSpellProblems(values)
		: t.name === 'merchantlist' ? merchantProblems(values)
		: lootTables.includes(t.name) ? lootProblems(t.name, values)
		: t.name === 'npc_spells' && Number(values.id) > 0 && Number(values.parent_list) === Number(values.id)
			? { parent_list: 'A list cannot be its own parent.' }
		: t.name === 'tradeskill_recipe' || t.name === 'tradeskill_recipe_entries' ? recipeProblems(t.name, values) : {};
	for (const c of editableColumns(t)) {
		const v = values[c.name];
		if (t.key.includes(c.name)) {
			if (v === null || v === undefined || v === '') {
				out[c.name] = mode === 'insert' ? 'the key needs a value' : 'missing';
				continue;
			}
		}
		if (v === undefined) continue;
		const why = checkValue(c, v);
		if (why) out[c.name] = why;
	}
	return out;
}

/** The columns whose value differs from `original` (all of them when there is none). */
export function changedColumns(t: TableDesc, original: RowValues | null, values: RowValues): string[] {
	return editableColumns(t)
		.map((c) => c.name)
		.filter((n) => n in values && (!original || (original[n] ?? null) !== (values[n] ?? null)));
}

export type Built = { ok: true; put: PutRow } | { ok: false; error: string; problems?: Record<string, string> };

/**
 * The change set row for the form. An update names the row by `original`'s key, sends the changed columns only
 * (partial), and its base_hash when given (what the form was read from: a newer publish then answers 409). An insert
 * sends every editable column.
 */
export function buildPut(
	t: TableDesc,
	mode: Mode,
	values: RowValues,
	opts: { original?: RowValues | null; baseHash?: string | null } = {},
): Built {
	if (!t.editable) return { ok: false, error: `${t.name} is read-only${t.read_only_why ? `: ${t.read_only_why}` : ''}` };
	const problems = fieldProblems(t, values, mode);
	if (Object.keys(problems).length) return { ok: false, error: 'fix the marked columns first', problems };
	if (mode === 'update') {
		if (!opts.original) return { ok: false, error: 'the row to update was not read' };
		const key = keyOf(t, opts.original);
		for (const k of t.key) {
			if ((values[k] ?? null) !== (key[k] ?? null)) return { ok: false, error: `the key (${k}) cannot change: copy the row as a new one instead` };
		}
		const changed = changedColumns(t, opts.original, values);
		if (!changed.length) return { ok: false, error: 'nothing changed' };
		const row: RowValues = {};
		for (const n of changed) row[n] = values[n] ?? null;
		const put: PutRow = { table: t.name, key, op: 'update', row, partial: true };
		if (opts.baseHash) put.base_hash = opts.baseHash;
		return { ok: true, put };
	}
	const row: RowValues = {};
	for (const c of editableColumns(t)) if (c.name in values) row[c.name] = values[c.name] ?? null;
	return { ok: true, put: { table: t.name, key: keyOf(t, values), op: 'insert', row, partial: true } };
}

/** The change set row that deletes a row. */
export function deletePut(t: TableDesc, key: RowValues, baseHash?: string | null): PutRow {
	const put: PutRow = { table: t.name, key, op: 'delete' };
	if (baseHash) put.base_hash = baseHash;
	return put;
}

export type RefLink = { table: string; key: RowValues } | { table: string; filters: Record<string, string> };

/**
 * Where a reference column's value points: the target row when the target column is that table's whole key, else
 * the target table filtered on it. null for an empty value, or 0 where 0 means none.
 */
export function refLink(ref: TableRef, value: string | null | undefined, tables: TableDesc[]): RefLink | null {
	if (value === null || value === undefined || value === '') return null;
	// A delimited list names several target rows; the scalar link cannot represent them safely.
	if (ref.list_separator) return null;
	if (ref.zero_is_none && value === '0') return null;
	const target = tables.find((x) => x.name === ref.table);
	if (target && target.key.length === 1 && target.key[0] === ref.target) return { table: ref.table, key: { [ref.target]: value } };
	return { table: ref.table, filters: { [ref.target]: value } };
}

/** The reference a column is, if any. */
export function refOf(t: TableDesc, column: string): TableRef | undefined {
	return t.refs.find((r) => r.column === column);
}

/** A key as the Row page's URL carries it, and back. */
export function keyParam(key: RowValues): string {
	return JSON.stringify(key);
}

export function parseKeyParam(t: TableDesc | null, s: string | undefined): RowValues | null {
	if (!s) return null;
	try {
		const j = JSON.parse(s) as unknown;
		if (!j || typeof j !== 'object' || Array.isArray(j)) return null;
		const out: RowValues = {};
		for (const [k, v] of Object.entries(j as Record<string, unknown>)) {
			if (v !== null && typeof v !== 'string' && typeof v !== 'number') return null;
			out[k] = v === null ? null : String(v);
		}
		if (t && (t.key.length !== Object.keys(out).length || !t.key.every((k) => k in out))) return null;
		return out;
	} catch {
		return null;
	}
}

/** What a table's publish does in game, for the page's note. */
export function liveText(t: TableDesc): string {
	switch (t.live) {
		case 'zone_boot':
			return 'Zones load published evolution stages on their next boot.';
		case 'on_demand':
			if (t.name === 'auras') return 'Newly created auras use the published definition. Existing auras keep their loaded settings.';
			return 'Zones read published recipes from the content database on the next lookup.';
		case 'feed':
			return 'Goes live through the content feed (clients and zones get the new data at once).';
		case 'npc_types':
			return 'New spawns of these NPC types use the new row; NPCs already up keep theirs until they respawn.';
		case 'npc_tint':
			return 'NPC types using this tint are refreshed for new spawns.';
		case 'spawn_groups':
			return 'Spawn groups are refreshed: the next respawn uses the new row.';
		case 'spawn2':
			return 'Spawn points change at a repop of the zone (chosen at publish; it resets encounters and quest timers) or at its next boot.';
		case 'reload':
			return `Reloads ${t.reload ?? 'its data'} on every zone: used from then on.`;
		case 'document':
			return 'A document row (quest data): edited whole.';
		case 'scripts':
			return 'Quest scripts: the zones reload them.';
	}
	return '';
}

/** Spells: running buffs keep the data they were cast with (content-registry.md R7, owner's answer 15 A). */
export function buffNote(t: TableDesc): string {
	return t.name === 'spells_new'
		? 'Affects running buffs: buffs already on players keep the data they were cast with until they fade (or the player leaves the zone); new casts use the new data.'
		: '';
}
