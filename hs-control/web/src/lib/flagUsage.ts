import type { Definition, FlagUsage } from './api-types';
import { definitionProblem, validReason } from './definitions';

export interface Usage {
	rows: Array<FlagUsage & { samples?: string[] }>;
	snapshot?: string;
	writable?: boolean;
}

export function usageCounts(usage: Usage) {
	const required = usage.rows.filter(r => r.column === 'content_flags').reduce((n, r) => n + r.count, 0);
	const disabled = usage.rows.filter(r => r.column === 'content_flags_disabled').reduce((n, r) => n + r.count, 0);
	const tables = new Set(usage.rows.filter(r => r.count > 0).map(r => r.table)).size;
	return { required, disabled, tables };
}

export type ReferenceAction = '' | 'rename' | 'remove' | 'replace';
export function referenceChange(
	usage: Usage, before: Definition, action: ReferenceAction, token: string,
	confirmation: string, reason: string, replacement?: Definition
) {
	if (!action || !usage.writable || !usage.snapshot || !usage.rows.some(r => r.count > 0)
		|| confirmation !== before.flag_name || !validReason(reason)) return null;
	const row = { ...before };
	if (action === 'rename') {
		if (token.toLowerCase() === before.flag_name.toLowerCase()) return null;
		row.flag_name = token;
		if (definitionProblem('flags', row)) return null;
	}
	if (action === 'replace' && (!replacement || replacement.id === before.id)) return null;
	return { action, before, row, reason: reason.trim(), snapshot: usage.snapshot,
		...(action === 'replace' ? { replacement } : {}) };
}
