<script lang="ts">
	import { onMount } from 'svelte';
	import { gallerySlots } from '../lib/iconGallery';
	import { itemType } from '../lib/itemIcons';
	import { modelGroupQuery, parseModelMap, type ModelGroup, type ModelMap } from '../lib/itemModelGroups';
	import { parseHash, replace } from '../lib/router';

	let { apply }: { apply: (ids: Set<number> | null) => void } = $props();
	const filenames = { slot: 'item-slot-idfile-mapping.json', type: 'item-type-model-mapping.json' };
	let maps = $state.raw<Partial<Record<ModelGroup, ModelMap>>>({});
	let selected = $state.raw({ slot: '', type: '' });
	let reading = $state(false);
	let error = $state('');
	let disposed = false;
	const types = $derived([...maps.type?.keys() ?? []].sort((a, b) => Number(a) - Number(b)));
	const kind = $derived<ModelGroup>(selected.type ? 'type' : 'slot');
	const key = $derived(selected[kind]);

	function filter() {
		apply(key && maps[kind] ? maps[kind].get(key) ?? new Set<number>() : null);
	}

	function restore() {
		const route = parseHash(location.hash);
		if (route.name !== 'asset-viewer') return;
		selected = modelGroupQuery(route.query);
		filter();
	}

	onMount(() => {
		restore();
		window.addEventListener('hashchange', restore);
		return () => {
			disposed = true;
			window.removeEventListener('hashchange', restore);
		};
	});

	function choose(slot = '', type = '') {
		selected = { slot, type };
		replace('/asset-viewer', { ...parseHash(location.hash).query, itemModelSlot: slot, itemModelType: type });
		filter();
	}

	async function load(input: HTMLInputElement, group: ModelGroup) {
		const file = input.files?.[0];
		input.value = '';
		if (!file || reading) return;
		reading = true;
		error = '';
		try {
			if (file.size > 2 * 1024 * 1024) throw new Error();
			const text = await file.text();
			if (disposed) return;
			maps = { ...maps, [group]: parseModelMap(group, JSON.parse(text)) };
			filter();
		} catch {
			error = 'Expected ' + filenames[group] + ' up to 2 MiB with up to 100,000 entries. Previous maps are unchanged.';
		} finally { reading = false; }
	}
</script>

<section aria-label="Local model groups">
	<h3>Local model groups</h3>
	<p class="muted">Optional maps filter the local previews alongside published item filters. Select one group at a time.
		Counts show distinct model IDs in each map. Files stay in this tab.</p>
	<div class="row">
		<label>Slot model map <input type="file" accept=".json" disabled={reading} onchange={e => load(e.currentTarget, 'slot')} /></label>
		<label>Type model map <input type="file" accept=".json" disabled={reading} onchange={e => load(e.currentTarget, 'type')} /></label>
	</div>
	<p class="muted">Use {filenames.slot} for equipment slots and {filenames.type} for item types.</p>
	{#if error}<p role="alert" class="error">{error}</p>{/if}
	<div class="row">
		<label>Model slot
			<select disabled={!maps.slot || reading} value={selected.slot} onchange={e => choose(e.currentTarget.value)}>
				<option value="">All slots</option>
				{#each gallerySlots as slot}
					<option value={String(slot.mask)}>{slot.label} ({maps.slot?.get(String(slot.mask))?.size ?? 0} models)</option>
				{/each}
			</select>
		</label>
		<label>Model type
			<select disabled={!maps.type || reading} value={selected.type} onchange={e => choose('', e.currentTarget.value)}>
				<option value="">All types</option>
				{#if selected.type && !types.includes(selected.type)}
					<option value={selected.type}>{itemType(selected.type)} (0 models)</option>
				{/if}
				{#each types as id}
					<option value={id}>{itemType(id)} ({maps.type?.get(id)?.size} models)</option>
				{/each}
			</select>
		</label>
		<button disabled={reading || !key} onclick={() => choose()}>Reset model group</button>
		<button disabled={reading || !(maps.slot || maps.type || error)} onclick={() => { maps = {}; error = ''; choose(); }}>Clear model maps</button>
	</div>
	{#if key && !maps[kind]}<p class="notice">Load {filenames[kind]} to apply the saved group.</p>{/if}
</section>
