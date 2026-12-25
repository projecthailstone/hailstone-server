<script lang="ts">
	import { onDestroy, onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { replace } from '../lib/router';
	import { errorText } from '../lib/format';
	import { checkDetail, limit, queryFor, type Kind, type Directory, type Faction } from '../lib/factions';
	import FactionEditor from '../components/FactionEditor.svelte';

	let { query }: { query: Record<string, string> } = $props();
	let mode = $state<Kind>('player');
	let q = $state('');
	let applied = $state('');
	let offset = $state(0);
	let page = $state.raw<Directory>();
	let detail = $state.raw<Promise<Faction>>();
	let active = $state('');
	let creating = $state(false);
	let error = $state('');
	let loading = $state(false);
	let staging = $state(false);
	let dirty = $state(false);
	let disposed = false;
	const locked = $derived(loading || staging);
	const player = $derived(mode === 'player');

	function discard() {
		return !locked && (!dirty || confirm('Discard the unsaved faction edits?'));
	}
	function select(id: string) {
		if (disposed || staging) return;
		dirty = false;
		active = id;
		creating = !id;
		replace('/factions', { mode, q: applied, offset, id });
		detail = id ? api.call<Faction>('GET faction', { query: { kind: mode, id } })
			.then(data => checkDetail(mode, id, data)) : undefined;
	}
	async function load(start = 0, id?: string, next = mode, term = q) {
		if (disposed || !discard()) return;
		loading = true;
		error = active = '';
		dirty = creating = false;
		page = detail = undefined;
		mode = next;
		try {
			const params = queryFor(next, term, start);
			const result = await api.call<Directory>('GET factions', { query: params });
			if (disposed) return;
			page = result;
			q = applied = params.q;
			offset = start;
			if (id) select(id);
			else replace('/factions', { mode, q, offset: offset || undefined });
		} catch (e) {
			if (!disposed) error = errorText(e);
		} finally { loading = false; }
	}

	onMount(() => {
		const id = query.id ?? query.faction;
		q = query.q ?? (query.offset === undefined ? id ?? '' : '');
		void load(Number(query.offset ?? 0), id, query.mode === 'npc' ? 'npc' : 'player');
	});
	onDestroy(() => { disposed = true; });
</script>

<svelte:window onbeforeunload={e => { if (dirty || staging) { e.preventDefault(); e.returnValue = true; } }} />
<a href="#/content">Content</a>
<h1>Faction editor</h1>
<div class="row">
	<button disabled={locked || player} aria-pressed={player} onclick={() => load(0, undefined, 'player', '')}>Player factions</button>
	<button disabled={locked || !player} aria-pressed={!player} onclick={() => load(0, undefined, 'npc', '')}>NPC templates</button>
</div>
<form class="row panel" onsubmit={e => { e.preventDefault(); void load(); }}>
	<label>Faction name or ID <input type="search" bind:value={q} disabled={locked} /></label>
	<button disabled={locked} class="primary">Search factions</button>
	<button type="button" disabled={locked} onclick={() => load(0, undefined, mode, '')}>Reset filters</button>
	{#if can('changes.edit') && page}
		<button type="button" disabled={locked || creating} onclick={() => { if (discard()) select(''); }}>New {player ? 'faction' : 'template'}</button>
	{/if}
</form>
{#if error}<p role="alert" class="error">{error}</p>{/if}
{#if loading}<p role="status">Loading directory…</p>{/if}
{#if page}
	{#if creating}
		<FactionEditor kind={mode} {page} bind:dirty bind:staging />
	{:else if detail}
		{#await detail}
			<p role="status">Loading faction…</p>
		{:then source}
			{#key source}
				<FactionEditor kind={mode} {page} {source} bind:dirty bind:staging />
			{/key}
		{:catch e}
			<p role="alert" class="error">{errorText(e)}</p>
		{/await}
	{/if}
	<h2>{page.total} published {player ? 'factions' : 'templates'}</h2>
	<p class="muted">Draft changes are excluded.</p>
	<table aria-label="Faction directory">
		<thead><tr>
			<th>ID</th><th>Name</th><th>{player ? 'Base' : 'Primary faction'}</th>
			<th>{player ? 'Modifiers' : 'Standings'}</th><th>{player ? 'Primary / standings' : 'NPCs'}</th>
			{#if player}<th>Items</th>{/if}<th>Tasks</th><th>Details</th>
		</tr></thead>
		<tbody>
			{#each page.items as item (item.row.id)}
				<tr>
					<td>{item.row.id}</td><td>{item.row.name}</td>
					{#if player}
						<td>{item.row.base}</td><td>{item.counts.modifiers}</td>
						<td>{item.counts.primary} / {item.counts.standings}</td><td>{item.counts.items}</td>
					{:else}
						<td>{item.primaryName || '—'} (#{item.row.primaryfaction})</td>
						<td>{item.counts.entries}</td><td>{item.counts.npcs}</td>
					{/if}
					<td>{item.counts.tasks}</td>
					<td><button disabled={locked || q !== applied} aria-pressed={active === item.row.id}
						onclick={() => { if (discard()) select(item.row.id!); }}>Preview #{item.row.id}</button></td>
				</tr>
			{:else}
				<tr><td colspan={player ? 8 : 7}>No matching factions.</td></tr>
			{/each}
		</tbody>
	</table>
	<div class="row">
		<button disabled={locked || q !== applied || !offset} onclick={() => load(0)}>First page</button>
		<button disabled={locked || q !== applied || !offset} onclick={() => load(Math.max(0, offset - limit))}>Previous factions</button>
		Page {Math.floor(offset / limit) + 1} of {Math.max(1, Math.ceil(page.total / limit))}
		<button disabled={locked || q !== applied || offset + limit >= page.total} onclick={() => load(offset + limit)}>Next factions</button>
		<button disabled={locked || q !== applied || offset + limit >= page.total} onclick={() => load(Math.floor((page!.total - 1) / limit) * limit)}>Last page</button>
	</div>
{/if}
