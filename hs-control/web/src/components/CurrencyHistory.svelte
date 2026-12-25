<script lang="ts">
	import { onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText, when } from '../lib/format';

	type Entry = {
		id: string; character: string; name: string; operation: string; amount: string; before: string; after: string;
		state: 'pending' | 'applied' | 'expired' | 'stale'; reason: string; actor: string; at: string; expires: string; finished: string;
	};
	type History = { currency: string; rows: Entry[]; more: boolean };
	let { currency }: { currency: string } = $props();
	let page = $state.raw<History | null>(null);
	let error = $state('');
	let offset = $state(0);
	let busy = $state(false);
	let disposed = false;

	onMount(() => {
		void load();
		return () => { disposed = true; };
	});

	async function load(start = 0) {
		if (busy || disposed || !can('content.read') || !can('players.read') || !can('logs.read')) return;
		page = null;
		busy = true;
		error = '';
		try {
			const result = await api.call<History>('GET currency-adjustments', { query: { currency, offset: start } });
			if (disposed) return;
			if (result.currency !== currency) throw new Error('Currency selection changed. Refresh history.');
			page = result;
			offset = start;
		} catch (e) {
			if (!disposed) error = errorText(e);
		} finally { busy = false; }
	}
</script>

<section class="panel" aria-label="Adjustment history">
	<div class="row">
		<h2>Adjustment history</h2>
		<button disabled={busy} onclick={() => load()}>Refresh history</button>
	</div>
	<p class="muted">Times are local. Only applied requests changed a balance.</p>
	{#if error}<p role="alert" class="error">{error}</p>{/if}
	{#if busy}
		<p role="status">Loading history…</p>
	{:else if page}
		<div class="history">
			<table>
				<thead><tr><th>ID</th><th>Requested</th><th>Character</th><th>Operation</th><th>Before</th><th>Requested balance</th><th>State</th><th>Expires</th><th>Finished</th><th>Operator</th><th>Reason</th></tr></thead>
				<tbody>
					{#each page.rows as row (row.id)}
						<tr>
							<td>{row.id}</td><td>{row.at ? when(Number(row.at)) : '—'}</td><td>{row.name} (#{row.character})</td>
							<td>{row.operation} {row.amount}</td><td>{row.before}</td><td>{row.after}</td>
							<td>{row.state}</td><td>{row.expires ? when(Number(row.expires)) : '—'}</td>
							<td>{row.finished ? when(Number(row.finished)) : "—"}</td><td>{row.actor}</td><td>{row.reason}</td>
						</tr>
					{:else}
						<tr><td colspan="11">No adjustments recorded.</td></tr>
					{/each}
				</tbody>
			</table>
		</div>
		<div class="row">
			<button disabled={!offset} onclick={() => load(offset - 50)}>Previous adjustments</button>
			Page {offset / 50 + 1}
			<button disabled={!page.more} onclick={() => load(offset + 50)}>Next adjustments</button>
		</div>
	{/if}
</section>

<style>
	.history { overflow-x: auto; }
	td:last-child { min-width: 10rem; overflow-wrap: anywhere; }
</style>
