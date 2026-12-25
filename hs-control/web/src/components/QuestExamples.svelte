<script lang="ts">
	import { onDestroy } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { href } from '../lib/router';
	import { errorText } from '../lib/format';
	import { exampleLines } from '../lib/questApi';
	import type { QuestItem } from '../lib/api-types';

	let { term }: { term: string } = $props();
	let scripts = $state.raw<QuestItem[] | null>(null);
	let next = $state<string | null>(null);
	let path = $state('');
	let matches = $state.raw<ReturnType<typeof exampleLines>>([]);
	let error = $state('');
	let busy = $state(false);
	let disposed = false;
	onDestroy(() => { disposed = true; });

	async function find(after?: string) {
		if (busy || !can('quests.read')) return;
		busy = true;
		error = path = '';
		matches = [];
		try {
			const results = await api.quests({ q: term, limit: 50, after });
			if (disposed) return;
			scripts = results.items;
			next = results.next;
		} catch (e) {
			error = errorText(e);
		} finally { busy = false; }
	}

	async function preview(file: string) {
		if (busy || !can('quests.read')) return;
		busy = true;
		error = path = '';
		matches = [];
		try {
			const result = await api.questFile(file);
			if (disposed) return;
			if (result.path !== file) throw new Error('Unexpected quest file. Find examples again.');
			matches = exampleLines(result.body, term);
			path = file;
		} catch (e) {
			error = errorText(e);
		} finally { busy = false; }
	}
</script>

<h3>Local quest examples</h3>
<p>Find <code>{term}</code> in published quest paths and script text. Text matches can include comments or other overloads.</p>
<div class="row">
	<button disabled={busy} onclick={() => find()}>Find examples</button>
	{#if next}<button disabled={busy} onclick={() => find(next ?? undefined)}>Next scripts</button>{/if}
	{#if busy}<span role="status">Reading quests…</span>{/if}
</div>
{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if scripts}
	<ul>
		{#each scripts as script}
			<li>
				<button disabled={busy} onclick={() => preview(script.path)}>Show lines</button>
				<a href={href('/quests/edit', { path: script.path })}>{script.path}</a>
				{#if path === script.path}
					{#each matches as match}
						<strong>Line {match.number}</strong>
						<pre>{match.text}</pre>
					{:else}
						<p>No matching lines in the current script.</p>
					{/each}
					{#if matches.length === 50}<p>Showing the first 50 matches.</p>{/if}
				{/if}
			</li>
		{:else}
			<li>No matching quests.</li>
		{/each}
	</ul>
{/if}

<style>
	li { padding-block: .25rem; overflow-wrap: anywhere; }
	pre { white-space: pre-wrap; }
	strong { display: block; margin-top: .75rem; }
</style>
