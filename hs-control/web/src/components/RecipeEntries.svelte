<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import { href } from '../lib/router';
	import { errorText } from '../lib/format';
	import { keyParam } from '../lib/rowform';
	import { recipeEntries, describeEntry, roles, roleKeys } from '../lib/recipes';
	import type { ChangeSet } from '../lib/api-types';

	let { recipe, draft, editable }: { recipe: string; draft: ChangeSet | null; editable: boolean } = $props();
	const table = 'tradeskill_recipe_entries';
	const page = $derived(api.contentSearch(table, { filters: { recipe_id: recipe }, limit: 500 }));
</script>

<section class="panel">
	<h2>Recipe entries</h2>
	<p class="muted">Published entries{draft ? ' with changes from draft #' + draft.id : ''}. Use a separate entry for each container.</p>
	{#await page}
		<p>Loading entries…</p>
	{:then result}
		{#if result.next}
			<p class="notice">More than 500 entries. <a href={href('/content/' + table, { recipe_id: recipe })}>Browse the published list</a></p>
		{:else}
			{@const rows = recipeEntries(recipe, result.items, draft?.rows ?? [])}
			{@const count = rows.reduce((sum, row) => sum + Number(row.componentcount ?? 0), 0)}
			<p class:warn={count < 1 || count > 10}>Component slots used: {count} / 10</p>
			<table>
				<thead><tr><th>Entry</th><th>Item or container type</th><th>Role and quantity</th></tr></thead>
				<tbody>
					{#each rows as row (row.key.id)}
						<tr>
							<td><a href={href('/content/' + table + '/row', { key: keyParam(row.key) })}>#{row.key.id}</a> {row.draft ? '(draft)' : ''}</td>
							<td>
								{#if row.iscontainer === '1' && Number(row.label) <= 255}
									Type {row.label}
								{:else if row.label}
									<a href={href('/content/items/row', { key: keyParam({ id: row.label }) })}>Item #{row.label}</a>
								{/if}
							</td>
							<td>{describeEntry(row)}</td>
						</tr>
					{:else}
						<tr><td colspan="3">No entries yet.</td></tr>
					{/each}
				</tbody>
			</table>
		{/if}
	{:catch error}
		<p class="error" role="alert">{errorText(error)}</p>
	{/await}
	{#if editable && can('changes.edit')}
		<div class="row">
			{#each roleKeys as role}
				<a href={href('/content/' + table + '/row', { new: 1, recipe_id: recipe, role })}>Add {roles[role].toLowerCase()}</a>
			{/each}
		</div>
	{/if}
</section>
