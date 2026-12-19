<script lang="ts">
	// One content table (slice M8): search, the descriptor's filters (zone, a column), the result list, a new row.
	import { onMount, untrack } from 'svelte';
	import { api, can, contentTables } from '../lib/state.svelte';
	import { go, href, replace } from '../lib/router';
	import { errorText, keyText } from '../lib/format';
	import { buffNote, keyParam, liveText } from '../lib/rowform';
	import type { ContentItem, TableDesc } from '../lib/api-types';

	let { table, query }: { table: string; query: Record<string, string> } = $props();

	let t = $state<TableDesc | null>(null);
	let items = $state<ContentItem[]>([]);
	let next = $state<string | null>(null);
	let error = $state('');
	let loading = $state(false);
	// the page's first search comes from the URL; changed here after
	let q = $state(untrack(() => query.q ?? ''));
	let zone = $state(untrack(() => query.zone ?? ''));
	let filterColumn = $state(untrack(() => Object.keys(query).find((k) => k !== 'q' && k !== 'zone') ?? ''));
	let filterValue = $state(untrack(() => (filterColumn ? query[filterColumn] : '')));

	const filters = () => (filterColumn && filterValue !== '' ? { [filterColumn]: filterValue } : undefined);

	async function search(more = false) {
		if (!t) return;
		loading = true;
		try {
			const page = await api.contentSearch(t.name, { q, zone: t.zone_column ? zone : undefined, filters: filters(), after: more ? (next ?? '') : undefined });
			items = more ? [...items, ...page.items] : page.items;
			next = page.next;
			error = '';
			if (!more) replace('/content/' + t.name, { q, zone, ...(filters() ?? {}) });
		} catch (e) {
			error = errorText(e);
		} finally {
			loading = false;
		}
	}

	onMount(async () => {
		try {
			t = (await contentTables()).find((x) => x.name === table) ?? null;
			if (!t) {
				error = `${table} is not a content table`;
				return;
			}
			if (t.document) {
				error = `${table} holds documents: open one by key from a change set or the quest data editors`;
				return;
			}
			await search();
		} catch (e) {
			error = errorText(e);
		}
	});

	function submit(e: Event) {
		e.preventDefault();
		void search();
	}

	const rowHref = (it: ContentItem) => href(`/content/${table}/row`, { key: keyParam(it.key) });
</script>

<p><a href="#/content">Content</a> / <span class="mono">{table}</span></p>
<h1 class="mono">{table}</h1>
{#if error}<p class="error" role="alert">{error}</p>{/if}

{#if t}
	<p class="muted">
		{liveText(t)}
		{#if !t.editable}<strong>Read-only:</strong> {t.read_only_why}{/if}
	</p>
	{#if buffNote(t)}<p class="notice">{buffNote(t)}</p>{/if}

	<form class="row panel" onsubmit={submit}>
		<input class="grow" placeholder={`search ${t.search.join(', ') || 'the key'}`} bind:value={q} aria-label="search" />
		{#if t.zone_column}<input placeholder="zone (short name)" bind:value={zone} aria-label="zone" size="12" />{/if}
		<select bind:value={filterColumn} aria-label="filter column">
			<option value="">no column filter</option>
			{#each t.columns.filter((c) => c.hashed) as c (c.name)}<option value={c.name}>{c.name}</option>{/each}
		</select>
		{#if filterColumn}<input placeholder="= value" bind:value={filterValue} aria-label="filter value" size="10" />{/if}
		<button type="submit" disabled={loading}>Search</button>
		{#if t.editable && can('changes.edit')}
			<button type="button" onclick={() => go(`/content/${table}/row`, { new: 1 })}>New row</button>
		{/if}
	</form>

	<table>
		<thead>
			<tr><th>Key</th>{#if t.label}<th>{t.label}</th>{/if}{#if t.zone_column}<th>{t.zone_column}</th>{/if}</tr>
		</thead>
		<tbody>
			{#each items as it (keyParam(it.key))}
				<tr>
					<td class="mono"><a href={rowHref(it)}>{keyText(it.key)}</a></td>
					{#if t.label}<td>{it.label ?? ''}</td>{/if}
					{#if t.zone_column}<td class="mono">{it.zone ?? ''}</td>{/if}
				</tr>
			{:else}
				<tr><td colspan="3" class="muted">{loading ? 'Searching...' : 'No rows.'}</td></tr>
			{/each}
		</tbody>
	</table>
	{#if next}<button onclick={() => search(true)} disabled={loading}>More</button>{/if}
{/if}
