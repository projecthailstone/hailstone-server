<script lang="ts">
	import { onDestroy, untrack } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText, keyText } from '../lib/format';
	import { href } from '../lib/router';
	import { keyParam } from '../lib/rowform';
	import { roleKeys, roles, skills } from '../lib/recipes';
	import { checkLearningBit, cloneRecipe, containers, currentEntries, newEntry, recipeModel, recipePlan, stageRecipe, suggestions,
		type Item, type RecipeData, type RecipePage, type RecipePlan, type Role } from '../lib/tradeskills';
	import TaskPicker from './TaskPicker.svelte';

	let { source, page, skill, dirty = $bindable(), staging = $bindable() }: {
		source?: RecipeData; page: RecipePage; skill:string; dirty:boolean; staging:boolean;
	} = $props();
	const edit = $derived(can('changes.edit'));
	const next = $derived(source?.nextId ?? page.nextId);
	const first = $derived(source?.nextEntry ?? page.nextEntry);
	const initialSkill = untrack(() => skill);
	let model = $state(untrack(() => recipeModel(next, initialSkill, source)));
	const initial = untrack(() => JSON.stringify(model));
	const signature = $derived(JSON.stringify(model));
	const row = $derived(model.row);
	const entries = $derived(currentEntries(model));
	const slots = $derived(entries.reduce((n,e) => n + Number(e.componentcount),0));
	const originalItems = $derived(new Set([source?.row.learned_by_item_id,...(source?.entries.map(e => e.item_id) ?? [])]));
	const originals = $derived(new Map(source?.entries.map(e => [e.id!,e])));
	let items = $state<Record<string,Item>>(untrack(() => ({ ...source?.items })));
	let picker = $state<Role | 'learning'>();
	let dragged = $state<(Item & {id:string}) | undefined>();
	let cloned = $state(false);
	let container = $state('');
	let proposal = $state.raw<RecipePlan>();
	let reviewed = $state('');
	const plan = $derived(reviewed === signature ? proposal : undefined);
	let draft = $state(0);
	let count = $state(0);
	let failed = $state(false);
	let message = $state('');
	const locked = $derived(!edit || staging || !!draft || failed);
	let disposed = false;
	onDestroy(() => { disposed = true; });
	$effect(() => { dirty = signature !== initial && !draft; });

	function clear() {
		dragged = undefined;
		proposal = picker = undefined;
		message = '';
	}
	function reset() {
		clear();
		model = recipeModel(next,initialSkill,source);
		container = '';
		cloned = false;
	}
	function clone() {
		clear();
		try {
			model = cloneRecipe(model,next,first);
			cloned = true;
		} catch (e) { message = errorText(e); }
	}
	function add(role: Role | 'learning', id: string, item?: Item) {
		if (locked) return;
		clear();
		try {
			if (item) items[id] = { name:item.name,icon:item.icon };
			if (role === 'learning') row.learned_by_item_id = id;
			else model.entries.push(newEntry(model,first,role,id));
		} catch (e) { message = errorText(e); }
	}
	function remove(id: string) {
		clear();
		if (cloned || !originals.has(id)) model.entries = model.entries.filter(e => e.id !== id);
		else if (model.removed.includes(id)) model.removed = model.removed.filter(v => v !== id);
		else model.removed.push(id);
	}
	function preview(remove = false) {
		clear();
		reviewed = signature;
		try { proposal = recipePlan(model,source,cloned,remove); }
		catch (e) { message = errorText(e); }
	}
	async function stage() {
		if (locked || !plan || !confirm(plan.title + ' in a separate draft?')) return;
		staging = true;
		try {
			await stageRecipe(api,source,plan,(id,n) => { draft = id; count = n; },() => disposed);
		} catch (e) {
			message = errorText(e);
			failed = true;
		} finally { if (!disposed) staging = false; }
	}
</script>

