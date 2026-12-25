<script lang="ts">
	import { api } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { limit, queryFor, type Directory, type Kind } from '../lib/factions';

	let { kind, pick }: { kind: Kind; pick: (id: string) => void } = $props();
	let q = $state('');
	let result = $state.raw<Promise<Directory>>();
	let offset = $state(0);
	let error = $state('');

	function search(start: number) {
		error = '';
		try {
			const query = queryFor(kind, q, start);
			offset = start;
			result = api.call<Directory>('GET factions', { query });
		} catch (e) { error = errorText(e); }
	}
</script>

<section aria-label="Faction lookup">
	<form class="row" onsubmit={e => { e.preventDefault(); search(0); }}>
		<label>Lookup name or ID <input type="search" bind:value={q} oninput={() => result = undefined} /></label>
		<button>Find {kind === 'player' ? 'player factions' : 'templates'}</button>
	</form>
	{#if error}<p role="alert" class="error">{error}</p>{/if}
	{#if result}
		{#await result}
			<p role="status">Searching…</p>
		{:then page}
			{#each page.items as item}
				<div class="row">
					<button onclick={() => pick(item.row.id!)}>Use #{item.row.id}</button>{item.row.name}
				</div>
			{:else}
				<p>No matching records.</p>
			{/each}
			<div class="row">
				<button disabled={!offset} onclick={() => search(offset - limit)}>Previous choices</button>
				<button disabled={offset + limit >= page.total} onclick={() => search(offset + limit)}>Next choices</button>
			</div>
		{:catch e}
			<p role="alert" class="error">{errorText(e)}</p>
		{/await}
	{/if}
</section>
