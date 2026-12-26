import { describe, expect, it } from 'vitest';
import { ApiError } from '../api';
import type { ContentPage, ContentRow, RowValues } from '../api-types';
import { describeChainStop, isChainEnd, loadAaRankChain, MAX_AA_CHAIN_RANKS, type AaChainApi } from './aaChain';

interface Fixture {
	ranks: Record<string, RowValues>;
	effects?: Record<string, RowValues[]>;
	prereqs?: Record<string, RowValues[]>;
}

function fakeApi(fixture: Fixture): AaChainApi {
	return {
		async contentRow(table: string, key: RowValues): Promise<ContentRow> {
			if (table === 'aa_ranks') {
				const row = fixture.ranks[key.id ?? ''];
				if (!row) throw new ApiError(404, 'not_found', `no aa_ranks ${key.id}`);
				return { table, key, row, base_hash: 'h', editable: true };
			}
			if (table === 'aa_rank_effects') {
				const list = fixture.effects?.[key.rank_id ?? ''] ?? [];
				const row = list.find((r) => r.slot === key.slot);
				if (!row) throw new ApiError(404, 'not_found', 'missing effect');
				return { table, key, row, base_hash: 'h', editable: true };
			}
			if (table === 'aa_rank_prereqs') {
				const list = fixture.prereqs?.[key.rank_id ?? ''] ?? [];
				const row = list.find((r) => r.aa_id === key.aa_id);
				if (!row) throw new ApiError(404, 'not_found', 'missing prereq');
				return { table, key, row, base_hash: 'h', editable: true };
			}
			throw new Error(`unexpected table ${table}`);
		},
		async contentSearch(table: string, q?: { filters?: Record<string, string> }): Promise<ContentPage> {
			const rankId = q?.filters?.rank_id ?? '';
			if (table === 'aa_rank_effects') {
				const list = fixture.effects?.[rankId] ?? [];
				return {
					table,
					items: list.map((r) => ({ key: { rank_id: rankId, slot: r.slot ?? '' } })),
					next: null,
				};
			}
			if (table === 'aa_rank_prereqs') {
				const list = fixture.prereqs?.[rankId] ?? [];
				return {
					table,
					items: list.map((r) => ({ key: { rank_id: rankId, aa_id: r.aa_id ?? '' } })),
					next: null,
				};
			}
			throw new Error(`unexpected search ${table}`);
		},
	};
}

const noPace = async () => {};

describe('aaChain', () => {
	it('recognizes chain terminators', () => {
		expect(isChainEnd('-1')).toBe(true);
		expect(isChainEnd('0')).toBe(true);
		expect(isChainEnd('')).toBe(true);
		expect(isChainEnd(null)).toBe(true);
		expect(isChainEnd('100')).toBe(false);
	});

	it('walks a multi-rank chain ending at -1 and loads sorted effects and prereqs', async () => {
		const paced: number[] = [];
		const api = fakeApi({
			ranks: {
				'10': { id: '10', level_req: '55', cost: '2', spell: '-1', next_id: '11' },
				'11': { id: '11', level_req: '60', cost: '4', spell: '500', next_id: '-1' },
			},
			effects: {
				'10': [
					{ rank_id: '10', slot: '2', effect_id: '69', base1: '100', base2: '0' },
					{ rank_id: '10', slot: '1', effect_id: '1', base1: '10', base2: '0' },
				],
			},
			prereqs: {
				'11': [
					{ rank_id: '11', aa_id: '30', points: '3' },
					{ rank_id: '11', aa_id: '5', points: '1' },
				],
			},
		});

		const result = await loadAaRankChain(api, '10', { pace: async (i) => { paced.push(i); } });
		expect(result.stopReason).toBe('end');
		expect(result.stoppedAtId).toBeNull();
		expect(describeChainStop(result)).toBe('');
		expect(result.ranks).toHaveLength(2);
		expect(result.ranks[0]).toMatchObject({
			rankNumber: 1,
			id: '10',
			levelReq: '55',
			cost: '2',
			spell: '-1',
			nextId: '11',
		});
		expect(result.ranks[0].effects.map((e) => e.slot)).toEqual(['1', '2']);
		expect(result.ranks[1].prereqs.map((p) => p.aaId)).toEqual(['5', '30']);
		expect(paced).toEqual([0, 1, 2, 3, 4, 5, 6, 7, 8, 9]);
	});

	it('ends cleanly when next_id is 0', async () => {
		const api = fakeApi({
			ranks: {
				'1': { id: '1', level_req: '51', cost: '1', spell: '0', next_id: '0' },
			},
		});
		const result = await loadAaRankChain(api, '1', { pace: noPace });
		expect(result.stopReason).toBe('end');
		expect(result.ranks).toHaveLength(1);
	});

	it('stops on a cycle and reports the repeated rank ID', async () => {
		const api = fakeApi({
			ranks: {
				'10': { id: '10', level_req: '55', cost: '2', spell: '0', next_id: '11' },
				'11': { id: '11', level_req: '60', cost: '4', spell: '0', next_id: '10' },
			},
		});
		const result = await loadAaRankChain(api, '10', { pace: noPace });
		expect(result.stopReason).toBe('cycle');
		expect(result.stoppedAtId).toBe('10');
		expect(result.ranks.map((r) => r.id)).toEqual(['10', '11']);
		expect(describeChainStop(result)).toContain('#10');
		expect(describeChainStop(result)).toContain('cycle');
	});

	it('stops after 100 ranks and reports the limit', async () => {
		const ranks: Record<string, RowValues> = {};
		for (let i = 1; i <= MAX_AA_CHAIN_RANKS + 5; i++) {
			ranks[String(i)] = { id: String(i), level_req: '51', cost: '1', spell: '0', next_id: String(i + 1) };
		}
		const result = await loadAaRankChain(fakeApi({ ranks }), '1', { pace: noPace });
		expect(result.stopReason).toBe('limit');
		expect(result.ranks).toHaveLength(MAX_AA_CHAIN_RANKS);
		expect(result.stoppedAtId).toBe(String(MAX_AA_CHAIN_RANKS + 1));
		expect(describeChainStop(result)).toContain('100');
	});

	it('stops cleanly when a rank in the chain is missing (404)', async () => {
		const api = fakeApi({
			ranks: {
				'10': { id: '10', level_req: '55', cost: '2', spell: '0', next_id: '999' },
			},
		});
		const result = await loadAaRankChain(api, '10', { pace: noPace });
		expect(result.stopReason).toBe('missing');
		expect(result.stoppedAtId).toBe('999');
		expect(result.ranks).toHaveLength(1);
		expect(describeChainStop(result)).toContain('#999');
	});
});
