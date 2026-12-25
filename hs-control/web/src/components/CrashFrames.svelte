<script lang="ts">
	import { onDestroy } from 'svelte';
	import { compareTraces, groupTraces, readTraces, type Trace } from '../lib/crashFrames';

	let traces = $state.raw<Trace[]>([]);
	let batch = $derived(traces.length > 2 ? groupTraces(traces) : null);
	let error = $state(false);
	let loading = $state(false);
	let generation = 0;

	function clear() {
		generation++;
		traces = [];
		error = loading = false;
	}
	onDestroy(clear);

	async function load(input: HTMLInputElement) {
		const files = input.files && input.files.length <= 16 ? Array.from(input.files) : [];
		input.value = '';
		clear();
		const token = generation;
		loading = true;
		try {
			const result = await readTraces(files);
			if (token === generation) traces = result;
		} catch {
			if (token === generation) error = true;
		} finally {
			if (token === generation) loading = false;
		}
	}
</script>

<section class="panel">
	<h2>Compare local stacks</h2>
	<p>Select one to sixteen .log or .txt files under 2 MiB each (8 MiB total). Files stay in this tab.
		Comparison uses only the ordered C/C++ source basenames and line numbers recognized in each file.</p>
	<div class="row">
		<label>Stack traces <input type="file" multiple accept=".log,.txt" onchange={e => load(e.currentTarget)} /></label>
		<button onclick={clear} disabled={!traces.length && !error && !loading}>Clear traces</button>
	</div>
	{#if error}<p role="alert" class="error">Cannot read selection. Choose one to sixteen .log or .txt files under 2 MiB each, 8 MiB total.</p>{/if}
	{#if loading}<p role="status">Reading traces…</p>{/if}

	{#if batch}
		{#if batch.groups.length > 0}
			<h3>Stack groups ({batch.groups.length})</h3>
			<div class="stacks">
				{#each batch.groups as group, gi}
					<div>
						<h4>Group {gi + 1} — {group.count} trace{group.count !== 1 ? 's' : ''}</h4>
						<p>Traces: {group.traces.join(', ')}</p>
						<ol aria-label={'Group ' + (gi + 1) + ' frames'}>
							{#each group.frames as frame}<li><code>{frame}</code></li>{/each}
						</ol>
					</div>
				{/each}
			</div>
		{/if}
		{#if batch.unavailable.length > 0}
			<p class="notice">Unavailable traces (empty or truncated): {batch.unavailable.join(', ')}</p>
		{/if}
	{:else}
		{#if traces.length === 2}<p role="status">{compareTraces(traces[0], traces[1])}</p>{/if}
		<div class="stacks">
			{#each traces as trace, i}
				<div>
					<h3>Trace {i + 1}</h3>
					{#if trace.truncated}<p class="notice">Truncated. Limits are 10,000 lines, 8,192 characters per line and 256 frames.</p>{/if}
					{#if trace.frames.length}
						<ol aria-label={'Trace ' + (i + 1)}>
							{#each trace.frames as frame}<li><code>{frame}</code></li>{/each}
						</ol>
					{:else}
						<p>No C/C++ source frames found.</p>
					{/if}
				</div>
			{/each}
		</div>
	{/if}
</section>

<style>
	.stacks { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(18rem, 100%), 1fr)); gap: 1rem; overflow-wrap: anywhere; }
</style>
