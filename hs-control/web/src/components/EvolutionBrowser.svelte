<script lang="ts">
	import { onDestroy, untrack } from 'svelte';
	import { api, app, can } from '../lib/state.svelte';
	import { href, replace } from '../lib/router';
	import { keyParam } from '../lib/rowform';
	import { errorText } from '../lib/format';
	import { draftItemNames, evolutionGroups, evolutionTable, evolutionTypes, loadEvolutionRows, matchingChains, stageSeed,
		stageSubtype, type Catalog, type EvolutionGroup } from '../lib/evolving';

	let { query = {}, pick }: { query?:Record<string,string>; pick?:(id:string) => void } = $props();
	const path = '/content/' + evolutionTable + '/row';
	const limit = 25;
	let search = $state(untrack(() => query.q ?? ''));
	let type = $state(untrack(() => query.type ?? ''));
	let selected = $state(untrack(() => query.evoId ?? ''));
	let offset = $state(0);
	let refresh = $state(0);
	let disposed = false;
	onDestroy(() => { disposed = true; });

	async function names(kind:string):Promise<Catalog | undefined> {
		try {
			const result = await api.call<{options:{id:string;name:string}[]}>('GET evolution-options',{query:{kind}});
			return new Map(result.options.map(option => [option.id,option.name]));
		} catch { return undefined; }
	}
	async function load(ticket:number, draftId:number | null) {
		const stopped = () => disposed || ticket !== refresh || draftId !== currentDraft;
		const [published,draft] = await Promise.all([
			loadEvolutionRows(api,stopped),
			draftId ? api.changeset(draftId) : null,
		]);
		const changes = draft?.rows ?? [];
		const extraNames = await draftItemNames(api,published,changes,stopped);
		const data = evolutionGroups(published,changes,extraNames);
		const needed = (type:string) => !stopped() && !pick && data.groups.some(group => group.types.includes(type));
		const [race,zone] = await Promise.all([needed('3') ? names('race') : null,needed('4') ? names('zone') : null]);
		return { ...data, race, zone, draftId };
	}
	const currentDraft = $derived(can('changes.read') ? app.draft : null);
	const directory = $derived(load(refresh,currentDraft));
	function select(id:string, q = search, category = type) {
		search = q;
		type = category;
		selected = id;
		if (!id) offset = 0;
		if (!pick) replace('/evolving-items',{evoId:id,q,type:category});
	}
</script>

{#snippet detail(group:EvolutionGroup, id:string, race:Catalog | undefined | null, zone:Catalog | undefined | null)}
	{@const last = group.stages.at(-1)}
	<section aria-label="Evolution details" class="panel">
		<h2>Evolution #{group.id}</h2>
		<p>Each linked item needs evoitem = 1, the same evoid and evomax, and a matching evolvinglevel.
			Save all linked item changes in the same draft. Reboot affected zones after publication.</p>
		{#if group.stages.some((stage,i) => Number(stage.item_evolve_level) !== i + 1)}
			<p class="warn">This chain has missing or duplicate levels.</p>
		{/if}
		{#if (group.types.includes('3') && !race) || (group.types.includes('4') && !zone)}
			<p class="notice">Some names are unavailable. The stored IDs are shown. Refresh chains to retry.</p>
		{/if}
		<div class="row">
			<a href={href('/content/' + evolutionTable,{item_evo_id:group.id})}>Browse chain #{group.id}</a>
			{#if can('changes.edit') && Number(last?.item_evolve_level) < 127}
				<a href={href(path,stageSeed(id,group.id,last))}>Add level</a>
			{/if}
		</div>
		<table aria-label="Evolution stages">
			<thead><tr><th>Level</th><th>Item</th><th>Type</th><th>Subtype</th><th>Required amount</th></tr></thead>
			<tbody>
				{#each group.stages as row (row.key.id)}
					{@const item = row.label ?? row.item_id}
					<tr>
						<td><a href={href(path,{key:keyParam(row.key)})}>Level {row.item_evolve_level}</a> {row.draft ? '(draft)' : ''}</td>
						<td><a href={href('/content/items/row',{key:keyParam({id:item!})})}>{row.item_name || 'Item'} (#{item})</a></td>
						<td>{evolutionTypes[row.type ?? ''] ?? row.type}</td>
						<td>{stageSubtype(row,(row.type === '3' ? race : zone) ?? undefined)}</td>
						<td>{row.required_amount}{row.required_amount === '0' ? ' (disabled)' : ''}</td>
					</tr>
				{/each}
			</tbody>
		</table>
	</section>
{/snippet}

<section aria-label="Evolution chains">
	<div class="row">
		<label>Evolution or item <input type="search" value={search} oninput={e => select('',e.currentTarget.value)} /></label>
		<label>Evolution type
			<select aria-label="Evolution type" value={type} onchange={e => select('',search,e.currentTarget.value)}>
				<option value="">All types</option>
				{#each Object.entries(evolutionTypes) as [key,label]}<option value={key}>{label}</option>{/each}
			</select>
		</label>
		<button type="button" onclick={() => select('','','')}>Reset filters</button>
		<button type="button" onclick={() => { offset = 0; refresh++; }}>Refresh chains</button>
	</div>
	{#await directory}
		<p role="status">Loading chains…</p>
	{:then data}
		{@const groups = matchingChains(data.groups,search,type)}
		{@const current = selected ? groups.find(group => group.id === selected) : groups[0]}
		<p>{groups.length} chains · Published stages{data.draftId ? ' with draft #' + data.draftId : ''}</p>
		{#if !pick}
			{#if can('changes.edit')}
				<a href={href(path,stageSeed(data.nextId,data.nextChain))}>New evolution</a>
				<span class="muted">Suggested IDs are unreserved.</span>
			{/if}
			{#if current}
				{@render detail(current,data.nextId,data.race,data.zone)}
			{:else if selected}
				<p class="notice">Chain #{selected} is unavailable or filtered out.</p>
			{/if}
		{/if}
		<table aria-label="Grouped evolutions">
			<thead><tr><th>Evolution ID</th><th>Levels</th><th>Items</th><th>Types</th><th>Action</th></tr></thead>
			<tbody>
				{#each groups.slice(offset,offset+limit) as group (group.id)}
					<tr>
						<td>{group.id}</td><td>{group.stages.length}</td><td>{group.summary}</td>
						<td>{group.types.map(id => evolutionTypes[id] ?? id).join(', ')}</td>
						<td>
							{#if pick}
								<button type="button" onclick={() => pick?.(group.id)}>Use chain #{group.id}</button>
							{:else}
								<button type="button" aria-pressed={current?.id === group.id} onclick={() => select(group.id)}>Preview #{group.id}</button>
							{/if}
						</td>
					</tr>
				{:else}<tr><td colspan="5">No matching chains.</td></tr>{/each}
			</tbody>
		</table>
		<div class="row">
			<button type="button" disabled={!offset} onclick={() => offset = Math.max(0,offset-limit)}>Previous chains</button>
			<button type="button" disabled={offset + limit >= groups.length} onclick={() => offset += limit}>Next chains</button>
		</div>
	{:catch error}
		<p class="error" role="alert">{errorText(error)}</p>
	{/await}
</section>
