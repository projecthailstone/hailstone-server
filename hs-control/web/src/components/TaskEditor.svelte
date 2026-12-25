<script lang="ts">
	import { onDestroy, untrack } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText, keyText } from '../lib/format';
	import { href } from '../lib/router';
	import { keyParam } from '../lib/rowform';
	import { coins } from '../lib/merchants';
	import type { RowValues } from '../lib/api-types';
	import {
		taskTypes, activityTypes, experienceHint, timerHint, pickers, taskModel, cloneTask, activityLabel, activityLimit,
		changeActivity, taskPlan, stageTask, pickedValue, type ActivityAction, type Picker, type TaskData, type TaskPlan,
	} from '../lib/tasks';
	import TaskJournal from './TaskJournal.svelte';
	import TaskPicker from './TaskPicker.svelte';

	let { source, nextId, dirty = $bindable(), staging = $bindable() }: {
		source?: TaskData; nextId: string; dirty: boolean; staging: boolean;
	} = $props();
	let model = $state(untrack(() => taskModel(nextId, source)));
	const initial = untrack(() => JSON.stringify(model));
	const signature = $derived(JSON.stringify(model));
	const row = $derived(model.row);
	let index = $state(0);
	const activity = $derived(model.activities[index]);
	const size = $derived(model.activities.length);
	const zeroGoals = $derived(model.activities.filter(a => a.goalcount === '0').map(a => '#' + a.activityid));
	const edit = $derived(can('changes.edit') && source?.row.reward_method !== '3');
	let cloned = $state(false);
	let picker = $state<Picker>();
	let reviewed = $state('');
	let proposal = $state.raw<TaskPlan>();
	const plan = $derived(reviewed === signature ? proposal : undefined);
	let draft = $state(0);
	let count = $state(0);
	let failed = $state(false);
	let message = $state('');
	const locked = $derived(!edit || staging || !!draft || failed);
	let copied = $state('');
	async function copy(code: HTMLElement) {
		try {
			await navigator.clipboard.writeText(code.textContent ?? '');
			copied = 'Lua example copied.';
		} catch {
			if (code.isConnected) window.getSelection()?.selectAllChildren(code);
			copied = 'Clipboard unavailable. Copy the selected code manually.';
		}
	}
	let disposed = false;
	onDestroy(() => { disposed = true; });
	$effect(() => { dirty = signature !== initial && !draft; });

	function clear() {
		proposal = picker = undefined;
		message = '';
	}
	function reset() {
		clear();
		model = taskModel(nextId, source);
		index = 0;
		cloned = false;
	}
	function change(action: ActivityAction) {
		clear();
		try {
			const result = changeActivity(model, index, action);
			model = result.model;
			index = result.index;
		} catch (e) { message = errorText(e); }
	}
	function choose(target: RowValues, field: Picker, id: string) {
		clear();
		try { target[field] = pickedValue(field, target[field], id); }
		catch (e) { message = errorText(e); }
	}
	function preview(remove = false) {
		clear();
		reviewed = signature;
		try { proposal = taskPlan(model, source, cloned, remove); }
		catch (e) { message = errorText(e); }
	}
	async function stage() {
		if (locked || !plan || !confirm(plan.title + ' in a separate draft?')) return;
		staging = true;
		try {
			await stageTask(api, source, plan, (id, n) => { draft = id; count = n; }, () => disposed);
		} catch (e) {
			message = errorText(e);
			failed = true;
		} finally { if (!disposed) staging = false; }
	}
</script>

