<script lang="ts">
	import { onMount } from 'svelte';
	import { api } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { pickers, taskQuery, type TaskChoices, type Picker } from '../lib/tasks';
	const limit = 20;

	type Choice = TaskChoices['items'][number];
	let { field, pick, drag }: {
		field: Picker; pick: (id: string, item: Choice) => void; drag?: (item?: Choice) => void;
	} = $props();
	let q = $state('');
	let result = $state.raw<Promise<TaskChoices>>();
	let offset = $state(0);
	let error = $state('');

	function search(start: number) {
		error = '';
		try {
			const query = { kind: pickers[field][0], ...taskQuery(q, start), limit: String(limit) };
			offset = start;
			result = api.call<TaskChoices>('GET task-choices', { query });
		} catch (e) { error = errorText(e); }
	}
	onMount(() => search(0));
</script>

<section aria-label={pickers[field][0] === 'item' ? 'Item lookup' : 'Task lookup'}>
	<form class="row" onsubmit={e => { e.preventDefault(); search(0); }}>
		<label>Choice name or ID <input type="search" bind:value={q} oninput={() => result = undefined} /></label>
		<button>Find choices</button>
	</form>
	{#if error}<p role="alert" class="error">{error}</p>{/if}
	{#if result}
		{#await result}
			<p role="status">Searching…</p>
		{:then page}
			{#each page.items as item}
				<div class="row">
					<button draggable={!!drag} ondragstart={e => {
						if (!drag || !e.dataTransfer) return;
						e.dataTransfer.setData('text/plain',item.id);
						e.dataTransfer.effectAllowed = 'copy';
						drag(item);
					}} ondragend={() => drag?.()} onclick={() => pick(item.id, item)}>Use #{item.id}</button>{item.name}
					{#if item.uses !== '0'} · {item.uses} tasks{/if}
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
