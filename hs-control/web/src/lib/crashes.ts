import type { CrashRow } from './api-types';
import { validReason } from './definitions';

export type CrashFilters = { q: string; state: string; release: string; exact?: string };

export function crashQuery(filters: CrashFilters, offset: number) {
	if (filters.exact !== undefined) return { exact_release: filters.exact || 'unknown', offset };
	return { q: filters.q, state: filters.state, release: filters.release, offset };
}

export function cause(row: CrashRow) {
	return [row.exitCode && 'Exit ' + row.exitCode, row.signal && row.signal !== '0' && 'Signal ' + row.signal].filter(Boolean).join(' · ') || 'Unknown';
}

export function occurrences(rows: CrashRow[]) {
	const signature = (r: CrashRow) => JSON.stringify([r.process, r.kind, r.release, r.zone, r.exitCode, r.signal === '0' ? '' : r.signal]);
	const counts = new Map<string, number>();
	for (const row of rows) {
		const key = signature(row);
		counts.set(key, (counts.get(key) ?? 0) + 1);
	}
	return new Map(rows.map(row => [row.id, counts.get(signature(row))!]));
}

export function crashChange(before: CrashRow, reason: string) {
	const action = before.state === 'open' ? 'resolve' : before.state === 'resolved' ? 'reopen' : null;
	if (!action || !validReason(reason) || /\p{Cc}/u.test(reason)) return null;
	return { before, action, reason: reason.trim() };
}

// Stack columns arrive as strings; only canonical, in-range counts can be shown as a share.
function stackCount(value: unknown) {
	if (typeof value !== 'string' || !/^(?:0|[1-9][0-9]*)$/.test(value)) return null;
	const count = Number(value);
	if (!Number.isSafeInteger(count)) return null;
	return count;
}

// Display-only helper: em dash for anything that is not a canonical count pair, no share for an empty release.
export function stackDisplay(resolved: unknown, total: unknown) {
	const done = stackCount(resolved);
	const stacks = stackCount(total);
	if (done === null || stacks === null || done > stacks) return '—';
	if (stacks < 1) return `${done} / ${stacks}`;
	// Bounded BigInt ratio keeps the floored percentage exact across the whole safe-integer range.
	return `${done} / ${stacks} (${Number((BigInt(done) * 100n) / BigInt(stacks))}%)`;
}
