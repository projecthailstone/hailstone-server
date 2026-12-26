<script lang="ts">
	import { api } from '../lib/state.svelte';
	import type { ZoneSummary } from '../lib/api-types';
	import { errorText } from '../lib/format';
	import {
		assignPathPlan,
		createPathPlan,
		deletePathPlan,
		editPathPlan,
		loadPath,
		MAX_WAYPOINTS,
		parseWaypoints,
		PAUSE_TYPES,
		stagePath,
		WANDER_TYPES,
		type LoadedPath,
		type PathOperation,
		type PathPlan,
		type WaypointDraft,
	} from '../lib/pathDraft';

	let { zone, grids = [], selectedSpawnId = '' }: {
		zone: ZoneSummary;
		grids?: string[];
		selectedSpawnId?: string;
	} = $props();

	let op = $state<PathOperation>('create');
	let gridId = $state('');
	let type = $state('0');
	let type2 = $state('0');
	let waypoints = $state<WaypointDraft[]>([{ x: '0', y: '0', z: '0', heading: '0', pause: '0', centerpoint: '0' }]);
	let pasteText = $state('');
	let loaded = $state.raw<LoadedPath | null>(null);
	let loading = $state(false);
	let spawn2Id = $state('');
	let assignGridId = $state('');
	let plan = $state.raw<PathPlan>();
	let busy = $state(false);
	let error = $state('');
	let draft = $state(0);
	let staged = $state(0);

	function invalidate() {
		plan = undefined;
		error = '';
	}

	function switchOp(next: PathOperation) {
		op = next;
		loaded = null;
		plan = undefined;
		error = '';
		if (next === 'create' && !waypoints.length) {
			waypoints = [{ x: '0', y: '0', z: '0', heading: '0', pause: '0', centerpoint: '0' }];
		}
		if (next === 'assign' && !spawn2Id && selectedSpawnId) {
			spawn2Id = selectedSpawnId;
		}
	}

	function addWaypoint() {
		if (waypoints.length >= MAX_WAYPOINTS) {
			error = `At most ${MAX_WAYPOINTS} waypoints are allowed.`;
			return;
		}
		invalidate();
		const last = waypoints.at(-1);
		waypoints = [
			...waypoints,
			last ? { ...last } : { x: '0', y: '0', z: '0', heading: '0', pause: '0', centerpoint: '0' },
		];
	}

	function removeWaypoint(index: number) {
		invalidate();
		waypoints = waypoints.filter((_, i) => i !== index);
	}

	function moveWaypoint(index: number, delta: -1 | 1) {
		const target = index + delta;
		if (target < 0 || target >= waypoints.length) return;
		invalidate();
		const copy = [...waypoints];
		[copy[index], copy[target]] = [copy[target], copy[index]];
		waypoints = copy;
	}

	function applyPaste(replace: boolean) {
		invalidate();
		try {
			const parsed = parseWaypoints(pasteText);
			const combined = replace ? parsed : [...waypoints, ...parsed];
			if (combined.length > MAX_WAYPOINTS) {
				throw new Error(`At most ${MAX_WAYPOINTS} waypoints are allowed.`);
			}
			waypoints = combined;
			pasteText = '';
		} catch (e) {
			error = errorText(e);
		}
	}

	async function loadExisting() {
		if (loading || busy || draft) return;
		loading = true;
		loaded = null;
		plan = undefined;
		error = '';
		try {
			const result = await loadPath(api, zone, gridId.trim());
			loaded = result;
			type = result.grid.type ?? '0';
			type2 = result.grid.type2 ?? '0';
			waypoints = result.entries.map(({ x, y, z, heading, pause, centerpoint }) => ({
				x, y, z, heading, pause, centerpoint,
			}));
			if (!result.complete) {
				error = 'Waypoints may be incomplete; editing and deleting are disabled.';
			}
		} catch (e) {
			error = errorText(e);
		} finally {
			loading = false;
		}
	}

	function preview() {
		plan = undefined;
		error = '';
		try {
			if (op === 'create') {
				plan = createPathPlan(zone.number, gridId.trim(), type, type2, waypoints);
			} else if (op === 'edit') {
				if (!loaded) throw new Error('Load an existing path first.');
				plan = editPathPlan(loaded, type, type2, waypoints);
			} else if (op === 'delete') {
				if (!loaded) throw new Error('Load an existing path first.');
				plan = deletePathPlan(loaded);
			} else {
				plan = assignPathPlan(spawn2Id.trim(), assignGridId.trim());
			}
		} catch (e) {
			error = errorText(e);
		}
	}

	async function stage() {
		if (busy || !plan || draft) return;
		busy = true;
		error = '';
		try {
			await stagePath(api, plan, (id, count) => { draft = id; staged = count; });
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
		}
	}
</script>

