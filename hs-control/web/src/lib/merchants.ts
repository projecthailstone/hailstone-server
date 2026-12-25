import type { Api } from './api';
import type { PutRow, RowValues } from './api-types';
import { calculators } from './bitmasks';
import { comparisons } from './botSpells';
import { utf8Bytes } from './columns';
import { paceBatch } from './drafts';

export type MerchantNpc = { id: string; name: string; zones: string[] };
export type MerchantPage = {
	total: number; nextId: string;
	items: { id: string; count: string; npcs: MerchantNpc[] }[];
};
export type Merchant = {
	id: string; nextSlot: string; npcs: MerchantNpc[];
	items: { row: RowValues; name: string | null; icon: string | null; price: string | null; stacksize: string | null; readOnly?: boolean }[];
};
export const merchantLimit = 25;
export const classBits = calculators.find(c => c.name === 'Class bitmask')!.bits;

export function merchantProblems(row: RowValues) {
	const problems: Record<string, string> = {};
	function range(field: string, min: number, max: number, optional = true) {
		const value = row[field];
		if (optional && value == null) return;
		if (!/^-?\d+$/.test(value ?? '') || Number(value) < min || Number(value) > max)
			problems[field] = 'Use a whole number from ' + min + ' to ' + max + '.';
	}
	range('merchantid', 1, 2147483647, false);
	range('slot', 1, 500, false);
	range('item', 1, 2147483647, false);
	range('faction_required', -32768, 32767);
	range('level_required', 0, 127);
	range('min_status', 0, 255);
	range('max_status', 0, 255);
	range('alt_currency_cost', 0, 65535);
	range('classes_required', -2147483648, 2147483647);
	range('probability', 0, 100);
	range('bucket_comparison', 0, comparisons.length - 1);
	range('min_expansion', -1, 127);
	range('max_expansion', -1, 127);
	if (Number(row.max_status ?? 255) < Number(row.min_status ?? 0)) problems.max_status = 'Below minimum status.';
	if (Number(row.max_expansion ?? -1) !== -1 && Number(row.min_expansion ?? -1) > Number(row.max_expansion))
		problems.max_expansion = 'Below minimum expansion.';
	if (!!row.bucket_name !== !!row.bucket_value) problems[row.bucket_name ? 'bucket_value' : 'bucket_name'] = 'Provide both bucket name and value.';
	return problems;
}

export function merchantQuery(filters: Record<string, string>, start: number) {
	const q = filters.q?.trim() ?? '';
	const item = filters.item?.trim() ?? '';
	const zone = filters.zone?.trim().toLowerCase() ?? '';
	const version = filters.version?.trim() ?? '';
	if ([q, item].some(v => utf8Bytes(v) > 80 || (/^\d+$/.test(v) && Number(v) > 2147483647)))
		throw new Error('Use names up to 80 UTF-8 bytes or IDs up to 2147483647.');
	if ((zone || version) && (!/^[a-z0-9_]{1,32}$/.test(zone) ||
		!/^(-1|0|[1-9]\d*)$/.test(version) || Number(version) > 32767))
		throw new Error('Enter a short zone name and version −1 to 32767, or clear both.');
	if (!Number.isInteger(start) || start < 0 || start > 4294967295) throw new Error('Invalid page offset.');
	return { q, item, zone, version, offset: String(start), limit: String(merchantLimit) };
}

export function merchantDefaults(values: RowValues, query: Record<string, string>) {
	const row: RowValues = { ...values, merchantid: query.merchantid ?? '', slot: query.slot ?? '1', item: '' };
	// Use repository defaults only when the descriptor has no value.
	const defaults: RowValues = {
		faction_required: '-100', level_required: '0', min_status: '0', max_status: '255',
		alt_currency_cost: '0', classes_required: '65535', probability: '100',
		bucket_name: '', bucket_value: '', bucket_comparison: '0', min_expansion: '-1', max_expansion: '-1',
		content_flags: '', content_flags_disabled: '',
	};
	for (const k of Object.keys(defaults)) if (values[k] === '') row[k] = defaults[k];
	return row;
}

export function coins(price: string | null) {
	if (!price || !/^\d+$/.test(price)) return 'Unknown price';
	const n = BigInt(price);
	return [n / 1000n + ' pp', n / 100n % 10n + ' gp', n / 10n % 10n + ' sp', n % 10n + ' cp'].join(' ');
}

