<script lang="ts">
	import { onDestroy, onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { href, replace } from '../lib/router';
	import { errorText } from '../lib/format';
	import { keyParam } from '../lib/rowform';
	import SpawnZonePicker from '../components/SpawnZonePicker.svelte';
	import NpcBatch from '../components/NpcBatch.svelte';
	import {
		npcColumns, npcDetails, npcDefaults, npcFromHash, npcParams, numericOps, pageSizes, playableIds, selectedNpcs, textOps,
		type NpcOptions, type NpcPage, type NpcQuery, type NpcRow,
	} from '../lib/npcSearch';

	let { query }: { query: Record<string, string> } = $props();
	const editable = $derived(can('changes.edit'));
	const columns = Object.keys(npcColumns) as (keyof typeof npcColumns)[];
	const details = Object.keys(npcDetails) as (keyof typeof npcDetails)[];
	const sets = ['classes', 'races'] as const;
	let draft = $state<NpcQuery>(npcFromHash({}));
	let options = $state.raw<NpcOptions>();
	let result = $state.raw<NpcPage>();
	let applied = $state('');
	let error = $state('');
	let busy = $state(false);
	let disposed = false;
	const pending = $derived(!!result && applied !== JSON.stringify(draft));
	let locked = $state(false);
	let selection = $state<string[]>([]);
	const ids = $derived(selectedNpcs(result?.rows ?? [], selection));
	$effect(() => {
		if (pending || !editable) selection = [];
	});
	const extra = $derived(options?.columns ?? {});
	const fields = $derived(Object.keys(extra).sort());
	const offset = $derived(Number(draft.offset));
	const size = $derived(Number(draft.limit));

	onMount(() => {
		try {
			draft = npcFromHash(query);
			void search(Number(draft.offset));
		} catch (e) { error = errorText(e); }
	});
	onDestroy(() => { disposed = true; });

	async function search(start = 0, sort?: string) {
		if (busy || locked || disposed || !can('content.read')) return;
		selection = [];
		busy = true;
		error = '';
		try {
			const direction = sort ? (draft.sort === sort && draft.direction === 'asc' ? 'desc' : 'asc') : draft.direction;
			const params = npcParams({ ...draft, sort: sort ?? draft.sort, direction, offset: String(start) }, options?.columns);
			const page = await api.call<NpcPage>('GET npc-search', {
				query: { ...params, options: options ? undefined : '1' },
			});
			if (disposed) return;
			if (page.options) options = page.options;
			const { filters, ...basic } = params;
			draft = { ...basic, filters: filters ? JSON.parse(filters) : [] };
			applied = JSON.stringify(draft);
			result = page;
			const address = Object.fromEntries(Object.entries(params).filter(([key, value]) =>
				key === 'filters' || value !== npcDefaults[key as keyof typeof npcDefaults]));
			replace('/npc-search', address);
		} catch (e) {
			if (!disposed) error = errorText(e);
		} finally {
			busy = false;
		}
	}

	function selectId(set: typeof sets[number], id: string, toggle = false) {
		const selected = new Set(draft[set].split(',').map(part => part.trim()).filter(Boolean));
		if (toggle && selected.has(id)) selected.delete(id);
		else selected.add(id);
		draft[set] = [...selected].join(',');
	}

	function display(row: NpcRow, column: keyof typeof npcColumns) {
		const name = column === 'class' ? row.className : column === 'race' ? row.raceName :
			column === 'bodytype' ? row.bodytypeName : '';
		return name ? name + ' (#' + row[column] + ')' : row[column] || '—';
	}
</script>

<a href="#/content/npc_types">NPC types</a>
<h1>NPC search</h1>
{#if !busy && !locked}
	{#key draft.zone + '|' + draft.version}
		<SpawnZonePicker scope="NPC" pick={zone => {
			selection = [];
			draft.zone = zone.short.toLowerCase();
			draft.version = zone.version;
			draft.sort = 'zone_name';
			draft.direction = 'asc';
		}} />
	{/key}
{/if}
<form class="panel" onsubmit={e => { e.preventDefault(); void search(); }}>
	<fieldset disabled={busy || locked}>
		<legend>Published NPCs</legend>
		<div class="row">
			<label>Spawn zone <input id="npc-zone" bind:value={draft.zone} placeholder="Short name" /></label>
			<label>Exact version <input id="npc-version" size="6" bind:value={draft.version} /></label>
			<button type="button" onclick={() => { draft.zone = draft.version = ''; }}>Clear zone</button>
		</div>
		<p class="muted">Zone filters use published spawn points. Enter −1 to find shared points only. Each NPC appears once.</p>
		<div class="row">
			<label>Name or ID <input type="search" id="npc-q" bind:value={draft.q} /></label>
			<label>Level comparison <select id="npc-levelOp" bind:value={draft.levelOp}>
				{#each Object.entries(numericOps) as [op, label]}<option value={op}>{label}</option>{/each}
			</select></label>
			<label>Level <input id="npc-level" size="4" inputmode="numeric" bind:value={draft.level} /></label>
			<label>Body type <input id="npc-bodytype" size="10" list="npc-bodytypes" inputmode="numeric" bind:value={draft.bodytype} /></label>
			<datalist id="npc-bodytypes">
				{#each Object.entries(options?.bodytypes ?? {}) as [id, name]}<option value={id} label={name}></option>{/each}
			</datalist>
			<label>Rows per page <select id="npc-limit" bind:value={draft.limit}>
				{#if !pageSizes.includes(draft.limit)}<option value={draft.limit}>{draft.limit}</option>{/if}
				{#each pageSizes as limit}<option value={limit}>{limit}</option>{/each}
			</select></label>
		</div>
		<p class="muted">Use a name fragment or an exact numeric NPC ID. Enter class and race IDs separated by commas. Leave a field blank for all.</p>
		{#each sets as set}
			{@const label = set === 'classes' ? 'Class' : 'Race'}
			{@const names = options?.[set]}
			<div class="row">
				<label>{label} IDs <input id={'npc-' + set} bind:value={draft[set]} /></label>
				{#if names}
					<select id={'npc-add-' + set} aria-label={'Add ' + label.toLowerCase()} onchange={e => {
						if (e.currentTarget.value) selectId(set, e.currentTarget.value);
						e.currentTarget.value = '';
					}}>
						<option value="">Add {label.toLowerCase()}…</option>
						{#each Object.entries(names) as [id, name]}<option value={id}>{name} (#{id})</option>{/each}
					</select>
					<button type="button" onclick={() => { draft[set] = playableIds[set].join(','); }}>Playable {set}</button>
				{/if}
				<button type="button" onclick={() => { draft[set] = ''; }}>Clear {set}</button>
			</div>
			{#if names}
				<details>
					<summary>Choose playable {set}</summary>
					<div class="row">
						{#each playableIds[set] as id}
							{#if names[id]}
								<label><input type="checkbox" checked={draft[set].split(',').some(part => part.trim() === id)}
									onchange={() => selectId(set, id, true)} /> {names[id]}</label>
							{/if}
						{/each}
					</div>
				</details>
			{/if}
		{/each}
		{#if fields.length || draft.filters.length}
			{#each draft.filters as filter, i}
				<div class="row">
					<select aria-label={'Column ' + (i + 1)} bind:value={filter.field} onchange={() => { filter.op = 'eq'; }}>
						{#if !fields.includes(filter.field)}<option value={filter.field}>{filter.field}</option>{/if}
						{#each fields as field}<option value={field}>{field}</option>{/each}
					</select>
					<select aria-label={'Comparison ' + (i + 1)} bind:value={filter.op}>
						{#each Object.entries(extra[filter.field] === 'text' ? textOps : numericOps) as [op, name]}
							<option value={op}>{name}</option>
						{/each}
					</select>
					<input aria-label={'Value ' + (i + 1)} bind:value={filter.value} />
					<button type="button" onclick={() => draft.filters.splice(i, 1)}>Remove filter {i + 1}</button>
				</div>
			{/each}
			<button type="button" disabled={!fields.length || draft.filters.length >= 8}
				onclick={() => draft.filters.push({ field: fields[0], op: 'eq', value: '' })}>Add column filter</button>
		{/if}
		<div class="row">
			<button class="primary">Search NPCs</button>
			<button type="button" onclick={() => { draft = npcFromHash({}); void search(); }}>Reset filters</button>
		</div>
	</fieldset>
</form>

{#if error}<p role="alert" class="error">{error}</p>{/if}
{#if busy}<p role="status">Searching NPCs…</p>
{:else if pending}<p class="notice">Results show the previous search. Apply the new filters before paging.</p>{/if}
{#if result && !busy}
	{#if result.total !== undefined && !pending}
		<p>Matching NPCs in {draft.zone} version {draft.version}: {result.total}</p>
	{/if}
	<div class="row">
		<button disabled={locked} aria-label="Sort by Zone name order" aria-pressed={draft.sort === 'zone_name'}
			onclick={() => search(0, 'zone_name')}>Zone name order {draft.sort === 'zone_name' ? (draft.direction === 'asc' ? '↑' : '↓') : ''}</button>
		<span class="muted">Ascending puts NPC names starting with uppercase letters first.</span>
	</div>
	{#if editable}
		<p class="muted">Edit opens the NPC editor, where you can also delete the NPC in a draft.</p>
		<div class="row">
			<button disabled={locked || pending || !result.rows.length} onclick={() => { selection = result!.rows.map(row => row.id); }}>Select page</button>
			<button disabled={locked || !ids.length} onclick={() => { selection = []; }}>Clear selection</button>
			{#if ids.length && !pending}<span>Selected IDs: {ids.join(', ')}</span>{/if}
		</div>
		{#if ids.length && !pending}
			{#key ids.join(',')}<NpcBatch {ids} lock={value => { locked = value; }} />{/key}
		{/if}
	{/if}
	<div class="results">
		<table>
			<thead><tr>
				{#each columns as column}
					<th aria-sort={draft.sort !== column ? 'none' : draft.direction === 'asc' ? 'ascending' : 'descending'}>
						<button disabled={locked} aria-label={'Sort by ' + npcColumns[column]} onclick={() => search(0, column)}>
							{npcColumns[column]}{draft.sort === column ? (draft.direction === 'asc' ? ' ↑' : ' ↓') : ''}
						</button>
					</th>
				{/each}
				<th>Actions</th>
				{#if editable}<th>Select</th>{/if}
			</tr></thead>
			<tbody>
				{#each result.rows as npc (npc.id)}
					{@const key = keyParam({ id: npc.id })}
					<tr>
						{#each columns as column}<td>{display(npc, column)}</td>{/each}
						<td>
							<a href={href('/content/npc_types/row', { key })}>{editable ? 'Edit' : 'View'}</a>
							{#if editable}<a href={href('/content/npc_types/row', { new: 1, like: key })}>Copy</a>{/if}
							{#if details.some(field => npc[field])}
								<details><summary>Details</summary>
									{#each details as field}
										{#if npc[field]}<div>{npcDetails[field]} {npc[field]}</div>{/if}
									{/each}
								</details>
							{/if}
						</td>
						{#if editable}
							<td><input type="checkbox" aria-label={'Select NPC #' + npc.id} disabled={pending || locked}
								value={npc.id} bind:group={selection} /></td>
						{/if}
					</tr>
				{:else}
					<tr><td colspan={editable ? 11 : 10}>No matching NPCs.</td></tr>
				{/each}
			</tbody>
		</table>
	</div>
	<div class="row">
		<button disabled={locked || pending || !offset} onclick={() => search(Math.max(0, offset - size))}>Previous</button>
		Page {Math.floor(offset / size) + 1}
		<button disabled={locked || pending || !result.more} onclick={() => search(offset + size)}>Next</button>
	</div>
{/if}

<style>
	fieldset { min-width: 0; border: none; padding: 0; }
	.results { overflow: auto; max-height: 75vh; }
	.results button, td:last-child { white-space: nowrap; }
	td a { margin-right: .75rem; }
</style>
