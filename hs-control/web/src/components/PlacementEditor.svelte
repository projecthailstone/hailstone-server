<script lang="ts">
	import { untrack } from 'svelte';
	import { api, app, can, setDraft } from '../lib/state.svelte';
	import type { RowValues, TableDesc, ZoneSummary } from '../lib/api-types';
	import { errorText } from '../lib/format';
	import { putIntoDraft } from '../lib/drafts';
	import { layouts } from '../lib/layouts';
	import { editableColumns, deletePut, keyOf, keyParam } from '../lib/rowform';
	import { href } from '../lib/router';
	import { plot, safePoint, width, height, type MapPoint } from '../lib/zoneMap';
	import {
		placements, placementTables, placementPublishNote, loadPlacements, overlayPlacements,
		placementKey, placementPoint, groundCorners, movePlacement, newPlacement, placementPut, unplot, nextPlacementId, checkDoorNumber,
		type PlacementTable, type PlacementRow,
	} from '../lib/placementDraft';

	let { zone, tables, frame, selected, terrainPick = null, terrainTarget = $bindable('') }: {
		zone: ZoneSummary; tables: TableDesc[]; frame: MapPoint[]; selected: MapPoint | null;
		terrainPick?: { x: number; y: number; z: number } | null;
		terrainTarget?: string;
	} = $props();
	let table = $state<PlacementTable>('doors');
	let opened = $state(false);
	let rows = $state.raw<PlacementRow[]>([]);
	let current = $state.raw<PlacementRow | undefined>();
	let values = $state<RowValues>({});
	let active = $state(false);
	let placing = $state(false);
	let busy = $state(false);
	let error = $state('');
	let notice = $state('');
	let destination = $state('');
	let request = 0;
	let reserved = $state.raw<RowValues[]>([]);
	let formSequence = $state(0);
	let loadedDraft = $state<number | null>(null);
	const descriptor = $derived(tables.find(t => t.name === table));
	// The row form's order: named sections, then any column the layout does not name.
	const fieldGroups = $derived.by(() => {
		if (!descriptor) return [];
		const columns = new Map(editableColumns(descriptor).map(c => [c.name, c]));
		const groups = (layouts[table]?.sections ?? []).map(s => ({
			title: s.title, columns: s.columns.flatMap(name => { const c = columns.get(name); columns.delete(name); return c ? [c] : []; }),
		}));
		return [...groups, { title: 'Other', columns: [...columns.values()] }].filter(g => g.columns.length);
	});
	const tableWritable = $derived(!!descriptor?.editable && can('changes.edit') && (!app.draft || can('changes.read')));
	const writable = $derived(current?.editable !== false && tableWritable);
	const points = $derived(rows.map(r => ({ ...placementPoint(table, r.row), id: placementKey(r.key) })));
	const mapFrame = $derived([...frame, safePoint(zone), ...points, ...(table === 'ground_spawns' ? rows.flatMap(r => groundCorners(r.row)) : [])]);
	const markers = $derived(plot(points, false, mapFrame));
	const editingPoint = $derived(active ? placementPoint(table, { ...values, [placements[table].xyz[2]]: values[placements[table].xyz[2]] || '0' }) : null);
	const preview = $derived(editingPoint ? plot([editingPoint], false, mapFrame)[0] : undefined);
	const targetMarker = $derived(table === 'zone_points' && active && values.target_zone_id === zone.number
		? plot([{ ...placementPoint('zone_points', values), x: values.target_x ?? '', y: values.target_y ?? '', z: values.target_z ?? '' }], false, mapFrame)[0]
		: undefined);
	const previewBox = $derived(table === 'ground_spawns' && active ? plot(groundCorners({ ...values, max_z: values.max_z || '0' }), false, mapFrame) : []);

	async function load() {
		const ticket = ++request;
		const draft = app.draft;
		active = placing = false;
		current = undefined;
		rows = [];
		error = '';
		if (!descriptor || !opened) { busy = false; return; }
		busy = true;
		try {
			const result = await loadPlacements(api, table, zone);
			const changes = draft && can('changes.read') ? (await api.changeset(draft)).rows ?? [] : [];
			if (ticket !== request) return;
			rows = overlayPlacements(table, zone, result, changes);
			reserved = changes.filter(r => r.table === table).map(r => r.key);
			loadedDraft = draft;
		} catch (e) {
			if (ticket === request) error = errorText(e);
		} finally {
			if (ticket === request) busy = false;
		}
	}

	$effect(() => {
		table; app.draft; descriptor; opened;
		untrack(() => void load());
	});

	function choose(row: PlacementRow) {
		formSequence++;
		current = row;
		values = { ...row.row };
		active = true;
		placing = false;
		error = notice = '';
	}

	$effect(() => {
		const point = selected;
		if (!opened || !point) return;
		const kind = table === 'doors' ? 'door' : table === 'traps' ? 'trap' : table === 'zone_points' ? 'exit' : '';
		if (point.kind === kind) {
			const row = rows.find(r => r.row.id === point.id);
			if (row) untrack(() => choose(row));
		}
	});

	$effect(() => {
		const id = table === 'zone_points' && active ? values.target_zone_id : '';
		destination = '';
		if (!id) return;
		let valid = true;
		void api.contentSearch('zone', { filters: { zoneidnumber: id, version: '0' }, limit: 1 })
			.then(page => page.items[0] ? api.contentRow('zone', page.items[0].key) : null)
			.then(row => { if (valid) destination = row?.row.long_name ?? row?.row.short_name ?? 'Unknown zone'; })
			.catch(() => { if (valid) destination = 'Zone name unavailable'; });
		return () => { valid = false; };
	});

	async function add() {
		if (!descriptor || !tableWritable) return;
		formSequence++;
		current = undefined;
		values = newPlacement(descriptor, table, zone);
		if (table === 'doors' && 'doorid' in values) {
			const used = new Set(rows.map(row => Number(row.row.doorid)));
			const free = Array.from({ length: 255 }, (_, i) => i + 1).find(id => !used.has(id));
			values.doorid = free === undefined ? '' : String(free);
		}
		active = placing = true;
		error = notice = '';
		const ticket = request;
		busy = true;
		try {
			if (descriptor.key.length === 1 && descriptor.key[0] === 'id') {
				const id = await nextPlacementId(api, table, reserved);
				if (ticket === request) values.id = id;
			}
		} catch (e) { if (ticket === request) error = errorText(e); }
		finally { if (ticket === request) busy = false; }
	}

	function move(x: number, y: number, z?: number) {
		if (!active || !placing || !writable || busy) return;
		values = movePlacement(table, values, x, y, z);
		if (z === undefined) values[placements[table].xyz[2]] = '';
		placing = false;
	}

	$effect(() => { terrainTarget = opened && active && writable && !busy ? table + '/' + formSequence + '/' + (app.draft ?? '') : ''; });

	$effect(() => {
		const position = terrainPick;
		if (position) untrack(() => { if (active && writable && !busy) { values = movePlacement(table, values, position.x, position.y, position.z); placing = false; } });
	});

	function clickMap(e: MouseEvent) {
		if (busy) return;
		if (!placing) {
			const key = e.target instanceof SVGElement ? e.target.dataset.key : undefined;
			const row = rows.find(r => placementKey(r.key) === key);
			if (row) choose(row);
			return;
		}
		const svg = e.currentTarget as SVGSVGElement;
		const matrix = svg.getScreenCTM();
		if (!matrix) return;
		const p = new DOMPoint(e.clientX, e.clientY).matrixTransform(matrix.inverse());
		const world = unplot(p.x, p.y, mapFrame);
		move(Number(world.x.toFixed(2)), Number(world.y.toFixed(2)));
	}

	function interact(svg: SVGSVGElement) {
		svg.addEventListener('click', clickMap);
		return { destroy: () => svg.removeEventListener('click', clickMap) };
	}

	async function save(remove = false) {
		if (!descriptor || !writable || !active || busy || loadedDraft !== app.draft) return;
		if (remove && (!current || !confirm('Delete this placement when the draft is published?'))) return;
		busy = true;
		error = notice = '';
		try {
			if (!current && reserved.some(key => placementKey(key) === placementKey(keyOf(descriptor!, values)))) {
				throw new Error('This ID is already in the selected draft. Choose another ID.');
			}
			if (remove && current?.draft?.op === 'insert' && app.draft) {
				await api.deleteRow(app.draft, table, current.key);
			} else {
				if (!remove && table === 'doors' && (!current || values.doorid !== current.row.doorid)) checkDoorNumber(values, rows, current);
				const put = remove && current ? deletePut(descriptor, current.key, current.base_hash) : placementPut(descriptor, values, current);
				const result = await putIntoDraft(api, app.draft, put, 'Edit ' + placements[table].label, setDraft);
				if (result.answer.problems?.length) throw new Error('Resolve row problems in the draft.');
				notice = 'Staged in draft #' + result.id + '.';
			}
			await load();
		} catch (e) {
			error = errorText(e) + ' Reload placements if the row changed since you opened it.';
		} finally {
			busy = false;
		}
	}
