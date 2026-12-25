<script lang="ts">
	import { onMount, onDestroy } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { href, replace } from '../lib/router';
	import { errorText } from '../lib/format';
	import { keyParam } from '../lib/rowform';
	import { entries, listHeadings, listQuery, sortSpellLists, type ListSort, type SpellList, type SpellPage } from '../lib/npcSpells';
	import NpcSpellPreview from '../components/NpcSpellPreview.svelte';

	let { query }: { query: Record<string, string> } = $props();
	const edit = $derived(can('changes.edit'));
	let q = $state('');
	let applied = $state('');
	let offset = $state(0);
	let result = $state<SpellPage<SpellList>>();
	let selected = $state<SpellList>();
	let error = $state('');
	let busy = $state(false);
	let disposed = false;
	const columns = Object.keys(listHeadings) as (keyof SpellList)[];
	let sort = $state<ListSort>();

	function select(list: SpellList) {
		selected = list;
		replace('/npc-spell-lists', { q: applied, offset, id: list.id });
	}

	async function load(start = 0, id?: string) {
		if (busy || disposed) return;
		busy = true;
		selected = result = undefined;
		error = '';
		try {
			const params = listQuery(q.trim(), start);
			const page = await api.call<SpellPage<SpellList>>('GET npc-spell-lists', { query: params });
			if (disposed) return;
			result = page;
			q = applied = params.q;
			offset = start;
			const active = page.items.find(row => row.id === id);
			if (active) select(active);
			else {
				if (id) error = 'Selected list is unavailable on this page.';
				replace('/npc-spell-lists', { q, offset: offset || undefined });
			}
		} catch (e) {
			if (!disposed) error = errorText(e);
		} finally { busy = false; }
	}

	onMount(() => {
		q = query.q ?? (query.offset === undefined ? query.id ?? '' : '');
		void load(Number(query.offset ?? 0), query.id);
	});
	onDestroy(() => { disposed = true; });
</script>

<a href="#/content/npc_spells">List headers</a> · <a href={href('/content/' + entries)}>All spell entries</a>
<h1>NPC spell lists</h1>
<form class="panel row" onsubmit={e => { e.preventDefault(); void load(); }}>
	<label>List name or ID <input type="search" bind:value={q} disabled={busy} /></label>
	<button class="primary" disabled={busy}>Search lists</button>
	<button type="button" disabled={busy} onclick={() => { q = ''; sort = undefined; void load(); }}>Reset filters</button>
	{#if edit}<a href="#/content/npc_spells/row?new=1">New list</a>{/if}
</form>
{#if error}<p role="alert" class="error">{error}</p>{/if}
{#if busy}<p>Loading spell lists…</p>{/if}
{#if result}
	<p>Published lists ({result.total}). Draft changes are excluded.</p>
	{#if selected}
		{#key selected.id}<NpcSpellPreview list={selected} />{/key}
	{/if}
	<p class="muted">Column sorting applies to this page only.</p>
	<table aria-label="Published spell lists">
		<thead><tr>
			{#each columns as field}
				<th aria-sort={sort?.field !== field ? 'none' : sort.descending ? 'descending' : 'ascending'}>
					<button aria-label={'Sort by ' + listHeadings[field]}
						onclick={() => { sort = { field, descending: sort?.field === field && !sort.descending }; }}>
						{listHeadings[field]}{sort?.field === field ? (sort.descending ? ' ↓' : ' ↑') : ''}
					</button>
				</th>
			{/each}
			<th>Actions</th>
		</tr></thead>
		<tbody>
			{#each sortSpellLists(result.items, sort) as list (list.id)}
				<tr>
					<td>{list.id}</td><td>{list.name}</td>
					<td>{#if Number(list.parent_list) > 0}<a href={href('/npc-spell-lists', { id: list.parent_list })}>#{list.parent_list}</a>{:else}—{/if}</td>
					<td>{list.spell_count}</td><td>{list.npc_count}</td>
					<td>
						<button aria-pressed={selected?.id === list.id} onclick={() => select(list)}>Preview #{list.id}</button>
						<a href={href('/content/npc_spells/row', { key: keyParam({ id: list.id }) })}>{edit ? 'Edit list' : 'View list'}</a>
					</td>
				</tr>
			{:else}
				<tr><td colspan="6">No matching lists.</td></tr>
			{/each}
		</tbody>
	</table>
	<div class="row">
		<button disabled={!offset || q !== applied} onclick={() => load(Math.max(offset - 25, 0))}>Previous lists</button>
		Page {Math.floor(offset / 25) + 1}
		<button disabled={offset + 25 >= result.total || q !== applied} onclick={() => load(offset + 25)}>Next lists</button>
	</div>
{/if}
