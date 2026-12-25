<script lang="ts">
	import { api } from '../lib/state.svelte';
	import { href } from '../lib/router';
	import { errorText } from '../lib/format';
	import { keyParam } from '../lib/rowform';
	import { chainStages, evolutionTable, stageGoal } from '../lib/evolving';
	import type { ChangeSet, RowValues } from '../lib/api-types';

	let { chain, item, editable, draft }: { chain: string; item?: RowValues; editable: boolean; draft: ChangeSet | null } = $props();
	const path = '/content/' + evolutionTable;
	// Edits replace the entire item object. Fetch again only if its chain ID changes.
	const chainId = $derived(chain);
	const page = $derived(api.contentSearch(evolutionTable, { filters: { item_evo_id: chainId }, limit: 500 }));
</script>

<section class="panel" aria-label="Evolution chain">
	<h2>Evolution chain #{chain}</h2>
	<p>Save linked item changes in the same draft. Each item needs evoitem = 1, matching evoid and evolvinglevel,
		and the same evomax. Levels must run from 1 to the maximum without gaps.</p>
	<a href={href(path, { item_evo_id: chain })}>Browse chain #{chain}</a>
	{#await page}
		<p>Loading stages…</p>
	{:then result}
		{#if result.next}
			<p class="notice">Too many stages for a preview. Check the full list for duplicate levels.</p>
		{:else}
			{@const rows = chainStages(chain, result.items, draft?.rows ?? [])}
			{@const max = Number(rows.at(-1)?.item_evolve_level ?? 0)}
			<p class="muted">Published stages{draft ? ' with saved changes from draft #' + draft.id : ''}. Unsaved changes are excluded.</p>
			{#if rows.some((row, i) => Number(row.item_evolve_level) !== i + 1)}
				<p class="notice">This chain has missing or duplicate levels.</p>
			{/if}
			{#if item && Number(item.evomax) !== max}
				<p class="notice">Maximum level {item.evomax} differs from the {draft ? 'draft' : 'published'} chain ({max}).</p>
			{/if}
			{#if item && !rows.some(row => (row.label ?? row.item_id) === item.id && row.item_evolve_level === item.evolvinglevel)}
				<p class="notice">No matching stage for item #{item.id} at level {item.evolvinglevel}.</p>
			{/if}
			<table>
				<thead><tr><th>Stage</th><th>Item</th><th>Goal</th></tr></thead>
				<tbody>
					{#each rows as row (row.key.id)}
						{@const id = row.label ?? row.item_id}
						<tr>
							<td><a href={href(path + '/row', { key: keyParam(row.key) })}>Level {row.item_evolve_level}</a> {row.draft ? '(draft)' : ''}</td>
							<td>{#if id}<a href={href('/content/items/row', { key: keyParam({ id }) })}>{row.item_name ?? 'Item'} (#{id})</a>{/if}</td>
							<td>{stageGoal(row)}</td>
						</tr>
					{:else}
						<tr><td colspan="3">No stages yet.</td></tr>
					{/each}
				</tbody>
			</table>
			{#if editable && max < 127}
				<a href={href(path + '/row', { new: 1, item_evo_id: chain, item_evolve_level: max + 1 })}>Add stage</a>
			{/if}
		{/if}
	{:catch error}
		<p class="error" role="alert">{errorText(error)}</p>
	{/await}
</section>
