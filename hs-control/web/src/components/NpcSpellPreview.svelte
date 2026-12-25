<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import { href } from '../lib/router';
	import { errorText } from '../lib/format';
	import { keyParam } from '../lib/rowform';
	import { castLabels, entries, npcSpellTypes, previewSpells, type SpellList, type SpellPage, type SpellUser } from '../lib/npcSpells';

	let { list }: { list: SpellList } = $props();
	const edit = $derived(can('changes.edit'));
	const parent = $derived(Number(list.parent_list) > 0 && list.id !== list.parent_list ? list.parent_list : '');
	const ids = $derived(parent ? [list.id, parent] : [list.id]);
	const pages = $derived(Promise.all(ids.map(npc_spells_id =>
		api.contentSearch(entries, { filters: { npc_spells_id }, limit: 500 }))));
	let offset = $state(0);
	const users = $derived(api.call<SpellPage<SpellUser>>('GET npc-spell-users', { query: { id: list.id, offset, limit: 25 } }));
</script>

<section class="panel" aria-label={'Spell list ' + list.id}>
	<h2>{list.name} (#{list.id})</h2>
	<div class="row">
		<a href={href('/content/' + entries, { npc_spells_id: list.id })}>Direct entries</a>
		{#if parent}
			<a href={href('/npc-spell-lists', { id: parent })}>Parent list #{parent}</a>
			<a href={href('/content/' + entries, { npc_spells_id: parent })}>Parent entries</a>
		{/if}
		{#if edit}<a href={href('/content/' + entries + '/row', { new: 1, npc_spells_id: list.id })}>Add entry</a>{/if}
	</div>
	<p>Stored entries before content flags, expansion and level checks. A direct spell overrides the same spell on the immediate parent,
		even outside the direct entry’s level range. Content filters can change which entries load.</p>
	{#await pages}
		<p>Loading spells…</p>
	{:then results}
		{#if results.some(page => page.next)}
			<p class="notice">A list exceeds 500 entries. Open the paged entries above to inspect each list.</p>
		{:else}
			<div class="scroll">
				<table aria-label="Published spells">
					<thead><tr><th>Source</th><th>Entry</th><th>Spell</th><th>Type</th><th>Levels</th><th>Priority</th><th>Mana</th><th>Recast</th><th>HP %</th><th>Resist</th></tr></thead>
					<tbody>
						{#each previewSpells(results[0].items, results[1]?.items ?? []) as { row, source }}
							{@const cast = castLabels(row)}
							<tr>
								<td>{source}</td>
								<td><a href={href('/content/' + entries + '/row', { key: keyParam(row.key) })}>{edit ? 'Edit' : 'View'} #{row.key.id}</a></td>
								<td>
									{#if row.spell_name && row.spellid}
										<a href={href('/content/spells_new/row', { key: keyParam({ id: row.spellid }) })}>{row.spell_name} (#{row.spellid})</a>
									{:else}Missing spell #{row.spellid}{/if}
									{#if row.content_flags || row.content_flags_disabled || Number(row.min_expansion) >= 0 || Number(row.max_expansion) >= 0}
										<details><summary>Content filters</summary>
											Expansion {row.min_expansion ?? '—'} to {row.max_expansion ?? '—'} · Required {row.content_flags || '—'} · Disabled {row.content_flags_disabled || '—'}
										</details>
									{/if}
								</td>
								<td>{npcSpellTypes[row.type ?? ''] ?? 'Unknown'} ({row.type})</td>
								<td>{row.minlevel}–{row.maxlevel}</td><td>{row.priority}</td>
								<td>{cast.mana}</td>
								<td>{cast.recast}</td>
								<td>{row.min_hp ?? '—'}–{row.max_hp === '0' ? 'any' : row.max_hp ?? '—'}</td>
								<td>{cast.resist}</td>
							</tr>
						{:else}
							<tr><td colspan="10">No spell entries.</td></tr>
						{/each}
					</tbody>
				</table>
			</div>
		{/if}
	{:catch e}
		<p class="error" role="alert">{errorText(e)}</p>
	{/await}
	{#await users}
		<p>Loading NPCs…</p>
	{:then page}
		<h3>NPCs using this list ({page.total})</h3>
		<p class="muted">Direct assignments and stored spawn zones only.</p>
		<ul>
			{#each page.items as npc (npc.id)}
				<li><a href={href('/content/npc_types/row', { key: keyParam({ id: npc.id }) })}>#{npc.id} {npc.name}</a>
					· Level {npc.level} · {npc.zones.join(', ') || 'No spawn zones'}</li>
			{/each}
		</ul>
		<div class="row">
			<button disabled={!offset} onclick={() => offset -= 25}>Previous NPCs</button>
			Page {offset / 25 + 1}
			<button disabled={offset + 25 >= page.total} onclick={() => offset += 25}>Next NPCs</button>
		</div>
	{:catch e}
		<p class="error" role="alert">{errorText(e)}</p>
	{/await}
</section>

<style>
	.scroll { max-height: 26rem; overflow: auto; }
</style>
