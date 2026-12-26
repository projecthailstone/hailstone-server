import { ApiError, type Api } from '../api';
import type { ContentRow, RowValues } from '../api-types';
import { paceBatch } from '../drafts';

export const MAX_AA_CHAIN_RANKS = 100;

export type ChainStopReason = 'end' | 'cycle' | 'limit' | 'missing';

export interface AaEffectRow {
	key: RowValues;
	slot: string;
	effectId: string;
	base1: string;
	base2: string;
}

export interface AaPrereqRow {
	key: RowValues;
	aaId: string;
	points: string;
}

export interface AaChainRank {
	rankNumber: number;
	id: string;
	key: RowValues;
	levelReq: string;
	cost: string;
	spell: string;
	nextId: string;
	effects: AaEffectRow[];
	effectsTruncated: boolean;
	prereqs: AaPrereqRow[];
	prereqsTruncated: boolean;
}

export interface AaChainResult {
	ranks: AaChainRank[];
	stopReason: ChainStopReason;
	stoppedAtId: string | null;
}

export type AaChainApi = Pick<Api, 'contentRow' | 'contentSearch'>;

/** True when a rank ID terminates the chain (-1, 0, or blank). */
export function isChainEnd(id: string | null | undefined): boolean {
	if (id === null || id === undefined) return true;
	const trimmed = id.trim();
	return trimmed === '' || trimmed === '0' || trimmed === '-1';
}

/** Plain explanation when chain walking stopped early; empty when the chain ended normally. */
export function describeChainStop(result: Pick<AaChainResult, 'stopReason' | 'stoppedAtId'>, maxRanks = MAX_AA_CHAIN_RANKS): string {
	switch (result.stopReason) {
		case 'cycle':
			return `Stopped at repeated rank #${result.stoppedAtId} (cycle detected).`;
		case 'limit':
			return `Stopped after ${maxRanks} ranks (chain continues at rank #${result.stoppedAtId}).`;
		case 'missing':
			return `Rank #${result.stoppedAtId} was not found.`;
		case 'end':
			return '';
	}
}

/**
 * Walks an AA ability's rank chain starting at `firstRankId` and following `aa_ranks.next_id`.
 * Loads each rank's `aa_rank_effects` and `aa_rank_prereqs` rows, pacing requests with `paceBatch`.
 * Stops on `-1` or `0`, on a repeated rank ID (cycle), on a missing rank (404), or after `maxRanks` ranks.
 */
export async function loadAaRankChain(
	api: AaChainApi,
	firstRankId: string,
	opts: {
		stopped?: () => boolean;
		pace?: (index: number) => Promise<void>;
		maxRanks?: number;
	} = {},
): Promise<AaChainResult> {
	const stopped = opts.stopped ?? (() => false);
	const pace = opts.pace ?? paceBatch;
	const maxRanks = opts.maxRanks ?? MAX_AA_CHAIN_RANKS;

	let calls = 0;
	const paceNext = async () => {
		await pace(calls++);
	};

	const ranks: AaChainRank[] = [];
	const seen = new Set<string>();
	let currentId: string | null | undefined = firstRankId;

	while (!isChainEnd(currentId)) {
		if (stopped()) return { ranks, stopReason: 'end', stoppedAtId: null };
		const id = currentId!.trim();
		if (seen.has(id)) return { ranks, stopReason: 'cycle', stoppedAtId: id };
		if (ranks.length >= maxRanks) return { ranks, stopReason: 'limit', stoppedAtId: id };
		seen.add(id);

		await paceNext();
		if (stopped()) return { ranks, stopReason: 'end', stoppedAtId: null };
		let rankRow: ContentRow;
		try {
			rankRow = await api.contentRow('aa_ranks', { id });
		} catch (e) {
			if (e instanceof ApiError && e.status === 404) {
				return { ranks, stopReason: 'missing', stoppedAtId: id };
			}
			throw e;
		}

		await paceNext();
		if (stopped()) return { ranks, stopReason: 'end', stoppedAtId: null };
		const effectsPage = await api.contentSearch('aa_rank_effects', { filters: { rank_id: id }, limit: 100 });
		const effects: AaEffectRow[] = [];
		for (const item of effectsPage.items) {
			await paceNext();
			if (stopped()) return { ranks, stopReason: 'end', stoppedAtId: null };
			const detail = await api.contentRow('aa_rank_effects', item.key);
			effects.push({
				key: detail.key,
				slot: detail.row.slot ?? item.key.slot ?? '',
				effectId: detail.row.effect_id ?? '',
				base1: detail.row.base1 ?? '',
				base2: detail.row.base2 ?? '',
			});
		}
		effects.sort((a, b) => Number(a.slot) - Number(b.slot));

		await paceNext();
		if (stopped()) return { ranks, stopReason: 'end', stoppedAtId: null };
		const prereqsPage = await api.contentSearch('aa_rank_prereqs', { filters: { rank_id: id }, limit: 100 });
		const prereqs: AaPrereqRow[] = [];
		for (const item of prereqsPage.items) {
			await paceNext();
			if (stopped()) return { ranks, stopReason: 'end', stoppedAtId: null };
			const detail = await api.contentRow('aa_rank_prereqs', item.key);
			prereqs.push({
				key: detail.key,
				aaId: detail.row.aa_id ?? item.key.aa_id ?? '',
				points: detail.row.points ?? '',
			});
		}
		prereqs.sort((a, b) => Number(a.aaId) - Number(b.aaId));

		const nextId = rankRow.row.next_id ?? '-1';
		ranks.push({
			rankNumber: ranks.length + 1,
			id,
			key: rankRow.key,
			levelReq: rankRow.row.level_req ?? '',
			cost: rankRow.row.cost ?? '',
			spell: rankRow.row.spell ?? '',
			nextId,
			effects,
			effectsTruncated: !!effectsPage.next,
			prereqs,
			prereqsTruncated: !!prereqsPage.next,
		});
		currentId = nextId;
	}

	return { ranks, stopReason: 'end', stoppedAtId: null };
}
