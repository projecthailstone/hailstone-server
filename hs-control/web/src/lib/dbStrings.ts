import type { Api } from './api';
import { utf8Bytes } from './columns';
import type { RowValues } from './api-types';

// Client dbstr_us.txt categories. Unlisted numeric types are valid for custom clients.
export const stringTypes: Record<string, string> = {
	0: 'Banner Description', 1: 'AA Name', 2: 'Hotkey Line 1', 3: 'Hotkey Line 2', 4: 'AA Desc',
	5: 'Spell Effect Type', 6: 'Spell Description', 7: 'Lore Group', 8: 'Race Description',
	9: 'Class Description', 10: 'Stat Description', 11: 'Race', 12: 'Races', 13: 'Classes',
	14: 'Deity Description', 15: 'City Description', 16: 'Augmentation Type', 17: 'Currency',
	18: 'Currencies', 19: 'AA Category', 20: 'Expansion', 21: 'Mercenary Type', 22: 'Mercenary Tier',
	23: 'Mercenary Description', 24: 'Mercenary Stance', 25: 'Mercenary Stance Description #1',
	26: 'Mercenary Stance Description #2', 27: 'Unknown', 28: 'Button Description', 29: 'Unknown',
	30: 'Button Description 2', 31: 'Help Description', 32: 'Button Description 3', 33: 'Button Description 4',
	34: 'Achievement', 35: 'Achievement 2', 36: 'Mercenary Class', 37: 'Unknown', 38: 'Unknown', 71: 'Token',
};

export function stringKeyValid(value: string) {
	return /^(0|[1-9]\d{0,9})$/.test(value) && Number(value) <= 2147483647;
}

export function dbStringProblems(row: RowValues) {
	const problems: Record<string, string> = {};
	for (const key of ['id', 'type']) {
		if (!stringKeyValid(row[key] ?? '')) problems[key] = 'Enter a number from 0 to 2147483647 without leading zeros.';
	}
	const text = row.value ?? '';
	if (!text.trim()) problems.value = 'Enter nonblank text.';
	else if (/[\x00\r^]/.test(text)) problems.value = 'Remove carets (^), NUL and carriage returns.';
	else if (/[\uD800-\uDFFF]/u.test(text)) problems.value = 'Replace invalid Unicode characters.';
	else if (utf8Bytes(text) > 60000) problems.value = 'Text exceeds 60000 UTF-8 bytes.';
	return problems;
}

export const stringPageSize = 50;

// DB strings can carry literal LF or a client line-break tag. Keep the stored
// text untouched. Never parse arbitrary markup as HTML.
export function stringPreview(value?: string | null) {
	return (value ?? '').replace(/<br\s*\/?\s*>/gi,'\n');
}

export function stringQuery(type: string, text: string, page: number) {
	const filters:Record<string,string> = {};
	if (type) {
		if (!stringKeyValid(type)) throw new Error('Enter a string type from 0 to 2147483647 without leading zeros.');
		filters.type = type;
	}
	const term = text.trim();
	const exact = /^\d+$/.test(term);
	if (exact) {
		const id = term.replace(/^0+(?=\d)/,'');
		if (!stringKeyValid(id)) throw new Error('Enter a string ID from 0 to 2147483647.');
		filters.id = id;
	}
	const offset = (page - 1) * stringPageSize;
	if (!Number.isInteger(page) || offset < 0 || offset > 4294967295) throw new Error('Invalid string page.');
	return { filters,q:exact || !term ? undefined : term,after:offset ? String(offset) : undefined,limit:stringPageSize };
}

export function stringSummary(page:number, count:number, total?:number) {
	if (!count) return 'No matching strings.';
	const first = (page - 1) * stringPageSize + 1;
	return 'Showing ' + first + '–' + (first + count - 1) + (total == null ? '' : ' of ' + total) + ((total ?? count) === 1 ? ' string' : ' strings');
}


// Draft inserts can occupy a key that is still free in published db_str.
// The backend remains authoritative if it changes after this check.
export async function inspectStringKey(api: Pick<Api,'contentSearch' | 'changeset'>, type:string, id:string, draft:number | null) {
	if (!stringKeyValid(type) || !stringKeyValid(id)) throw new Error('Invalid string key.');
	const page = await api.contentSearch('db_str',{filters:{type,id},limit:1});
	if (page.table !== 'db_str' || page.items.some(row => row.key.id !== id || row.key.type !== type))
		throw new Error('Unexpected string lookup result. Check the ID again.');
	if (page.items.length) return 'published';
	if (draft) {
		const set = await api.changeset(draft);
		if (set.id !== draft) throw new Error('The selected draft changed. Check the ID again.');
		if (set.rows?.some(row => row.table === 'db_str' && row.key.id === id && row.key.type === type)) return 'draft';
	}
	return 'available';
}
