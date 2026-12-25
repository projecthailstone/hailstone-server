<script lang="ts">
	import { onDestroy, onMount, untrack } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { replace } from '../lib/router';
	import { errorText } from '../lib/format';
	import { skills } from '../lib/recipes';
	import { recipeQuery, recipeFilters, checkRecipe, sorts, limit, type RecipePage, type RecipeData } from '../lib/tradeskills';
	import RecipeEditor from '../components/RecipeEditor.svelte';

	let { query }: { query: Record<string, string> } = $props();
	let filter = $state(untrack(() => recipeFilters(query)));
	let applied = $state('');
	let offset = $state(0);
	let page = $state.raw<RecipePage>();
	let detail = $state.raw<Promise<RecipeData>>();
	let active = $state('');
	let creating = $state(false);
	let error = $state('');
	let loading = $state(false);
	let staging = $state(false);
	let dirty = $state(false);
	let disposed = false;
	const locked = $derived(loading || staging);
	const pending = $derived(locked || applied !== JSON.stringify(filter));
	const allSkills = $derived([...new Set([...Object.keys(skills),...Object.keys(page?.counts ?? {}),filter.skill])].filter(id => /^\d+$/.test(id))
		.sort((a,b) => (skills[a] ?? a).localeCompare(skills[b] ?? b)));

	function discard() {
		return !locked && (!dirty || confirm('Discard the unsaved recipe edits?'));
	}
	function select(id: string) {
		if (disposed || staging) return;
		dirty = false;
		active = id;
		creating = !id;
		replace('/tradeskills', { ...filter, offset, id });
		detail = id ? api.call<RecipeData>('GET recipe', { query: { id } })
			.then(data => checkRecipe(data, id)) : undefined;
	}
	async function load(start = 0, id?: string, criteria = filter) {
		if (disposed || !discard()) return;
		loading = true;
		error = active = '';
		dirty = creating = false;
		page = detail = undefined;
		filter = criteria;
		try {
			const params = recipeQuery(filter, start);
			const result = await api.call<RecipePage>('GET recipes', { query: params });
			if (disposed) return;
			page = result;
			filter.q = params.q;
			applied = JSON.stringify(filter);
			offset = start;
			if (id) select(id);
			else replace('/tradeskills', { ...filter, offset: offset || undefined });
		} catch (e) {
			if (!disposed) error = errorText(e);
		} finally { loading = false; }
	}
	function sort(key: string) {
		void load(0,undefined,{ ...filter,sort:key,direction:filter.sort === key && filter.direction === 'asc' ? 'desc' : 'asc' });
	}
	onMount(() => { void load(Number(query.offset ?? 0), query.id); });
	onDestroy(() => { disposed = true; });
</script>

<svelte:window onbeforeunload={e => { if (dirty || staging) { e.preventDefault(); e.returnValue = true; } }} />
<a href="#/content">Content</a>
<h1>Tradeskill editor</h1>
<form class="row panel" onsubmit={e => { e.preventDefault(); void load(); }}>
	<label>Recipe name or ID <input type="search" bind:value={filter.q} disabled={locked} /></label>
	<label>Tradeskill
		<select aria-label="Tradeskill" bind:value={filter.skill} disabled={locked}>
			<option value="">All tradeskills</option>
			{#each allSkills as id}<option value={id}>{skills[id] ?? 'Skill ' + id} ({page?.counts[id] ?? 0})</option>{/each}
		</select>
	</label>
	<label>Maximum trivial <input inputmode="numeric" bind:value={filter.maxTrivial} disabled={locked} /></label>
	<label>Sort recipes
		<select aria-label="Sort recipes" bind:value={filter.sort} disabled={locked}>
			{#each Object.entries(sorts) as [key,label]}<option value={key}>{label}</option>{/each}
		</select>
	</label>
	<label>Direction
		<select aria-label="Direction" bind:value={filter.direction} disabled={locked}>
			<option value="asc">Ascending</option><option value="desc">Descending</option>
		</select>
	</label>
	<button disabled={locked} class="primary">Search recipes</button>
	<button type="button" disabled={locked} onclick={() => load(0, undefined, recipeFilters())}>Reset filters</button>
	{#if can('changes.edit') && page}
		<button type="button" disabled={pending || creating} onclick={() => { if (discard()) select(''); }}>New recipe</button>
	{/if}
</form>
{#if error}<p role="alert" class="error">{error}</p>{/if}
{#if loading}<p role="status">Loading recipes…</p>{/if}
{#if page}
	{#if creating}
		<RecipeEditor {page} skill={filter.skill} bind:dirty bind:staging />
	{:else if detail}
		{#await detail}
			<p role="status">Loading recipe…</p>
		{:then source}
			{#key source}<RecipeEditor {page} {source} skill={source.row.tradeskill ?? ''} bind:dirty bind:staging />{/key}
		{:catch e}
			<p role="alert" class="error">{errorText(e)}</p>
		{/await}
	{/if}
	<h2>{page.total} published recipes</h2>
	<p class="muted">The tradeskill counts show all published recipes. Draft changes are excluded.</p>
	<table aria-label="Recipe directory">
		<thead><tr>
			{#each ['id','name','trivial','skillneeded'] as key}
				<th aria-sort={filter.sort !== key ? 'none' : filter.direction === 'asc' ? 'ascending' : 'descending'}>
					<button disabled={pending} onclick={() => sort(key)}>{sorts[key]}</button>
				</th>
			{/each}
			<th>Tradeskill</th><th>Entries</th><th>Status</th><th>Details</th>
		</tr></thead>
		<tbody>
			{#each page.items as item (item.id)}
				<tr>
					<td>{item.id}</td><td>{item.name}</td><td>{item.trivial}</td><td>{item.skillneeded}</td>
					<td>{skills[item.tradeskill] ?? item.tradeskill}</td><td>{item.entries}</td>
					<td>{item.enabled === '1' ? 'Enabled' : 'Disabled'}{item.quest === '1' ? ' · Quest' : ''}</td>
					<td><button disabled={pending} aria-pressed={active === item.id}
						onclick={() => { if (discard()) select(item.id); }}>Preview #{item.id}</button></td>
				</tr>
			{:else}<tr><td colspan="8">No matching recipes.</td></tr>{/each}
		</tbody>
	</table>
	<div class="row">
		<button disabled={pending || !offset} onclick={() => load(0)}>First page</button>
		<button disabled={pending || !offset} onclick={() => load(Math.max(0,offset - limit))}>Previous recipes</button>
		Page {Math.floor(offset / limit) + 1} of {Math.max(1,Math.ceil(page.total / limit))}
		<button disabled={pending || offset + limit >= page.total} onclick={() => load(offset + limit)}>Next recipes</button>
		<button disabled={pending || offset + limit >= page.total} onclick={() => load(Math.floor((page!.total - 1) / limit) * limit)}>Last page</button>
	</div>
{/if}
