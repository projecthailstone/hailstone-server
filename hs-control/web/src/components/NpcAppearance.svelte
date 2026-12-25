<script lang="ts">
	import { onDestroy } from 'svelte';
	import type { RowValues, ColumnDesc, TableDesc } from '../lib/api-types';
	import { loadSprites, type SpriteSheet } from '../lib/modelSprites';
	import { faceLayers, loadFaces, tint, tintFields } from '../lib/npcAppearance';
	import { errorText } from '../lib/format';
	import { raceInventory, raceZones, matchingRaces, type Race } from '../lib/raceInventory';

	let { values, t, editable, inputDisabled, setValue }: {
		values: RowValues; t: TableDesc; editable: boolean;
		inputDisabled: (c: ColumnDesc) => boolean; setValue: (c: ColumnDesc, v: string) => void;
	} = $props();
	const columns = $derived(new Map(t.columns.map(c => [c.name, c])));
	const writable = (name: string) => {
		const c = columns.get(name);
		return !!c && editable && !inputDisabled(c);
	};
	function change(field: string, value: string) {
		if (writable(field)) setValue(columns.get(field)!, value);
	}
	let kind = $state<'face' | 'race' | 'item'>('face');
	let sheet = $state.raw<SpriteSheet>();
	let canvas = $state<HTMLCanvasElement>();
	let error = $state('');
	let loading = $state(false);
	let weapon = $state('d_melee_texture1');
	let generation = 0;
	let inventory = $state.raw(new Map<number, Race>());
	let zone = $state(0);
	let term = $state('');
	let includeGlobal = $state(true);
	let inventoryError = $state('');
	let inventoryRequest = 0;
	const zones = $derived(raceZones(inventory));
	const allowed = $derived(new Set(matchingRaces(inventory, term, zone, includeGlobal)));
	async function loadInventory(file?: File) {
		const ticket = ++inventoryRequest;
		inventory = new Map();
		zone = 0;
		term = inventoryError = '';
		if (!file) return;
		try {
			if (file.size > 8 * 1024 * 1024) throw new Error();
			const text = await file.text();
			if (ticket === inventoryRequest) inventory = raceInventory(JSON.parse(text));
		} catch {
			if (ticket === inventoryRequest) inventoryError = 'Expected race-inventory-map.json up to 8 MiB.';
		}
	}
	function clear() {
		++generation;
		sheet?.bitmap.close();
		sheet = undefined;
		loading = false;
		error = '';
	}
	onDestroy(clear);
	async function load(files: File[]) {
		clear();
		const ticket = generation;
		loading = true;
		try {
			const next = kind === 'face' ? await loadFaces(files) : await loadSprites(kind, files);
			if (generation === ticket) sheet = next;
			else next.bitmap.close();
		} catch (e) { if (ticket === generation) error = errorText(e); }
		finally { if (ticket === generation) loading = false; }
	}
	const layers = $derived(faceLayers(sheet?.frames ?? [], values));
	const spriteName = $derived(kind === 'item' ? 'CTN_' + (values[weapon] ?? '').replace(/^IT/i, '') + '.png' :
		'CTN_' + [values.race, values.gender, values.texture, values.helmtexture].join('_') + '.png');
	const sprite = $derived(sheet?.frames.find(f => f.name === spriteName));
	const models = $derived(sheet?.frames.filter(f => {
		if (kind === 'item') return true;
		const race = f.name.split('_')[1];
		return inventory.size ? allowed.has(Number(race)) : race.includes(term.trim());
	}) ?? []);
	const modelFields = ['race', 'gender', 'texture', 'helmtexture'];
	const color = $derived(tint(values));
	const weapons = ['d_melee_texture1', 'd_melee_texture2', 'ammo_idfile'];
	const hasFrame = $derived(kind === 'face' ? !!layers[0].current : !!sprite);
	$effect(() => {
		const ctx = canvas?.getContext('2d');
		if (!sheet || !ctx) return;
		ctx.clearRect(0, 0, 192, 192);
		if (!hasFrame) return;
		for (const frame of kind === 'face' ? layers.map(l => l.current) : [sprite]) {
			if (!frame) continue;
			const { x, y, width, height } = frame;
			const scale = 192 / Math.max(width, height);
			ctx.drawImage(sheet.bitmap, x, y, width, height, (192 - width * scale) / 2, (192 - height * scale) / 2,
				width * scale, height * scale);
		}
	});
</script>

