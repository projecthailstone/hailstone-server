<script lang="ts">
	import { api } from '../lib/state.svelte';
	import type { ZoneDetail } from '../lib/api-types';
	import { errorText } from '../lib/format';
	import { loadZoneCopySource, stageZoneCopy, zoneCopyPlan, zoneRowLink, type ZoneCopyPlan } from '../lib/zoneCopy';

	let { detail }: { detail: ZoneDetail } = $props();

	let newId = $state('');
	let newVersion = $state('');
	let copySpawns = $state(false);
	let firstSpawnId = $state('');
	let plan = $state.raw<ZoneCopyPlan>();
	let loading = $state(false);
	let busy = $state(false);
	let error = $state('');
	let draft = $state(0);
	let staged = $state(0);

	const sourceSpawnCount = $derived(
		detail.points.filter(p => p.kind === 'spawn' && p.version === detail.zone.version).length,
	);

	function invalidate() {
		plan = undefined;
		error = '';
	}

	async function preview() {
		if (loading || busy || draft) return;
		loading = true;
		plan = undefined;
		error = '';
		try {
			const { sourceZone, spawns } = await loadZoneCopySource(api, detail, copySpawns);
			plan = zoneCopyPlan(sourceZone, {
				newId: newId.trim(),
				newVersion: newVersion.trim(),
				copySpawns,
				firstSpawnId: firstSpawnId.trim(),
				spawns,
				truncated: detail.more,
			});
		} catch (e) {
			error = errorText(e);
		} finally {
			loading = false;
		}
	}

	async function stage() {
		if (busy || !plan || draft) return;
		busy = true;
		error = '';
		try {
			await stageZoneCopy(api, plan, (id, count) => { draft = id; staged = count; });
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
		}
	}
</script>

<details>
	<summary>Copy zone to a new version</summary>
	<p class="muted">
		Copies stored zone row #{detail.zone.id} ({detail.zone.short}, version {detail.zone.version}) into a new draft.
		Doors, traps and zone lines are not copied; NPC paths are shared by all versions.
		<a href={zoneRowLink(detail.zone.id)}>Edit source zone row</a>
	</p>
	<form onsubmit={e => { e.preventDefault(); void preview(); }} oninput={invalidate}>
		<fieldset disabled={loading || busy || !!draft}>
			<div class="row">
				<label>Unused new zone row ID <input inputmode="numeric" bind:value={newId} /></label>
				<label>New version (1–32767) <input inputmode="numeric" bind:value={newVersion} /></label>
			</div>
			<div class="row">
				<label>
					<input type="checkbox" bind:checked={copySpawns} onchange={invalidate} />
					Also copy spawn points ({sourceSpawnCount} in version {detail.zone.version}; version −1 points already apply to every version)
				</label>
			</div>
			{#if copySpawns}
				{#if detail.more}
					<p class="notice">This zone’s map point list is truncated at 5,000 records. Copying spawn points is refused until all points can be read.</p>
				{:else if sourceSpawnCount > 0}
					<div class="row">
						<label>First unused spawn2 ID <input inputmode="numeric" bind:value={firstSpawnId} /></label>
					</div>
				{:else}
					<p class="muted">No version-{detail.zone.version} spawn points to copy.</p>
				{/if}
			{/if}
			<button disabled={loading || (copySpawns && detail.more)}>{loading ? 'Reading rows…' : 'Preview draft rows'}</button>
		</fieldset>
	</form>

	{#if plan}
		<p>{plan.title} · {plan.rows.length} rows</p>
		<div class="preview">
			{#each plan.rows as row}
				<p>{row.op} {row.table} {JSON.stringify(row.key)}{#if row.row?.version !== undefined} · version {row.row.version}{/if}</p>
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
	.preview { max-height: 12rem; overflow: auto; }
</style>
