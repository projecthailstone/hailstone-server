<script lang="ts">
	import { spellNames } from '../lib/spellNames';
	import { api, app } from '../lib/state.svelte';
	import { parseHash, replace } from '../lib/router';
	import RaceBrowser from '../components/RaceBrowser.svelte';
	import ItemModelGroups from '../components/ItemModelGroups.svelte';
	import ClipPreview from '../components/ClipPreview.svelte';
	import { clipBlob, clipSettings, isNimbus, matchesClip, previewStart } from '../lib/clipViewer';
	import { iconSearchProblem, itemType, slots } from '../lib/itemIcons';
	import { errorText } from '../lib/format';
	import { raceAliases, withAliases, raceInventory, scopeInventory, type Availability, type Race } from '../lib/raceInventory';
	import { onDestroy, untrack } from 'svelte';
	import { loadSprites } from '../lib/modelSprites';
	import { decodePreview, indexPreviews, type Kind, type Preview } from '../lib/assetViewer';

	const kinds: Record<Kind, string> = {
		item: 'Item models', race: 'Race models', spell: 'Spell animations',
		player: 'Player animations', emitter: 'Emitters'
	};
	let kind = $state<Kind>('item');
	let pictures = $derived(kind === 'item' || kind === 'race');
	let rows = $state.raw<Preview[]>([]);
	let names = $state.raw(new Map<number, string>());
	let rawInventory = $state.raw(new Map<number, Race>());
	let aliases = $state.raw(new Map<number, string>());
	const inventory = $derived(withAliases(rawInventory, aliases));
	let aliasRequest = 0;
	let aliasError = $state('');
	let groupIds = $state.raw<Set<number> | null>(null);
	function raceSettings(q: Record<string, string>) {
		return {
			raceSearch: (q.raceSearch ?? '').slice(0, 100),
			zoneSearch: /^\d{1,9}$/.test(q.zoneSearch) ? Number(q.zoneSearch) : 0,
			global: q.global === '0' ? '0' : '',
			race: /^\d{1,9}$/.test(q.race) ? Number(q.race) : undefined
		};
	}
	let filters = $state(raceSettings({}));
	let availability = $state<Availability>('');
	const races = $derived(scopeInventory(inventory, availability));
	let skipped = $state(0);
	let query = $state('');
	let nimbus = $state(false);
	let start = $state(0);
	let playing = $state(true);
	let offset = $state(0);
	let error = $state('');
	let selected = $state.raw<Preview | null>(null);
	let clip = $state('');
	let dialog: HTMLDialogElement;
	let generation = 0;
	let sheet: ImageBitmap | undefined;
	let spriteRequest = 0;
	let readingSprites = $state(false);
	function releaseSheet() {
		spriteRequest++;
		readingSprites = false;
		sheet?.close();
		sheet = undefined;
	}
	let mapping = 0;
	const pageSize = 12;
	let modelIds = $state.raw<Set<number> | null>(null);
	let modelSearch = $state({ q: '', type: '', slot: '' });
	let busy = $state(false);
	let modelError = $state('');
	let searchRequest = 0;
	const problem = $derived(iconSearchProblem(modelSearch.q, ''));

	$effect(() => {
		const settings = clipSettings(app.route.query);
		const directory = raceSettings(app.route.query);
		const saved = app.route.query.search?.slice(0, 80) ?? '';
		untrack(() => {
			if (settings.kind !== kind) {
				clear();
				playing = !matchMedia('(prefers-reduced-motion: reduce)').matches;
			} else if (selected) close();
			kind = settings.kind;
			if (kind === 'item') {
				resetModels();
				modelSearch = { q: saved, type: '', slot: '' };
			}
			filters = directory;
			query = settings.query;
			nimbus = settings.nimbus;
			start = settings.start;
			offset = 0;
		});
	});

	function updateAddress() {
		replace('/asset-viewer', kind === 'item' ? {} : {
			...(kind === 'race' ? { ...filters, zoneSearch: filters.zoneSearch || undefined } : {}),
			kind, q: query, nimbus: nimbus ? 'true' : '',
			startVideoTime: kind === 'spell' ? start : undefined,
		});
	}

	function changeKind(value: Kind) {
		clear();
		kind = value;
		start = value === 'spell' ? 3 : 0;
		nimbus = false;
		playing = !matchMedia('(prefers-reduced-motion: reduce)').matches;
		updateAddress();
	}

	function modelAddress(search: string) {
		const params = parseHash(location.hash).query;
		replace('/asset-viewer', { ...params, search });
	}

	function resetModels() {
		searchRequest++;
		busy = false;
		modelError = '';
		modelIds = null;
		offset = 0;
	}

	async function findModels() {
		if (busy || problem) return;
		const request = ++searchRequest;
		busy = true;
		modelError = '';
		try {
			const result = await api.call<{ models: string[] }>('GET item-models', { query: { ...modelSearch } });
			if (request !== searchRequest) return;
			modelIds = new Set(result.models.map(Number));
			modelAddress(modelSearch.q);
			offset = 0;
		} catch (e) {
			if (request === searchRequest) modelError = errorText(e);
		} finally {
			if (request === searchRequest) busy = false;
		}
	}
	const matches = $derived.by(() => {
		const terms = query.trim().toLowerCase().split(/\s+/).filter(Boolean);
		// Variants share an inventory entry. Search its zone list once per race.
		const remaining = new Map<number, string[]>();
		return rows.filter(row => {
			if (!pictures) return nimbus ? isNimbus(row.id) : matchesClip(row.search, names.get(row.id) ?? '', query);
			if (kind === 'item' && groupIds && !groupIds.has(row.id)) return false;
			if (modelIds && !modelIds.has(row.id)) return false;
			if (inventory.size) {
				const race = races.get(row.id);
				if (!race) return !availability && terms.every(term => row.search.includes(term));
				let rest = remaining.get(row.id);
				if (!rest) {
					rest = terms.filter(term => !race.search.includes(term));
					remaining.set(row.id, rest);
				}
				return rest.every(term => row.search.includes(term));
			}
			return terms.every(term => row.search.includes(term));
		});
	});

	function clear(replacingFiles = false) {
		close();
		releaseSheet();
		resetModels();
		if (!replacingFiles) modelSearch = { q: '', type: '', slot: '' };
		rows = [];
		groupIds = null;
		if (!replacingFiles || kind !== 'race') {
			mapping++;
			aliasRequest++;
			aliasError = '';
			aliases = new Map();
			filters = raceSettings({});
			names = new Map();
			rawInventory = new Map();
			availability = '';
		}
		error = '';
		if (!replacingFiles || kind === 'item') query = '';
		offset = skipped = 0;
	}

	function load(input: HTMLInputElement) {
		clear(true);
		try {
			const result = indexPreviews(kind, Array.from(input.files ?? []));
			rows = result.rows;
			skipped = result.skipped;
		} catch (e) {
			error = e instanceof Error ? e.message : 'Cannot index files.';
		}
		input.value = '';
	}

	async function loadNames(input: HTMLInputElement) {
		const file = input.files?.[0];
		input.value = '';
		if (!file) return;
		const token = ++mapping;
		names = new Map();
		rawInventory = new Map();
		availability = '';
		error = '';
		offset = 0;
		try {
			if (file.size > 8 * 1024 * 1024) throw new Error();
			const text = await file.text();
			if (token !== mapping) return;
			offset = 0;
			if (kind === 'race') rawInventory = raceInventory(JSON.parse(text));
			else names = spellNames(JSON.parse(text));
		} catch {
			if (token === mapping) error = kind === 'race'
				? 'Expected race-inventory-map.json up to 8 MiB.'
				: 'Expected spell-icon-anim-name-map.json up to 8 MiB.';
		}
	}

	async function loadAliases(input: HTMLInputElement) {
		const file = input.files?.[0];
		input.value = '';
		if (!file) return;
		const token = ++aliasRequest;
		aliasError = '';
		aliases = new Map();
		offset = 0;
		try {
			if (file.size > 256 * 1024) throw new Error();
			const text = await file.text();
			if (token !== aliasRequest) return;
			aliases = raceAliases(text);
			offset = 0;
		} catch {
			if (token === aliasRequest) aliasError = 'Expected eq-race-constants.ts up to 256 KiB.';
		}
	}

	async function sprites(input: HTMLInputElement) {
		const files = Array.from(input.files ?? []);
		input.value = '';
		if (!files.length || (kind !== 'race' && kind !== 'item')) return;
		const token = ++spriteRequest;
		readingSprites = true;
		error = '';
		let pending: ImageBitmap | undefined;
		try {
			const { bitmap, frames } = await loadSprites(kind, files);
			pending = bitmap;
			if (token !== spriteRequest) return;
			const png = files.find(file => file.name.endsWith('.png'));
			const indexed = indexPreviews(kind, frames.map(frame => ({ ...frame, size: frame.width * frame.height * 4 })));
			if (!png || indexed.skipped || !indexed.rows.length) throw new Error('Invalid model sprite entries.');
			const previews = indexed.rows.map(row => ({ ...row, file: png, frame: row.file }));
			clear(true);
			sheet = bitmap;
			pending = undefined;
			rows = previews;
		} catch (e) {
			if (token === spriteRequest) error = errorText(e);
		} finally {
			pending?.close();
			if (token === spriteRequest) readingSprites = false;
		}
	}

	function paint(canvas: HTMLCanvasElement, row: Preview) {
		let active = true;
		const f = row.frame;
		const image = f && sheet ? createImageBitmap(sheet, f.x, f.y, f.width, f.height) : decodePreview(row.file);
		void image.then(bitmap => {
			try {
				if (!active) return;
				const ctx = canvas.getContext('2d');
				if (!ctx) throw new Error();
				const scale = Math.min(canvas.width / bitmap.width, canvas.height / bitmap.height);
				const w = bitmap.width * scale, h = bitmap.height * scale;
				ctx.drawImage(bitmap, (canvas.width - w) / 2, (canvas.height - h) / 2, w, h);
			} finally {
				bitmap.close();
			}
		}).catch(() => {
			if (active) canvas.dataset.failed = "true";
		});
		return { destroy() { active = false; } };
	}

	function close() {
		generation++;
		dialog?.close();
		selected = null;
		if (clip) URL.revokeObjectURL(clip);
		clip = '';
	}
	onDestroy(() => { releaseSheet(); aliasRequest++; mapping++; close(); });

	async function open(row: Preview) {
		close();
		const token = generation;
		error = '';
		if (!pictures) {
			try {
				const blob = await clipBlob(row.file);
				if (token !== generation) return;
				clip = URL.createObjectURL(blob);
			} catch {
				if (token === generation) error = 'Cannot read this MP4 file.';
				return;
			}
		}
		selected = row;
		dialog.showModal();
	}