<details>
	<summary>NPC appearance</summary>
	<div class="row">
		{#each ['race', 'gender', 'size', 'texture', 'helmtexture'] as key}
			{#if columns.has(key)}
				<label>{key} <input aria-label={'Appearance ' + key} size="6" value={values[key] ?? ''} disabled={!writable(key)}
					oninput={e => change(key, e.currentTarget.value)} /></label>
			{/if}
		{/each}
		{#if tintFields.every(k => columns.has(k))}
			<label>Armor tint <input type="color" value={color || '#000000'} disabled={!tintFields.every(writable)}
				oninput={e => {
					const rgb = e.currentTarget.value;
					tintFields.forEach((k, i) => change(k, String(parseInt(rgb.slice(1 + 2*i, 3 + 2*i), 16))));
				}} /></label>
			{color || 'Check RGB values'}
			{#if Number(values.armortint_id)}<span>Review linked tint #{values.armortint_id} too.</span>{/if}
		{/if}
	</div>
	<p>Choose an authorized local sprite sheet and its matching layout. Files stay in this tab. Changes update the form only.</p>
	<div class="row">
		<label>Preview sheet <select bind:value={kind} onchange={clear}>
			<option value="face">Face layers</option><option value="race">Race models</option><option value="item">Equipment</option>
		</select></label>
		{#key kind}
			<label>{kind === 'face' ? 'faces' : kind === 'race' ? 'race-models' : 'objects'} (.css and .png)
				<input aria-label="NPC sprite files" type="file" accept=".css,.png" multiple onchange={e => {
					void load(Array.from(e.currentTarget.files ?? []));
					e.currentTarget.value = '';
				}} />
			</label>
		{/key}
	</div>
	{#if loading}<p>Loading preview…</p>{/if}
	{#if error}<p role="alert" class="error">{error}</p>{/if}
	{#if sheet}
		{#if kind === 'race'}
			<div class="row">
				<label>Local race inventory <input type="file" accept=".json" onchange={e => loadInventory(e.currentTarget.files?.[0])} /></label>
				<label>{inventory.size ? 'Race name, ID or code' : 'Race ID filter'} <input type="search" bind:value={term} /></label>
				{#if inventory.size}
					<label>Model zone <select bind:value={zone}>
						<option value={0}>All zones</option>
						{#each zones as z}<option value={z.id}>{z.label}</option>{/each}
					</select></label>
					<label><input type="checkbox" bind:checked={includeGlobal} /> Include global models</label>
				{/if}
			</div>
			{#if inventoryError}<p role="alert" class="error">{inventoryError}</p>{/if}
			<p>Picking a model sets race, gender, texture and helm together. {models.length} matches.</p>
		{/if}
		<div class="row">
			<canvas bind:this={canvas} width="192" height="192" aria-label="NPC local preview"></canvas>
			{#if kind === 'face'}
				{#each layers as layer}
					{#if layer.available.length}
						<label>{layer.kind}
							<select aria-label={'Appearance ' + layer.kind} value={layer.current?.name ?? ''}
								disabled={!writable(layer.field) || (!!layer.color && !writable(layer.color))}
								onchange={e => {
									const parts = e.currentTarget.value.split('_');
									change(layer.field, parts[3]);
									if (layer.color && parts[4]) change(layer.color, parts[4]);
								}}>
								<option disabled value="">Unavailable</option>
								{#each layer.available as f}<option value={f.name}>{f.name.split('_').slice(3).filter(Boolean).join(' · color ')}</option>{/each}
							</select>
						</label>
					{/if}
				{/each}
			{:else}
				{#if kind === 'item'}
					<label>Slot <select bind:value={weapon}>
						{#each weapons.filter(w => columns.has(w)) as w}<option value={w}>{w}</option>{/each}
					</select></label>
				{/if}
				<label>Model <select value={sprite && models.includes(sprite) ? sprite.name : ''} disabled={kind === 'item' ? !writable(weapon) : !modelFields.every(writable)}
					onchange={e => {
						const parts = e.currentTarget.value.replace('.png', '').split('_');
						if (kind === 'item') change(weapon, (weapon === 'ammo_idfile' ? 'IT' : '') + parts[1]);
						else modelFields.forEach((key, index) => change(key, parts[index + 1]));
					}}>
					<option disabled value="">Unavailable</option>
					{#each models as f}
						<option value={f.name}>{kind === 'race' ? inventory.get(Number(f.name.split('_')[1]))?.name ?? '' : ''} {f.name}</option>
					{/each}
				</select></label>
			{/if}
			<button type="button" onclick={clear}>Release preview</button>
		</div>
		{#if !hasFrame}<p>No matching preview for these values.</p>{/if}
	{/if}
</details>
