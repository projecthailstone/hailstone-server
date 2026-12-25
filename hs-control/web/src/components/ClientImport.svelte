<script lang="ts">
	import { onDestroy } from 'svelte';
	import { api } from '../lib/state.svelte';
	import type { RowValues, TableDesc } from '../lib/api-types';
	import { reviewClientFile, ReviewError, maxFileSize, type ClientColumns } from '../lib/clientImport';

	let { table, current, apply }: { table: TableDesc; current: RowValues; apply: (values: RowValues) => void } = $props();
	type Review = Awaited<ReturnType<typeof reviewClientFile>> & { source: RowValues; table: TableDesc };
	let review = $state.raw<Review | null>(null);
	let error = $state('');
	let busy = $state(false);
	let version = 0;
	const valid = $derived(review && review.source === current && review.table === table ? review : null);
	const filename = $derived(table.name === 'db_str' ? 'dbstr_us.txt' : 'spells_us.txt');

	function clear() {
		version++;
		review = null;
		error = '';
		busy = false;
	}

	onDestroy(() => { version++; });

	async function select(input: HTMLInputElement) {
		const file = input.files?.[0];
		input.value = '';
		if (!file) return;
		clear();
		const source = current;
		const descriptor = table;
		const request = version;
		const stale = () => request !== version || current !== source || descriptor !== table;
		busy = true;
		try {
			if (!file.size || file.size > maxFileSize) throw new ReviewError('Select a nonempty file up to 64 MiB.');
			const columns = await api.call<ClientColumns>('GET client-file-columns');
			if (stale()) return;
			const result = await reviewClientFile(file, descriptor, source, columns, stale);
			if (!stale()) review = { ...result, source, table: descriptor };
		} catch (e) {
			if (!stale()) error = e instanceof ReviewError ? e.message : 'Unable to read the file or retrieve the column order.';
		} finally {
			if (request === version) busy = false;
		}
	}

	function accept() {
		if (!valid?.changed.length) return;
		const next = valid.values;
		clear();
		apply(next);
	}
</script>

<section class="panel" aria-label="Review client file">
	<h2>Review client file</h2>
	<p>Choose a local <code>{filename}</code> to compare {table.name === 'db_str' ? 'type ' + current.type + ', ' : ''}ID {current.id}.
		Use headerless UTF-8 text up to 64 MiB. Only the matching row is previewed.</p>
	<p class="muted">The file stays in your browser. Applying changes fills the form. Review the form before saving to a draft.</p>
	<div class="row">
		<label>Local client file <input type="file" accept=".txt,text/plain" onchange={(e) => select(e.currentTarget)} /></label>
		{#if busy || error || valid}<button type="button" onclick={clear}>Clear review</button>{/if}
	</div>
	{#if busy}<p role="status">Checking the local file…</p>{/if}
	{#if error}<p role="alert" class="error">{error}</p>{/if}
	{#if valid}
		{#if valid.changed.length}
			<table>
				<thead><tr><th>Field</th><th>Current</th><th>From file</th></tr></thead>
				<tbody>
					{#each valid.changed as field}
						<tr>
							<td class="mono">{field}</td>
							{#each [current[field], valid.values[field]] as value}
								<td>{#if value === null}<em>NULL</em>{:else if value === ''}<em>Empty</em>{:else}<pre>{value}</pre>{/if}</td>
							{/each}
						</tr>
					{/each}
				</tbody>
			</table>
		{:else}
			<p role="status">The matching row has no changes.</p>
		{/if}
	{/if}
	<button type="button" disabled={!valid?.changed.length} onclick={accept}>Apply to form</button>
</section>

<style>
	pre { max-height: 14rem; overflow: auto; }
</style>
