<script lang="ts">
	import { onDestroy, onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { href, replace } from '../lib/router';
	import { errorText } from '../lib/format';
	import { merchantLimit, merchantQuery, validateMerchant, type MerchantPage, type Merchant } from '../lib/merchants';
	import MerchantPreview from '../components/MerchantPreview.svelte';
	import SpawnZonePicker from '../components/SpawnZonePicker.svelte';

	let { query }: { query: Record<string, string> } = $props();
	const empty = { q: '', item: '', zone: '', version: '' };
	let filters = $state({ ...empty });
	let applied = $state({ ...empty });
	let offset = $state(0);
	let page = $state.raw<MerchantPage>();
	let selected = $state.raw<Promise<Merchant>>();
	let active = $state('');
	let loading = $state(false);
	let staging = $state(false);
	let error = $state('');
	let disposed = false;
	const dirty = $derived(JSON.stringify(filters) !== JSON.stringify(applied));
	const locked = $derived(loading || staging);

	function select(id: string) {
		if (staging || disposed) return;
		active = id;
		replace('/merchants', { ...applied, offset, id });
		selected = api.call<Merchant>('GET merchant', { query: { id } }).then(card => validateMerchant(card, id));
	}

	async function load(start = 0, id?: string) {
		if (locked || disposed) return;
		loading = true;
		error = active = '';
		selected = undefined;
		page = undefined;
		try {
			const params = merchantQuery(filters, start);
			const response = await api.call<MerchantPage>('GET merchants', { query: params });
			if (disposed) return;
			const { q, item, zone, version } = params;
			filters = { q, item, zone, version };
			applied = { ...filters };
			offset = start;
			page = response;
			if (id && response.items.some(row => row.id === id)) select(id);
			else {
				if (id) error = 'Selected merchant is unavailable on this page.';
				replace('/merchants', { ...applied, offset: offset || undefined });
			}
		} catch (e) {
			if (!disposed) error = errorText(e);
		} finally { loading = false; }
	}

	onMount(() => {
		filters = { q: query.q ?? (query.offset === undefined ? query.id ?? '' : ''), item: query.item ?? '', zone: query.zone ?? '', version: query.version ?? '' };
		void load(Number(query.offset ?? 0), query.id);
	});
	onDestroy(() => { disposed = true; });
</script>

<a href="#/content/merchantlist">All merchant slots</a>
<h1>Merchant lists</h1>
<fieldset class="panel" disabled={locked}>
	<legend>Published inventory</legend>
	<form class="row" onsubmit={e => { e.preventDefault(); void load(); }}>
		<label>Merchant name or ID <input type="search" bind:value={filters.q} /></label>
		<label>Item name or ID <input type="search" bind:value={filters.item} /></label>
		<label>Merchant zone <input bind:value={filters.zone} placeholder="Short name" /></label>
		<label>Merchant version <input bind:value={filters.version} placeholder="-1 for all" /></label>
		<button class="primary">Search merchants</button>
		<button type="button" onclick={() => { filters = { ...empty }; void load(); }}>Reset filters</button>
	</form>
	<SpawnZonePicker scope="Merchant" pick={zone => { filters.zone = zone.short.toLowerCase(); filters.version = zone.version; }} />
</fieldset>
{#if error}<p role="alert" class="error">{error}</p>{/if}
{#if loading}<p role="status">Loading merchant lists…</p>{/if}
{#if page}
	<div class="row">
		<span>{page.total} published lists. Draft changes are excluded.</span>
		{#if can('changes.edit') && !staging}
			<a href={href('/content/merchantlist/row', { new: 1, merchantid: page.nextId, slot: '1' })}>New merchant</a>
		{/if}
	</div>
	{#if dirty}
		<p role="status">Search to apply the new filters.</p>
	{:else if selected}
		{#await selected}
			<p role="status">Loading inventory…</p>
		{:then card}
			<MerchantPreview {card} lock={value => staging = value} />
		{:catch e}
			<p class="error" role="alert">{errorText(e)}</p>
		{/await}
	{/if}
	<table aria-label="Published merchants">
		<thead><tr><th>Merchant ID</th><th>Slots</th><th>Linked NPCs and zones</th><th>Inventory</th></tr></thead>
		<tbody>
			{#each page.items as row (row.id)}
				<tr>
					<td>{row.id}</td><td>{row.count}</td>
					<td>
						{#each row.npcs as npc}
							<div>{npc.name} (#{npc.id}) · {npc.zones.join(', ') || 'No spawns'}</div>
						{:else}
							No linked NPCs
						{/each}
					</td>
					<td><button disabled={locked || dirty} aria-pressed={active === row.id} onclick={() => select(row.id)}>Preview #{row.id}</button></td>
				</tr>
			{:else}
				<tr><td colspan="4">No matching merchants.</td></tr>
			{/each}
		</tbody>
	</table>
	<div class="row">
		<button disabled={locked || dirty || !offset} onclick={() => load(Math.max(0, offset - merchantLimit))}>Previous merchants</button>
		Page {Math.floor(offset / merchantLimit) + 1}
		<button disabled={locked || dirty || offset + merchantLimit >= page.total} onclick={() => load(offset + merchantLimit)}>Next merchants</button>
	</div>
{/if}