{#snippet field(key:string, label:string, fixed = false)}
	<label>{label} <input aria-label={label} disabled={fixed} value={row[key] ?? ''} oninput={e => row[key] = e.currentTarget.value} /></label>
{/snippet}
{#snippet item(id:string, world = false)}
	{#if world && Object.hasOwn(containers,id)}
		{containers[id]} (#{id})
	{:else if Object.hasOwn(items,id)}
		<a target="_blank" rel="noreferrer" href={href('/content/items/row',{key:keyParam({id})})}>{items[id].name} (#{id})</a>
		{#if items[id].icon}<span class="muted"> · Icon {items[id].icon}</span>{/if}
	{:else if !world && originalItems.has(id)}
		<span class="warn">Missing item #{id}</span>
	{:else if /^\d+$/.test(id)}
		<span class="muted">Unverified {world ? 'container' : 'item'} #{id}</span>
	{/if}
{/snippet}

<section class="panel" aria-label="Recipe details">
	<h2>{source && !cloned ? 'Recipe #' + row.id : cloned ? 'Clone of recipe #' + source?.row.id : 'New recipe'}</h2>
	{#if source && !cloned}
		<p>Published recipe. <a onclick={e => {
			if (staging || (dirty && !confirm('Discard the unsaved recipe edits?'))) e.preventDefault();
		}} href={href('/content/tradeskill_recipe/row', { key:keyParam({id:source.row.id}) })}>View with the current draft</a></p>
	{:else}
		<p>Suggested IDs are unreserved. Verify enabled recipes for duplicate combines before publishing.</p>
	{/if}
	<fieldset disabled={locked}>
		<legend>Recipe</legend>
		<div class="row">
			{@render field('id','Recipe ID',!!source && !cloned)}
			{@render field('name','Recipe name')}
			<label>Recipe skill
				<select aria-label="Recipe skill" bind:value={row.tradeskill}>
					{#if !skills[row.tradeskill ?? '']}<option value={row.tradeskill}>Unknown ({row.tradeskill})</option>{/if}
					{#each Object.entries(skills) as [id,name]}<option value={id}>{name} ({id})</option>{/each}
				</select>
			</label>
			{#each Object.entries({skillneeded:'Skill needed',trivial:'Trivial'}) as [key,label]}
				<div>
					{@render field(key,label)}
					<input type="range" min="0" max="350" aria-label={label + ' slider'} value={Number(row[key])}
						disabled={Number(row[key]) > 350} oninput={e => row[key] = e.currentTarget.value} />
				</div>
			{/each}
		</div>
		<div class="row">
			{#each Object.entries({ enabled:'Enabled', quest:'Quest combine', nofail:'Never fail', replace_container:'Replace container' }) as [key,label]}
				<label><input type="checkbox" checked={row[key] === '1'} onchange={e => row[key] = e.currentTarget.checked ? '1' : '0'} /> {label}</label>
			{/each}
		</div>
		<div class="row">
			{@render field('must_learn','Learning flags')}
			{#each Object.entries({ 1:'Learning mode 1 or 5', 2:'Learning mode 2 or 6', 16:'Suppress learn message', 32:'Unlisted' }) as [bit,label]}
				<label><input type="checkbox" checked={!!(Number(row.must_learn) & Number(bit))}
					disabled={!/^\d+$/.test(row.must_learn ?? '') || Number(row.must_learn) > 63}
					onchange={e => row.must_learn = checkLearningBit(row.must_learn,Number(bit),e.currentTarget.checked)} /> {label}</label>
			{/each}
		</div>
		<p class="muted">The low four bits control learning. A value of 1 in those bits blocks experimentation. Any nonzero value requires learning before auto-combine.</p>
		<div class="row">
			{@render field('learned_by_item_id','Learned by item ID')}
			{#if Number(row.learned_by_item_id) > 0}{@render item(row.learned_by_item_id!)}{/if}
			{#if edit}
				<button onclick={() => picker = picker === 'learning' ? undefined : 'learning'}>Find learning item</button>
				<button onclick={() => { picker = undefined; row.learned_by_item_id = '0'; }}>Clear learning item</button>
			{/if}
		</div>
		{#if picker === 'learning'}<TaskPicker field="reward_id_list" pick={(id,data) => add('learning',id,data)} />{/if}
		<div class="row">
			{@render field('min_expansion','Minimum expansion')}
			{@render field('max_expansion','Maximum expansion')}
			{@render field('content_flags','Required flags')}
			{@render field('content_flags_disabled','Excluded flags')}
		</div>
		<label>Notes <textarea rows="2" bind:value={row.notes}></textarea></label>
	</fieldset>
	<h3>Recipe entries</h3>
	{#if entries.some(e => e.iscontainer !== '1' && e.item_id === '0')}
		<p class="warn">An item entry uses ID zero. Replace or remove that entry before staging.</p>
	{/if}
	{#if entries.some(e => e.iscontainer !== '1' && !Object.hasOwn(items,e.item_id ?? ''))}
		<p class="warn">Check unresolved items. Add missing definitions to the same draft before publication.</p>
	{/if}
	<p class:warn={!slots || slots > 10}>Component slots used: {slots} / 10</p>
	<p class="muted">An enabled recipe needs a container and 1–10 components. Include a success product unless this is a quest combine.</p>
	{#if edit}
		<fieldset disabled={locked}>
			<legend>Containers and items</legend>
			<div class="row">
				<label>World container
					<select aria-label="World container" bind:value={container}>
						<option value="">Choose a container</option>
						{#each Object.entries(containers) as [id,name]}<option value={id}>{name} (#{id})</option>{/each}
					</select>
				</label>
				<button disabled={!container} onclick={() => add('iscontainer',container)}>Add world container</button>
			</div>
			<div class="row">
				For {skills[row.tradeskill ?? ''] ?? 'this skill'}
				{#each suggestions[row.tradeskill ?? ''] ?? [] as id}
					<button disabled={entries.some(e => e.iscontainer === '1' && e.item_id === String(id))}
						onclick={() => add('iscontainer',String(id))}>{containers[id]}</button>
				{/each}
			</div>
			<div class="row">
				{#each roleKeys as role}
					<button aria-expanded={picker === role} class:drop={!!dragged}
						ondragover={e => { if (dragged) e.preventDefault(); }}
						ondrop={e => { e.preventDefault(); if (dragged) add(role, dragged.id, dragged); }}
						onclick={() => picker = picker === role ? undefined : role}>Add {roles[role].toLowerCase()}</button>
				{/each}
			</div>
			{#if picker && picker !== 'learning'}
				{#key picker}
					{@const role = picker}
					<p>Select a {roles[role].toLowerCase()} item or drag its Use button to another role above.</p>
					<TaskPicker field="reward_id_list" drag={item => dragged = item} pick={(id,data) => add(role,id,data)} />
				{/key}
			{/if}
		</fieldset>
	{/if}
	<div class="scroll">
		<table aria-label="Recipe entries">
			<thead><tr>
				<th>Entry</th><th>Item or container</th>
				{#each roleKeys as role}<th>{roles[role]}</th>{/each}
				{#if edit}<th>Actions</th>{/if}
			</tr></thead>
			<tbody>
				{#each model.entries as entry (entry.id)}
					{@const removed = model.removed.includes(entry.id!)}
					<tr class:removed>
						<td>#{entry.id}{#if cloned || !originals.has(entry.id!)} (new){:else if removed} (removed){:else if JSON.stringify(entry) !== JSON.stringify(originals.get(entry.id!))} (edited){/if}</td>
						<td>
							{@render item(entry.item_id!,entry.iscontainer === '1')}
							{#if edit}<input aria-label={'Item ID #' + entry.id} disabled={locked || removed} bind:value={entry.item_id} />{/if}
						</td>
						{#each roleKeys as role}
							<td>
								{#if role === 'iscontainer'}
									<input aria-label={'Container #' + entry.id} type="checkbox" disabled={locked || removed} checked={entry.iscontainer === '1'}
										onchange={e => entry.iscontainer = e.currentTarget.checked ? '1' : '0'} />
								{:else}
									{@const label = roles[role] + ' #' + entry.id}
									{@const value = Number(entry[role])}
									<div class="quantity">
										{#if edit}
											<button aria-label={'Decrease ' + label} disabled={locked || removed || !(value > 0)}
												onclick={() => entry[role] = String(value - 1)}>−</button>
										{/if}
										<input aria-label={label} disabled={locked || removed} inputmode="numeric" bind:value={entry[role]} />
										{#if edit}
											<button aria-label={'Increase ' + label} disabled={locked || removed || !(value < (role === 'componentcount' ? 10 : 127))}
												onclick={() => entry[role] = String(value + 1)}>+</button>
										{/if}
									</div>
								{/if}
							</td>
						{/each}
						{#if edit}<td><button disabled={locked} onclick={() => remove(entry.id!)}>{removed ? 'Restore' : 'Remove'} entry #{entry.id}</button></td>{/if}
					</tr>
				{:else}<tr><td colspan={edit ? 8 : 7}>No entries.</td></tr>{/each}
			</tbody>
		</table>
	</div>
	{#if edit}
		<p>Staging creates a separate draft including these entries. Review and publish separately.</p>
		{#if !draft && !failed}
			<div class="row">
				<button disabled={staging} onclick={() => preview()}>Preview recipe changes</button>
				<button disabled={staging} onclick={reset}>Reset editor</button>
				{#if source && !cloned}
					<button disabled={staging} onclick={clone}>Clone recipe</button>
					<button disabled={staging || dirty} onclick={() => preview(true)}>Delete recipe</button>
				{/if}
			</div>
		{/if}
		{#if plan}
			<h3>{plan.title}</h3>
			<ol class="scroll">
				{#each plan.changes as change}
					<li>{change.put.op} {change.put.table} {keyText(change.put.key)}
						{#if change.put.row} · {keyText(change.put.row)}{/if}</li>
				{/each}
			</ol>
			{#if !draft && !failed}<button disabled={staging} onclick={stage}>Stage recipe draft</button>{/if}
			{#if draft}
				<p role="status">Confirmed {count} of {plan.changes.length} rows in <a href={'#/changesets/' + draft}>draft #{draft}</a>.</p>
			{:else if staging}
				<p role="status">Checking published records…</p>
			{/if}
		{/if}
		{#if message}<p role="alert" class="error">{message} {failed ? 'Inspect change sets for an incomplete draft and reload before retrying.' : ''}</p>{/if}
	{/if}
</section>

<style>
	fieldset { margin-block:.8rem; min-width:0; border:1px solid var(--border, #737b86); }
	textarea { width:100%; }
	.scroll { overflow:auto; max-height:30rem; }
	.drop { outline:2px dashed currentColor; }
	.quantity { display:flex; align-items:center; }
	.quantity button { padding:.25rem .4rem; }
	.quantity input { width:3.4rem; text-align:center; }
	td:nth-child(2) input { width:7rem; }
	.removed { opacity:.75; }
	li { overflow-wrap:anywhere; }
</style>
