<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { zoneProblem } from '../lib/zoneMap';
	import type { ZonePage, ZoneSummary } from '../lib/api-types';

	let { scope, pick }: { scope: 'Filter' | 'Draft' | 'Point' | 'NPC' | 'Merchant'; pick: (zone: ZoneSummary) => void } = $props();
	let query = $state('');
	let offset = $state(0);
	let results = $state<Promise<ZonePage> | null>(null);
	const problem = $derived(zoneProblem(query.trim(), ''));

	function search(start: number) {
		if (!can('content.read') || problem) return;
		offset = start;
		results = api.call<ZonePage>('GET zone-map', { query: { q: query.trim(), offset: start } });
	}
</script>

{#if can('content.read')}
	<details>
		<summary>Browse {scope === 'NPC' ? scope : scope.toLowerCase()} zones</summary>
		<section aria-label={scope + ' zones'}>
			<form class="row" onsubmit={e => { e.preventDefault(); search(0); }}>
				<label>Zone name or number <input type="search" bind:value={query} oninput={() => results = null} /></label>
				<button disabled={!!problem}>Find zones</button>
			</form>
			{#if problem}<p role="alert" class="error">{problem}</p>{/if}
			{#if results}
				{#await results}
					<p role="status">Finding zones…</p>
				{:then page}
					<ul>
						{#each page.rows as zone (zone.id)}
							<li>
								<button type="button" onclick={() => {
									pick(zone);
									if (scope !== 'Filter') results = null;
								}}>{scope === 'Filter' ? 'Add' : 'Use'} {zone.short} version {zone.version}</button>
								{zone.long} (#{zone.number})
							</li>
						{:else}
							<li>No matching zones.</li>
						{/each}
					</ul>
					<div class="row">
						<button type="button" disabled={!offset} onclick={() => search(offset - 50)}>Previous zones</button>
						Page {offset / 50 + 1}
						<button type="button" disabled={!page.more} onclick={() => search(offset + 50)}>Next zones</button>
					</div>
				{:catch e}
					<p role="alert" class="error">{errorText(e)}</p>
				{/await}
			{/if}
		</section>
	</details>
{/if}

<style>
	ul { max-height: 18rem; overflow: auto; padding-left: 1rem; list-style: none; }
	li { margin-bottom: .25rem; }
</style>
