<script lang="ts">
	import { href } from '../lib/router';
	import { spawnMap, spawnRow, type SpawnGroup } from '../lib/spawnEditor';
	import type { RowValues } from '../lib/api-types';
	import SpawnStatus from './SpawnStatus.svelte';
	import SpawnDraft from './SpawnDraft.svelte';

	let { card, editable }: { card: SpawnGroup; editable: boolean } = $props();
	const id = $derived(card.group.id);
	const verb = $derived(editable ? 'Edit' : 'View');
	const weight = $derived(card.entries.reduce((sum, entry) => sum + Number(entry.row.chance), 0));
	let entries = $state(25);
	let points = $state(25);
	let statusPoint = $state('');
	let writing = $state(false);
</script>

{#snippet fields(row: RowValues)}
	<details>
		<summary>Stored fields</summary>
		<dl>
			{#each Object.entries(row) as [key, value]}
				<dt>{key}</dt><dd>{value ?? 'NULL'}</dd>
			{/each}
		</dl>
	</details>
{/snippet}

<section class="panel" aria-label={'Spawn group ' + id}>
	<h3>Group #{id} · {card.group.name}</h3>
	{#if editable}<SpawnDraft {card} />{/if}
	<div class="row">
		<a href={spawnRow('spawngroup', card.group)}>{verb} group</a>
		{#if editable}
			<a href={href('/content/spawnentry/row', { new: 1, spawngroupID: id })}>Add entry</a>
			<a href={href('/content/spawn2/row', { new: 1, spawngroupID: id })}>Add point</a>
		{/if}
	</div>
	<p>Spawn limit {card.group.spawn_limit ?? '—'} · Roam distance {card.group.dist ?? '—'} · Despawn mode {card.group.despawn ?? '—'}</p>
	{@render fields(card.group)}
	<h4>Entries ({card.entries.length})</h4>
	<p>Stored weight total {weight}. The game rolls among eligible entries after time, condition and spawn limit checks.</p>
	<div class="scroll">
		<table>
			<thead><tr><th>NPC</th><th>Weight</th><th>Condition</th><th>Time</th><th>Expansion</th><th>Actions</th></tr></thead>
			<tbody>
				{#each card.entries.slice(0, entries) as entry}
					{@const row = entry.row}
					<tr>
						<td>
							{#if entry.name === null}Missing NPC #{row.npcID}
							{:else}<a href={spawnRow('npc_types', { id: row.npcID })}>#{row.npcID} {entry.name}</a>{/if}
						</td>
						<td>{row.chance}</td><td>{row.condition_value_filter ?? '—'}</td>
						<td>{row.min_time ?? '—'}–{row.max_time ?? '—'}</td>
						<td>{row.min_expansion ?? '—'}–{row.max_expansion ?? '—'}</td>
						<td><a href={spawnRow('spawnentry', row)}>{verb} entry #{row.npcID}</a>{@render fields(row)}</td>
					</tr>
				{:else}
					<tr><td colspan="6">No entries.</td></tr>
				{/each}
			</tbody>
		</table>
	</div>
	{#if entries < card.entries.length}<button onclick={() => entries += 25}>More entries</button>{/if}
	<h4>Spawn points ({card.points.length})</h4>
	<div class="scroll">
		<table>
			<thead><tr><th>Zone</th><th>Version</th><th>X, Y, Z</th><th>Heading</th><th>Respawn (s)</th><th>Variance (s)</th><th>Grid</th><th>Actions</th></tr></thead>
			<tbody>
				{#each card.points.slice(0, points) as point (point.id)}
					<tr>
						<td>{point.zone}</td><td>{point.version}</td><td>{point.x}, {point.y}, {point.z}</td>
						<td>{point.heading}</td><td>{point.respawntime}</td><td>{point.variance}</td><td>{point.pathgrid}</td>
						<td>
							<a href={spawnRow('spawn2', point)}>{verb} point #{point.id}</a>
							{#if editable}<a href={spawnRow('spawn2', point, true)}>Copy point #{point.id}</a>{/if}
							{#if point.zone}<a href={spawnMap(point)}>Map #{point.id}</a>{/if}
							{#if point.id}
								<button disabled={writing || statusPoint === point.id} onclick={() => { statusPoint = point.id!; }}>Check status #{point.id}</button>
							{/if}
							{@render fields(point)}
						</td>
					</tr>
					{#if statusPoint && statusPoint === point.id}
						<tr><td colspan="8">
							<SpawnStatus {point} close={() => { statusPoint = ''; }} bind:writing />
						</td></tr>
					{/if}
				{:else}
					<tr><td colspan="8">No spawn points.</td></tr>
				{/each}
			</tbody>
		</table>
	</div>
	{#if points < card.points.length}<button onclick={() => points += 25}>More points</button>{/if}
</section>

<style>
	.scroll { overflow: auto; max-height: 28rem; }
	td a { display: block; white-space: nowrap; }
	dl { display: grid; grid-template-columns: max-content 1fr; gap: .25rem .75rem; }
	dd { margin: 0; overflow-wrap: anywhere; }
</style>