{#snippet field(target: RowValues, key: string, label: string, fixed = false)}
	<label>{label} <input aria-label={label} value={target[key] ?? ''} disabled={fixed} oninput={e => target[key] = e.currentTarget.value} /></label>
{/snippet}
{#snippet flag(target: RowValues, key: string, label: string)}
	<label><input type="checkbox" checked={target[key] === '1'} onchange={e => target[key] = e.currentTarget.checked ? '1' : '0'} /> {label}</label>
{/snippet}
{#snippet pick(target: RowValues, key: Picker, label: string)}
	<div class="row">
		{@render field(target, key, label)}
		{#if edit}<button aria-expanded={picker === key} onclick={() => picker = picker === key ? undefined : key}>Find {pickers[key][1]}</button>{/if}
	</div>
	{#if target[key] && target[key] !== '0' && !key.endsWith('_group')}
		{@const delimiter = key === 'zones' ? ';' : '|'}
		{@const list = target[key]!.split(delimiter)}
		<div class="row">
			{#each list.slice(0, 100) as entry, i}
				{@const token = key === 'reward_id_list' ? entry.split(',')[0] : entry}
				{#if /^[1-9]\d*$/.test(token)}
					<a target="_blank" rel="noreferrer" href={key === 'zones' ? href('/zone-map', { q: token })
						: href('/content/' + (key === 'npc_match_list' ? 'npc_types' : 'items') + '/row', { key: keyParam({ id: token }) })}>{entry}</a>
				{:else}{entry}{/if}
				{#if edit}<button aria-label={'Remove ' + entry + ' from ' + label}
					onclick={() => target[key] = list.filter((_, j) => i !== j).join(delimiter)}>×</button>{/if}
			{/each}
			{#if list.length > 100}<span>Showing the first 100 entries.</span>{/if}
		</div>
	{/if}
	{#if picker === key}<TaskPicker field={key} pick={id => choose(target, key, id)} />{/if}
{/snippet}
{#snippet select(target: RowValues, key: string, label: string, options: Record<string,string>)}
	<label>{label}
		<select aria-label={label} bind:value={target[key]}>
			{#each Object.entries(options) as [id, text]}<option value={id}>{text} ({id})</option>{/each}
			{#if !Object.hasOwn(options, target[key] ?? '')}<option value={target[key]}>Unknown ({target[key]})</option>{/if}
		</select>
	</label>
{/snippet}
{#snippet reference(target: RowValues, key: string, label: string)}
	<label>{label}
		<select aria-label={label} bind:value={target[key]}>
			<option value="-1">None</option>
			{#each model.activities as a}<option value={a.activityid}>{activityLabel(a)}</option>{/each}
			{#if target[key] !== '-1' && !model.activities.some(a => a.activityid === target[key])}
				<option value={target[key]}>Missing #{target[key]}</option>
			{/if}
		</select>
	</label>
{/snippet}

<section class="panel" aria-label="Task details">
	<h2>{source && !cloned ? 'Task #' + row.id : cloned ? 'Clone of task #' + source?.row.id : 'New task'}</h2>
	{#if source && !cloned && source.sets.length}
		<p>Task sets · {source.sets.map(s => '#' + s.id).join(', ')}. Remove links before deleting.</p>
	{/if}
	{#if source?.row.reward_method === '3'}
		<p>Selectable reward sets require separate management. This task is read-only.</p>
	{/if}
	{#if !source || cloned}
		<p>Suggested IDs are unreserved. Task set links are excluded.</p>
	{/if}
	<details>
		<summary>Quest journal preview</summary>
		{#key signature}<TaskJournal {model} />{/key}
	</details>
	<fieldset disabled={locked}>
		<legend>Definition</legend>
		<div class="row">
			{@render field(row, 'id', 'Task ID', !!source && !cloned)}
			{@render field(row, 'title', 'Task title')}
			{@render select(row, 'type', 'Task type', taskTypes)}
			{@render flag(row, 'enabled', 'Enabled')}
			{@render flag(row, 'repeatable', 'Repeatable')}
		</div>
		<label>Task description <textarea rows="3" bind:value={row.description}></textarea></label>
		<div class="row">
			{@render field(row, 'min_level', 'Minimum level')}
			{@render field(row, 'max_level', 'Maximum level')}
			{@render field(row, 'level_spread', 'Level spread')}
			{@render field(row, 'min_players', 'Minimum players')}
			{@render field(row, 'max_players', 'Maximum players')}
			{@render field(row, 'dz_template_id', 'Dynamic zone template')}
			{@render reference(row, 'lock_activity_id', 'Lock activity')}
		</div>
		<p class="muted">The lock controls when a shared task stops accepting members. Class restrictions are unavailable on this server.</p>
	</fieldset>
	<fieldset disabled={locked}>
		<legend>Timers</legend>
		<div class="row">
			{@render field(row, 'duration', 'Duration (seconds)')} {timerHint(row.duration)}
			{@render select(row, 'duration_code', 'Duration code', {0:'None',1:'Short',2:'Medium',3:'Long'})}
		</div>
		{#each ['replay', 'request'] as group}
			{@render pick(row, group === 'request' ? 'request_timer_group' : 'replay_timer_group', group === 'request' ? 'Request timer group' : 'Replay timer group')}
			{@render field(row, group + '_timer_seconds', group === 'request' ? 'Request timer (seconds)' : 'Replay timer (seconds)')} {timerHint(row[group + '_timer_seconds'])}
		{/each}
	</fieldset>
	<fieldset disabled={locked}>
		<legend>Rewards</legend>
		{#if row.reward_method === '3'}
			<p>Reward method · Selectable (3)</p>
		{:else}
			{@render select(row, 'reward_method', 'Reward method', {0:'Automatic',2:'Quest'})}
		{/if}
		{@render pick(row, 'reward_id_list', 'Reward items')}
		<p class="muted">Separate item IDs with | and include charges after a comma, e.g. 501,2|502.</p>
		<div class="row">
			{@render field(row, 'cash_reward', 'Cash (copper)')} {coins(row.cash_reward)}
			{@render field(row, 'exp_reward', 'Experience')} {experienceHint(row.exp_reward)}
			{@render field(row, 'reward_point_type', 'Alternate currency ID')}
			{@render field(row, 'reward_points', 'Reward points')}
			{@render field(row, 'faction_reward', 'Faction reward')}
			{@render field(row, 'faction_amount', 'Faction amount')}
		</div>
		<p class="muted">A zero faction amount uses an NPC faction template. A nonzero amount uses a player faction ID.</p>
		<label>Reward text <textarea bind:value={row.reward_text}></textarea></label>
		<label>Completion emote <textarea bind:value={row.completion_emote}></textarea></label>
	</fieldset>
	<h3>Activities ({size} of {activityLimit})</h3>
	{#if zeroGoals.length}
		<p role="status">Zero goal count on {zeroGoals.join(', ')}. Check how these objectives advance before publishing.</p>
	{/if}
	{#if activity}
		<label>Activity
			<select aria-label="Activity" value={activity.activityid} onchange={e => {
				picker = undefined;
				index = model.activities.findIndex(a => a.activityid === e.currentTarget.value);
			}}>
				{#each model.activities as a}<option value={a.activityid}>{activityLabel(a)}</option>{/each}
			</select>
		</label>
	{/if}
	{#if edit}
		<div class="row">
			<button disabled={locked || size >= activityLimit} onclick={() => change('Add')}>Add activity</button>
			<button disabled={locked || !activity || size >= activityLimit} onclick={() => change('Clone')}>Clone activity</button>
			<button disabled={locked || !index} onclick={() => change('Up')}>Move activity up</button>
			<button disabled={locked || index + 1 >= size} onclick={() => change('Down')}>Move activity down</button>
			<button disabled={locked || !activity} onclick={() => change('Remove')}>Remove activity</button>
			<button disabled={locked || !activity} onclick={() => change('Reindex')}>Reindex activities</button>
		</div>
		<p class="muted">All steps at zero use sequential order. Explicit prerequisites override step order. Moving activities preserves each slot’s step and updates prerequisites and locks. Check Lua scripts for hardcoded activity IDs.</p>
	{/if}
	{#if activity}
		<fieldset disabled={locked}>
			<legend>{activityLabel(activity)}</legend>
			<div class="row">
				{@render select(activity, 'activitytype', 'Activity type', activityTypes)}
				{@render select(activity, 'goalmethod', 'Goal method', {0:'Automatic',2:'Quest'})}
				{@render field(activity, 'goalcount', 'Goal count')}
				{@render field(activity, 'step', 'Step')}
				{@render reference(activity, 'req_activity_id', 'Prerequisite')}
				{@render flag(activity, 'optional', 'Optional')}
				{@render field(activity, 'list_group', 'List group')}
			</div>
			<label>Activity description <textarea bind:value={activity.description_override}></textarea></label>
			{@render field(activity, 'target_name', 'Target name')}
			{@render field(activity, 'item_list', 'Displayed item list')}
			{@render pick(activity, 'item_id_list', 'Item match list')}
			{@render pick(activity, 'npc_match_list', 'NPC match list')}
			<p class="muted">Separate item IDs and NPC matches with |. NPC matches can include name fragments.</p>
			{@render pick(activity, 'zones', 'Zones')}
			<div class="row">
				{@render field(activity, 'zone_version', 'Zone version')}
				{@render field(activity, 'dz_switch_id', 'Dynamic zone switch')}
				{@render field(activity, 'skill_list', 'Skill list')}
				{@render field(activity, 'spell_list', 'Spell list')}
			</div>
			<p class="muted">Separate zones, skills and spells with a semicolon. Version -1 covers all versions.</p>
			<div class="row">
				{#each ['x','y','z'] as axis}
					{@render field(activity, 'min_' + axis, 'Minimum ' + axis.toUpperCase())}
					{@render field(activity, 'max_' + axis, 'Maximum ' + axis.toUpperCase())}
				{/each}
			</div>
		</fieldset>
		{#if /^[1-9]\d*$/.test(row.id ?? '')}
			<h4>Lua examples</h4>
			{#each ['client:AssignTask(' + row.id + ')', 'client:TaskSelector({' + row.id + '})',
				...(activity.goalmethod === '2' ? ['client:UpdateTaskActivity(' + row.id + ', ' + activity.activityid + ', 1)'] : [])] as example}
				<div class="row">
					<code>{example}</code>
					<button aria-label={'Copy ' + example} onclick={e => copy(e.currentTarget.previousElementSibling as HTMLElement)}>Copy</button>
				</div>
			{/each}
			{#if copied}<p role="status">{copied}</p>{/if}
			<a href="#/quest-api?q=task" target="_blank" rel="noreferrer">Lua task API</a>
		{/if}
	{/if}
	{#if edit}
		<p>Existing player progress can prevent deletion, disabling, type changes and objective edits. Staging creates a separate draft for review.</p>
		{#if !draft && !failed}
			<div class="row">
				<button disabled={staging} onclick={() => preview()}>Preview task changes</button>
				<button disabled={staging} onclick={reset}>Reset editor</button>
				{#if source && !cloned}
					<button disabled={staging} onclick={() => { clear(); model = cloneTask(model, nextId); cloned = true; }}>Clone task</button>
					<button disabled={staging || dirty || !!source.sets.length} onclick={() => preview(true)}>Delete task</button>
				{/if}
			</div>
		{/if}
		{#if plan}
			<h3>{plan.title}</h3>
			<ol>
				{#each plan.changes as change}
					<li>{change.put.op} {change.put.table} {keyText(change.put.key)}
						{#if change.put.row} · {keyText(change.put.row)}{/if}</li>
				{/each}
			</ol>
			{#if !draft && !failed}<button disabled={staging} onclick={stage}>Stage task draft</button>{/if}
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
	fieldset { margin-block: .8rem; min-width: 0; border: 1px solid var(--border, #737b86); }
	textarea { width: 100%; }
	select { max-width: 100%; }
	li { overflow-wrap: anywhere; }
</style>
