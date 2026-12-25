<script lang="ts">
	import { onMount } from 'svelte';
	import { api, can, contentTables } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { editableColumns } from '../lib/rowform';
	import { paceBatch } from '../lib/drafts';
	import type { ColumnDesc } from '../lib/api-types';
	import { numeric, previewNpcs, type Edit, type Operation } from '../lib/npcBatch';

	let { ids, lock }: { ids: string[]; lock: (value: boolean) => void } = $props();
	let fields = $state.raw<ColumnDesc[]>([]);
	let field = $state('');
	let mode = $state<Operation>('set');
	let value = $state('');
	let maximum = $state('');
	let edits = $state.raw<Edit[]>([]);
	let error = $state('');
	let busy = $state(false);
	let draft = $state(0);
	let staged = $state(0);
	let disposed = false;
	const column = $derived(fields.find(c => c.name === field));
	const changes = $derived(edits.filter(e => e.before !== e.after));
	onMount(() => {
		contentTables().then(tables => {
			const table = tables.find(t => t.name === 'npc_types' && t.loaded && t.editable);
			if (!table) throw new Error('NPC editing unavailable.');
			fields = editableColumns(table).filter(c => !table.key.includes(c.name));
		}).catch(e => error = errorText(e));
		return () => { disposed = true; };
	});
	function invalidate() {
		edits = [];
		error = '';
	}
	async function preview() {
		if (!column || busy || draft || !can('changes.edit')) return;
		invalidate();
		busy = true;
		try {
			edits = await previewNpcs(api, ids, column, mode, value, maximum, () => disposed);
		} catch (e) { error = errorText(e); }
		finally { busy = false; }
	}
	async function stage() {
		if (!changes.length || busy || draft || !can('changes.edit')) return;
		busy = true;
		lock(true);
		error = '';
		try {
			draft = (await api.createChangeset('Edit ' + field + ' on ' + changes.length + ' NPCs', 'NPC search')).id;
			for (const change of changes) {
				await paceBatch(staged);
				if (disposed) return;
				const answer = await api.putRow(draft, change.put);
				staged++;
				if (answer.problems?.length) throw new Error('Resolve the row problems before continuing.');
			}
		} catch (e) { error = errorText(e); }
		finally { busy = false; lock(false); }
	}
</script>
<section class="panel" aria-label="Bulk NPC edit">
	<h2>Bulk NPC edit ({ids.length} selected)</h2>
	<p>Changes affect every zone using these NPCs. Staging creates a separate draft and leaves your current draft selected.</p>
	<form onsubmit={e => { e.preventDefault(); preview(); }} oninput={invalidate}>
		<fieldset disabled={busy || !!draft} class="row">
			<label>NPC field
				<select bind:value={field} onchange={() => { mode = 'set'; invalidate(); }}>
					<option value="">Choose a field</option>
					{#each fields as c}<option value={c.name}>{c.name}</option>{/each}
				</select>
			</label>
			<label>Operation
				<select bind:value={mode} onchange={invalidate}>
					<option value="set">Set value</option>
					{#if column && numeric(column)}
						<option value="range">Random range</option>
						<option value="percent">Scale by percent</option>
					{/if}
				</select>
			</label>
			<label>{mode === 'set' ? 'Value' : mode === 'range' ? 'Minimum' : 'Percent of current'} <input bind:value /></label>
			{#if mode === 'range'}<label>Maximum <input bind:value={maximum} /></label>{/if}
			<button disabled={!column}>Preview NPC edits</button>
		</fieldset>
	</form>
	{#if mode !== 'set'}<p>Results round to whole numbers. Staging uses the exact preview.</p>{/if}
	{#if busy}<p role="status">{draft ? 'Staging…' : 'Loading NPCs…'}</p>{/if}
	{#if edits.length}
		<div class="preview">
			<table>
				<thead><tr><th>NPC</th><th>Published {field}</th><th>Proposed {field}</th></tr></thead>
				<tbody>
					{#each edits as edit}
						<tr><td>#{edit.id} {edit.name}</td><td>{edit.before ?? 'NULL'}</td><td>{edit.after}</td></tr>
					{/each}
				</tbody>
			</table>
		</div>
		{#if draft}
			<p>Confirmed {staged} of {changes.length} NPCs in <a href={'#/changesets/' + draft}>draft #{draft}</a>.</p>
		{:else}
			<p>{changes.length} changed. Unchanged rows are skipped.</p>
			<button disabled={busy || !changes.length} onclick={stage}>Stage NPC edits in new draft</button>
		{/if}
	{/if}
	{#if error}<p class="error" role="alert">{error} {draft ? 'Review the incomplete draft before retrying.' : ''}</p>{/if}
</section>

<style>
	.preview { max-height: 20rem; overflow: auto; }
	fieldset { border: 0; padding: 0; }
	td { white-space: pre-wrap; }
</style>
