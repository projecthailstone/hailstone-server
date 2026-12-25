<script lang="ts">
	import { untrack } from 'svelte';
	import { api, app, can } from '../lib/state.svelte';
	import { href, replace } from '../lib/router';
	import { errorText } from '../lib/format';
	import { keyParam } from '../lib/rowform';
	import { botDirectory, botLists, nextBotEntry, type BotSpellDirectory } from '../lib/botSpells';
	import BotSpellPreview from '../components/BotSpellPreview.svelte';

	let { query }: { query:Record<string,string> } = $props();
	let search = $state(untrack(() => query.q ?? ''));
	let selected = $state(untrack(() => query.id ?? ''));
	let refresh = $state(0);
	const directory = $derived.by(() => {
		const draft = can('changes.read') ? app.draft : null;
		void refresh;
		return Promise.all([api.call<BotSpellDirectory>('GET bot-spell-lists'),draft ? api.changeset(draft) : null]);
	});
	function select(id: string, term = search) {
		selected = id;
		search = term;
		replace('/bot-spell-lists',{id,q:term});
	}
</script>

<a href="#/content">Content</a>
<h1>Bot spell lists</h1>
<div class="row panel">
	<label>Class, list name or ID <input type="search" value={search} oninput={e => select('',e.currentTarget.value)} /></label>
	<button onclick={() => select('','')}>Reset filters</button>
	<button onclick={() => refresh++}>Refresh lists</button>
	<a href="#/content/bot_spells_entries">All bot spell entries</a>
</div>
{#await directory}
	<p role="status">Loading bot spell lists…</p>
{:then [data,draft]}
	{@const rows = botDirectory(data,search)}
	{@const active = rows.find(row => row.id === selected)}
	{#if active}
		{@const header = draft?.rows?.find(r => r.table === 'npc_spells' && r.key.id === active.id)}
		{#if header?.op === 'delete'}
			<p class="notice">The selected draft deletes this list header.</p>
		{:else}
			{#key active.id}
				<BotSpellPreview list={active.id} parent={header?.after?.parent_list ?? active.parent_list}
					name={header?.after?.name ?? active.name} {draft} editable={can('changes.edit')}
					nextId={nextBotEntry(data.nextId,draft?.rows ?? [])} standalone />
			{/key}
		{/if}
	{:else if selected}
		<p class="notice">No matching class list #{selected}.</p>
	{/if}
	<h2>{rows.length} published class lists</h2>
	<p class="muted">Counts include direct entries only. Preview a class to include its parent and the selected draft.</p>
	<table aria-label="Bot classes">
		<thead><tr><th>ID</th><th>Class</th><th>Name</th><th>Spell count</th><th>Details</th></tr></thead>
		<tbody>
			{#each rows as row (row.id)}
				<tr>
					<td>{row.id}</td><td>{botLists[row.id]}</td>
					<td><a href={href('/content/npc_spells/row',{key:keyParam({id:row.id})})}>{row.name || 'Open list header'}</a></td>
					<td>{row.spell_count}</td>
					<td><button aria-pressed={selected === row.id} onclick={() => select(row.id)}>Preview #{row.id}</button></td>
				</tr>
			{:else}<tr><td colspan="5">No matching bot spell lists.</td></tr>{/each}
		</tbody>
	</table>
{:catch error}
	<p role="alert" class="error">{errorText(error)}</p>
{/await}
