<script lang="ts">
	import { api } from '../lib/state.svelte';
	import { href } from '../lib/router';
	import { errorText } from '../lib/format';
	import { keyParam } from '../lib/rowform';
	import type { RowValues } from '../lib/api-types';

	type Drop = { entry: RowValues; lootdrop: RowValues | null; items: { entry: RowValues; name: string | null; icon: string | null }[] };
	type Loot = { id: string; loottable_id: string; loottable: RowValues | null; drops: Drop[] };
	let { id }: { id: string } = $props();
	let open = $state(false);
	const result = $derived(open ? api.call<Loot>('GET npc-loot', { query: { id } }) : undefined);
	const link = (table: string, id: string) => href('/content/' + table + '/row', { key: keyParam({ id }) });
</script>

{#snippet restrictions(row: RowValues)}
	{#if Number(row.min_expansion) >= 0 || Number(row.max_expansion) >= 0 || row.content_flags || row.content_flags_disabled}
		<span>Expansion {row.min_expansion}–{row.max_expansion} · Required {row.content_flags || '—'} · Disabled {row.content_flags_disabled || '—'}</span>
	{/if}
{/snippet}

<details ontoggle={e => open = e.currentTarget.open}>
	<summary>Published NPC loot</summary>
	{#if result}
		{#await result}
			<p>Loading loot…</p>
		{:then data}
			{#if data.id !== id}
				<p role="alert">NPC selection changed. Reopen the preview.</p>
			{:else if data.loottable_id === '0'}
				<p>No loot table assigned.</p>
			{:else}
				<p>Published configuration only. Conditions, roll limits and multipliers affect actual drop rates.</p>
				{#if data.loottable}
					<a href={link('loottable', data.loottable_id)}>#{data.loottable_id} {data.loottable.name}</a>
					· Cash {data.loottable.mincash}–{data.loottable.maxcash} · Average {data.loottable.avgcoin}
					{@render restrictions(data.loottable)}
				{:else}
					<p>Missing loot table #{data.loottable_id}</p>
				{/if}
				{#each data.drops as drop}
					<details>
						<summary>#{drop.entry.lootdrop_id} {drop.lootdrop?.name ?? 'Missing drop'} · {drop.entry.probability}% × {drop.entry.multiplier} · {drop.items.length} items</summary>
						<p>Minimum drops {drop.entry.mindrop} · Limit {drop.entry.droplimit}
							{#if drop.lootdrop && drop.entry.lootdrop_id}
								<a href={link('lootdrop', drop.entry.lootdrop_id)}>Open drop</a>
								{@render restrictions(drop.lootdrop)}
							{/if}
						</p>
						<div class="scroll"><table>
							<thead><tr><th>Item</th><th>Chance</th><th>Disabled chance</th><th>Charges</th><th>Equip</th><th>NPC levels</th><th>Trivial levels</th><th>Filters</th></tr></thead>
							<tbody>
								{#each drop.items as item}
									{@const row = item.entry}
									<tr>
										<td>{#if item.name !== null && row.item_id}
											<a href={link('items', row.item_id)}>#{row.item_id} {item.name}</a>
										{:else}Missing item #{row.item_id}{/if}</td>
										<td>{row.chance}% × {row.multiplier}</td><td>{row.disabled_chance}</td>
										<td>{row.item_charges}</td><td>{row.equip_item}</td>
										<td>{row.npc_min_level}–{row.npc_max_level}</td>
										<td>{row.trivial_min_level}–{row.trivial_max_level}</td>
										<td>{@render restrictions(row)}</td>
									</tr>
								{/each}
							</tbody>
						</table></div>
					</details>
				{:else}<p>No linked drops.</p>{/each}
			{/if}
		{:catch error}<p role="alert" class="error">{errorText(error)}</p>{/await}
	{/if}
</details>

<style>
	.scroll { max-height: 25rem; overflow: auto; }
</style>
