<script lang="ts">
	import { onDestroy, untrack } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText, keyText } from '../lib/format';
	import { href } from '../lib/router';
	import { keyParam } from '../lib/rowform';
	import {
		boundKeys, boundsPreview, editorModel, factionPlan, assignmentPage, assignmentLimit, toggleAssignments, modifierKinds, presets, reactions, referenced, stageFaction,
		targets, updates, type Directory, type Faction, type Kind, type Plan, type Reference,
	} from '../lib/factions';
	import FactionPicker from './FactionPicker.svelte';

	let { kind, page, source, dirty = $bindable(), staging = $bindable() }: {
		kind: Kind; page: Directory; source?: Faction; dirty: boolean; staging: boolean;
	} = $props();
	const edit = $derived(can('changes.edit'));
	const player = $derived(kind === 'player');
	let model = $state(untrack(() => editorModel(source)));
	const initial = untrack(() => JSON.stringify(model));
	const signature = $derived(JSON.stringify(model));
	const bounds = $derived(boundsPreview(model.base, model.bounds.min, model.bounds.max));
	const npcs = $derived(source?.npcs ?? []);
	let search = $state('');
	let assignmentIndex = $state(1);
	let selectedOnly = $state(false);
	const selected = $derived(new Set(model.selected));
	const list = $derived(assignmentPage(npcs, search, assignmentIndex, selected, selectedOnly));
	const originals = $derived(new Map(source?.entries?.map(entry => [entry.row.faction_id, entry])));
	let lookup = $state<'primary' | 'target' | number>();
	let draft = $state(0);
	let count = $state(0);
	let failed = $state(false);
	let message = $state('');
	let reviewed = $state('');
	let proposal = $state.raw<Plan>();
	const plan = $derived(reviewed === signature ? proposal : undefined);
	let disposed = false;
	onDestroy(() => { disposed = true; });

	$effect(() => { dirty = signature !== initial && !draft; });
	function reset() {
		model = editorModel(source);
		search = '';
		assignmentIndex = 1;
		selectedOnly = false;
		proposal = lookup = undefined;
		message = '';
	}
	function preview(remove = false) {
		proposal = lookup = undefined;
		reviewed = signature;
		message = '';
		try {
			proposal = factionPlan(kind, model, source, page.nextMod, remove);
		} catch (e) { message = errorText(e); }
	}
	async function stage() {
		if (!plan || !edit || staging || draft || failed || !confirm(plan.title + (selected.size ? ' including all ' + selected.size + ' selected NPCs' : '') + ' in a separate draft?')) return;
		staging = true;
		try {
			await stageFaction(api, kind, source, plan, (id, n) => { draft = id; count = n; }, () => disposed);
		} catch (e) {
			message = errorText(e);
			failed = true;
		} finally {
			if (!disposed) staging = false;
		}
	}
	function choose(id: string) {
		if (lookup === 'primary') model.primary = id;
		else if (lookup === 'target') model.target = id;
		else if (typeof lookup === 'number' && model.entries[lookup]) model.entries[lookup].faction_id = id;
		lookup = undefined;
	}
	function navigate(e: MouseEvent) {
		if (e.ctrlKey || e.metaKey || e.shiftKey || e.altKey) return;
		if (staging || (dirty && !confirm('Discard the unsaved faction edits?'))) e.preventDefault();
	}
</script>

