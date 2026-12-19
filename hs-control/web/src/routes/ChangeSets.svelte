<script lang="ts">
	import { onMount, untrack } from 'svelte';
	import { api, can, socket } from '../lib/state.svelte';
	import { go, href } from '../lib/router';
	import { errorText, when } from '../lib/format';
	import type { ChangeSet } from '../lib/api-types';

	let { query }: { query: Record<string, string> } = $props();

	const states = ['', 'draft', 'submitted', 'approved', 'rejected', 'failed', 'published', 'abandoned'];
	let filter = $state(untrack(() => query.state ?? '')); // the page's first filter; changed here after
	let items = $state<ChangeSet[]>([]);
	let next = $state<string | null>(null);
	let error = $state('');
	let title = $state('');
	let description = $state('');

	async function load(more = false) {
		try {
			const page = await api.changesets(filter, more ? (next ?? '') : '');
			items = more ? [...items, ...page.items] : page.items;
			next = page.next;
			error = '';
		} catch (e) {
			error = errorText(e);
		}
	}

	$effect(() => {
		void filter;
		void load();
	});

	onMount(() => socket.subscribe('changesets', () => void load()));

	async function create(e: Event) {
		e.preventDefault();
		try {
			const cs = await api.createChangeset(title.trim(), description);
			go('/changesets/' + cs.id);
		} catch (err) {
			error = errorText(err);
		}
	}
</script>

<h1>Change sets</h1>
<div class="row">
	<label>State
		<select bind:value={filter} aria-label="state">
			{#each states as s (s)}<option value={s}>{s || 'any'}</option>{/each}
		</select>
	</label>
	{#if can('changes.approve')}
		<a href={href('/changesets', { state: 'submitted' })} onclick={() => (filter = 'submitted')}>waiting for review</a>
	{/if}
</div>
{#if error}<p class="error">{error}</p>{/if}

{#if can('changes.edit')}
	<form class="row panel" onsubmit={create}>
		<input placeholder="title" bind:value={title} required maxlength="200" />
		<input class="grow" placeholder="description" bind:value={description} />
		<button type="submit">New change set</button>
	</form>
{/if}

<table>
	<thead>
		<tr><th>#</th><th>Title</th><th>State</th><th>Live</th><th>By</th><th>Updated</th><th>Version</th></tr>
	</thead>
	<tbody>
		{#each items as c (c.id)}
			<tr>
				<td><a href={'#/changesets/' + c.id}>#{c.id}</a></td>
				<td>{c.title}</td>
				<td><span class={'badge ' + c.state}>{c.state}</span></td>
				<td>{#if c.live_state !== 'none'}<span class={'badge ' + c.live_state}>{c.live_state}</span>{/if}</td>
				<td>{c.created_by}</td>
				<td>{when(c.updated_at)}</td>
				<td>{c.content_version ?? ''}</td>
			</tr>
		{:else}
			<tr><td colspan="7" class="muted">None.</td></tr>
		{/each}
	</tbody>
</table>
{#if next}<button onclick={() => load(true)}>More</button>{/if}
