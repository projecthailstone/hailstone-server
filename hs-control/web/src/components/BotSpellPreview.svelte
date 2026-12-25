<script lang="ts">
	import { onDestroy } from 'svelte';
	import type { ChangeSet } from '../lib/api-types';
	import { api } from '../lib/state.svelte';
	import { href } from '../lib/router';
	import { keyParam } from '../lib/rowform';
	import { errorText } from '../lib/format';
	import { botLists, botTypes, comparisons, previewBotSpells, botCast, botColumns, botSpellPage,
		loadBotEntries, type BotColumn } from '../lib/botSpells';

	let { list, parent, draft, editable, standalone = false, name = '', nextId = '' }: {
		list: string; parent: string; draft: ChangeSet | null; editable: boolean;
		standalone?:boolean; name?:string; nextId?:string;
	} = $props();
	const path = '/content/bot_spells_entries';
	const lists = $derived(Number(parent) && Number(parent) !== Number(list) ? [list, parent] : [list]);
	let disposed = false;
	onDestroy(() => { disposed = true; });
	const pages = $derived(Promise.all(lists.map(id => loadBotEntries(api,id,() => disposed))));
	let search = $state('');
	let column = $state<BotColumn>('minlevel');
	let descending = $state(false);
	let offset = $state(0);
	const limit = 100;

	function sort(key: BotColumn) {
		descending = column === key && !descending;
		column = key;
		offset = 0;
	}
</script>

<section class="panel">
	<h2>{botLists[list] ?? 'Custom list'} · Bot spells{standalone ? ' · ' + name + ' (#' + list + ')' : ''}</h2>
	<div class="row">
		<a href={href(path, { npc_spells_id: list })}>View bot spells for list #{list}</a>
		{#if lists.length > 1}<a href={href(path, { npc_spells_id: parent })}>Parent entries #{parent}</a>{/if}
		{#if editable}<a href={href(path + '/row', { new: 1, npc_spells_id: list, entry:nextId || undefined })}>{standalone ? 'Add bot spell' : 'Add spell'}</a>{/if}
	</div>
	{#await pages}
		<p>Loading bot spells…</p>
	{:then results}
		{@const all = previewBotSpells(list, parent, results.flat(), draft?.rows ?? [], true)}
		{@const rows = botSpellPage(all,search,column,descending)}
		<p>{all.filter(row => !row.overridden).length} entries{draft ? ' including draft #' + draft.id : ''} before level, bucket and player settings.
			Direct entries override the same spell in the parent.</p>
		{#snippet grid()}
			<div class="row">
				<label>Spell name or ID <input type="search" bind:value={search} oninput={() => offset = 0} /></label>
				<span>{rows.length} matching rows including overrides</span>
			</div>
			<div class="scroll">
				<table aria-label="Bot spell entries">
					<thead><tr><th>Source</th><th>Entry</th>
						{#each Object.entries(botColumns) as [key,label]}
							<th aria-sort={column !== key ? 'none' : descending ? 'descending' : 'ascending'}>
								<button type="button" onclick={() => sort(key as BotColumn)}>{label}</button>
							</th>
						{/each}
					</tr></thead>
					<tbody>
						{#each rows.slice(offset,offset + limit) as row (row.key.id)}
							{@const cast = botCast(row)}
							<tr>
								<td>{row.overridden ? 'Overridden' : row.inherited ? 'Inherited' : 'Direct'}</td>
								<td><a href={href(path + '/row', { key: keyParam(row.key) })}>Entry #{row.key.id}</a> {row.draft ? '(draft)' : ''}</td>
								<td>
									{#if row.spell_name}
										<a href={href('/content/spells_new/row',{key:keyParam({id:row.label!})})}>{row.spell_name} (#{row.label})</a>
									{:else if row.draft}
										<a href={href('/content/spells_new/row',{key:keyParam({id:row.label!})})}>Spell #{row.label}</a>
									{:else}Missing spell #{row.label}{/if}
								</td>
								<td>{botTypes[row.type ?? ''] ?? row.type}</td><td>{cast.mana}</td><td>{row.priority}</td>
								<td>{cast.recast}</td><td>{row.minlevel}</td><td>{row.maxlevel}</td>
								<td>{row.min_hp ?? '—'}</td><td>{row.max_hp === '0' ? 'Any' : row.max_hp ?? '—'}</td>
								<td>{cast.resist}</td><td>{row.bucket_name || '—'}</td><td>{row.bucket_value || '—'}</td>
								<td>{row.bucket_name ? comparisons[Number(row.bucket_comparison)] ?? row.bucket_comparison : '—'}</td>
							</tr>
						{:else}<tr><td colspan="15">No spells.</td></tr>{/each}
					</tbody>
				</table>
			</div>
			{#if rows.length > limit || offset}
				<div class="row">
					<button disabled={!offset} onclick={() => offset -= limit}>Previous spells</button>
					Page {offset / limit + 1} of {Math.ceil(rows.length / limit)}
					<button disabled={offset + limit >= rows.length} onclick={() => offset += limit}>Next spells</button>
				</div>
			{/if}
		{/snippet}
		{#if standalone}
			{@render grid()}
		{:else}
			<details><summary>Preview bot spells</summary>{@render grid()}</details>
		{/if}
	{:catch error}
		<p class="error" role="alert">{errorText(error)}</p>
	{/await}
</section>

<style>
	.scroll { overflow:auto; max-height:34rem; }
	td { min-width:6rem; overflow-wrap:anywhere; }
	td:nth-child(3) { min-width:12rem; }
</style>
