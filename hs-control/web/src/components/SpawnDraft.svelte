<script lang="ts">
	import { api } from '../lib/state.svelte';
	import ContentPicker from './ContentPicker.svelte';
	import SpawnZonePicker from './SpawnZonePicker.svelte';
	import { errorText } from '../lib/format';
	import type { SpawnGroup } from '../lib/spawnEditor';
	import { groupPlan, newSpawn, stageSpawn, type Operation, type Plan } from '../lib/spawnDraft';

	let { card }: { card?: SpawnGroup } = $props();
	let action = $state<Operation>('clone');
	let target = $state('');
	let name = $state('');
	let npc = $state('');
	let point = $state({ id: '', zone: '', version: '0', x: '', y: '', z: '', heading: '0', respawntime: '1200' });
	let plan = $state.raw<Plan>();
	let busy = $state(false);
	let error = $state('');
	let draft = $state(0);
	let staged = $state(0);
	function invalidate() {
		plan = undefined;
		error = '';
	}
	function preview() {
		plan = undefined;
		error = '';
		try {
			plan = card ? groupPlan(card, action, target, name) : newSpawn(target, name, npc, point);
		} catch (e) { error = errorText(e); }
	}
	async function stage() {
		if (busy || !plan || draft) return;
		busy = true;
		error = '';
		try {
			await stageSpawn(api, plan, card, (id, count) => { draft = id; staged = count; });
		} catch (e) { error = errorText(e); }
		finally { busy = false; }
	}
</script>

<details>
	<summary>{card ? 'Clone, balance or remove group' : 'Create group with NPC and point'}</summary>
	<p>These changes go into a separate draft. Your current draft stays selected. Review and validate the new draft before publication.</p>
	{#if !card && !busy && !draft}
		{#key npc}
			<ContentPicker table="npc_types" label="Draft NPC" pick={id => { invalidate(); npc = id; }} />
		{/key}
		{#key [point.zone, point.version].join('|')}
			<SpawnZonePicker scope="Draft" pick={zone => {
				invalidate();
				point.zone = zone.short.toLowerCase();
				point.version = zone.version;
			}} />
		{/key}
	{/if}
	<form onsubmit={e => { e.preventDefault(); preview(); }} oninput={invalidate}>
		<fieldset disabled={busy || !!draft}>
			{#if card}
				<label>Group operation
					<select bind:value={action} onchange={() => plan = undefined}>
						<option value="clone">Clone group and entries</option>
						<option value="balance">Balance weights</option>
						<option value="remove">Remove group, entries and points</option>
					</select>
				</label>
				{#if action === 'balance'}
					<p>Split 100 units across all entries in NPC ID order, including zero weights. Time and condition filters still apply.</p>
				{:else if action === 'remove'}
					<p class="notice">This covers every zone and version in the group. Check instance overrides before removal. Runtime overrides remain separate.</p>
				{:else}
					<p>The copy has no spawn points. Add a point when ready.</p>
				{/if}
			{/if}
			{#if !card || action === 'clone'}
				<div class="row">
					<label>New group ID <input inputmode="numeric" bind:value={target} /></label>
					<label>New group name <input bind:value={name} /></label>
				</div>
			{/if}
			{#if !card}
				<div class="row">
					<label>Existing NPC ID <input inputmode="numeric" bind:value={npc} /></label>
					<label>Unused point ID <input inputmode="numeric" bind:value={point.id} /></label>
					<label>Zone short name <input bind:value={point.zone} /></label>
					<label>Version <input bind:value={point.version} /></label>
				</div>
				<div class="row">
					<label>X <input bind:value={point.x} /></label>
					<label>Y <input bind:value={point.y} /></label>
					<label>Z <input bind:value={point.z} /></label>
					<label>Heading <input bind:value={point.heading} /></label>
					<label>Respawn seconds <input bind:value={point.respawntime} /></label>
				</div>
			{/if}
			<button>Preview draft rows</button>
		</fieldset>
	</form>
	{#if plan}
		<p>{plan.title} · {plan.rows.length} rows</p>
		<div class="preview">
			{#each plan.rows as row}
				<p>{row.op} {row.table} {JSON.stringify(row.key)}
					{#if row.row?.chance} · weight {row.row.chance}{/if}</p>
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