</script>


<h1>Asset viewer</h1>
<section class="panel">
	<p>Select a single collection of local previews. Files stay in this tab. Changing type clears the collection.</p>
	<div class="row">
		<label>Preview type
			<select value={kind} onchange={e => changeKind(e.currentTarget.value as Kind)}>
				{#each Object.entries(kinds) as [value, label]}<option {value}>{label}</option>{/each}
			</select>
		</label>
		<label>Preview files
			<input type="file" multiple accept={pictures ? '.png' : '.mp4'} onchange={e => load(e.currentTarget)} />
		</label>
		{#if pictures}
			<label>Model sprite files <input type="file" multiple accept=".png,.css" onchange={e => sprites(e.currentTarget)} /></label>
			{#if readingSprites}<span role="status">Reading model sprites…</span>{/if}
		{/if}
		<button onclick={() => changeKind(kind)}>Clear files</button>
	</div>
	<p class="muted">Select up to 30,000 files.
		{#if pictures}
			Use {kind === 'item' ? 'CTN_42.png' : 'CTN_1_0_2_3.png (race, gender, texture, helm)'} format, up to 2048 × 2048 and 8 MiB each.
			Alternatively, select the matching CSS and PNG together under Model sprite files.
			Use {kind === 'item' ? 'objects' : 'race-models or race-models-sm'} from the beta sprites folder.
		{:else}
			Use numbered clips such as 42.mp4, up to 64 MiB each.
		{/if}
	</p>
	{#if kind === 'item' && rows.length}
		{#key rows}
			<ItemModelGroups apply={ids => { groupIds = ids; offset = 0; }} />
		{/key}
		<form class="row" onsubmit={e => { e.preventDefault(); void findModels(); }}>
			<label>Item name or ID <input bind:value={modelSearch.q} oninput={() => { resetModels(); modelAddress(''); }} maxlength="80" /></label>
			<label>Equipment slot
				<select bind:value={modelSearch.slot} onchange={resetModels}>
					<option value="">All slots</option>
					{#each slots as slot, index}<option value={String(index)}>{slot.label}</option>{/each}
				</select>
			</label>
			<label>Item type
				<select bind:value={modelSearch.type} onchange={resetModels}>
					<option value="">All types</option>
					{#each Array(256) as _, index}<option value={String(index)}>{itemType(String(index))}</option>{/each}
				</select>
			</label>
			<button disabled={busy || !!problem}>{busy ? 'Searching…' : 'Find models'}</button>
			<button type="button" onclick={() => { modelSearch = { q: '', type: '', slot: '' }; resetModels(); modelAddress(''); }}>Reset item filters</button>
		</form>
		{#if problem || modelError}<p role="alert" class="error">{problem || modelError}</p>{/if}
		<p class="muted">{modelIds ? modelIds.size + ' matching model IDs in published items.' : 'Find models sends only the item filters to HS Control and records the name or ID in the address.'}</p>
	{/if}
	<div class="row">
		<label>Filter previews <input type="search" maxlength="100" value={query} disabled={nimbus}
			oninput={e => { query = e.currentTarget.value; offset = 0; if (kind !== 'item') updateAddress(); }} /></label>
		{#if kind === 'spell' && rows.length}
			<label>Spell name map <input type="file" accept=".json" onchange={e => loadNames(e.currentTarget)} /></label>
			<span>{names.size} animation IDs mapped</span>
		{:else if kind === 'race'}
			<label>Race aliases <input type="file" accept=".ts" onchange={e => loadAliases(e.currentTarget)} /></label>
			{#if aliasError}<span role="alert" class="error">{aliasError}</span>{/if}
			{#if aliases.size}<span>{aliases.size} aliases loaded</span>{/if}
			<label>Race inventory <input type="file" accept=".json" onchange={e => loadNames(e.currentTarget)} /></label>
			{#if inventory.size}
				<span>{inventory.size} races mapped</span>
				<label>Model availability
					<select bind:value={availability} onchange={() => offset = 0}>
						<option value="">All previews</option>
						<option>Global</option><option>Local</option><option>Imported</option>
					</select>
				</label>
			{/if}
		{/if}
	</div>
	{#if !pictures}
		<div class="row">
			<button onclick={() => playing = !playing}>{playing ? 'Pause previews' : 'Play previews'}</button>
			{#if kind === 'spell'}
				<label><input type="checkbox" checked={nimbus} onchange={e => { nimbus = e.currentTarget.checked; offset = 0; updateAddress(); }} /> Nimbuses only</label>
				{#each [0, 3] as seconds}
					<button aria-pressed={start === seconds} onclick={() => { start = seconds; updateAddress(); }}>Start at {seconds} s</button>
				{/each}
			{/if}
			<button onclick={() => { nimbus = false; query = ''; offset = start = 0; updateAddress(); }}>Reset previews</button>
		</div>
		<p class="muted">Visible previews loop silently. Open a clip for playback controls. The address records your filters.
			{#if kind === 'spell'}Clips of three seconds or less start at zero. Nimbus mode ignores the search text.{/if}
		</p>
	{/if}
	{#if kind === 'race'}
		<p class="muted">Optionally select race-inventory-map.json to search by race name, archive, model code or zone. Add eq-race-constants.ts for alternate names. Availability is listed by race and can vary with client settings.</p>
		{#if inventory.size}
			{#key filters}
				<RaceBrowser {inventory} {rows} bind:filters changed={updateAddress} {open} {paint} />
			{/key}
		{/if}
	{/if}
	{#if error}<p class="error" role="alert">{error}</p>{/if}
	<div class="row">
		<button disabled={!offset} onclick={() => offset -= pageSize}>Previous</button>
		<span>{matches.length ? offset + 1 : 0}–{Math.min(offset + pageSize, matches.length)} of {matches.length} · {skipped} skipped</span>
		<button disabled={offset + pageSize >= matches.length} onclick={() => offset += pageSize}>Next</button>
	</div>
	<div class="previews">
		{#each matches.slice(offset, offset + pageSize) as row (row)}
			<button aria-label={'Open ' + (row.frame?.name ?? row.file.name)} onclick={() => open(row)}>
				{#if pictures}
					<canvas use:paint={row} width="200" height="160"></canvas><span class="decode-error">Cannot decode PNG</span>
				{:else if !selected}
					<ClipPreview file={row.file} {start} {playing} />
				{:else}
					<span class="placeholder"></span>
				{/if}
				{row.label}
				{#if races.has(row.id)}<strong class="race">{races.get(row.id)?.name}</strong>{/if}
			</button>
		{/each}
	</div>
</section>
<dialog bind:this={dialog} oncancel={close} aria-label="Asset preview">
	{#if selected}
		<div class="row"><strong>{selected.label}</strong><button onclick={close}>Close</button></div>
		{#if clip}
			<video src={clip} controls muted loop playsinline onloadedmetadata={e => {
				const video = e.currentTarget;
				video.currentTime = previewStart(start, video.duration);
				if (playing) void video.play().catch(() => {});
			}} onerror={() => error = 'This clip cannot be played in this browser.'}></video>
			{#if error}<p role="alert">{error}</p>{/if}
		{:else}
			<canvas use:paint={selected} width="900" height="720"></canvas><span class="decode-error">Cannot decode PNG</span>
			{@const race = races.get(selected.id)}
			{#if race}
				<section class="inventory">
					<h2>{race.name}</h2>
					{#if race.codes.length}<p>Model codes · {race.codes.join(', ')}</p>{/if}
					{#each race.sources as source}
						<p><strong>{source.archive}</strong>{source.global ? ' · Global' : ''}
							{#if source.codes.length} · {source.codes.join(', ')}{/if}
							{#if source.zones.length}<br />{source.zones.map(z => z.kind + ' · ' + z.label).join(' / ')}{/if}
						</p>
					{:else}
						<p>No source archives listed.</p>
					{/each}
				</section>
			{/if}
		{/if}
	{/if}
</dialog>

<style>
	.placeholder { display: block; height: 10rem; }
	button[aria-pressed="true"] { border-color: var(--accent); color: var(--accent); font-weight: bold; }
	.race { display: block; }
	.race, .inventory { overflow-wrap: anywhere; }
	.inventory { max-width: min(54rem, 80vw); }
	.decode-error, canvas:global([data-failed]) { display: none; }
	canvas:global([data-failed]) + .decode-error { display: block; }
	.previews { display: grid; grid-template-columns: repeat(auto-fill, minmax(min(14rem,100%), 1fr)); gap: .6rem; margin-top: 1rem; }
	canvas, video { display: block; margin: auto; max-width: 100%; max-height: 75vh; object-fit: contain; }
	dialog { color: inherit; background: #172332; max-width: 94vw; }
	dialog::backdrop { background: #000a; }
</style>
