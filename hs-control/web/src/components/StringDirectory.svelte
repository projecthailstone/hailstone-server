<script lang="ts">
	import { onDestroy, onMount, untrack } from 'svelte';
	import { api } from '../lib/state.svelte';
	import { errorText, keyText } from '../lib/format';
	import { go, href, replace } from '../lib/router';
	import { keyParam } from '../lib/rowform';
	import type { ContentPage } from '../lib/api-types';
	import { stringKeyValid, stringPageSize, stringPreview, stringQuery, stringSummary, stringTypes } from '../lib/dbStrings';
	import StringType from './StringType.svelte';

	let { query, editable }: { query: Record<string,string>; editable:boolean } = $props();
	let q = $state(untrack(() => query.q ?? query.id ?? ''));
	let type = $state(untrack(() => query.type ?? ''));
	let page = $state(1);
	let results = $state.raw<ContentPage>();
	let loading = $state(false);
	let error = $state('');
	let ticket = 0;
	const signature = $derived(JSON.stringify([type,q.trim()]));
	let applied = $state('');
	const pending = $derived(applied !== signature);
	const context = $derived({ q:q.trim(),type,page:page > 1 ? page : undefined });

	async function load(target = 1) {
		const request = ++ticket;
		const selected = signature;
		error = '';
		results = undefined;
		loading = true;
		try {
			let response = await api.contentSearch('db_str',stringQuery(type,q,target));
			if (request !== ticket || selected !== signature) return;
			if (response.total != null && !response.items.length && target > 1) {
				// A publication may have removed the last row on a bookmarked page.
				const last = Math.max(1,Math.ceil(response.total / stringPageSize));
				if (target > last) {
					target = last;
					response = await api.contentSearch('db_str',stringQuery(type,q,target));
					if (request !== ticket || selected !== signature) return;
				}
			}
			page = target;
			applied = selected;
			results = response;
			replace('/content/db_str',context);
		} catch (e) {
			if (ticket === request && selected === signature) error = errorText(e);
		} finally {
			if (ticket === request) loading = false;
		}
	}

	onMount(() => { void load(Number(query.page ?? 1)); });
	onDestroy(() => { ticket++; });
</script>

<form class="row panel" onsubmit={e => { e.preventDefault(); void load(); }}>
	<input class="grow" aria-label="search" placeholder="Exact string ID or text" bind:value={q} />
	<StringType filter value={type} change={value => type = value} />
	<button type="submit">Search</button>
	<button type="button" onclick={() => { q = ''; void load(); }}>Clear search</button>
	{#if editable}
		<button type="button" disabled={!!type && !stringKeyValid(type)} onclick={() => go('/content/db_str/row',{
			new:1, type, q:q.trim(), page:!pending && page > 1 ? page : undefined,
		})}>New row</button>
	{/if}
</form>
{#if loading}<p role="status">Searching…</p>
{:else if error}<p role="alert" class="error">{error}</p>
{:else if pending}<p class="muted">Choose Search to apply the new filters.</p>
{:else if results}
	<p role="status">{stringSummary(page,results.items.length,results.total)}</p>
	<table aria-label="Database strings">
		<thead><tr><th>Key</th><th>String type</th><th>Value</th></tr></thead>
		<tbody>
			{#each results.items as item (keyParam(item.key))}
				<tr>
					<td><a class="mono" href={href('/content/db_str/row',{key:keyParam(item.key),...context})}>{keyText(item.key)}</a></td>
					<td>{stringTypes[item.key.type ?? ''] ?? 'Custom'} ({item.key.type})</td>
					<td><div class="string-value">{stringPreview(item.label)}</div></td>
				</tr>
			{/each}
		</tbody>
	</table>
	<div class="row">
		<button disabled={page <= 1} onclick={() => load(page - 1)}>Previous strings</button>
		Page {page}
		<button disabled={!results.next} onclick={() => load(page + 1)}>Next strings</button>
	</div>
{/if}

<style>
	.string-value { white-space: pre-wrap; overflow-wrap: anywhere; max-height: 8rem; overflow: auto; }
</style>