<details>
	<summary>NPC waypoint path editor</summary>
	<p class="muted">Paths belong to zone #{zone.number} across all versions and apply when the zone next boots. Changes go into a new draft for review and publication.</p>
	<form onsubmit={e => { e.preventDefault(); preview(); }} oninput={invalidate}>
		<fieldset disabled={busy || loading || !!draft}>
			<div class="row">
				<label>Path operation
					<select value={op} onchange={e => switchOp(e.currentTarget.value as PathOperation)}>
						<option value="create">Create new path</option>
						<option value="edit">Edit existing path</option>
						<option value="delete">Delete path</option>
						<option value="assign">Assign path to spawn point</option>
					</select>
				</label>
			</div>

			{#if op === 'assign'}
				<div class="row">
					<label>Spawn point ID (spawn2) <input inputmode="numeric" bind:value={spawn2Id} /></label>
					{#if selectedSpawnId && spawn2Id !== selectedSpawnId}
						<button type="button" onclick={() => { invalidate(); spawn2Id = selectedSpawnId; }}>Use selected spawn #{selectedSpawnId}</button>
					{/if}
					<label>Path grid ID (0 clears) <input inputmode="numeric" bind:value={assignGridId} /></label>
					{#if grids.length}
						<label>Loaded grids
							<select onchange={e => { if (e.currentTarget.value) { invalidate(); assignGridId = e.currentTarget.value; } }}>
								<option value="">Choose…</option>
								{#each grids as id}<option value={id}>Grid {id}</option>{/each}
							</select>
						</label>
					{/if}
				</div>
			{:else}
				<div class="row">
					<label>Path ID <input inputmode="numeric" bind:value={gridId} oninput={() => { loaded = null; }} /></label>
					{#if (op === 'edit' || op === 'delete') && grids.length}
						<label>Loaded grids
							<select onchange={e => { if (e.currentTarget.value) { invalidate(); loaded = null; gridId = e.currentTarget.value; } }}>
								<option value="">Choose…</option>
								{#each grids as id}<option value={id}>Grid {id}</option>{/each}
							</select>
						</label>
					{/if}
					{#if op === 'edit' || op === 'delete'}
						<button type="button" disabled={loading || !gridId.trim()} onclick={loadExisting}>
							{loading ? 'Loading path…' : 'Load path'}
						</button>
					{/if}
				</div>

				{#if loaded && (op === 'edit' || op === 'delete')}
					<p class="notice">
						Loaded path #{loaded.gridId} in zone #{loaded.zoneid} · {loaded.entries.length} stored waypoints
						({loaded.complete ? 'all waypoints loaded' : 'incomplete — staging blocked'}).
					</p>
				{/if}

				{#if op === 'create' || (op === 'edit' && loaded)}
					<div class="row">
						<label>Wander type (type)
							<select bind:value={type}>
								{#each WANDER_TYPES as label, i}<option value={String(i)}>{i} · {label}</option>{/each}
							</select>
						</label>
						<label>Pause type (type2)
							<select bind:value={type2}>
								{#each PAUSE_TYPES as label, i}<option value={String(i)}>{i} · {label}</option>{/each}
							</select>
						</label>
					</div>

					<div class="waypoints">
						<table>
							<thead>
								<tr><th>#</th><th>X</th><th>Y</th><th>Z</th><th>Heading (−1..512)</th><th>Pause (s)</th><th>Center</th><th>Order</th></tr>
							</thead>
							<tbody>
								{#each waypoints as wp, i (i)}
									<tr>
										<td>{i + 1}</td>
										<td><input size="8" bind:value={wp.x} /></td>
										<td><input size="8" bind:value={wp.y} /></td>
										<td><input size="8" bind:value={wp.z} /></td>
										<td><input size="6" bind:value={wp.heading} /></td>
										<td><input size="6" bind:value={wp.pause} /></td>
										<td>
											<select bind:value={wp.centerpoint}>
												<option value="0">0</option>
												<option value="1">1</option>
											</select>
										</td>
										<td>
											<button type="button" disabled={i === 0} onclick={() => moveWaypoint(i, -1)}>Up</button>
											<button type="button" disabled={i === waypoints.length - 1} onclick={() => moveWaypoint(i, 1)}>Down</button>
											<button type="button" onclick={() => removeWaypoint(i)}>Remove</button>
										</td>
									</tr>
								{:else}
									<tr><td colspan="8">No waypoints.</td></tr>
								{/each}
							</tbody>
						</table>
					</div>
					<div class="row">
						<button type="button" disabled={waypoints.length >= MAX_WAYPOINTS} onclick={addWaypoint}>Add waypoint</button>
						<span class="muted">{waypoints.length} of {MAX_WAYPOINTS} waypoints · renumbered 1..{waypoints.length} in order</span>
					</div>

					<div class="paste">
						<label>Paste waypoints (one per line: <code>x y z [heading] [pause]</code>)
							<textarea rows="3" bind:value={pasteText} placeholder="100.5 -200 10 0 5"></textarea>
						</label>
						<div class="row">
							<button type="button" disabled={!pasteText.trim()} onclick={() => applyPaste(false)}>Append pasted</button>
							<button type="button" disabled={!pasteText.trim()} onclick={() => applyPaste(true)}>Replace with pasted</button>
						</div>
					</div>
				{/if}
			{/if}

			<button disabled={(op === 'edit' || op === 'delete') && (!loaded || !loaded.complete)}>Preview draft rows</button>
		</fieldset>
	</form>

	{#if plan}
		<p>{plan.title} · {plan.rows.length} rows</p>
		<div class="preview">
			{#each plan.rows as row}
				<p>{row.op} {row.table} {JSON.stringify(row.key)}{#if row.row?.pathgrid !== undefined} · pathgrid {row.row.pathgrid}{/if}</p>
			{/each}
		</div>
		{#if !draft}<button disabled={busy} onclick={stage}>Stage in new draft</button>{/if}
		{#if draft}
			<p role="status">Confirmed {staged} of {plan.rows.length} rows in <a href={'#/changesets/' + draft}>draft #{draft}</a>.</p>
		{/if}
	{/if}
	{#if error}<p class="error" role="alert">{error} {draft ? 'Inspect the incomplete draft before retrying.' : ''}</p>{/if}
</details>

<style>
	fieldset { border: 0; padding: 0; }
	.waypoints { overflow-x: auto; margin: .5rem 0; }
	.paste { margin: .5rem 0; }
	textarea { width: 100%; box-sizing: border-box; font-family: monospace; }
	.preview { max-height: 12rem; overflow: auto; }
</style>
