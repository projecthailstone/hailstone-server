<script lang="ts">
	import { matchScripts, type LocalScript } from '../lib/localExamples';
	import { exampleLines } from '../lib/questApi';

	let { scripts, term }: { scripts: readonly LocalScript[]; term: string } = $props();

	const PAGE = 50;
	let matches = $state.raw<LocalScript[] | null>(null);
	let page = $state(0);
	let preview = $state.raw<{ script: LocalScript; lines: ReturnType<typeof exampleLines> } | null>(null);

	const shown = $derived(matches?.slice(page * PAGE, (page + 1) * PAGE) ?? []);
	const pages = $derived(Math.ceil((matches?.length ?? 0) / PAGE));

	function find() {
		matches = matchScripts(scripts, term);
		go(0);
	}
	function go(next: number) {
		page = next;
		preview = null;
	}
</script>

<h3>Checkout examples</h3>
<p>Find <code>{term}</code> in the selected Lua files.</p>

<button type="button" onclick={find}>Find examples</button>
<p role="status">
	{#if matches}{matches.length} matching scripts{#if pages}, page {page + 1} of {pages}{/if}{/if}
</p>
{#if pages > 1}
	<nav aria-label="Script pages">
		<button type="button" onclick={() => go(page - 1)} disabled={page === 0}>Previous scripts</button>
		<button type="button" onclick={() => go(page + 1)} disabled={page >= pages - 1}>Next scripts</button>
	</nav>
{/if}
<ul aria-label="Matched scripts">
	{#each shown as script (script)}
		<li>
			<strong>{script.path}</strong>
			<button type="button" aria-label="Show lines for {script.path}" onclick={() => (preview = { script, lines: exampleLines(script.body, term) })}>Show lines</button>
			{#if preview?.script === script}
				<div role="region" aria-label="Preview of {script.path}">
					{#if preview.lines.length === 0}
						<p>Only the file path matched.</p>
					{:else}
						<pre>{#each preview.lines as line (line.number)}{line.number}: {line.text}{'\n'}{/each}</pre>
						{#if preview.lines.length >= 50}<p>Showing the first 50 matching lines. There may be more.</p>{/if}
					{/if}
				</div>
			{/if}
		</li>
	{/each}
</ul>

<style>
	pre {
		white-space: pre-wrap;
		overflow-wrap: anywhere;
	}
</style>
