<script lang="ts">
	import { onDestroy, onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { replace } from '../lib/router';
	import { spawnId, spawnQuery, spawnRow, verifyGroups, type Selection, type SpawnGroup, type SpawnPage } from '../lib/spawnEditor';
	import SpawnGroupPanel from '../components/SpawnGroupPanel.svelte';
	import SpawnDraft from '../components/SpawnDraft.svelte';
	import SpawnZonePicker from '../components/SpawnZonePicker.svelte';

	let { query }: { query: Record<string, string> } = $props();
	const editable = $derived(can('changes.edit'));
	let q = $state('');
	let zones = $state('');
	let all = $state(false);
	let groupId = $state('');
	let page = $state.raw<SpawnPage>();
	let applied = $state(spawnQuery('', '', false, 0));
	const dirty = $derived(applied.q !== q || applied.zones !== zones || all !== (applied.spawned === '0'));
	let selected = $state<Selection>();
	let groups = $state.raw<SpawnGroup[]>();
	let shown = $state(5);
	let error = $state('');
	let groupError = $state('');
	let busy = $state(false);
	let disposed = false;
	let generation = 0;

	function address() {
		replace('/spawn-editor', { q: applied.q, zones: applied.zones, spawned: applied.spawned === '0' ? '0' : undefined,
			offset: applied.offset || undefined, ...selected });
	}

	function clearSelection() {
		generation++;
		selected = groups = undefined;
		shown = 5;
		groupError = '';
	}

	function addZone(short: string) {
		clearSelection();
		try {
			zones = spawnQuery('', zones.trim() ? zones + ',' + short : short, all, 0).zones;
			error = '';
		} catch (e) { error = errorText(e); }
	}

	async function inspect(selection: Selection) {
		if (busy || disposed) return;
		clearSelection();
		const ticket = generation;
		if (!spawnId('group' in selection ? selection.group : selection.npc)) {
			groupError = 'Enter an ID from 1 to 2147483647 without leading zeros.';
			return;
		}
		selected = selection;
		groupId = 'group' in selection ? selection.group : '';
		address();
		try {
			const result = await api.call<{ items: SpawnGroup[] }>('GET spawn-groups', { query: selection });
			if (!disposed && ticket === generation) groups = verifyGroups(selection, result.items);
		} catch (e) {
			if (!disposed && ticket === generation) groupError = errorText(e);
		}
	}

	async function search(offset = 0) {
		if (busy || disposed) return;
		clearSelection();
		page = undefined;
		busy = true;
		error = groupId = '';
		try {
			const params = spawnQuery(q, zones, all, offset);
			const result = await api.call<SpawnPage>('GET spawn-npcs', { query: params });
			if (disposed) return;
			applied = params;
			q = params.q;
			zones = params.zones;
			page = result;
			address();
		} catch (e) {
			if (!disposed) error = errorText(e);
		} finally { busy = false; }
	}

	onMount(async () => {
		q = query.q ?? '';
		zones = query.zones ?? '';
		all = query.spawned === '0';
		await search(Number(query.offset ?? 0));
		if (query.group) await inspect({ group: query.group });
		else if (query.npc) await inspect({ npc: query.npc });
	});
	onDestroy(() => { disposed = true; generation++; });
</script>

<a href="#/content/spawngroup">Groups</a> · <a href="#/content/spawnentry">Entries</a> · <a href="#/content/spawn2">Spawn points</a>
<h1>Spawn editor</h1>
{#if editable}<SpawnDraft />{/if}
<p>Published records only. Drafts and runtime overrides are excluded.
	{#if editable}Open a row to edit or delete it in a draft. Save a new group before adding its entries and points.{/if}</p>
<form class="panel" onsubmit={e => { e.preventDefault(); void search(); }} oninput={clearSelection}>
	<div class="row">
		<label>NPC name or ID <input type="search" disabled={busy} bind:value={q} /></label>
		<label>Zone short names <input placeholder="east,west" disabled={busy} bind:value={zones} /></label>
		<label><input type="checkbox" disabled={busy} bind:checked={all} /> Include unassigned NPCs</label>
		<button disabled={busy}>Search NPCs</button>
		<button type="button" disabled={busy} onclick={() => { q = zones = ''; all = false; void search(); }}>Reset filters</button>
	</div>
	<p class="muted">A match in any listed zone and version includes the NPC’s full set of groups and zones. Clear zones to include NPCs without spawn points.</p>
</form>
{#if !busy}
	<SpawnZonePicker scope="Filter" pick={zone => addZone(zone.short)} />
{/if}
<form class="row" onsubmit={e => { e.preventDefault(); void inspect({ group: groupId.trim() }); }}>
	<label>Group ID <input inputmode="numeric" bind:value={groupId} oninput={clearSelection} disabled={busy} /></label>
	<button disabled={busy || !groupId.trim()}>Open group</button>
	{#if editable}<a href="#/content/spawngroup/row?new=1">New group</a>{/if}
</form>
{#if error}<p role="alert" class="error">{error}</p>{/if}
{#if groupError}<p role="alert" class="error">{groupError}</p>{/if}
{#if selected}
	<h2>{'npc' in selected ? 'Groups for NPC #' + selected.npc : 'Group #' + selected.group}</h2>
	{#if groups}
		{#each groups.slice(0, shown) as card (card.group.id)}
			<SpawnGroupPanel {card} {editable} />
		{:else}
			<p>No published groups found.</p>
		{/each}
		{#if shown < groups.length}
			<button onclick={() => shown += 5}>More groups</button> {shown} of {groups.length} groups shown
		{/if}
	{:else if !groupError}
		<p role="status">Loading groups…</p>
	{/if}
{/if}
{#if busy}<p role="status">Loading NPCs…</p>{/if}
{#if page}
	<h2>NPCs ({page.total})</h2>
	{#if dirty}<p class="notice">Search to apply the new filters.</p>{/if}
	<table>
		<thead><tr><th>NPC</th><th>Level</th><th>Race</th><th>Class</th><th>Groups</th><th>Zones</th><th>Inspect</th></tr></thead>
		<tbody>
			{#each page.items as npc (npc.id)}
				<tr>
					<td><a href={spawnRow('npc_types', { id: npc.id })}>#{npc.id} {npc.name}</a></td>
					<td>{npc.level}</td><td>{npc.race}</td><td>{npc.class}</td>
					<td>{npc.groups.join(', ') || 'Unassigned'}</td><td>{npc.zones.join(', ') || 'No spawn zones'}</td>
					<td><button disabled={dirty} onclick={() => inspect({ npc: npc.id })}>Inspect NPC #{npc.id}</button></td>
				</tr>
			{:else}
				<tr><td colspan="7">No matching NPCs.</td></tr>
			{/each}
		</tbody>
	</table>
	<div class="row">
		<button disabled={dirty || !applied.offset} onclick={() => search(Math.max(0, applied.offset - 25))}>Previous NPCs</button>
		Page {Math.floor(applied.offset / 25) + 1}
		<button disabled={dirty || applied.offset + 25 >= page.total} onclick={() => search(applied.offset + 25)}>Next NPCs</button>
	</div>
{/if}
