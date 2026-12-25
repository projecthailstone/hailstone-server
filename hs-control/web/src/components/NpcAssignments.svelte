<script lang="ts">
	import type { ColumnDesc, RowValues, TableDesc } from '../lib/api-types';
	import { checkValue } from '../lib/columns';
	import { errorText } from '../lib/format';
	import { assignments, choiceLimit, choiceQuery, namedFields, type Choices } from '../lib/npcAssignments';
	import type { NpcPage } from '../lib/npcSearch';
	import { api } from '../lib/state.svelte';

	let { values, t, inputDisabled, setValue }: {
		values: RowValues;
		t: TableDesc;
		inputDisabled: (column: ColumnDesc) => boolean;
		setValue: (column: ColumnDesc, value: string) => void;
	} = $props();

	const columns = $derived(new Map(t.columns.map(c => [c.name, c])));
	const named = $derived(namedFields.filter(item => columns.has(item.field)));
	const fields = $derived(assignments.filter(item => columns.has(item.field)));
	let options = $state.raw<Promise<NpcPage> | null>(null);
	let selected = $state('');
	const current = $derived(fields.find(item => item.field === selected) ?? fields[0]);
	const column = $derived(current && columns.get(current.field));
	let search = $state('');
	let offset = $state(0);
	let result = $state.raw<Promise<Choices> | null>(null);

	function loadNames() {
		options = api.call<NpcPage>('GET npc-search', { query: { options: '1', limit: '1' } });
	}

	function find(start: number) {
		const query = choiceQuery(current.field, search, start);
		if (!query) return;
		offset = start;
		result = api.call<Choices>('GET npc-choices', { query });
	}

	function choose(c: ColumnDesc, id: string) {
		if (inputDisabled(c) || checkValue(c, id)) return;
		setValue(c, id);
		result = null;
	}
</script>

{#if fields.length || named.length}
	<details class="panel" ontoggle={e => { if (e.currentTarget.open && named.length && !options) loadNames(); }}>
		<summary>NPC assignments</summary>
		<p class="muted">Look up published records. Changes here update the form for review before saving.</p>
		{#if options}
			{#await options}
				<p role="status">Loading names…</p>
			{:then page}
				{#if page.options}
					<div class="row">
						{#each named as item}
							{@const c = columns.get(item.field)}
							{@const choices = page.options[item.key]}
							{@const val = values[item.field] ?? ''}
							{#if c && choices}
								<label>{item.label}
									<select aria-label={item.label} value={val} disabled={inputDisabled(c)}
										onchange={e => choose(c, e.currentTarget.value)}>
										{#if !Object.hasOwn(choices, val)}
											<option value={val} disabled>{val ? 'Unknown #' + val : 'Unset'}</option>
										{/if}
										{#each Object.entries(choices) as [id, name]}
											<option value={id} disabled={!!checkValue(c, id)}>{name} (#{id})</option>
										{/each}
									</select>
								</label>
							{/if}
						{/each}
					</div>
				{:else}
					<p>Named options are unavailable. Use the numeric fields below.</p>
				{/if}
			{:catch error}
				<p role="alert" class="error">{errorText(error)}</p>
				<button type="button" onclick={loadNames}>Retry names</button>
			{/await}
		{/if}
		{#if column}
			<form onsubmit={e => { e.preventDefault(); find(0); }}>
				<div class="row">
					<label>Assignment field
						<select value={current.field} onchange={e => { selected = e.currentTarget.value; search = ''; result = null; }}>
							{#each fields as item}<option value={item.field}>{item.label}</option>{/each}
						</select>
					</label>
					<span>Current ID {values[current.field] ?? '—'}</span>
					{#if !inputDisabled(column)}
						<button type="button" disabled={!Number(values[current.field])} onclick={() => choose(column, '0')}>Clear assignment</button>
					{/if}
				</div>
				<div class="row">
					<label>Assignment search
						<input type="search" bind:value={search} placeholder="Name or ID" oninput={() => result = null} />
					</label>
					<button type="submit" disabled={!choiceQuery(current.field, search, 0)}>Find choices</button>
				</div>
			</form>
			{#if !choiceQuery(current.field, search, 0)}
				<p class="error">Use up to 80 UTF-8 bytes or an ID from 0 to 4294967295.</p>
			{/if}
			{#if result}
				{#await result}
					<p role="status">Searching…</p>
				{:then page}
					<div class="scroll">
						<table aria-label="Assignment choices">
							<thead><tr><th>ID</th><th>Name</th><th>{current.count}</th>{#if !inputDisabled(column)}<th>Choose</th>{/if}</tr></thead>
							<tbody>
								{#each page.items as item}
									<tr>
										<td>{item.id}</td><td>{item.name || '—'}</td><td>{item.count}</td>
										{#if !inputDisabled(column)}
											<td><button type="button" disabled={!!checkValue(column, item.id)}
												onclick={() => choose(column, item.id)}>Use #{item.id}</button></td>
										{/if}
									</tr>
								{:else}
									<tr><td colspan={inputDisabled(column) ? 3 : 4}>No matching choices.</td></tr>
								{/each}
							</tbody>
						</table>
					</div>
					<div class="row">
						<button type="button" disabled={!offset} onclick={() => find(offset - choiceLimit)}>Previous choices</button>
						<span>{page.total} matches</span>
						<button type="button" disabled={offset + choiceLimit >= page.total} onclick={() => find(offset + choiceLimit)}>Next choices</button>
					</div>
				{:catch error}
					<p role="alert" class="error">{errorText(error)}</p>
				{/await}
			{/if}
		{/if}
	</details>
{/if}

<style>
	.scroll { overflow-x: auto; }
	label, select { max-width: 100%; }
	td { overflow-wrap: anywhere; }
</style>
