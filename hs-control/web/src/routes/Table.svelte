<script lang="ts">
	import AuraDirectory from '../components/AuraDirectory.svelte';
	import StringDirectory from '../components/StringDirectory.svelte';
	import { lootTables } from '../lib/loot';
	import { taskTables } from '../lib/tasks';
	import { playerTables, templateTables } from '../lib/factions';
	import { evolutionTable, evolutionTypes, stageGoal } from '../lib/evolving';
	import { auraTypes } from '../lib/auras';
	import { botLists, botTypes } from '../lib/botSpells';
	import { describeEntry, skills } from '../lib/recipes';
	import { events, delivery } from '../lib/emotes';
	// One content table (slice M8): search, the descriptor's filters (zone, a column), the result list, a new row.
	import { onDestroy, onMount, untrack } from 'svelte';
	import { api, can, contentTables } from '../lib/state.svelte';
	import { go, href, replace } from '../lib/router';
	import { errorText, keyText } from '../lib/format';
	import { buffNote, keyParam, liveText } from '../lib/rowform';
	import type { ContentItem, TableDesc } from '../lib/api-types';

	let { table, query }: { table: string; query: Record<string, string> } = $props();

	let t = $state<TableDesc | null>(null);
	let items = $state<ContentItem[]>([]);
	let next = $state<string | null>(null);
	let error = $state('');
	let loading = $state(false);
	let disposed = false;
	onDestroy(() => { disposed = true; });
	// the page's first search comes from the URL; changed here after
	let q = $state(untrack(() => query.q ?? ''));
	let zone = $state(untrack(() => query.zone ?? ''));
	let filterColumn = $state(untrack(() => Object.keys(query).find((k) =>
		k !== 'q' && k !== 'zone' && !(table === 'auras' && ['group', 'page'].includes(k))) ?? ''));
	let filterValue = $state(untrack(() => (filterColumn ? query[filterColumn] : '')));

	let paged = $state(false);
	const directory = $derived(!paged && table === 'auras' && Object.keys(query).every(k => ['q', 'group', 'page', 'aura_type'].includes(k)));
	const strings = $derived(table === 'db_str');
	const evolving = $derived(table === evolutionTable);
	let chain = $state(untrack(() => query.item_evo_id ?? ''));
	const bots = $derived(table === 'bot_spells_entries');
	let list = $state(untrack(() => query.npc_spells_id ?? ''));
	let auraType = $state(untrack(() => query.aura_type ?? ''));
	let skill = $state(untrack(() => query.tradeskill ?? ''));
	let group = $state(untrack(() => query.emoteid ?? ''));
	let event = $state(untrack(() => query.event_ ?? ''));
	let type = $state(untrack(() => query.type ?? ''));

	function filters(): Record<string, string> {
		if (bots || evolving) {
			const selected: Record<string, string> = {};
			if (evolving && chain) selected.item_evo_id = chain;
			if (bots && list) selected.npc_spells_id = list;
			if (type) selected.type = type;
			return selected;
		}
		if (table === 'auras' && (!filterColumn || filterColumn === 'aura_type')) return auraType ? { aura_type: auraType } : {};
		if (table === 'tradeskill_recipe') return skill ? { tradeskill: skill } : {};
		if (table !== 'npc_emotes') return filterColumn && filterValue !== '' ? { [filterColumn]: filterValue } : {};
		const result: Record<string, string> = {};
		if (group) result.emoteid = group;
		if (event) result.event_ = event;
		if (type) result.type = type;
		return result;
	}

	const criteria = $derived({ q, zone: t?.zone_column ? zone : undefined, filters: filters() });
	const signature = $derived(JSON.stringify(criteria));
	let applied = $state('');
	const pending = $derived(signature !== applied);
	const selectedSpellList = $derived(table === 'npc_spells_entries' ? criteria.filters.npc_spells_id : undefined);

	async function search(more = false) {
		if (!t || disposed || loading || (more && (pending || !next))) return;
		loading = true;
		const request = criteria;
		const requested = signature;
		try {
			const page = await api.contentSearch(t.name, { ...request, after: more ? next! : undefined });
			if (disposed || requested !== signature) return;
			items = more ? [...items, ...page.items] : page.items;
			next = page.next;
			applied = requested;
			error = '';
			if (!more) replace('/content/' + t.name, { q: request.q, zone: request.zone, ...request.filters });
		} catch (e) {
			if (!disposed && requested === signature) error = errorText(e);
		} finally {
			loading = false;
		}
	}

	onMount(async () => {
		if (table === 'auras' && !can('content.read')) {
			error = 'Requires content.read.';
			return;
		}
		try {
			t = (await contentTables()).find((x) => x.name === table) ?? null;
			if (!t) {
				error = `${table} is not a content table`;
				return;
			}
			if (t.document) {
				error = `${table} holds documents: open one by key from a change set or the quest data editors`;
				return;
			}
			if (!directory && !strings) await search();
		} catch (e) {
			error = errorText(e);
		}
	});

	function submit(e: Event) {
		e.preventDefault();
		void search();
	}

	const rowHref = (it: ContentItem) => href(`/content/${table}/row`, { key: keyParam(it.key) });
