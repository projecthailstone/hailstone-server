<script lang="ts">
	import { matchingRaces, modelLocation, raceZones, type Race } from '../lib/raceInventory';
	import type { Preview } from '../lib/assetViewer';
	import { tick } from 'svelte';

	let { inventory, rows, filters = $bindable(), changed, open, paint }: {
		inventory: Map<number, Race>;
		rows: Preview[];
		filters: { raceSearch: string; zoneSearch: number; global: string; race?: number };
		changed: () => void;
		open: (row: Preview) => void;
		paint: (canvas: HTMLCanvasElement, row: Preview) => { destroy(): void };
	} = $props();

	const zones = $derived(raceZones(inventory));
	const zone = $derived(filters.zoneSearch);
	const ids = $derived(matchingRaces(inventory, filters.raceSearch, zone, filters.global !== '0'));
	const selected = $derived(filters.race !== undefined && ids.includes(filters.race) ? filters.race : ids[0]);
	const race = $derived(inventory.get(selected));
	const variants = $derived(rows.filter(row => row.id === selected));
	let limit = $state(60);
	const visible = $derived(Math.max(limit, ids.indexOf(selected) + 1));
	let inspector = $state<HTMLElement>();
	let images = $state(6);
	let copied = $state('');
	let manual = $state('');
	let field = $state<HTMLInputElement>();
	let request = 0;

	function update(patch: Partial<typeof filters>) {
		limit = patch.race === undefined ? 60 : visible;
		Object.assign(filters, patch);
		filters.race = selected;
		images = 6;
		request++;
		copied = manual = '';
		changed();
		if (patch.race !== undefined && matchMedia('(max-width:700px)').matches) {
			void tick().then(() => inspector?.scrollIntoView({ block: 'start' }));
		}
	}

	async function copy(value: string) {
		const token = ++request;
		copied = manual = '';
		try {
			await navigator.clipboard.writeText(value);
			if (token === request) copied = value;
		} catch {
			if (token !== request) return;
			manual = value;
			await tick();
			if (token === request) field?.select();
		}
	}
</script>

<section aria-label="Race directory">
	<h2>Race directory</h2>
	<div class="row">
		<label>Search races <input type="search" maxlength="100" value={filters.raceSearch}
			oninput={e => update({ raceSearch: e.currentTarget.value })} /></label>
		<label>Filter by zone
			<select value={zone} onchange={e => update({ zoneSearch: Number(e.currentTarget.value) })}>
				<option value={0}>All zones</option>
				{#if zone && !zones.some(z => z.id === zone)}<option value={zone}>Unknown zone #{zone}</option>{/if}
				{#each zones as z}<option value={z.id}>{z.label} ({z.count})</option>{/each}
			</select>
		</label>
		<label><input type="checkbox" disabled={!zone} checked={filters.global !== '0'}
			onchange={e => update({ global: e.currentTarget.checked ? '' : '0' })} /> Include global models</label>
		<button onclick={() => update({ raceSearch: '', zoneSearch: 0, global: '', race: undefined })}>Reset race filters</button>
	</div>
	<p aria-live="polite">{ids.length} matching races</p>
	<div class="directory">
		<div class="results">
			{#each ids.slice(0, visible) as id (id)}
				<button aria-pressed={selected === id} aria-label={'Inspect race #' + id}
					onclick={() => update({ race: id })}>#{id} {inventory.get(id)?.name}</button>
			{/each}
			{#if visible < ids.length}
				<button onclick={() => limit = visible + 60}>Load more races</button>
			{/if}
		</div>
		{#if race}
			<section aria-label="Race details" bind:this={inspector}>
				<h3>#{selected} {race.name} {race.playable ? '· Playable' : ''}</h3>
				<div class="row">
					<button onclick={() => copy(String(selected))}>Copy race ID</button>
					{#each race.models as m}
						<button onclick={() => copy(m.code)}>Copy {m.gender} · {m.code}</button>
					{/each}
				</div>
				{#if manual}<label>Copy manually <input readonly bind:this={field} value={manual} /></label>{/if}
				<span role="status">{copied ? 'Copied ' + copied : ''}</span>
				<div class="row">
					{#each variants.slice(0, images) as row (row)}
						<button onclick={() => open(row)}>
							<canvas use:paint={row} width="120" height="96"></canvas>
							<span>Cannot decode PNG</span>{row.label}
						</button>
					{:else}<p class="muted">No local appearances loaded for this race.</p>{/each}
					{#if variants.length > images}<button onclick={() => images += 12}>More appearances ({variants.length - images})</button>{/if}
				</div>
				{#each race.sources as source}
					{#if !zone || (source.global && filters.global !== '0') || source.zones.some(z => z.id === zone)}
						<h4>{source.archive} {source.global ? '· Global' : ''}</h4>
						<div class="row">
							{#each source.models as m}
								{@const location = modelLocation(m.code, source.archive)}
								<button onclick={() => copy(location)}>Copy {m.gender} location · {location}</button>
							{/each}
							{#each source.zones as z}
								<button aria-pressed={z.id === zone} onclick={() => update({ zoneSearch: z.id, raceSearch: '' })}>{z.kind} · {z.label}</button>
							{/each}
						</div>
					{/if}
				{/each}
			</section>
		{/if}
	</div>
</section>

<style>
	.directory { display:grid; grid-template-columns:minmax(12rem, 28%) minmax(0, 1fr); gap:1rem; margin-bottom:1rem }
	.results, .directory section { max-height:32rem; overflow:auto; overflow-wrap:anywhere }
	.results button { display:block; width:100%; text-align:left }
	.results button[aria-pressed=true] { outline:2px solid currentColor; outline-offset:-3px }
	select { max-width:min(24rem, 72vw) }
	canvas { display:block; margin:auto }
	canvas:not([data-failed]) + span, canvas:global([data-failed]) { display:none }
	@media (max-width:700px) {
		.directory { grid-template-columns:1fr }
		.results { max-height:10rem }
	}
</style>
