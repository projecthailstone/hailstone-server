<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import { href } from '../lib/router';
	import { errorText } from '../lib/format';
	import { keyParam } from '../lib/rowform';
	import { spellEffects } from '../lib/layouts/spellEffects';
	import { describeChainStop, loadAaRankChain, type AaChainResult } from '../lib/layouts/aaChain';

	let { firstRankId }: { firstRankId: string } = $props();

	let loading = $state(true);
	let error = $state('');
	let result = $state<AaChainResult | null>(null);

	$effect(() => {
		const startId = firstRankId;
		let cancelled = false;
		loading = true;
		error = '';
		result = null;
		void loadAaRankChain(api, startId, { stopped: () => cancelled })
			.then((r) => {
				if (!cancelled) result = r;
			})
			.catch((e) => {
				if (!cancelled) error = errorText(e);
			})
			.finally(() => {
				if (!cancelled) loading = false;
			});
		return () => {
			cancelled = true;
		};
	});
</script>

<section class="panel" aria-label="Rank chain">
	<h2>Rank chain</h2>
	{#if loading}
		<p role="status">Loading rank chain…</p>
	{:else if error}
		<p class="error" role="alert">{error}</p>
	{:else if result}
		{#if describeChainStop(result)}
			<p class="notice" role="status">{describeChainStop(result)}</p>
		{/if}
		{#if result.ranks.length}
			<table>
				<thead>
					<tr>
						<th>Rank</th>
						<th>Level</th>
						<th>Cost</th>
						<th>Spell</th>
						<th>Effects</th>
						<th>Prerequisites</th>
					</tr>
				</thead>
				<tbody>
					{#each result.ranks as rank (rank.id)}
						<tr>
							<td>
								<a href={href('/content/aa_ranks/row', { key: keyParam(rank.key) })}>
									Rank {rank.rankNumber} (<span class="mono">#{rank.id}</span>)
								</a>
							</td>
							<td>{rank.levelReq || '—'}</td>
							<td>{rank.cost || '—'}</td>
							<td>
								{#if Number(rank.spell) > 0}
									<a href={href('/content/spells_new/row', { key: keyParam({ id: rank.spell }) })}>
										#{rank.spell}
									</a>
								{:else}
									—
								{/if}
							</td>
							<td>
								{#if rank.effects.length}
									<ul class="chain-list">
										{#each rank.effects as ef (keyParam(ef.key))}
											<li>
												<a href={href('/content/aa_rank_effects/row', { key: keyParam(ef.key) })}>
													Slot {ef.slot}: {spellEffects[ef.effectId] ?? `Effect #${ef.effectId}`} ({ef.effectId})
												</a>
												<span class="muted">base1 {ef.base1}, base2 {ef.base2}</span>
											</li>
										{/each}
									</ul>
								{:else}
									<span class="muted">None</span>
								{/if}
								{#if rank.effectsTruncated}
									<p class="muted">
										More effects exist (<a href={href('/content/aa_rank_effects', { rank_id: rank.id })}>all</a>).
									</p>
								{/if}
								{#if can('changes.edit')}
									<div>
										<a href={href('/content/aa_rank_effects/row', { new: 1, rank_id: rank.id })}>Add effect</a>
									</div>
								{/if}
							</td>
							<td>
								{#if rank.prereqs.length}
									<ul class="chain-list">
										{#each rank.prereqs as pr (keyParam(pr.key))}
											<li>
												<a href={href('/content/aa_rank_prereqs/row', { key: keyParam(pr.key) })}>
													AA #{pr.aaId}: {pr.points} rank(s)
												</a>
											</li>
										{/each}
									</ul>
								{:else}
									<span class="muted">None</span>
								{/if}
								{#if rank.prereqsTruncated}
									<p class="muted">
										More prerequisites exist (<a href={href('/content/aa_rank_prereqs', { rank_id: rank.id })}>all</a>).
									</p>
								{/if}
								{#if can('changes.edit')}
									<div>
										<a href={href('/content/aa_rank_prereqs/row', { new: 1, rank_id: rank.id })}>Add prerequisite</a>
									</div>
								{/if}
							</td>
						</tr>
					{/each}
				</tbody>
			</table>
		{:else if !describeChainStop(result)}
			<p class="muted">No ranks in chain.</p>
		{/if}
	{/if}
</section>

<style>
	.chain-list {
		margin: 0 0 0.25rem;
		padding-left: 1.1rem;
	}
</style>
