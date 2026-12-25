import { expect, it, vi } from 'vitest';
import { parseHash } from './router';
import {
	coins, merchantDefaults, merchantPlan, merchantProblems, merchantQuery, restrictions, stageMerchant,
	validateMerchant, type Merchant,
} from './merchants';

function fixture(): Merchant {
	return {
		id: '80', nextSlot: '10', npcs: [],
		items: ['1', '9'].map((slot, i) => ({
			row: { merchantid: '80', slot, item: String(51 + i), probability: i ? '100' : '80', content_flags: i ? null : 'winter' },
			name: 'Food', icon: '99', stacksize: '1', price: '100',
		})),
	};
}

it('restores search parameters and validates paired zone and version filters', () => {
	const route = parseHash('#/merchants?q=Smith&item=Hat&zone=North&version=-1&offset=25');
	expect(route.name).toBe('merchants');
	expect(merchantQuery(route.query, 25)).toEqual({ q: 'Smith', item: 'Hat', zone: 'north', version: '-1', offset: '25', limit: '25' });
	expect(() => merchantQuery({ zone: 'north' }, 0)).toThrow(/version/);
	expect(() => merchantQuery({ q: 'é'.repeat(41) }, 0)).toThrow(/80/);
	expect(() => merchantQuery({}, -1)).toThrow(/offset/);
});

it('shows base coins, classes, buckets and flags', () => {
	expect(coins('1234')).toBe('1 pp 2 gp 3 sp 4 cp');
	expect(coins(null)).toBe('Unknown price');
	const text = restrictions({ classes_required: '3', bucket_name: 'Gate', bucket_value: 'on', bucket_comparison: '0', content_flags: 'winter' });
	expect(text).toContain('Warrior, Cleric');
	expect(text).toContain('Gate Equal on');
	expect(text).toContain('winter');
});

it('retains schema defaults and checks slot, status, level, bucket and expansion limits', () => {
	const key = { merchantid: '80', slot: '500' };
	const row = merchantDefaults({ probability: '', classes_required: '7' }, key);
	expect(row).toEqual({ ...key, item: '', probability: '100', classes_required: '7' });
	const legal = { ...row, item: '52', min_expansion: '40', max_expansion: '-1', level_required: '127' };
	expect(merchantProblems(legal)).toEqual({});
	const invalid = merchantProblems({ ...legal, slot: '501', level_required: '128', min_status: '5', max_status: '2',
		max_expansion: '1', bucket_value: 'missing name', probability: '101' });
	expect(Object.keys(invalid).sort()).toEqual(['bucket_name', 'level_required', 'max_expansion', 'max_status', 'probability', 'slot']);
});

it('moves all restrictions between existing keys and removes only merchant slots', () => {
	const card = fixture();
	const plan = merchantPlan(card, { index: 1, delta: -1 });
	expect(plan.rows[0]).toEqual({ table: 'merchantlist', key: { merchantid: '80', slot: '9' }, op: 'update', partial: true,
		row: { item: '51', probability: '80', content_flags: 'winter' } });
	expect(plan.rows[1].row?.content_flags).toBeNull();
	expect(merchantPlan(card).rows.map(r => r.op)).toEqual(['delete', 'delete']);
	expect(() => validateMerchant(card, '81')).toThrow();
	expect(() => merchantPlan(card, { index: 0, delta: -1 })).toThrow();
	card.items[1].readOnly = true;
	expect(() => merchantPlan(card)).toThrow(/read-only/);
	card.items[0].row.slot = '9';
	expect(() => validateMerchant(card, '80')).toThrow(/order/);
});

it('refuses stale previews and preserves confirmed progress on partial failures without retry', async () => {
	const card = fixture();
	const plan = merchantPlan(card);
	const createChangeset = vi.fn().mockResolvedValue({ id: 23 });
	const putRow = vi.fn().mockResolvedValueOnce({}).mockRejectedValueOnce(new Error('unavailable'));
	const progress = vi.fn();
	const api = {
		call: vi.fn().mockResolvedValueOnce({ ...card, nextSlot: '11' }).mockResolvedValue(card),
		contentRow: vi.fn().mockResolvedValueOnce({ editable: true, base_hash: 'a', row: card.items[0].row })
			.mockResolvedValueOnce({ editable: true, base_hash: 'b', row: card.items[1].row }),
		createChangeset, putRow,
	};
	const stage = () => stageMerchant(api, card, plan, progress, () => false);
	await expect(stage()).rejects.toThrow(/changed/);
	expect(createChangeset).not.toHaveBeenCalled();
	await expect(stage()).rejects.toThrow(/unavailable/);
	expect(putRow).toHaveBeenCalledTimes(2);
	expect(putRow).toHaveBeenCalledWith(23, { ...plan.rows[1], base_hash: 'b' });
	expect(progress).toHaveBeenLastCalledWith(23, 1);
});
