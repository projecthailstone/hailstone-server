<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { utf8Bytes } from '../lib/columns';
	import { referenceChange, usageCounts, type ReferenceAction, type Usage } from '../lib/flagUsage';
	import type { Definition } from '../lib/api-types';

	let { usage, before, dirty, busy = $bindable(false), done }: {
		usage: Usage; before: Definition; dirty: boolean; busy: boolean; done: (result: string) => void;
	} = $props();
	const counts = $derived(usageCounts(usage));
	let filter = $state('');
	let action = $state<ReferenceAction>('');
	let token = $state('');
	let reason = $state('');
	let confirmation = $state('');
	let text = $state('');
	let choices = $state<Definition[]>([]);
	let selected = $state('');
	let position = $state(0);
	let more = $state(false);
	let searching = $state(false);
	let searched = $state(false);
	let error = $state('');
	let failed = $state(false);
	const replacement = $derived(choices.find(f => f.id === selected));
	const body = $derived(referenceChange(usage, before, action, token, confirmation, reason, replacement));
	const label = $derived(action === 'rename' ? 'Rename flag' : action === 'remove' ? 'Remove references' : 'Replace references');

	function clearChoices() {
		selected = '';
		choices = [];
		more = searched = false;
		position = 0;
	}

	function clearAction() {
		reason = confirmation = text = token = error = '';
		clearChoices();
	}

	async function search(offset: number) {
		if (searching || busy || utf8Bytes(text) > 100) return;
		searching = true;
		clearChoices();
		error = '';
		try {
			const result = await api.definitions('flags', text, offset);
			choices = result.rows.filter(f => f.id !== before.id);
			more = result.more;
			position = offset;
			searched = true;
		} catch (e) {
			error = errorText(e);
		} finally {
			searching = false;
		}
	}

	async function submit() {
		if (!can('changes.publish') || dirty || busy || searching || failed || !body) return;
		const target = action === 'rename' ? token : replacement?.flag_name;
		if (!confirm(label + ' for ' + before.flag_name + (target ? ' → ' + target : '') +
			' across all ' + counts.tables + ' affected tables? This writes directly to the database.')) return;
		busy = true;
		error = '';
		try {
			const result = await api.call<{ message: string }>('POST flags', { body });
			busy = false;
			done(result.message);
		} catch (e) {
			busy = false;
			failed = true;
			error = errorText(e);
		}
	}
</script>

<section class="panel" aria-label="Flag usage">
	<h3>Flag usage</h3>
	<p>{counts.tables} affected {counts.tables === 1 ? 'table' : 'tables'} · {counts.required} require enabled · {counts.disabled} require disabled</p>
	{#if usage.writable === false}<p class="notice">Renaming, deletion and reference changes are unavailable for this configuration.</p>{/if}
	{#if counts.tables}
		<label>Reference filter
			<select bind:value={filter}>
				<option value="">All references</option>
				<option value="content_flags">Requires enabled</option>
				<option value="content_flags_disabled">Requires disabled</option>
			</select>
		</label>
		<ul>
			{#each usage.rows.filter(u => u.count > 0 && (!filter || u.column === filter)) as u}
				<li>{u.table}.{u.column} · {u.count}
					{#if u.samples?.length} · Sample keys {u.samples.join(', ')}{/if}
				</li>
			{:else}
				<li>No references match this filter.</li>
			{/each}
		</ul>
		{#if usage.writable && usage.snapshot && can('changes.publish')}
			{#if dirty}<p>Save or reset definition edits before changing references.</p>{/if}
			<fieldset disabled={busy || searching || dirty || failed}>
				<legend>Change references</legend>
				<label>Reference action
					<select bind:value={action} onchange={clearAction}>
						<option value="">Choose an action</option>
						<option value="rename">Rename flag and update references</option>
						<option value="replace">Replace references</option>
						<option value="remove">Remove references</option>
					</select>
				</label>
				{#if action}
					<p class="notice">This changes every reference, including those hidden by the filter. Check scripts separately. Reload after saving.</p>
					{#if action === 'rename'}
						<label>New flag token <input maxlength="64" bind:value={token} /></label>
						<p>Use a distinct token with 1–64 letters, digits, underscores or dashes.</p>
					{:else}
						<p>The flag definition remains. Delete it separately after reviewing the changes.</p>
					{/if}
					{#if action === 'replace'}
						<div class="row">
							<label>Find replacement <input bind:value={text} oninput={clearChoices} /></label>
							<button disabled={utf8Bytes(text) > 100} onclick={() => search(0)}>Search replacements</button>
							{#if position}<button onclick={() => search(position - 50)}>Previous replacements</button>{/if}
							{#if more}<button onclick={() => search(position + 50)}>Next replacements</button>{/if}
						</div>
						{#if choices.length}
							<label>Replacement flag
								<select bind:value={selected}>
									<option value="">Choose a replacement</option>
									{#each choices as option}
										<option value={option.id}>{option.flag_name} · #{option.id} · {option.enabled === '1' ? 'Enabled' : 'Disabled'}</option>
									{/each}
								</select>
							</label>
						{:else if searched}
							<p>No alternative flags on this page.</p>
						{/if}
					{/if}
					<div class="row">
						<label>Confirm flag token <input placeholder={before.flag_name} autocomplete="off" bind:value={confirmation} /></label>
						<label>Reference reason <input bind:value={reason} /></label>
						<button class="danger" disabled={!body} onclick={submit}>{label}</button>
					</div>
				{/if}
			</fieldset>
		{/if}
	{:else}
		<p>No references found.</p>
	{/if}
	{#if error}<p class="error" role="alert">{error} {failed ? 'Refresh the flag before retrying.' : ''}</p>{/if}
</section>
