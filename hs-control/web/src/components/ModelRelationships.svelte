<script lang="ts">
	import { modelLinks, modelRoots } from '../lib/modelLinks';
	import { modelPaths } from '../lib/modelPaths';

	const models = [...modelRoots]
		.sort((a, b) => a.localeCompare(b))
		.map(name => ({ name, table: modelLinks[name].table, paths: modelPaths(name) }));
	let selected = $state('');
	let query = $state('');
	let output = $state<HTMLTextAreaElement>();
	const model = $derived(models.find(entry => entry.name === selected));
	const filter = $derived(query.trim().toLowerCase());
	const matches = $derived(model?.paths.filter(path => path.toLowerCase().includes(filter)) ?? []);
</script>

<section class="panel" aria-label="Model relationships">
	<h2>Model relationships</h2>
	<p>Explore the Spire beta’s model definitions. Each dot follows one relationship. A path ends when it returns to a table already on that path.</p>
	<p class="muted">These paths describe models only. See Table relationships above for the current HS Control content links.</p>
	<div class="row">
		<label>Model with relationships
			<select bind:value={selected} onchange={() => query = ''}>
				<option value="">Choose a model</option>
				{#each models as entry}
					<option value={entry.name}>{entry.name} ({entry.paths.length})</option>
				{/each}
			</select>
		</label>
		{#if model}
			<span>Table · {model.table}</span>
			<span>Model · {model.name}</span>
		{/if}
	</div>
	{#if model}
		<div class="row">
			<label>Filter paths <input type="search" bind:value={query} /></label>
			<span role="status">{matches.length} of {model.paths.length} paths</span>
			<button disabled={!matches.length} onclick={() => output?.select()}>Select paths</button>
		</div>
		{#key selected + '\n' + query}
			<textarea readonly class="mono" aria-label="Relationship paths" rows="14" wrap="off"
				bind:this={output} value={matches.join('\n')} placeholder="No matching paths"></textarea>
		{/key}
	{/if}
</section>

<style>
	textarea { display: block; width: 100%; overflow: auto; resize: vertical; }
	.row { margin-bottom: .75rem; }
</style>
