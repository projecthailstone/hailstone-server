import type { RuleType } from './api-types';
import { utf8Bytes } from './columns';

export type StoredRule = {
	id: string;
	name: string;
	type: RuleType;
	value: string | null;
	notes: string;
	notesHidden: boolean;
};
export type RuleCatalog = { sets: string[]; rows: StoredRule[]; more: boolean };
export const catalogPageSize = 50;

export function catalogProblem(q: string, set: string) {
	if (utf8Bytes(q) > 80 || /[\x00-\x1f\x7f]/.test(q)) return 'Use up to 80 UTF-8 bytes without control characters.';
	if (set && (!/^(0|[1-9]\d{0,2})$/.test(set) || Number(set) > 255)) return 'Select a ruleset ID from 0 to 255.';
	return '';
}

export function worldStatus(id: string, active?: number) {
	if (active === undefined) return 'Unknown';
	return id === String(active) ? 'Active in world' : 'Inactive in world';
}

export function catalogRows(page: RuleCatalog, selected: string) {
	if (page.rows.length > catalogPageSize || page.sets.some(id => !id || catalogProblem('', id)))
		throw new Error('Invalid ruleset catalog.');
	return page.rows.map(row => {
		if (!row.id || catalogProblem('', row.id) || (selected && row.id !== selected) ||
			!['int', 'real', 'bool', 'string'].includes(row.type)) throw new Error('Unexpected stored rule.');
		return {
			id: row.id,
			name: row.name,
			type: row.type,
			value: row.value ?? 'Hidden',
			notes: row.notesHidden === false ? row.notes || '—' : 'Hidden',
		};
	});
}