</script>

<details bind:open={opened}>
	<summary>Placement editor</summary>
	<p class="muted">{placementPublishNote} Changes go into the draft selected in the header.</p>
	<label>Placement type
		<select bind:value={table} disabled={busy}>
			{#each placementTables as name}
				<option value={name}>{placements[name].label}{tables.find(t => t.name === name)?.editable ? '' : ' (read-only or unavailable)'}</option>
			{/each}
		</select>
	</label>
	{#if !descriptor}<p>This table is unavailable.</p>
	{:else}
		<button onclick={load} disabled={busy}>Reload placements</button>
		{#if tableWritable}<button onclick={add} disabled={busy}>Add at a point</button>{/if}
		{#if !writable}<p class="muted">This table is read-only.</p>{/if}
		<svg role="img" aria-label="Placement map" viewBox={'0 0 ' + width + ' ' + height} use:interact>
			{#each markers as marker}
				{@const row = rows.find(r => placementKey(r.key) === marker.point.id)!}
				{#if table === 'ground_spawns'}
					{@const corners = plot(groundCorners(row.row), false, mapFrame)}
					{#if corners.length === 2}
						<rect x={Math.min(corners[0].x, corners[1].x)} y={Math.min(corners[0].y, corners[1].y)} width={Math.abs(corners[0].x - corners[1].x)} height={Math.abs(corners[0].y - corners[1].y)} fill="none" stroke={row.draft ? '#ffd166' : '#89b9ff'} pointer-events="none"/>
					{/if}
				{/if}
				<circle data-key={placementKey(row.key)} cx={marker.x} cy={marker.y} r="5" fill={row.draft ? '#ffd166' : '#89b9ff'} stroke={current === row ? 'white' : 'none'}>
					<title>{marker.point.label} #{row.row.id}</title>
				</circle>
			{/each}
			{#if targetMarker && preview}
				<line x1={preview.x} y1={preview.y} x2={targetMarker.x} y2={targetMarker.y} stroke="#ffd166" stroke-dasharray="5 4" pointer-events="none"/>
				<circle cx={targetMarker.x} cy={targetMarker.y} r="6" fill="none" stroke="#ffd166" pointer-events="none"><title>Destination</title></circle>
			{/if}
			{#if previewBox.length === 2}
				<rect x={Math.min(previewBox[0].x, previewBox[1].x)} y={Math.min(previewBox[0].y, previewBox[1].y)} width={Math.abs(previewBox[0].x - previewBox[1].x)} height={Math.abs(previewBox[0].y - previewBox[1].y)} fill="none" stroke="#ffd166" stroke-dasharray="4 3" pointer-events="none"/>
			{/if}
			{#if preview}<circle cx={preview.x} cy={preview.y} r="8" fill="none" stroke="#ffd166" stroke-width="2" pointer-events="none"/>{/if}
		</svg>
		<p class="muted">+X left · +Y up · Blue published · Gold draft. {placing ? 'Click the map, then enter the floor Z or pick it from the live terrain.' : 'Select a marker or row.'}</p>
		<label>Placement
			<select disabled={busy} value={current ? placementKey(current.key) : ''} onchange={e => { const row = rows.find(r => placementKey(r.key) === e.currentTarget.value); if (row) choose(row); }}>
				<option value="">Choose a row…</option>
				{#each rows as row}<option value={placementKey(row.key)}>#{row.row.id} {placementPoint(table, row.row).label} · version {row.row.version}{row.draft ? ' (draft)' : ''}</option>{/each}
			</select>
		</label>
		{#if active}
			{#if current?.row.version === '-1'}<p class="notice">This placement applies to all versions of this zone.</p>{/if}
			{#if current}<a href={href('/content/' + table + '/row', { key: keyParam(current.key) })}>Open full row and draft details</a>{/if}
			{#if table === 'zone_points'}<p>Destination: {destination || 'Choose a zone number'} · X {values.target_x} · Y {values.target_y} · Z {values.target_z} · Heading {values.target_heading}</p>{/if}
			{#if writable}<button onclick={() => placing = true} disabled={busy}>Pick position on map</button>{/if}
			<form onsubmit={e => { e.preventDefault(); void save(); }}>
				<fieldset disabled={!writable || busy}>
					{#each fieldGroups as group (group.title)}
					<fieldset><legend>{group.title}</legend>
					{#each group.columns as col (col.name)}
						{@const f = layouts[table]?.fields[col.name]}
						<label>{f?.label ?? (col.name === 'id' ? (current ? 'Database ID' : 'Unused database ID') : col.name)}
							{#if f?.widget?.kind === 'select'}
								<select value={values[col.name] ?? ''} disabled={(!!current && descriptor.key.includes(col.name)) || col.name === placements[table].zone || col.name === 'version'} onchange={e => values[col.name] = e.currentTarget.value}>
									{#if !(String(values[col.name]) in f.widget.options)}<option value={values[col.name] ?? ''}>{values[col.name] ?? 'Choose…'}</option>{/if}
									{#each Object.entries(f.widget.options) as [value, label]}<option {value}>{label} ({value})</option>{/each}
								</select>
							{:else if f?.widget?.kind === 'toggle'}
								<input type="checkbox" checked={values[col.name] === '1'} onchange={e => values[col.name] = e.currentTarget.checked ? '1' : '0'} />
							{:else}
								<input value={values[col.name] ?? ''} disabled={(!!current && descriptor.key.includes(col.name)) || col.name === placements[table].zone || col.name === 'version'} oninput={e => values[col.name] = e.currentTarget.value} />
							{/if}
							{#if f?.hint}<small>{f.hint}</small>{/if}
						</label>
					{/each}
					</fieldset>
					{/each}
					<button>Stage placement</button>
					{#if current}<button type="button" onclick={() => save(true)}>Delete placement</button>{/if}
				</fieldset>
			</form>
		{/if}
	{/if}
	{#if busy}<p role="status">Reading or staging placements…</p>{/if}
	{#if notice}<p role="status">{notice} {#if app.draft}<a href={'#/changesets/' + app.draft}>Open draft</a>{/if}</p>{/if}
	{#if error}<p class="error" role="alert">{error}</p>{/if}
</details>

<style>
	svg { display: block; width: 100%; background: var(--map); cursor: crosshair; }
	circle { cursor: pointer; }
	fieldset { display: flex; flex-wrap: wrap; gap: .5rem; border: 0; padding: .5rem 0; }
	fieldset fieldset { width: 100%; }
	legend { font-weight: 600; }
	fieldset label { display: flex; flex-direction: column; max-width: 15rem; }
</style>
