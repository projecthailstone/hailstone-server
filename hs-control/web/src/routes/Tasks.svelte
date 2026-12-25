<script lang="ts">
	import { onDestroy, onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { replace } from '../lib/router';
	import { errorText } from '../lib/format';
	import { checkTask, taskLimit as limit, taskQuery, taskTypes, type TaskPage, type TaskData } from '../lib/tasks';
	import TaskEditor from '../components/TaskEditor.svelte';

	let { query }: { query: Record<string, string> } = $props();
	let q = $state('');
	let applied = $state('');
	let offset = $state(0);
	let page = $state.raw<TaskPage>();
	let detail = $state.raw<Promise<TaskData>>();
	let active = $state('');
	let creating = $state(false);
	let error = $state('');
	let loading = $state(false);
	let staging = $state(false);
	let dirty = $state(false);
	let disposed = false;
	const locked = $derived(loading || staging);

	function discard() {
		return !locked && (!dirty || confirm('Discard the unsaved task edits?'));
	}
	function select(id: string) {
		if (disposed || staging) return;
		dirty = false;
		active = id;
		creating = !id;
		replace('/tasks', { q: applied, offset, id });
		detail = id ? api.call<TaskData>('GET task', { query: { id } })
			.then(data => checkTask(data, id)) : undefined;
	}
	async function load(start = 0, id?: string, term = q) {
		if (disposed || !discard()) return;
		loading = true;
		error = active = '';
		dirty = creating = false;
		page = detail = undefined;
		try {
			const params = { ...taskQuery(term, start), limit: String(limit) };
			const result = await api.call<TaskPage>('GET tasks', { query: params });
			if (disposed) return;
			page = result;
			q = applied = params.q;
			offset = start;
			if (id) select(id);
			else replace('/tasks', { q, offset: offset || undefined });
		} catch (e) {
			if (!disposed) error = errorText(e);
		} finally { loading = false; }
	}

	onMount(() => {
		const id = query.id;
		q = query.q ?? (query.offset === undefined ? id ?? '' : '');
		void load(Number(query.offset ?? 0), id);
	});
	onDestroy(() => { disposed = true; });
</script>

<svelte:window onbeforeunload={e => { if (dirty || staging) { e.preventDefault(); e.returnValue = true; } }} />
<a href="#/content">Content</a>
<h1>Task editor</h1>
<form class="row panel" onsubmit={e => { e.preventDefault(); void load(); }}>
	<label>Task title or ID <input type="search" bind:value={q} disabled={locked} /></label>
	<button disabled={locked} class="primary">Search tasks</button>
	<button type="button" disabled={locked} onclick={() => load(0, undefined, '')}>Reset filters</button>
	{#if can('changes.edit') && page}
		<button type="button" disabled={locked || creating} onclick={() => { if (discard()) select(''); }}>New task</button>
	{/if}
</form>
{#if error}<p role="alert" class="error">{error}</p>{/if}
{#if loading}<p role="status">Loading directory…</p>{/if}
{#if page}
	{#if creating}
		<TaskEditor nextId={page.nextId} bind:dirty bind:staging />
	{:else if detail}
		{#await detail}
			<p role="status">Loading task…</p>
		{:then source}
			{#key source}
				<TaskEditor nextId={page.nextId} {source} bind:dirty bind:staging />
			{/key}
		{:catch e}
			<p role="alert" class="error">{errorText(e)}</p>
		{/await}
	{/if}
	<h2>{page.total} published tasks</h2>
	<p class="muted">Draft changes are excluded.</p>
	<table aria-label="Task directory">
		<thead><tr><th>ID</th><th>Title</th><th>Type</th><th>Enabled</th><th>Activities</th><th>Details</th></tr></thead>
		<tbody>
			{#each page.items as item (item.id)}
				<tr>
					<td>{item.id}</td><td>{item.title}</td><td>{taskTypes[item.type] ?? item.type}</td>
					<td>{item.enabled === '1' ? 'Yes' : 'No'}</td><td>{item.activities}</td>
					<td><button disabled={locked || q !== applied} aria-pressed={active === item.id}
						onclick={() => { if (discard()) select(item.id); }}>Preview #{item.id}</button></td>
				</tr>
			{:else}
				<tr><td colspan="6">No matching tasks.</td></tr>
			{/each}
		</tbody>
	</table>
	<div class="row">
		<button disabled={locked || q !== applied || !offset} onclick={() => load(0)}>First page</button>
		<button disabled={locked || q !== applied || !offset} onclick={() => load(Math.max(0, offset - limit))}>Previous tasks</button>
		Page {Math.floor(offset / limit) + 1} of {Math.max(1, Math.ceil(page.total / limit))}
		<button disabled={locked || q !== applied || offset + limit >= page.total} onclick={() => load(offset + limit)}>Next tasks</button>
		<button disabled={locked || q !== applied || offset + limit >= page.total} onclick={() => load(Math.floor((page!.total - 1) / limit) * limit)}>Last page</button>
	</div>
{/if}
