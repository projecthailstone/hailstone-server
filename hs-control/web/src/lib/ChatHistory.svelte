<script lang="ts">
	import { api } from './state.svelte';
	import { errorText } from './format';
	import type { ChatMode } from './chat';
	import type { ChatRow } from './api-types';

	let { mode, rows }: { mode: ChatMode; rows: ChatRow[] } = $props();
	type Event = { id: string; at: string; actor: string; action: string; result: string; reason: string };
	type Page = { rows: Event[]; next: string };
	type Source = 'history' | 'spire';
	let id = $state('');
	let source = $state<Source | null>(null);
	let page = $state<Page | null>(null);
	let error = $state('');
	let busy = $state(false);
	let generation = 0;
	const valid = $derived(/^[1-9]\d{0,9}$/.test(id) && Number(id) <= 2147483647);

	function clear() {
		++generation; // drops any in-flight response
		page = null;
		error = '';
		busy = false;
	}

	function reset(value: string) {
		clear();
		id = value;
		source = null;
	}

	$effect(() => {
		// A new list can reflect a different record type or a just-completed edit.
		void mode;
		void rows;
		reset('');
		return () => { ++generation; };
	});

	async function load(from: Source, before = '') {
		if (from !== source) {
			clear();
			source = from;
		}
		if (!valid || busy) return;
		const request = ++generation;
		busy = true;
		error = '';
		if (!before) page = null;
		try {
			const path = from === 'spire' ? 'GET chat/spire-history' : 'GET chat/history';
			const result = await api.call<Page>(path, { query: { mode, id, before } });
			if (request === generation) page = result;
		} catch (e) {
			if (request === generation) error = `${from === 'spire' ? 'Spire' : 'HS Control'} history error: ${errorText(e)}`;
		} finally {
			if (request === generation) busy = false;
		}
	}
</script>

<details>
	<summary>Record history</summary>
	<p class="muted">Choose a record or enter a deleted record’s ID, then choose a history source. Results may span reuse of an ID.</p>
	<div class="row">
		<label>History record ID
			<input list="chat-records" inputmode="numeric" maxlength="10" value={id} oninput={e => reset(e.currentTarget.value)} />
		</label>
		<datalist id="chat-records">
			{#each rows as row}
				<option value={row.id}>{row.name ?? row.phrase}</option>
			{/each}
		</datalist>
		<button disabled={!valid || (busy && source === 'history')} onclick={() => load('history')}>Load history</button>
		<button disabled={!valid || (busy && source === 'spire')} onclick={() => load('spire')}>Load Spire history</button>
	</div>
	{#if source}<p class="muted">Source: {source === 'spire' ? 'Spire' : 'HS Control'}</p>{/if}
	{#if error}<p role="alert">{error}</p>{/if}
	{#if page && source}
		{#each page.rows as event (event.id)}
			<p><strong>{event.action}</strong> · {event.result} · {event.at} · {event.actor}<br />{event.reason}</p>
		{:else}
			<p>No {source === 'spire' ? 'Spire' : 'HS Control'} changes recorded for this ID.</p>
		{/each}
		{#if page.next}<button disabled={busy} onclick={() => load(source!, page?.next)}>Older changes</button>{/if}
	{/if}
</details>
