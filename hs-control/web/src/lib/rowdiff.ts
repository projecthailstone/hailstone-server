// The change set page's diff view and conflicts (slice M8). A row's diff is a column table (before, after) with long
// text as a line diff; a conflict compares three versions of a row: the base the draft was made on, the row as it is
// now (theirs) and the draft (mine). "Take theirs, reapply mine" keeps every column the draft changed and takes the
// rest from theirs; a column both changed differently is a clash, kept as mine and listed for the developer.
import type { ChangeSetRow, ColumnDesc, PutRow, RowValues } from './api-types';
import { isLongText } from './columns';
import { diffLines, type DiffLine } from './diff';

export interface CellDiff {
	column: string;
	before: string | null;
	after: string | null;
	changed: boolean;
	long: boolean; // shown as a line diff
	lines?: DiffLine[];
}

const LONG_CHARS = 120;

function columnOrder(rows: (RowValues | null | undefined)[], columns?: ColumnDesc[]): string[] {
	const names = new Set<string>();
	for (const r of rows) for (const k of Object.keys(r ?? {})) names.add(k);
	if (!columns) return [...names].sort();
	const ordered = columns.map((c) => c.name).filter((n) => names.has(n));
	const rest = [...names].filter((n) => !ordered.includes(n)).sort();
	return [...ordered, ...rest];
}

/**
 * The cells of one change set row. An insert shows every column of the new row, a delete every column of the old,
 * an update the changed columns (all of them with `all`). `columns` (the descriptor's) gives the order and which
 * columns are long text; a value with a line break or over 120 characters is long too.
 */
export function rowDiff(
	op: 'insert' | 'update' | 'delete',
	before: RowValues | null,
	after: RowValues | null,
	opts: { all?: boolean; columns?: ColumnDesc[] } = {},
): CellDiff[] {
	const out: CellDiff[] = [];
	for (const c of columnOrder([before, after], opts.columns)) {
		const b = op === 'insert' ? null : (before?.[c] ?? null);
		const a = op === 'delete' ? null : (after?.[c] ?? null);
		const changed = op !== 'update' || a !== b;
		if (!changed && !opts.all) continue;
		const desc = opts.columns?.find((x) => x.name === c);
		const long = (desc ? isLongText(desc) : false) || [a, b].some((v) => v !== null && (v.includes('\n') || v.length > LONG_CHARS));
		const cell: CellDiff = { column: c, before: b, after: a, changed, long };
		if (long && changed) cell.lines = diffLines(b ?? '', a ?? '');
		out.push(cell);
	}
	return out;
}

/** "3 of 41 columns changed", "new row, 12 columns", "deleted row". */
export function diffSummary(r: Pick<ChangeSetRow, 'op' | 'before' | 'after'>): string {
	if (r.op === 'insert') return `new row, ${Object.keys(r.after ?? {}).length} columns`;
	if (r.op === 'delete') return 'deleted row';
	const all = rowDiff('update', r.before, r.after, { all: true });
	const n = all.filter((c) => c.changed).length;
	return `${n} of ${all.length} column${all.length === 1 ? '' : 's'} changed`;
}

export interface Clash {
	column: string;
	base: string | null;
	mine: string | null;
	theirs: string | null;
}

export interface Rebased {
	row: RowValues; // the row to draft on top of theirs
	mine: string[]; // columns the draft changed (kept)
	theirs: string[]; // columns only theirs changed (taken)
	clashes: Clash[]; // changed on both sides, differently (kept as mine)
}

/**
 * Three-way merge of one row by column, over the draft's columns (a column only the stored row has, one the server
 * keeps, is left out: the change set row never holds it).
 */
export function rebaseRow(base: RowValues | null, mine: RowValues, theirs: RowValues): Rebased {
	const out: Rebased = { row: {}, mine: [], theirs: [], clashes: [] };
	for (const c of columnOrder([base, mine])) {
		const b = base?.[c] ?? null;
		const m = c in mine ? (mine[c] ?? null) : b;
		const t = c in theirs ? (theirs[c] ?? null) : b;
		if (m === b) {
			out.row[c] = t;
			if (t !== b) out.theirs.push(c);
		} else if (t === b || t === m) {
			out.row[c] = m;
			out.mine.push(c);
		} else {
			out.row[c] = m;
			out.mine.push(c);
			out.clashes.push({ column: c, base: b, mine: m, theirs: t });
		}
	}
	return out;
}

/**
 * The put that moves a conflicting draft row onto the row as it is now (`theirsHash`): an update carries the merged
 * row, a delete stays a delete. The server checks the hash still matches (409 otherwise) and keeps it as the new base.
 */
export function rebasePut(r: Pick<ChangeSetRow, 'table' | 'key' | 'op'>, theirsHash: string, merged: Rebased | null, keyColumns: string[]): PutRow {
	if (r.op === 'delete') return { table: r.table, key: r.key, op: 'delete', base_hash: theirsHash, rebase: true };
	const row: RowValues = {};
	for (const [k, v] of Object.entries(merged?.row ?? {})) if (!keyColumns.includes(k) || v === r.key[k]) row[k] = v;
	return { table: r.table, key: r.key, op: 'update', base_hash: theirsHash, row, partial: true, rebase: true };
}

/**
 * The put that makes a drafted insert whose key now exists an update of that row (`theirsHash`), in one request: the
 * server turns the drafted insert into an update only with `rebase` and a base_hash that still matches (409
 * otherwise, and the drafted insert stays as it was).
 */
export function insertAsUpdatePut(r: Pick<ChangeSetRow, 'table' | 'key' | 'after'>, theirsHash: string, keyColumns: string[]): PutRow {
	return rebasePut({ table: r.table, key: r.key, op: 'update' }, theirsHash, { row: r.after ?? {}, mine: [], theirs: [], clashes: [] }, keyColumns);
}

/** The validation's conflict for a row, if it has one. */
export function conflictOf(
	conflicts: { table: string; key: RowValues; why: string }[] | undefined,
	r: Pick<ChangeSetRow, 'table' | 'key'>,
): string {
	const same = (a: RowValues, b: RowValues) => {
		const ka = Object.keys(a).sort();
		const kb = Object.keys(b).sort();
		return ka.length === kb.length && ka.every((k, i) => k === kb[i] && (a[k] ?? null) === (b[k] ?? null));
	};
	return conflicts?.find((c) => c.table === r.table && same(c.key, r.key))?.why ?? '';
}
