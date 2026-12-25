<script lang="ts">
	import { onDestroy } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import type { CrashRow } from '../lib/api-types';
	import { errorText, when } from '../lib/format';
	import { stackDisplay } from '../lib/crashes';

	type Decision = Pick<CrashRow, 'revision' | 'state' | 'actor' | 'reason' | 'changedAt'>;
	type Release = { release: string; total: string; open: string; resolved: string; firstAt: string; lastAt: string; stacks?: string; resolvedStacks?: string };
	type Report = { rows: (Decision | Release)[]; more: boolean };
	let { id, drill }: { id: string; drill?: never } | { id?: never; drill: (release: string) => void } = $props();
	const title = $derived(id ? 'Decision history' : 'Crash releases');
	let open = $state(false);
	let offset = $state(0);
	let result = $state.raw<Report | null>(null);
	let error = $state('');
	let generation = 0;

	function close() {
		// Invalidate pending pages, including a close and reopen on the same crash.
		generation++;
		open = false;
		result = null;
		error = '';
	}
	onDestroy(close);

	async function load(start: number) {
		if (!can('logs.read') || !can('cluster.read')) return;
		const ticket = ++generation;
		open = true;
		offset = start;
		result = null;
		error = '';
		try {
			const query = id ? { history: id, offset: start } : { group: 'release', offset: start };
			const page = await api.call<Report>('GET crashes', { query });
			// An older server can ignore an unfamiliar filter and return ordinary crash rows.
			if (!page.rows.every(row => id ? 'revision' in row && !('release' in row) : 'total' in row && 'release' in row))
				throw new Error('Unexpected report format. Refresh and check server support.');
			if (ticket === generation) result = page;
		} catch (e) {
			if (ticket === generation) error = errorText(e);
		}
	}
</script>

{#if !open}
	<button onclick={() => load(0)}>{id ? title : 'Releases'}</button>
{:else}
	<section class="panel" aria-label={title}>
		<div class="row">
			<h2>{title}{id ? ' · Crash #' + id : ''}</h2>
			<button onclick={close}>{id ? 'Close history' : 'Close releases'}</button>
		</div>
		{#if !id}
			<p>Totals include all retained crashes across all filters. Crashes in the same release can have different causes.</p>
		{/if}
		{#if error}
			<p class="error" role="alert">{error}</p>
			<button onclick={() => load(offset)}>{id ? 'Retry history' : 'Retry releases'}</button>
		{:else if result}
			<div class="scroll">
				<table>
					<thead><tr>
						{#if id}
							<th>Revision</th><th>State</th><th>Operator</th><th>Reason</th><th>Time</th>
						{:else}
							<th>Release</th><th>Total</th><th>Open</th><th>Resolved</th><th>Stacks resolved / unique</th><th>First seen</th><th>Last seen</th><th>Details</th>
						{/if}
					</tr></thead>
					<tbody>
						{#each result.rows as entry}
							<tr>
								{#if 'release' in entry}
									<td class="wide">{entry.release || 'Unknown release'}</td>
									<td>{entry.total}</td><td>{entry.open}</td><td>{entry.resolved}</td>
									<td>{stackDisplay(entry.resolvedStacks, entry.stacks)}</td>
									<td>{entry.firstAt ? when(Number(entry.firstAt)) : '—'}</td>
									<td>{entry.lastAt ? when(Number(entry.lastAt)) : '—'}</td>
									<td><button onclick={() => drill?.(entry.release)}>View crashes</button></td>
								{:else}
									<td>{entry.revision}</td><td>{entry.state}</td><td>{entry.actor || '—'}</td>
									<td class="wide">{entry.reason || '—'}</td><td>{entry.changedAt ? when(Number(entry.changedAt)) : '—'}</td>
								{/if}
							</tr>
						{:else}
							<tr><td colspan={id ? 5 : 8}>{id ? 'No decisions recorded.' : 'No releases recorded.'}</td></tr>
						{/each}
					</tbody>
				</table>
			</div>
			<div class="row">
				<button disabled={!offset} onclick={() => load(offset - 50)}>{id ? 'Newer decisions' : 'Previous releases'}</button>
				Page {offset / 50 + 1}
				<button disabled={!result.more} onclick={() => load(offset + 50)}>{id ? 'Older decisions' : 'Next releases'}</button>
			</div>
		{:else}
			<p role="status">{id ? 'Loading decisions…' : 'Loading releases…'}</p>
		{/if}
	</section>
{/if}

<style>
	.scroll { overflow-x: auto; }
	td { overflow-wrap: anywhere; }
	.wide { min-width: 12rem; }
</style>
