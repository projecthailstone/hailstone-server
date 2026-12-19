<script lang="ts">
	// The quest data drafts (slice M9): keyword conversations and turn-ins kept as data (quest-data.md). Opening one
	// goes to its conversation and turn-in editors; a new one starts empty.
	import { untrack } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { go, href } from '../lib/router';
	import { errorText, when } from '../lib/format';
	import { nameProblem } from '../lib/questdoc';
	import type { QuestDataItem } from '../lib/api-types';

	let { query }: { query: Record<string, string> } = $props();

	let q = $state(untrack(() => query.q ?? ''));
	let items = $state<QuestDataItem[]>([]);
	let next = $state<string | null>(null);
	let error = $state('');
	let newName = $state('');
	const newProblem = $derived(newName.trim() ? nameProblem(newName.trim()) : '');

	async function load(more = false) {
		error = '';
		try {
			const page = await api.questData({ q: q.trim() || undefined, after: more ? (next ?? undefined) : undefined, limit: 500 });
			items = more ? [...items, ...page.items] : page.items;
			next = page.next;
		} catch (e) {
			error = errorText(e);
		}
	}

	$effect(() => {
		void q;
		const t = setTimeout(() => load(), 300);
		return () => clearTimeout(t);
	});

	function create(e: Event) {
		e.preventDefault();
		const n = newName.trim();
		if (n && !nameProblem(n)) go('/questdata/edit', { name: n, new: 1 });
	}
</script>

<h1>Quest data</h1>
<p class="muted">
	Conversations (say rules) and turn-ins (trade rules) kept as data. A script runs them with
	<span class="mono">quest.data("NAME")</span>. Edits are change set rows: they go live when the change set is published
	(a content developer's publish is reviewed by an admin or owner).
</p>
<div class="row">
	<input class="grow" placeholder="Search names and titles" bind:value={q} aria-label="search" />
	<span class="muted">{items.length}{next ? '+' : ''} quests</span>
</div>
{#if error}<p class="error" role="alert">{error}</p>{/if}

{#if can('changes.edit')}
	<form class="row" onsubmit={create}>
		<input class="grow" placeholder="New quest name, e.g. qeynos2/Guard_Bob" bind:value={newName} aria-label="new quest name" />
		<button type="submit" disabled={!newName.trim() || !!newProblem}>New quest</button>
		{#if newProblem}<span class="bad">{newProblem}</span>{/if}
	</form>
{/if}

<table>
	<thead><tr><th>Name</th><th>Title</th><th>Say</th><th>Trade</th><th>Updated</th></tr></thead>
	<tbody>
		{#each items as it (it.name)}
			<tr>
				<td class="mono"><a href={href('/questdata/edit', { name: it.name })}>{it.name}</a>{#if !it.enabled} <span class="badge warn">disabled</span>{/if}</td>
				<td>{it.title}</td>
				<td>{it.say}</td>
				<td>{it.trade}</td>
				<td class="muted">{when(it.updated_at)} {it.updated_by ?? ''}</td>
			</tr>
		{:else}
			<tr><td colspan="5" class="muted">No quest data{q ? ' matches' : ''}.</td></tr>
		{/each}
	</tbody>
</table>
{#if next}<button onclick={() => load(true)}>More</button>{/if}