{#snippet references(title: string, rows: Reference[] | undefined, table: string)}
	{#if rows?.length}
		<h4>{title}</h4>
		<ul>
			{#each rows as row}
				<li>
					<a onclick={navigate} href={table === 'npc_faction' ? href('/factions', { mode: 'npc', id: row.id })
						: href('/content/' + table + '/row', { key: keyParam({ id: row.id }) })}>{row.name} (#{row.id})</a>
					{row.extra}
				</li>
			{/each}
		</ul>
	{/if}
{/snippet}
{#snippet picker(location: 'target' | 'primary' | number)}
	{#if edit}
		<button onclick={() => lookup = lookup === location ? undefined : location}>
			{lookup === location ? 'Close lookup' : location === 'target' ? 'Choose template' : location === 'primary' ? 'Choose primary' : 'Choose faction ' + (location + 1)}
		</button>
		{#if lookup === location}<FactionPicker kind={location === 'target' ? 'npc' : 'player'} pick={choose} />{/if}
	{/if}
{/snippet}

<section class="panel" aria-label="Faction details">
	<h2>{source ? '#' + source.row.id + ' ' + source.row.name : player ? 'Create player faction' : 'Create NPC template'}</h2>
	<fieldset class="panel" disabled={!edit || staging || !!draft || failed}>
		<legend>{player ? 'Player faction' : 'NPC behavior'}</legend>
		<div class="row">
			{#if !source}
				<label>Faction ID <input bind:value={model.id} /></label>
				<button disabled={!page.nextId} onclick={() => model.id = page.nextId}>Suggest free ID</button>
				<span>Suggested IDs are not reserved.</span>
			{/if}
			<label>{player ? 'Faction name' : 'Template name'} <input bind:value={model.name} /></label>
			{#if player}
				<label>Base standing <input bind:value={model.base} /></label>
			{:else}
				<label>Primary faction ID <input bind:value={model.primary} /></label>
				{#if model.primary === source?.row.primaryfaction}{source?.primaryName ?? ''}{/if}
				{@render picker('primary')}
				<label><input type="checkbox" bind:checked={model.ignore} /> Ignore primary assist</label>
			{/if}
		</div>
		{#if player}
			<h3>Race, class and deity modifiers</h3>
			{#each model.modifiers as m, i}
				{@const options = targets[m.kind] ?? {}}
				<div class="row">
					<label>Type
						<select aria-label={'Modifier type ' + (i + 1)} value={m.kind}
							onchange={e => { m.kind = e.currentTarget.value; m.target = m.kind === 'd' ? '396' : '1'; }}>
							{#if !Object.hasOwn(modifierKinds, m.kind)}<option value={m.kind}>Legacy {m.kind}</option>{/if}
							{#each Object.entries(modifierKinds) as [key, name]}<option value={key}>{name}</option>{/each}
						</select>
					</label>
					<label>Target
						<select aria-label={'Modifier target ' + (i + 1)} bind:value={m.target}>
							{#if !Object.hasOwn(options, m.target)}
								<option value={m.target}>{m.target ? 'Custom #' + m.target : 'Choose target'}</option>
							{/if}
							{#each Object.entries(options) as [key, name]}<option value={key}>{name} (#{key})</option>{/each}
						</select>
					</label>
					<label>ID <input aria-label={'Modifier ID ' + (i + 1)} bind:value={m.target} /></label>
					<label>Amount <input aria-label={'Modifier amount ' + (i + 1)} bind:value={m.amount} /></label>
					{#if edit}
						<select aria-label={'Modifier preset ' + (i + 1)} value={presets.map(String).includes(m.amount) ? m.amount : ''}
							onchange={e => { if (e.currentTarget.value) m.amount = e.currentTarget.value; }}>
							<option value="">Custom</option>
							{#each presets as amount}<option value={String(amount)}>{amount > 0 ? '+' : ''}{amount}</option>{/each}
						</select>
						<button onclick={() => model.modifiers.splice(i + 1, 0, { ...m, id: '', target: '' })}>Copy modifier {i + 1}</button>
						<button onclick={() => model.modifiers.splice(i, 1)}>Remove modifier {i + 1}</button>
					{/if}
				</div>
			{/each}
			{#if edit}
				<button onclick={() => model.modifiers.push({ id: '', kind: 'r', target: '1', amount: '0' })}>Add modifier</button>
			{/if}
			<h3>Faction limits</h3>
			<label><input type="checkbox" bind:checked={model.useBounds} /> Use faction bounds</label>
			{#if model.useBounds}
				<div class="row">
					{#each boundKeys as field, i}
						<label>{i === 0 ? 'Minimum standing' : i === 1 ? 'Maximum standing' : 'Heroic ' + (i - 1)}
							<input bind:value={model.bounds[field]} />
						</label>
					{/each}
				</div>
				<progress max="100" value={bounds.position} aria-label="Base position"></progress> {bounds.status}
			{:else}
				<p class="muted">Zone defaults are −2000 to 2000.</p>
			{/if}
		{:else}
			<h3>Faction standings</h3>
			<p>NPC reaction applies to other NPCs. A negative value is hostile and a positive value is allied.</p>
			{#each model.entries as entry, i}
				{@const original = originals.get(entry.faction_id)}
				<div class="row">
					<label>Faction <input aria-label={'Standing faction ID ' + (i + 1)} bind:value={entry.faction_id} /></label>
					{#if original}<span>{original.name ?? 'Missing faction'}</span>{/if}
					{@render picker(i)}
					<label>Player change <input aria-label={'Player change ' + (i + 1)} bind:value={entry.value} /></label>
					<label>NPC reaction
						<select aria-label={'NPC reaction ' + (i + 1)} bind:value={entry.npc_value}>
							{#if !Object.hasOwn(reactions, entry.npc_value)}
								<option value={entry.npc_value}>{Number(entry.npc_value) < 0 ? 'Hostile' : 'Ally'} ({entry.npc_value})</option>
							{/if}
							{#each Object.entries(reactions) as [key, name]}<option value={key}>{name} ({key})</option>{/each}
						</select>
					</label>
					<label>Standing update
						<select aria-label={'Standing update ' + (i + 1)} bind:value={entry.temp}>
							{#if !updates[Number(entry.temp)]}<option value={entry.temp}>Legacy #{entry.temp}</option>{/if}
							{#each updates as name, j}<option value={String(j)}>{name}</option>{/each}
						</select>
					</label>
					{#if edit}
						<button onclick={() => { lookup = undefined; model.entries.splice(i + 1, 0, { ...entry, faction_id: '' }); }}>Copy standing {i + 1}</button>
						<button onclick={() => { lookup = undefined; model.entries.splice(i, 1); }}>Remove standing {i + 1}</button>
					{/if}
				</div>
			{/each}
			{#if edit}
				<button onclick={() => model.entries.push({ faction_id: '', value: '0', npc_value: '0', temp: '0' })}>Add standing</button>
			{/if}
		{/if}
	</fieldset>
	{#if npcs.length}
		<h3>Assigned NPCs ({npcs.length})</h3>
		<div class="row">
			<label>Assigned NPC name or ID <input type="search" bind:value={search} oninput={() => assignmentIndex = 1} /></label>
			{#if edit}
				<label><input type="checkbox" bind:checked={selectedOnly} onchange={() => assignmentIndex = 1} /> Selected NPCs only</label>
			{/if}
			<span>{list.total} matches</span>
		</div>
		<fieldset class="panel" disabled={staging || !!draft || failed}>
			<legend>Assignments</legend>
			{#if edit}
				<div class="row">
					<label><input type="checkbox" disabled={!list.rows.length || !list.canSelectPage}
						checked={!!list.rows.length && list.checked === list.rows.length}
						onchange={e => model.selected = toggleAssignments(model.selected, list.rows, e.currentTarget.checked)} />
						{list.rows.length === npcs.length ? 'Select all NPCs' : 'Select page NPCs'}</label>
					<button disabled={!selected.size} onclick={() => { model.selected = []; selectedOnly = false; assignmentIndex = 1; }}>
						Clear NPC selection
					</button>
					<label>Target template ID <input bind:value={model.target} /></label>
					{@render picker('target')}
				</div>
				<p>{selected.size} selected across all pages ({selected.size - list.checked} outside this page).
					Select up to {assignmentLimit} per draft. Target 0 unassigns them.</p>
				{#if !list.canSelectPage}<p class="notice">Selecting this whole page would exceed the draft limit. Choose individual NPCs or reduce your selection.</p>{/if}
			{/if}
			<div class="scroll">
				{#each list.rows as npc (npc.id)}
					<div class="row">
						{#if edit}<input aria-label={'Select NPC #' + npc.id} type="checkbox" checked={selected.has(npc.id)}
							disabled={!selected.has(npc.id) && selected.size >= assignmentLimit}
							onchange={e => model.selected = toggleAssignments(model.selected, [npc], e.currentTarget.checked)} />{/if}
						<a onclick={navigate} href={href('/content/npc_types/row', { key: keyParam({ id: npc.id }) })}>{npc.name} (#{npc.id})</a>
						Level {npc.level} · Race #{npc.race} · Class #{npc.class}
					</div>
				{:else}
					<p>No matching assignments.</p>
				{/each}
			</div>
		</fieldset>
		<div class="row">
			<button disabled={list.current === 1} onclick={() => assignmentIndex = 1}>First NPCs</button>
			<button disabled={list.current === 1} onclick={() => assignmentIndex = list.current - 1}>Previous NPCs</button>
			Page {list.current} of {list.pages}
			<button disabled={list.current === list.pages} onclick={() => assignmentIndex = list.current + 1}>Next NPCs</button>
			<button disabled={list.current === list.pages} onclick={() => assignmentIndex = list.pages}>Last NPCs</button>
		</div>
	{/if}
	{#if source}
		<h3>Published references</h3>
		{#if player}
			<p>Primary {source.counts.primary} · Standing {source.counts.standings} · Items {source.counts.items} · Associations {source.counts.associations}</p>
			{@render references('NPC templates', source.templates, 'npc_faction')}
			{@render references('Items', source.items, 'items')}
		{/if}
		<p>Task rewards {source.counts.tasks}. Up to 50 examples per category.</p>
		{@render references('Reward tasks', source.tasks, 'tasks')}
	{/if}
	{#if edit}
		<p>Review changes in a separate draft. Published references and player data can block deletion.</p>
		{#if !draft && !failed}
			<div class="row">
				<button disabled={staging} onclick={() => preview()}>Preview faction changes</button>
				<button disabled={staging} onclick={reset}>Reset editor</button>
				{#if source}
					<button disabled={staging || dirty || referenced(kind, source)} onclick={() => preview(true)}>Delete {player ? 'faction' : 'template'}</button>
				{/if}
			</div>
		{/if}
		{#if plan}
			<h3>{plan.title}</h3>
			{#if selected.size}
				<p>Move all {selected.size} selected NPCs across every page and filter to {model.target === '0' ? 'unassigned' : 'template #' + model.target}.</p>
			{/if}
			<ol class="scroll">
				{#each plan.changes as change}
					<li>{change.put.op} {change.put.table} {keyText(change.put.key)}
						{#if change.put.row} · {keyText(change.put.row)}{/if}</li>
				{/each}
			</ol>
			{#if !draft && !failed}
				<button disabled={staging} onclick={stage}>Stage faction draft</button>
			{/if}
			{#if draft}
				<p role="status">Confirmed {count} of {plan.changes.length} rows in <a href={'#/changesets/' + draft}>draft #{draft}</a>.</p>
			{:else if staging}
				<p role="status">Checking published records…</p>
			{/if}
		{/if}
		{#if message && reviewed === signature}
			<p role="alert" class="error">{message} {failed ? 'Inspect change sets for an incomplete draft and reload before retrying.' : ''}</p>
		{/if}
	{/if}
</section>

<style>
	input:not([type="checkbox"]) { width: 9rem; }
	.scroll { max-height: 24rem; overflow: auto; }
</style>
