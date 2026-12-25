<script lang="ts">
	import { onMount } from 'svelte';
	import { api, contentTables } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import type { TableDesc } from '../lib/api-types';
	import ModelRelationships from '../components/ModelRelationships.svelte';
	import BitmaskTools from '../components/BitmaskTools.svelte';
	import AbilityTools from '../components/AbilityTools.svelte';

	type Stats = { names: string[]; rows: { table: string; counts: Record<string,string> }[] };
	let tables = $state<TableDesc[]>([]);
	let tableError = $state('');
	let selected = $state('');
	let stats = $state<Stats | null>(null);
	let loading = $state(false);
	let statsError = $state('');
	const links = $derived(tables.flatMap(source => source.refs.map(ref => ({ source: source.name, ...ref })))
		.filter(ref => ref.source === selected || ref.table === selected));
	const columns = $derived.by(() => {
		if (!stats) return [];
		const ids = new Set(stats.names.map((_, i) => i));
		for (const row of stats.rows) for (const key of Object.keys(row.counts)) ids.add(Number(key));
		return [...ids].sort((a,b) => a-b);
	});

	onMount(async () => {
		try {
			tables = (await contentTables()).filter(t => !t.document).sort((a,b) => a.name.localeCompare(b.name));
			selected = tables.find(t => t.refs.length)?.name ?? tables[0]?.name ?? '';
		} catch (e) {
			tableError = errorText(e);
		}
	});

	async function count() {
		if (loading) return;
		loading = true;
		statsError = '';
		stats = null;
		try {
			stats = await api.call<Stats>('GET expansion-stats');
		} catch (e) {
			statsError = errorText(e);
		} finally {
			loading = false;
		}
	}
</script>

<h1>Tools</h1>
<section aria-labelledby="relationships">
	<h2 id="relationships">Table relationships</h2>
	{#if tableError}<p class="error" role="alert">{tableError}</p>{/if}
	<label>Content table
		<select bind:value={selected} disabled={!tables.length}>
			{#each tables as t}<option value={t.name}>{t.name}{t.loaded ? '' : ' (unavailable)'}</option>{/each}
		</select>
	</label>
	{#if links.length}
		<div class="scroll">
			<table>
				<thead><tr><th>Source</th><th>References</th><th>Zero means no link</th></tr></thead>
				<tbody>
					{#each links as ref}
						<tr>
							<td>{@render field(ref.source, ref.column)}</td>
							<td>{@render field(ref.table, ref.target)}</td>
							<td>{ref.zero_is_none ? 'Yes' : 'No'}</td>
						</tr>
					{/each}
				</tbody>
			</table>
		</div>
	{:else if selected}
		<p>No references declared for this table.</p>
	{/if}
</section>

{#snippet field(name: string, column: string)}
	{#if tables.some(t => t.name === name && t.loaded)}
		<a href={'#/content/' + name}>{name}.{column}</a>
	{:else}
		{name}.{column}
	{/if}
{/snippet}

<ModelRelationships />

<section aria-labelledby="expansions">
	<h2 id="expansions">Expansion counts</h2>
	<p>Counts rows by minimum expansion. Unrestricted rows are excluded. Maximum expansion and flags do not affect the counts.</p>
	<button onclick={count} disabled={loading}>{loading ? 'Counting…' : 'Load expansion counts'}</button>
	{#if statsError}<p class="error" role="alert">{statsError}</p>{/if}
	{#if stats && stats.rows.length}
		<div class="scroll">
			<table>
				<caption>Minimum expansion by table</caption>
				<thead><tr><th>Table</th>{#each columns as id}<th>{stats.names[id] ?? 'Expansion ' + id}</th>{/each}</tr></thead>
				<tbody>
					{#each stats.rows as row}
						<tr>
							<th scope="row">{row.table}</th>
							{#each columns as id}<td>{row.counts[id] ?? '0'}</td>{/each}
						</tr>
					{/each}
				</tbody>
			</table>
		</div>
	{:else if stats}
		<p>No supported expansion columns found.</p>
	{/if}
</section>
<BitmaskTools />
<AbilityTools />

<style>
	section { margin-bottom: 1.5rem; }
	.scroll { overflow: auto; margin-top: .75rem; }
	th[scope="row"], thead th:first-child { position: sticky; left: 0; background: var(--panel, #202830); }
	th { min-width: 7rem; }
</style>