export function restrictions(row: RowValues) {
	const mask = Number(row.classes_required);
	const names = classBits.filter(bit => mask & bit.value).map(b => b.label);
	const parts = [
		'Level ' + (row.level_required ?? '—') + '+', 'Faction ≥ ' + (row.faction_required ?? '—'),
		'Status ' + (row.min_status ?? '—') + '–' + (row.max_status ?? '—'),
		'Probability ' + (row.probability ?? '—') + '%',
	];
	if (row.classes_required != null) parts.push((names.length === 16 ? 'All classes' : names.join(', ') || 'No classes') + ' (' + row.classes_required + ')');
	if (row.bucket_name) parts.push('Bucket ' + row.bucket_name + ' ' + (comparisons[Number(row.bucket_comparison)] ?? row.bucket_comparison) + ' ' + row.bucket_value);
	if (row.min_expansion != null || row.max_expansion != null) parts.push('Expansion ' + (row.min_expansion ?? '—') + ' to ' + (row.max_expansion ?? '—'));
	if (row.content_flags) parts.push('Required flags ' + row.content_flags);
	if (row.content_flags_disabled) parts.push('Excluded flags ' + row.content_flags_disabled);
	return parts.join(' · ');
}

export function validateMerchant(card: Merchant, expected: string) {
	if (card.id !== expected || !/^[1-9]\d*$/.test(expected) || Number(expected) > 2147483647 || !card.items.length)
		throw new Error('Unexpected merchant. Reload the list.');
	let previous = -1;
	for (const { row } of card.items) {
		if (row.merchantid !== expected || !/^(0|[1-9]\d*)$/.test(row.slot ?? '') || Number(row.slot) <= previous || Number(row.slot) > 4294967295)
			throw new Error('Unexpected slot order. Reload the list.');
		previous = Number(row.slot);
	}
	return card;
}

export type MerchantPlan = { title: string; rows: PutRow[] };

export function readOnlySlot(entry: Merchant['items'][number]) {
	return !!entry.readOnly || Number(entry.row.slot) < 1 || Number(entry.row.slot) > 500;
}

// Swap all slot attributes, including restrictions. Preserve nonconsecutive primary keys.
export function merchantPlan(card: Merchant, move?: { index: number; delta: -1 | 1 }): MerchantPlan {
	validateMerchant(card, card.id);
	const slots = move ? [card.items[move.index], card.items[move.index + move.delta]] : card.items;
	if (slots.some(entry => !entry)) throw new Error('Choose two adjacent slots.');
	if (slots.some(readOnlySlot)) throw new Error('The selection includes read-only slots.');
	const rows = slots.map(({ row }, index): PutRow => {
		const table = 'merchantlist';
		const key = { merchantid: card.id, slot: row.slot };
		if (!move) return { table, key, op: 'delete' };
		const other = slots[1 - index].row;
		const changes = Object.fromEntries(Object.entries(other).filter(([k]) => k !== 'merchantid' && k !== 'slot'));
		return { table, key, op: 'update', partial: true, row: changes };
	});
	const title = (move ? 'Swap slots ' + rows[0].key.slot + ' and ' + rows[1].key.slot + ' on' : 'Remove') + ' merchant #' + card.id;
	return { title, rows };
}

// One isolated draft, optimistic row hashes, no automatic retry after an ambiguous response.
export async function stageMerchant(api: Pick<Api, 'call' | 'contentRow' | 'createChangeset' | 'putRow'>,
	card: Merchant, plan: MerchantPlan, progress: (draft: number, count: number) => void, disposed: () => boolean) {
	const stale = 'Merchant data changed. Refresh the preview before staging.';
	const latest = await api.call<Merchant>('GET merchant', { query: { id: card.id } });
	if (JSON.stringify(latest) !== JSON.stringify(card)) throw new Error(stale);
	const original = new Map(card.items.map(({ row }) => [row.slot, row]));
	const puts: PutRow[] = [];
	for (const row of plan.rows) {
		await paceBatch(puts.length);
		if (disposed()) return;
		const current = await api.contentRow(row.table, row.key);
		const before = original.get(row.key.slot);
		if (!current.editable || !current.base_hash || !before || Object.keys(before).some(k => before[k] !== current.row[k]))
			throw new Error(stale);
		puts.push({ ...row, base_hash: current.base_hash });
	}
	if (disposed()) return;
	const { id } = await api.createChangeset(plan.title, 'Merchant editor');
	progress(id, 0);
	let count = 0;
	for (const put of puts) {
		await paceBatch(count);
		if (disposed()) return;
		const answer = await api.putRow(id, put);
		progress(id, ++count);
		if (answer.problems?.length) throw new Error('Resolve the reported row problems in the draft.');
	}
}
