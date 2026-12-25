<script lang="ts">
	import { onDestroy, onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { href, replace } from '../lib/router';
	import { errorText } from '../lib/format';
	import { lootLimit, lootTerm, validateLoot, type LootPage, type LootTable } from '../lib/loot';
	import LootPreview from '../components/LootPreview.svelte';

	let { query }: { query: Record<string, string> } = $props();
	const empty = { q: '', drop: '', item: '' };
	let filters = $state({ ...empty });
	let applied = $state({ ...empty });
	let offset = $state(0);
	let page = $state.raw<LootPage>();
	let selection = $state.raw<Promise<LootTable>>();
	let active = $state('');
	let busy = $state(false);
	let staging = $state(false);
	let error = $state('');
	let disposed = false;
	const dirty = $derived(JSON.stringify(filters) !== JSON.stringify(applied));

	function preview(id: string) {
		if (disposed || staging) return;
		active = id;
		replace('/loot', { ...applied, offset, id });
		selection = api.call<LootTable>('GET loot-table', { query: { id } }).then(card => validateLoot(card, id));
	}

	async function load(start = 0, id?: string) {
		if (disposed || busy || staging) return;
		error = active = '';
		page = selection = undefined;
		busy = true;
		try {
			if (!Number.isInteger(start) || start < 0 || start > 4294967295) throw new Error('Invalid page offset.');
			const terms = { q: lootTerm(filters.q), drop: lootTerm(filters.drop), item: lootTerm(filters.item, true) };
			const result = await api.call<LootPage>('GET loot-tables', { query: { ...terms, offset: start, limit: lootLimit } });
			if (disposed) return;
			page = result;
			applied = terms;
			filters = { ...terms };
			offset = start;
			if (id && result.items.some(row => row.id === id)) preview(id);
			else {
				if (id) error = 'Selected loot table is unavailable on this page.';
				replace('/loot', { ...terms, offset: start || undefined });
			}
		} catch (e) {
			if (!disposed) error = errorText(e);
		} finally { busy = false; }
	}

	onMount(() => {
		filters = { q: query.q ?? (query.offset === undefined ? query.id ?? '' : ''), drop: query.drop ?? '', item: query.item ?? '' };
		void load(Number(query.offset ?? 0), query.id);
	});
	onDestroy(() => { disposed = true; });
</script>

<a href="#/content/loottable">All table headers</a> · <a href="#/content/lootdrop">All drop headers</a>
<h1>Loot editor</h1>
<form onsubmit={e => { e.preventDefault(); void load(); }}>
	<fieldset class="panel row" disabled={busy || staging}>
		<legend>Published loot</legend>
		<label>Loot table name or ID <input type="search" bind:value={filters.q} /></label>
		<label>Drop name or ID <input type="search" bind:value={filters.drop} /></label>
		<label>Loot item name or ID <input type="search" bind:value={filters.item} /></label>
		<button class="primary">Search loot</button>
		<button type="button" onclick={() => { filters = { ...empty }; void load(); }}>Reset filters</button>
	</fieldset>
</form>
{#if error}<p role="alert" class="error">{error}</p>{/if}
{#if busy}<p role="status">Loading tables…</p>{/if}
{#if page}
	<div class="row">
		<span>{page.total} tables. Draft changes are excluded.</span>
		{#if can('changes.edit') && !staging}
			<a href={href('/content/loottable/row', { new: 1, id: page.nextId })}>New loot table</a>
		{/if}
	</div>
	{#if dirty}
		<p role="status">Search to apply the new filters.</p>
	{:else if selection}
		{#await selection}
			<p role="status">Loading loot…</p>
		{:then card}
			{#key card}
				<LootPreview {card} nextId={page.nextId} nextDrop={page.nextDrop} lock={value => staging = value} />
			{/key}
		{:catch e}
			<p role="alert" class="error">{errorText(e)}</p>
		{/await}
	{/if}
	<table aria-label="Published loot tables">
		<thead><tr><th>ID</th><th>Name</th><th>Drops</th><th>NPCs</th><th>Cash (cp)</th><th>Details</th></tr></thead>
		<tbody>
			{#each page.items as row (row.id)}
				<tr>
					<td>{row.id}</td><td>{row.name}</td><td>{row.drops}</td><td>{row.npcs}</td><td>{row.mincash}–{row.maxcash}</td>
					<td><button aria-pressed={active === row.id} disabled={staging || dirty} onclick={() => preview(row.id)}>Preview #{row.id}</button></td>
				</tr>
			{:else}
				<tr><td colspan="6">No matching loot tables.</td></tr>
			{/each}
		</tbody>
	</table>
	<div class="row">
		<button disabled={staging || dirty || !offset} onclick={() => load(Math.max(0, offset - lootLimit))}>Previous tables</button>
		Page {Math.floor(offset / lootLimit) + 1}
		<button disabled={staging || dirty || offset + lootLimit >= page.total} onclick={() => load(offset + lootLimit)}>Next tables</button>
	</div>
{/if}
