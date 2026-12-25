<script lang="ts">
	import CurrencyAdjustment from './CurrencyAdjustment.svelte';
	import CurrencyHistory from './CurrencyHistory.svelte';
	import { onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { href } from '../lib/router';
	import { validId } from '../lib/storage';
	import { utf8Bytes } from '../lib/columns';
	import { errorText } from '../lib/format';

	type Holder = { character: string; name: string; state: 'active' | 'deleted' | 'missing'; amount: string };
	type Balances = { currency: string; total: string; held: string; matched: string; rows: Holder[] };
	let { currency, item }: { currency: string; item: string } = $props();
	const manage = $derived(can('players.manage'));
	let adjustment = $state.raw<CurrencyAdjustment>();
	let revision = $state(0);
	let q = $state('');
	let applied = $state('');
	let offset = $state(0);
	let page = $state.raw<Balances | null>(null);
	let busy = $state(false);
	let error = $state('');
	let disposed = false;

	onMount(() => {
		void search();
		return () => { disposed = true; };
	});

	function refresh() {
		revision++;
		if (page) void search(offset);
	}

	async function search(start = 0) {
		if (busy || disposed || !can('content.read') || !can('logs.read') || !can('players.read')) return;
		page = null;
		applied = q.trim();
		if (utf8Bytes(applied) > 64) {
			error = 'Search is limited to 64 UTF-8 bytes.';
			return;
		}
		busy = true;
		error = '';
		try {
			const result = await api.call<Balances>('GET currency-balances', { query: { currency, q: applied, offset: start } });
			if (disposed) return;
			if (result.currency !== currency) throw new Error('Currency selection changed. Search again.');
			page = result;
			offset = start;
		} catch (e) {
			if (!disposed) error = errorText(e);
		} finally { busy = false; }
	}
</script>

<section class="panel" aria-label="Currency holders">
	<h2>Currency holders</h2>
	<form class="row" onsubmit={e => { e.preventDefault(); void search(); }}>
		<label>Character name or ID <input type="search" bind:value={q} disabled={busy} oninput={() => { page = null; error = ''; }} /></label>
		<button disabled={busy}>Search holders</button>
	</form>
	{#if busy}
		<p role="status">Loading balances…</p>
	{:else if error}
		<p role="alert" class="error">{error}</p>
	{:else if page}
		<p>{page.total} holders · {page.held} units held · {page.matched} matching holders</p>
		<table>
			<thead><tr><th>Character ID</th><th>Name</th><th>State</th><th>Amount</th>{#if manage}<th>Action</th>{/if}</tr></thead>
			<tbody>
				{#each page.rows as row}
					<tr>
						<td>{row.character}</td>
						<td>
							{#if row.state === 'active' && validId(row.character)}
								<a href={href('/storage', { character: row.character, mode: 'currency' })}>{row.name || row.character}</a>
							{:else}
								{row.name || '—'}
							{/if}
						</td>
						<td>{row.state}</td><td>{row.amount}</td>
						{#if manage}
							<td>{#if row.state === 'active' && validId(row.character)}
								<button onclick={() => adjustment?.lookup(row.character)}>Adjust balance</button>
							{/if}</td>
						{/if}
					</tr>
				{:else}
					<tr><td colspan={manage ? 5 : 4}>No matching holders.</td></tr>
				{/each}
			</tbody>
		</table>
		<div class="row">
			<button disabled={!offset} onclick={() => search(offset - 50)}>Previous holders</button>
			Page {offset / 50 + 1}
			<button disabled={offset + 50 >= Number(page.matched)} onclick={() => search(offset + 50)}>Next holders</button>
		</div>
	{/if}
</section>
{#if manage}
	<CurrencyAdjustment bind:this={adjustment} {currency} {item} {refresh} />
{/if}
{#key revision}<CurrencyHistory {currency} />{/key}
