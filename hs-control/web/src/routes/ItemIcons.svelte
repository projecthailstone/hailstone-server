<script lang="ts">
	import IconGallery from '../components/IconGallery.svelte';
	import { onMount, onDestroy } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { href } from '../lib/router';
	import { keyParam } from '../lib/rowform';
	import { addIcons, closeIcons, IconError, iconSearchProblem, itemType, maxIcons, slots, slotNames, type IconMap } from '../lib/itemIcons';
	import type { IconPage } from '../lib/api-types';

	const read = $derived(can('content.read'));
	const empty = { q: '', type: '', slot: '', icon: '' };
	const pageSize = 50;
	let filters = $state({ ...empty });
	let applied = $state({ ...empty });
	let offset = $state(0);
	let page = $state<IconPage | null>(null);
	let loading = $state(false);
	let error = $state('');
	let localError = $state('');
	let decoding = $state(false);
	let icons = $state.raw<IconMap>(new Map());
	let disposed = false;
	const problem = $derived(iconSearchProblem(filters.q, filters.icon));
	const dirty = $derived(filters.q !== applied.q || filters.type !== applied.type || filters.slot !== applied.slot || filters.icon !== applied.icon);

	onMount(() => { void search(); });
	onDestroy(() => {
		disposed = true;
		closeIcons(icons);
	});

	function draw(node: HTMLCanvasElement, image: ImageBitmap) {
		function paint(bitmap: ImageBitmap) {
			const ctx = node.getContext('2d');
			if (!ctx) return;
			ctx.clearRect(0, 0, node.width, node.height);
			const scale = Math.min(node.width / bitmap.width, node.height / bitmap.height);
			const w = bitmap.width * scale, h = bitmap.height * scale;
			ctx.imageSmoothingEnabled = scale < 1;
			ctx.drawImage(bitmap, (node.width - w) / 2, (node.height - h) / 2, w, h);
		}
		paint(image);
		return { update: paint };
	}

	async function selectFiles(input: HTMLInputElement) {
		if (!read || decoding || !input.files?.length) return;
		const files = Array.from(input.files);
		input.value = '';
		decoding = true;
		localError = '';
		try {
			const next = await addIcons(files, icons, () => disposed);
			if (disposed) { closeIcons(next); return; }
			icons = next;
		} catch (e) {
			localError = e instanceof IconError ? e.message : 'Unable to read the selected icons.';
		} finally { decoding = false; }
	}

	function clearIcons() {
		closeIcons(icons);
		icons = new Map();
		localError = '';
	}

	async function search(criteria = filters, first = 0) {
		if (!read || loading || iconSearchProblem(criteria.q, criteria.icon)) return;
		loading = true;
		page = null;
		error = '';
		offset = first;
		filters = { ...criteria };
		applied = { ...criteria };
		try {
			page = await api.call<IconPage>('GET item-icons', { query: { ...applied, offset: String(offset) } });
		} catch (e) {
			error = errorText(e);
		} finally { loading = false; }
	}
</script>

<h1>Item icons</h1>
{#if read}
	<section class="panel" aria-label="Local icons">
		<h2>Local icons</h2>
		<p>Choose authorized <code>item_N.png</code> images or <code>dragitemN.dds</code> sheets. N is the PNG icon ID or DDS sheet number.
			Images stay in browser memory until you clear them or leave this page. Selecting an icon searches published items by ID.</p>
		<div class="row">
			<label>Local PNG or DDS files <input type="file" multiple accept=".png,.dds,image/png" disabled={decoding} onchange={(e) => selectFiles(e.currentTarget)} /></label>
			<button disabled={decoding || !icons.size} onclick={clearIcons}>Clear icons</button>
		</div>
		<p class="muted">Up to {maxIcons} icons and 32 megapixels total. Use PNGs up to 512 × 512 or DXT5 DDS sheets at 256 × 256 with 36 icons each. Each file can be up to 1 MiB. Select up to 128 MiB per batch.</p>
		{#if decoding}<p role="status">Reading local icons…</p>{/if}
		{#if localError}<p role="alert" class="error">{localError}</p>{/if}
		<IconGallery {icons} {draw} disabled={loading || decoding} selected={applied.icon} choose={id => search({ ...empty, icon: id })} />
	</section>
	<section aria-label="Item uses">
		<h2>Item uses</h2>
		<form class="row" onsubmit={(e) => { e.preventDefault(); void search(); }}>
			<label>Item name or ID <input type="search" disabled={loading} bind:value={filters.q} /></label>
			<label>Slot
				<select disabled={loading} bind:value={filters.slot}>
					<option value="">All slots</option>
					{#each slots as slot, index}<option value={String(index)}>{slot.label}</option>{/each}
				</select>
			</label>
			<label>Item type
				<select disabled={loading} bind:value={filters.type}>
					<option value="">All types</option>
					{#each Array(256) as _, index}<option value={String(index)}>{itemType(String(index))}</option>{/each}
				</select>
			</label>
			<label>Icon ID <input inputmode="numeric" size="10" disabled={loading} bind:value={filters.icon} /></label>
			<button disabled={loading || !!problem}>Search</button>
			<button type="button" disabled={loading} onclick={() => search(empty)}>Reset filters</button>
		</form>
		{#if problem || error}<p role="alert" class="error">{problem || error}</p>{/if}
		{#if loading}
			<p role="status">Searching items…</p>
		{:else if page}
			{#if dirty}<p class="notice">Search to apply changed filters.</p>{/if}
			<table>
				<thead><tr><th>Icon</th><th>Item ID</th><th>Name</th><th>Type</th><th>Slots</th></tr></thead>
				<tbody>
					{#each page.rows as row (row.id)}
						{@const image = icons.get(row.icon)}
						<tr>
							<td>
								{#if image}
									<canvas aria-label={'Icon #' + row.icon} use:draw={image} width="48" height="48"></canvas>
									#{row.icon}
								{:else}
									<span class="muted">Missing icon #{row.icon}</span>
								{/if}
							</td>
							<td><a href={href('/content/items/row', { key: keyParam({ id: row.id }) })}>{row.id}</a></td>
							<td>{row.name}</td><td>{itemType(row.type)}</td><td>{slotNames(row.slots)} ({row.slots})</td>
						</tr>
					{:else}
						<tr><td colspan="5">No matching items.</td></tr>
					{/each}
				</tbody>
			</table>
			<div class="row">
				<button disabled={dirty || !offset} onclick={() => search(applied, offset - pageSize)}>Previous</button>
				Page {offset / pageSize + 1}
				<button disabled={dirty || !page.more} onclick={() => search(applied, offset + pageSize)}>Next</button>
			</div>
		{/if}
	</section>
{:else}
	<p>Content read permission required.</p>
{/if}

<style>
	canvas { display: block; margin: 0 auto .25rem; }
</style>
