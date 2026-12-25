<script lang="ts">
	import { onDestroy } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { validId } from '../lib/storage';
	import { errorText } from '../lib/format';

	type Replacement = {
		currency: string; target: string; item: string; npcs: string; tasks: string;
		balances: string; held: string; collisions: string; overflow: string;
		examples: { character: string; source: string; target: string; combined: string }[];
	};

	let { currency }: { currency: string } = $props();
	let target = $state('');
	let result = $state.raw<Replacement | null>(null);
	let error = $state('');
	let busy = $state(false);
	let request = 0;
	const valid = $derived(validId(target) && target !== currency);

	function clear() {
		request++;
		busy = false;
		error = '';
		result = null;
	}

	onDestroy(() => { request++; });

	async function preview() {
		if (!valid || busy || !can('content.read') || !can('logs.read') || !can('players.read')) return;
		clear();
		const current = request;
		busy = true;
		try {
			const data = await api.call<Replacement>('GET currency-replacement', { query: { currency, target } });
			if (current !== request) return;
			if (data.currency !== currency || data.target !== target) throw new Error('Currency selection changed. Preview again.');
			result = data;
		} catch (e) {
			if (current === request) error = errorText(e);
		} finally {
			if (current === request) busy = false;
		}
	}
</script>

<section class="panel" aria-label="Currency replacement preview">
	<h2>Currency replacement preview</h2>
	<p>Check which references and balances would be affected by replacing currency #{currency}. This preview makes no changes.</p>
	<form class="row" onsubmit={e => { e.preventDefault(); void preview(); }}>
		<label>Target currency ID <input type="text" inputmode="numeric" bind:value={target} oninput={clear} /></label>
		<button disabled={!valid || busy}>Preview replacement</button>
	</form>
	{#if target && !valid}
		<p class="error">Enter a different currency ID from 1 to 4294967295 without leading zeros.</p>
	{:else if busy}
		<p role="status">Checking balances…</p>
	{:else if error}
		<p role="alert" class="error">{error}</p>
	{:else if result}
		<h3>Currency #{result.currency} → #{result.target} · Target token #{result.item}</h3>
		<div class="row">
			<span>Source NPCs · {result.npcs}</span>
			<span>Source tasks · {result.tasks}</span>
			<span>Source balances · {result.balances}</span>
			<span>Source units held · {result.held}</span>
		</div>
		<div class="row">
			<span>Overlapping holders · {result.collisions}</span>
			<span class:warn={result.overflow !== '0'}>Overflows · {result.overflow}</span>
		</div>
		{#if result.overflow !== '0'}
			<p class="notice">These combined balances exceed the limit of 4,294,967,295 units. Up to 10 examples are shown.</p>
			<table>
				<thead><tr><th>Character ID</th><th>Source</th><th>Target</th><th>Combined</th></tr></thead>
				<tbody>
					{#each result.examples.slice(0, 10) as example}
						<tr><td>{example.character}</td><td>{example.source}</td><td>{example.target}</td><td>{example.combined}</td></tr>
					{/each}
				</tbody>
			</table>
		{/if}
	{/if}
</section>
