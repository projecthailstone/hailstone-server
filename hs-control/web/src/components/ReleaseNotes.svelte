<script lang="ts">
	import { untrack } from 'svelte';
	import { cleanRevision, readSummaries, releaseNotes, releaseRange } from '../lib/releaseNotes';
	import type { Releases } from '../lib/deploy';
	let { inventory }: { inventory: Releases } = $props();
	let target = $state('HEAD');
	const range = $derived(releaseRange(inventory, target));
	let input = $state('');
	let notes = $state('');
	let notice = $state('');
	let categorized = $state(false);
	let markdown = $state(false);
	let reading = $state(false);
	let previous = $state('');
	let output = $state<HTMLTextAreaElement>();
	let generation = 0;
	let lastSelection = '';

	// A release inventory refresh can change the committed base or invalidate
	// a selected target even while a local file read is still in progress.
	$effect(() => {
		const selection = JSON.stringify([inventory.current, target, range]);
		if (lastSelection && selection !== lastSelection) {
			untrack(() => {
				if (input || previous || notes || reading) {
					clear();
					input = previous = '';
					notice = 'Range changed. Supply summaries for the new range.';
				}
			});
		}
		lastSelection = selection;
	});

	async function copyNotes() {
		const text = notes;
		try {
			await navigator.clipboard.writeText(text);
			if (notes === text) notice = 'Notes copied.';
		} catch {
			if (notes !== text) return;
			output?.select();
			notice = 'Notes selected. Use your browser’s Copy command.';
		}
	}
	function clear() {
		generation++;
		reading = false;
		notes = notice = '';
	}
	function generate(text: string) {
		notes = '';
		try {
			const result = releaseNotes(text, categorized, categorized ? previous : '', markdown);
			input = text;
			notes = result.notes;
			notice = result.count ? 'Commits included: ' + result.count : 'No changes matched. Check the category filter and previous notes.';
		} catch (e) {
			notice = e instanceof Error ? e.message : 'Check the supplied summaries.';
		}
	}
	async function load(field: HTMLInputElement) {
		const file = field.files?.[0];
		field.value = '';
		if (!file || reading) return;
		clear();
		input = '';
		const ticket = generation;
		reading = true;
		notice = 'Reading local summaries…';
		try {
			const text = await readSummaries(file);
			if (ticket === generation) generate(text);
		} catch {
			if (ticket === generation) notice = 'Choose a nonempty UTF-8 file up to 1 MiB.';
		} finally {
			if (ticket === generation) reading = false;
		}
	}
</script>

<details class="panel">
	<summary>Operator release notes</summary>
	{#if releaseRange(inventory, 'HEAD')}
		<label>Notes through
			<select disabled={reading} bind:value={target}>
				{#if !range}<option value={target} disabled>Target unavailable</option>{/if}
				<option value="HEAD">Local checkout HEAD</option>
				{#each inventory.releases.filter(r => r.release !== inventory.current && cleanRevision(r)) as r}
					<option value={r.release}>{r.release}</option>
				{/each}
			</select>
		</label>
	{/if}
	{#if range}
		<p>The suggested range starts after the committed release. Verify both revisions in the checkout that supplies the summaries.</p>
	{:else}
		<p>Release revisions unavailable or inconsistent. Replace BASE and TARGET with known commits in a Hailstone checkout.</p>
	{/if}
	<pre>git log --no-merges --format="%cs%x09%h%x09%s" {range ?? 'BASE..TARGET'}</pre>
	<p>For the latest stable GitHub release, run <code>python3 utils/control/release_summaries.py &gt; summaries.tsv</code> in your public Hailstone checkout, then use Load local summaries for successful nonempty output. Without a stable release or local tag, choose a range and run <code>git log</code> yourself.</p>
	<p>Without Git on the server, import summaries prepared in a separate checkout. The log excludes uncommitted edits,
		including local changes in development builds. Changing the range clears summaries and draft notes.</p>
	<p>Paste public commit summaries or load the command output from a UTF-8 file up to 1 MiB.
		Loading a file generates notes with the selected options and replaces the current draft.
		Review the text before sharing it. All edits stay in this tab.</p>
	<label>Commit summaries
		<textarea rows="4" maxlength="1048576" disabled={reading} bind:value={input} oninput={clear}></textarea>
	</label>
	<label><input type="checkbox" disabled={reading} bind:checked={categorized} onchange={clear} /> Only categorized changes</label>
	<label><input type="checkbox" disabled={reading} bind:checked={markdown} onchange={clear} /> Markdown release format</label>
	{#if markdown}
		<p>References like (#42) become Hailstone Server pull request links. Check each reference before sharing.
			For attribution, append a tab and a public @handle after the subject. Mentions can notify people when published.</p>
	{/if}
	{#if categorized}
		<p>Group related categories and skip release entries, repeated titles and changes mentioned in previous notes.</p>
		<label>Previous notes (optional)
			<textarea rows="3" maxlength="1048576" disabled={reading} bind:value={previous} oninput={clear}></textarea>
		</label>
	{/if}
	<div class="row">
		<label>Load local summaries <input type="file" accept=".txt,.tsv" disabled={reading} onchange={e => load(e.currentTarget)} /></label>
		<button disabled={reading || !input.trim()} onclick={() => generate(input)}>Generate notes</button>
		<button disabled={reading} onclick={() => { input = previous = ''; categorized = markdown = false; clear(); }}>Clear notes</button>
		<span role="status">{notice}</span>
	</div>
	{#if notes}
		<label>Release notes
			<textarea rows="10" disabled={reading} bind:this={output} bind:value={notes} oninput={() => notice = ''}></textarea>
		</label>
		<button disabled={reading} onclick={copyNotes}>Copy notes</button>
	{/if}
</details>

<style>
	pre { overflow: auto; }
	textarea { display: block; width: 100%; }
</style>
