<script lang="ts">
	import { api } from './state.svelte';
	import { errorText } from './format';
	import type { QuestStateRow } from './api-types';

	let { mode, rows }: {
		mode: 'player' | 'runtime';
		rows: QuestStateRow[];
	} = $props();

	type Event = { id: string; at: string; actor: string; action: string; result: string; reason: string };
	type Page = { rows: Event[]; next: string };
	type Source = 'control' | 'spire';

	const MAX_UINT64 = 18446744073709551615n;

	let id = $state('');
	let source = $state<Source>('control');
	let page = $state<Page | null>(null);
	let error = $state('');
	let busy = $state(false);
	let generation = 0;

	const valid = $derived(
		/^[1-9]\d{0,19}$/.test(id) && BigInt(id) > 0n && BigInt(id) <= MAX_UINT64
	);

	function clear() {
		++generation;
		page = null;
		error = '';
		busy = false;
	}

	function reset(value: string) {
		clear();
		id = value;
	}

	$effect(() => {
		void mode;
		void rows;
		source = 'control';
		reset('');
		return () => { ++generation; };
	});

	function start(next: Source) {
		if (!valid || busy) return;
		source = next;
		load(); // a first-page load clears the previous page and error
	}

	async function load(before = '') {
		if (!valid || busy) return;
		const request = ++generation;
		busy = true;
		error = '';
		if (!before) page = null;
		try {
			const result = await api.call<Page>(
				source === 'spire' ? 'GET quest-state/spire-history' : 'GET quest-state/history',
				{ query: { mode, id, before } }
			);
			if (request === generation) page = result;
		} catch (e) {
			if (request === generation) {
				error = `History error: ${errorText(e)}`;
				page = null;
			}
		} finally {
			if (request === generation) busy = false;
		}
	}
</script>

<details>
	<summary>Bucket history</summary>
	<p class="muted">Enter a bucket ID, including one for a deleted bucket, to view its audit trail.</p>
	<div class="row">
		<label for="bh-id">Bucket ID
			<input id="bh-id" list="bh-known-ids" inputmode="numeric"
				value={id} oninput={e => reset(e.currentTarget.value)} />
		</label>
		<datalist id="bh-known-ids">
			{#each rows as row (row.id)}
				<option value={row.id}>{row.key}</option>
			{/each}
		</datalist>
		<button disabled={!valid || busy} onclick={() => start('control')}>Load history</button>
		{#if mode === 'player'}
			<button disabled={!valid || busy} onclick={() => start('spire')}>Load Spire history</button>
		{/if}
	</div>
	<p class="muted">Active source: {source === 'spire' ? 'Legacy Spire' : 'HS Control'}</p>
	{#if id && !valid}
		<p class="muted">Enter a positive integer up to 20 digits (uint64 range).</p>
	{/if}
	{#if error}<p role="alert">{error}</p>{/if}
	{#if page}
		{#each page.rows as event (event.id)}
			<p><strong>{event.action}</strong> · {event.result} · {event.at} · {event.actor}<br />{event.reason}</p>
		{:else}
			<p>No {source === 'spire' ? 'legacy Spire' : 'HS Control'} history recorded for this ID.</p>
		{/each}
		{#if page.next}
			<button disabled={busy} onclick={() => load(page!.next)}>Older changes</button>
		{/if}
	{/if}
</details>
