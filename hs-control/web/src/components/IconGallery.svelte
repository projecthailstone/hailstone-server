<script lang="ts">
	import { onDestroy, onMount, untrack } from 'svelte';
	import { api, app } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { replace } from '../lib/router';
	import { iconSearchProblem, itemType, type IconMap } from '../lib/itemIcons';
	import { iconCatalog, galleryFilter, gallerySlots, groupIcons, parseIconMap, type GroupKind, type IconGroups,
		type IndexRow, type GalleryFilter } from '../lib/iconGallery';

	let { icons, disabled, selected, draw, choose }: {
		icons: IconMap; disabled: boolean; selected: string; choose: (id: string) => void;
		draw: (node: HTMLCanvasElement, image: ImageBitmap) => { update: (image: ImageBitmap) => void };
	} = $props();

	let filter = $state.raw(galleryFilter({}));
	let published = $state.raw(groupIcons([]));
	let maps = $state.raw<Partial<Record<GroupKind, IconGroups>>>({});
	let catalog = $state.raw<string[] | null>(null);
	let byName = $state.raw(new Set<string>());
	let start = $state(0);
	let indexError = $state('');
	let indexing = $state(true);
	let nameError = $state('');
	let mapError = $state('');
	let reading = $state(false);
	let searching = $state(false);
	let disposed = false;
	let version = 0;
	let timer: ReturnType<typeof setTimeout>;
	const size = 50;
	const slotIds = $derived(maps.slot ?? published.slot);
	const typeIds = $derived(maps.type ?? published.type);
	const visible = $derived.by(() => {
		const { search, iconSlot, iconItemType } = filter;
		const ids = catalog ?? [...icons.keys()];
		if (!search && !iconSlot && !iconItemType) return ids;
		const allowed = search ? byName : iconSlot ? slotIds.get(iconSlot) : typeIds.get(iconItemType);
		return ids.filter(id => allowed?.has(id));
	});
	const page = $derived(visible.slice(start, start + size));

	async function index(q: string) {
		const data = await api.call<{ rows: IndexRow[]; more?: boolean }>('GET item-icon-index', { query: { q } });
		if (data.more) throw new Error('Too many results. Narrow the item search.');
		return data.rows;
	}

	onMount(() => {
		void index('').then(rows => {
			if (!disposed) published = groupIcons(rows);
		}).catch(e => { if (!disposed) indexError = errorText(e); })
			.finally(() => { if (!disposed) indexing = false; });
	});
	onDestroy(() => {
		disposed = true;
		version++;
		clearTimeout(timer);
	});

	$effect(() => {
		const query = app.route.query;
		untrack(() => update(galleryFilter(query), false));
	});
	$effect(() => {
		if (!icons.size) start = 0;
	});

	function update(next: Partial<GalleryFilter>, edit = true) {
		clearTimeout(timer);
		const request = ++version;
		start = 0;
		filter = galleryFilter(next);
		const q = filter.search;
		byName = new Set();
		nameError = iconSearchProblem(q, '');
		searching = false;
		if (nameError) {
			if (edit) replace('/item-icons');
			return;
		}
		if (edit) replace('/item-icons', filter);
		if (!q) return;
		searching = true;
		timer = setTimeout(async () => {
			try {
				const rows = await index(q);
				if (request === version) byName = new Set(rows.map(row => row.icon));
			} catch (e) {
				if (request === version) nameError = errorText(e);
			} finally { if (request === version) searching = false; }
		}, edit ? 600 : 0);
	}

	async function loadMap(input: HTMLInputElement, kind: GroupKind | 'catalog') {
		const file = input.files?.[0];
		input.value = '';
		if (!file || reading) return;
		mapError = '';
		reading = true;
		try {
			if (file.size > 2 * 1024 * 1024) throw new Error();
			const text = await file.text();
			if (disposed) return;
			if (kind === 'catalog') catalog = iconCatalog(JSON.parse(text));
			else maps = { ...maps, [kind]: parseIconMap(kind, JSON.parse(text)) };
			start = 0;
		} catch {
			mapError = kind === 'catalog' ? 'Expected item-icons-map.json up to 2 MiB. Previous catalog unchanged.' : 'Expected item-' + kind + '-icon-mapping.json up to 2 MiB. Previous maps are unchanged.';
		} finally { reading = false; }
	}
