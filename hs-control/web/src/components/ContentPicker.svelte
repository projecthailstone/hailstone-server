<script lang="ts">
	import { api } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import type { ContentPage } from '../lib/api-types';

	let { table, pick, label }: { table: 'items' | 'spells_new' | 'npc_types'; label?: string; pick: (id: string) => void } = $props();
	const noun = $derived(label ?? (table === 'items' ? 'Item' : table === 'npc_types' ? 'NPC' : 'Spell'));
	let query = $state('');
	let result = $state<Promise<ContentPage> | null>(null);
</script>

<form class="panel" onsubmit={(e) => { e.preventDefault(); result = api.contentSearch(table, { q: query.trim(), limit: 20 }); }}>
	<div class="row">
		<input aria-label={noun + ' name or ID'} placeholder={noun + ' name or ID'} bind:value={query} oninput={() => result = null} />
		<button type="submit" disabled={!query.trim()}>Find {noun.toLowerCase()}</button>
	</div>
	{#if result}
		{#await result}
			<p>Searching…</p>
		{:then page}
			<ul>
				{#each page.items as item}
					{#if item.key.id}
						<li><button type="button" class="link" onclick={() => { pick(item.key.id!); result = null; }}>{item.label} (#{item.key.id})</button></li>
					{/if}
				{:else}
					<li>No matching results.</li>
				{/each}
			</ul>
			{#if page.next}<p>Showing the first 20 results. Refine your search for more.</p>{/if}
		{:catch error}
			<p class="error" role="alert">{errorText(error)}</p>
		{/await}
	{/if}
</form>