</script>

<p><a href="#/content">Content</a> / <span class="mono">{table}</span></p>
<h1 class="mono">{table}</h1>
{#if error}<p class="error" role="alert">{error}</p>{/if}

{#if t}
	<p class="muted">
		{liveText(t)}
		{#if !t.editable}<strong>Read-only:</strong> {t.read_only_why}{/if}
	</p>
	{#if buffNote(t)}<p class="notice">{buffNote(t)}</p>{/if}
	{#if table === 'npc_types' && can('content.read')}
		<p><a href={href('/npc-search', { q })}>NPC search</a> · Filter by level, class, race and body type.</p>
	{/if}
	{#if table === 'merchantlist' && can('content.read')}
		<p><a href={href('/merchants', { id: filterColumn === 'merchantid' ? filterValue : undefined })}>Merchant lists</a> · Search inventory and linked NPCs.</p>
	{/if}
	{#if lootTables.includes(table) && can('content.read')}
		<p><a href={href('/loot', { id: filterColumn === 'loottable_id' ? filterValue : undefined, drop: filterColumn === 'lootdrop_id' ? filterValue : undefined })}>Loot editor</a> · Browse drops, items and linked NPCs.</p>
	{/if}
	{#if ['tradeskill_recipe','tradeskill_recipe_entries'].includes(table) && can('content.read')}
		<p><a href={href('/tradeskills', { skill, id: filterColumn === 'recipe_id' ? filterValue : undefined })}>Tradeskill editor</a> · Review recipes, components and results.</p>
	{/if}
	{#if (bots || table === 'npc_spells') && can('content.read')}
		<p><a href={href('/bot-spell-lists', { id: bots && botLists[list] ? list : undefined })}>Bot spell lists</a> · Browse spells by class.</p>
	{/if}
	{#if (evolving || table === 'items') && can('content.read')}
		<p><a href={href('/evolving-items',{ evoId:evolving ? chain : undefined })}>Evolving items</a> · Browse complete chains.</p>
	{/if}
	{#if taskTables.includes(table) && can('content.read')}
		<p><a href={href('/tasks', { id: filterColumn === 'taskid' ? filterValue : undefined })}>Task editor</a> · Review activities, rewards and timers.</p>
	{/if}
	{#if (playerTables.includes(table) || templateTables.includes(table)) && can('content.read')}
		<p><a href={href('/factions', { mode: playerTables.includes(table) ? 'player' : 'npc' })}>Faction editor</a> · Review standings and assignments.</p>
	{/if}
	{#if ['spawnentry', 'spawn2', 'spawngroup', 'npc_types'].includes(table) && can('content.read')}
		<p><a href="#/spawn-editor">Spawn editor</a> · Browse published groups, NPCs and spawn points.</p>
	{/if}
	{#if (table === 'npc_spells' || table === 'npc_spells_entries') && can('content.read')}
		<p><a href={href('/npc-spell-lists', { id: selectedSpellList })}>NPC spell lists</a> · Preview parent spells and linked NPCs.</p>
	{/if}

	{#if strings}
		<StringDirectory {query} editable={t.editable && can('changes.edit')} />
	{:else if directory}
		<AuraDirectory {query} editable={t.editable && can('changes.edit')} fallback={() => { paged = true; void search(); }} />
	{:else}
	<form class="row panel" onsubmit={submit}>
		<input class="grow" placeholder={evolving ? 'Evolution ID, stage ID, item ID or item name' : table === 'auras' ? 'Aura, spell or NPC name or ID' : bots ? 'Spell name, spell ID, list ID or entry ID' : table === 'alternate_currency' ? 'Currency ID, item ID or item name' : `search ${t.search.join(', ') || 'the key'}`} bind:value={q} aria-label="search" />
		{#if t.zone_column}<input placeholder="zone (short name)" bind:value={zone} aria-label="zone" size="12" />{/if}
		{#if evolving}
			<input aria-label="Evolution ID" placeholder="Evolution ID" inputmode="numeric" pattern="[0-9]+" size="12" bind:value={chain} />
			<select aria-label="Evolution type" bind:value={type}>
				<option value="">All types</option>
				{#each Object.entries(evolutionTypes) as [id, label]}<option value={id}>{label}</option>{/each}
			</select>
		{:else if bots}
			<select aria-label="Bot class" bind:value={list}>
				<option value="">All lists</option>
				{#if list && !botLists[list]}<option value={list}>Custom list #{list}</option>{/if}
				{#each Object.entries(botLists) as [id, name]}<option value={id}>{name} (#{id})</option>{/each}
			</select>
			<select aria-label="Spell type" bind:value={type}>
				<option value="">All types</option>
				{#each Object.entries(botTypes) as [id, name]}<option value={id}>{name}</option>{/each}
			</select>
			{#if list}<a href={href('/content/npc_spells/row', { key: keyParam({ id: list }) })}>Open list header</a>{/if}
		{:else if table === 'auras' && (!filterColumn || filterColumn === 'aura_type')}
			<select aria-label="Aura type filter" bind:value={auraType}>
				<option value="">All aura types</option>
				{#each auraTypes as label, i}<option value={String(i)}>{label}</option>{/each}
			</select>
		{:else if table === 'tradeskill_recipe'}
			<select aria-label="Tradeskill" bind:value={skill}>
				<option value="">All tradeskills</option>
				{#each Object.entries(skills) as [id, label]}<option value={id}>{label}</option>{/each}
			</select>
		{:else if table === 'npc_emotes'}
			<input placeholder="Group ID" aria-label="Group ID" inputmode="numeric" pattern="[0-9]+" size="10" bind:value={group} />
			<select aria-label="Event" bind:value={event}>
				<option value="">All events</option>
				{#each events as label, i (label)}<option value={String(i)}>{label}</option>{/each}
			</select>
			<select aria-label="Delivery" bind:value={type}>
				<option value="">All delivery types</option>
				{#each delivery as label, i (label)}<option value={String(i)}>{label}</option>{/each}
			</select>
		{:else}
			<select bind:value={filterColumn} aria-label="filter column">
				<option value="">no column filter</option>
				{#each t.columns.filter((c) => c.hashed) as c (c.name)}<option value={c.name}>{c.name}</option>{/each}
			</select>
			{#if filterColumn}<input placeholder="= value" bind:value={filterValue} aria-label="filter value" size="10" />{/if}
		{/if}
		<button type="submit" disabled={loading}>Search</button>
		{#if table === 'npc_emotes'}
			<button type="button" disabled={loading} onclick={() => { q = group = event = type = ''; void search(); }}>Reset filters</button>
		{/if}
		{#if t.editable && can('changes.edit')}
			<button type="button" onclick={() => go(`/content/${table}/row`, { new: 1, aura_type: table === 'auras' ? auraType : undefined, npc_spells_id: bots ? list : selectedSpellList, item_evo_id: evolving ? chain : undefined, type: bots || evolving ? type : undefined, emoteid: table === 'npc_emotes' ? group : undefined, tradeskill: table === 'tradeskill_recipe' ? skill : undefined })}>New row</button>
		{/if}
	</form>
	{#if pending && !loading && !error}<p class="muted">Choose Search to apply the new filters.</p>{/if}

	<table>
		<thead>
			<tr>
				<th>Key</th>
				{#if evolving}<th>Evolution ID</th><th>Level</th><th>Item name</th><th>Type</th><th>Goal</th>
				{:else if bots}<th>List</th><th>Spell</th><th>Type</th><th>Levels</th><th>Priority</th>
				{:else if table === 'npc_spells_entries'}<th>List</th><th>Spell</th><th>Levels</th>
				{:else if table === 'auras'}<th>Behavior</th><th>Effect spell</th><th>NPC</th><th>Radius</th>
				{:else if table === 'npc_emotes'}<th>Group</th><th>Event</th><th>Delivery</th>
				{:else if table === 'tradeskill_recipe'}<th>Skill</th><th>Trivial</th><th>Status</th>
				{:else if table === 'tradeskill_recipe_entries'}<th>Recipe</th><th>Role and quantity</th>
				{:else if table === 'alternate_currency'}<th>Item name</th>{/if}
				{#if t.label}<th>{t.label}</th>{/if}
				{#if t.zone_column}<th>{t.zone_column}</th>{/if}
			</tr>
		</thead>
		<tbody>
			{#each items as it (keyParam(it.key))}
				<tr>
					<td>
						<a class="mono" href={rowHref(it)}>{keyText(it.key)}</a>
						{#if table === 'auras' && it.casting_name}<div>{it.casting_name}</div>{/if}
					</td>
					{#if evolving}
						<td><a href={href('/content/' + evolutionTable, { item_evo_id: it.item_evo_id ?? '' })}>{it.item_evo_id}</a></td>
						<td>{it.item_evolve_level}</td><td>{it.item_name ?? 'Unknown item'}</td>
						<td>{evolutionTypes[it.type ?? ''] ?? it.type}</td><td>{stageGoal(it)}</td>
					{:else if table === 'npc_spells_entries'}
						<td><a href={href('/npc-spell-lists', { id: it.npc_spells_id })}>{it.npc_spells_id}</a></td>
						<td>{it.spell_name ?? 'Unknown spell'} #{it.spellid}</td>
						<td>{it.minlevel}–{it.maxlevel}</td>
					{:else if bots}
						<td>{botLists[it.npc_spells_id ?? ''] ?? it.npc_spells_id}</td>
						<td>{it.spell_name ?? 'Unknown spell'}</td>
						<td>{botTypes[it.type ?? ''] ?? it.type}</td>
						<td>{it.minlevel}–{it.maxlevel}</td><td>{it.priority}</td>
					{:else if table === 'auras'}
						<td>{it.aura_type != null ? auraTypes[Number(it.aura_type)] ?? it.aura_type : '—'}</td>
						<td>{it.spell_name ?? 'Unknown spell'} (#{it.spell_id})</td>
						<td>{it.npc_name ?? 'Unknown NPC'} (#{it.npc_type})</td>
						<td>{it.distance} units</td>
					{:else if table === 'npc_emotes'}
						<td>{it.emoteid ?? '—'}</td>
						<td>{it.event_ != null ? events[Number(it.event_)] ?? it.event_ : '—'}</td>
						<td>{it.type != null ? delivery[Number(it.type)] ?? it.type : '—'}</td>
					{:else if table === 'tradeskill_recipe'}
						<td>{skills[it.tradeskill ?? ''] ?? it.tradeskill}</td>
						<td>{it.trivial}</td>
						<td>{it.enabled === '1' ? 'Enabled' : 'Disabled'}{it.quest === '1' ? ' · Quest' : ''}</td>
					{:else if table === 'tradeskill_recipe_entries'}
						<td>{it.recipe_id}</td><td>{describeEntry(it)}</td>
					{:else if table === 'alternate_currency'}
						<td>{it.item_name ?? 'Unknown item'}</td>
					{/if}
					{#if t.label}<td>{it.label ?? ''}</td>{/if}
					{#if t.zone_column}<td class="mono">{it.zone ?? ''}</td>{/if}
				</tr>
			{:else}
				<tr><td colspan={bots || evolving ? 7 : table === 'auras' ? 6 : table === 'npc_emotes' || table === 'tradeskill_recipe' ? 5 : table === 'tradeskill_recipe_entries' ? 4 : 3} class="muted">{loading ? 'Searching...' : 'No rows.'}</td></tr>
			{/each}
		</tbody>
	</table>
	{#if next}<button onclick={() => search(true)} disabled={loading || pending}>More</button>{/if}
	{/if}
{/if}