</script>

<div class="row">
	<label>Find icons by item <input type="search" value={filter.search} oninput={e => update({ search: e.currentTarget.value })} /></label>
	<label>Gallery slot
		<select value={filter.iconSlot} onchange={e => update({ iconSlot: e.currentTarget.value })}>
			<option value="">All slots</option>
			{#each gallerySlots as slot}
				<option value={String(slot.mask)}>{slot.label} ({slotIds.get(String(slot.mask))?.size ?? 0} icons)</option>
			{/each}
		</select>
	</label>
	<label>Gallery type
		<select value={filter.iconItemType} onchange={e => update({ iconItemType: e.currentTarget.value })}>
			<option value="">All types</option>
			{#each Array(256) as _, i}
				<option value={String(i)}>{itemType(String(i))} ({typeIds.get(String(i))?.size ?? 0} icons)</option>
			{/each}
		</select>
	</label>
	<button onclick={() => update({})}>Reset gallery</button>
</div>
<p class="muted">Choose one gallery filter. Counts show distinct icon IDs in the index. {#if catalog}Showing {catalog.length} beta catalog IDs. Missing local artwork is labeled.{:else}Only loaded images appear below.{/if}
	Slots use {maps.slot ? 'the local slot map' : 'published items'}. Types use {maps.type ? 'the local type map' : 'published items'}.</p>
<details>
	<summary>Optional local icon maps</summary>
	<p>Choose item-slot-icon-mapping.json or item-type-icon-mapping.json to override the corresponding index locally. Choose item-icons-map.json for beta catalog IDs through 10000, including missing artwork. Item searches still use published names and IDs.</p>
	<div class="row">
		<label>Beta icon catalog <input type="file" accept=".json" disabled={reading} onchange={e => loadMap(e.currentTarget, 'catalog')} /></label>
		<label>Slot icon map <input type="file" accept=".json" disabled={reading} onchange={e => loadMap(e.currentTarget, 'slot')} /></label>
		<label>Type icon map <input type="file" accept=".json" disabled={reading} onchange={e => loadMap(e.currentTarget, 'type')} /></label>
		<button disabled={reading || !(maps.slot || maps.type || catalog || mapError)} onclick={() => { maps = {}; catalog = null; start = 0; mapError = ''; }}>Clear maps</button>
	</div>
	{#if mapError}<p role="alert" class="error">{mapError}</p>{/if}
</details>
{#if indexError}<p role="alert" class="error">Published icon index unavailable. {indexError}</p>{/if}
{#if nameError}
	<p role="alert" class="error">{nameError}</p>
{:else if searching}
	<p role="status">Finding icons…</p>
{:else if indexing && ((filter.iconSlot && !maps.slot) || (filter.iconItemType && !maps.type))}
	<p role="status">Loading icon index…</p>
{:else if icons.size || catalog}
	{#if visible.length}
		<div class="grid">
			{#each page as id (id)}
				<button {disabled} aria-label={'Icon #' + id} aria-pressed={selected === id} onclick={() => choose(id)}>
					{#if icons.has(id)}
						<canvas use:draw={icons.get(id)!} width="48" height="48" aria-hidden="true"></canvas>
					{:else}
						<span class="muted">No artwork</span>
					{/if}
					#{id}
				</button>
			{/each}
		</div>
		<div class="row">
			<button disabled={!start} onclick={() => start -= size}>Previous icons</button>
			{start + 1}–{start + page.length} of {visible.length} {catalog ? 'catalog IDs' : 'local icons'}
			<button disabled={start + size >= visible.length} onclick={() => start += size}>Next icons</button>
		</div>
	{:else}
		<p>{catalog ? 'No matching catalog IDs.' : 'No matching local icons.'}</p>
	{/if}
{/if}

<style>
	.grid { display: grid; grid-template-columns: repeat(auto-fill, minmax(7rem, 1fr)); gap: .5rem; margin-block: 1rem; }
	.grid button { padding: .35rem; }
	canvas { display: block; margin: 0 auto .25rem; }
	button[aria-pressed="true"] { border-color: var(--accent); color: var(--accent); font-weight: bold; }
</style>
