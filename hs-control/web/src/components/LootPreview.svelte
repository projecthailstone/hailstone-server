<script lang="ts">
	import { tick } from 'svelte';
	import { can } from '../lib/state.svelte';
	import { href } from '../lib/router';
	import { keyParam } from '../lib/rowform';
	import { coins } from '../lib/merchants';
	import { invalidLootRow, lockedDrop, lockedItem, lockedLink, lockedTable, lootFilters, type Action, type LootTable, type Operation } from '../lib/loot';
	import type { RowValues } from '../lib/api-types';
	import LootDraft from './LootDraft.svelte';

	let { card, nextId, nextDrop, lock }: {
		card: LootTable; nextId: string; nextDrop: string; lock: (busy: boolean) => void;
	} = $props();
	const edit = $derived(can('changes.edit'));
	const verb = $derived(edit ? 'Edit' : 'View');
	const tableLocked = $derived(lockedTable(card));
	let action = $state.raw<Action>();
	let staging = $state(false);
	let expanded = $state(true);
	let pane: HTMLDivElement;
	const link = (table: string, key: RowValues) => href('/content/' + table + '/row', { key: keyParam(key) });

	async function start(op: Operation, source?: string | null) {
		if (staging || !edit) return;
		action = { op, source: source ?? undefined };
		await tick();
		pane?.scrollIntoView({ block: 'nearest' });
	}
	function setBusy(value: boolean) {
		staging = value;
		lock(value);
	}
</script>

<section class="panel" aria-label="Loot table details">
	<h2>#{card.id} {card.loottable.name}</h2>
	<p>Cash {coins(card.loottable.mincash)} – {coins(card.loottable.maxcash)} · Average {coins(card.loottable.avgcoin)}</p>
	<p>{lootFilters(card.loottable)} · {card.globals} global loot references</p>
	{#if tableLocked || card.drops.some(lockedDrop)}
		<p class="notice">Some published loot records have missing links or invalid stored values. Affected rows are read-only until repaired.</p>
	{/if}
	<div class="row">
		<a href={link('loottable', { id: card.id })}>{invalidLootRow('loottable', card.loottable) ? 'View' : verb} table #{card.id}</a>
		{#if edit}
			<button disabled={staging || tableLocked} onclick={() => start('Clone table')}>Clone table</button>
			<button disabled={staging || tableLocked || card.globals !== '0'} onclick={() => start('Remove table')}>Remove table</button>
			<button disabled={staging} onclick={() => start('Add drop')}>Add drop</button>
			<button disabled={staging} onclick={() => start('Link drop')}>Link drop</button>
		{/if}
	</div>
	<div bind:this={pane}>
		{#if edit && action}
			{#key action}
				<LootDraft {card} {action} {nextId} {nextDrop} close={() => action = undefined} lock={setBusy} />
			{/key}
		{/if}
	</div>
	<details open>
		<summary>Linked NPCs ({card.npcs.length})</summary>
		<div class="scroll">
			{#each card.npcs as npc}
				<div class="row">
					<a href={link('npc_types', { id: npc.id })}>{npc.name} (#{npc.id})</a>
					Level {npc.level} · Race #{npc.race}
					{#if edit}<button disabled={staging} onclick={() => start('Unlink NPC', npc.id)}>Unlink NPC #{npc.id}</button>{/if}
				</div>
			{:else}
				<p>No linked NPCs.</p>
			{/each}
		</div>
	</details>
	<div class="row">
		<h3>Drops ({card.drops.length})</h3>
		<button onclick={() => expanded = !expanded}>{expanded ? 'Collapse all drops' : 'Expand all drops'}</button>
	</div>
	<p class="muted">Item chances can be relative weights. Limits, multipliers and eligibility affect final rolls.</p>
	{#each card.drops as drop (drop.entry.lootdrop_id)}
		{@const id = drop.entry.lootdrop_id}
		{@const entry = drop.entry}
		{@const linkLocked = lockedLink(drop)}
		{@const dropLocked = lockedDrop(drop)}
		<details class="panel" open={expanded}>
			<summary>{drop.lootdrop ? 'Drop #' + id + ' · ' + drop.lootdrop.name : 'Missing drop #' + id}
				· {drop.items.length} items · {drop.uses} linked tables</summary>
			<p>Probability {entry.probability}% × {entry.multiplier} · Minimum {entry.mindrop} · Limit {entry.droplimit}</p>
			{#if drop.lootdrop}<p>{lootFilters(drop.lootdrop)}</p>{/if}
			{#if Number(drop.uses) > 1}<p class="notice">Shared drop. Changes to its items affect every linked table.</p>{/if}
			<div class="row">
				<a href={link('loottable_entries', { loottable_id: card.id, lootdrop_id: id })}>{linkLocked ? 'View' : verb} link #{id}</a>
				{#if drop.lootdrop}
					<a href={link('lootdrop', { id })}>{invalidLootRow('lootdrop', drop.lootdrop) ? 'View' : verb} drop #{id}</a>
				{:else if edit && Number(id) > 0}
					<a href={href('/content/lootdrop/row', { new: 1, id })}>Create missing drop #{id}</a>
				{/if}
				{#if edit}
					<button disabled={staging || linkLocked} onclick={() => start('Unlink drop', id)}>Unlink drop #{id}</button>
					{#if drop.lootdrop}
						<button disabled={staging || dropLocked} onclick={() => start('Clone drop', id)}>Clone drop #{id}</button>
						<button disabled={staging || dropLocked || drop.uses !== '1'} onclick={() => start('Delete drop', id)}>Delete drop #{id}</button>
						<button disabled={staging} onclick={() => start('Add item', id)}>Add item to #{id}</button>
					{/if}
				{/if}
			</div>
			<div class="scroll">
				<table aria-label={'Items in drop #' + id}>
					<thead><tr>
						<th>Item</th><th>Chance × multiplier</th><th>Disabled chance</th><th>Charges</th><th>Equip</th>
						<th>NPC levels</th><th>Trivial levels</th><th>Filters</th><th>Entry</th>
					</tr></thead>
					<tbody>
						{#each drop.items as item}
							{@const row = item.entry}
							<tr>
								<td>
									{#if item.name === null}Missing item #{row.item_id}
									{:else}<a href={link('items', { id: row.item_id })}>{item.name} (#{row.item_id})</a> · Icon {item.icon ?? '—'}{/if}
								</td>
								<td>{row.chance} × {row.multiplier}</td><td>{row.disabled_chance}</td><td>{row.item_charges}</td>
								<td>{row.equip_item === '1' ? 'Yes' : 'No'}</td>
								<td>{row.npc_min_level}–{row.npc_max_level}</td><td>{row.trivial_min_level}–{row.trivial_max_level}</td>
								<td>{lootFilters(row)}</td>
								<td><a href={link('lootdrop_entries', { lootdrop_id: id, item_id: row.item_id })}>{lockedItem(drop, item) ? 'View' : verb} item #{row.item_id}</a></td>
							</tr>
						{:else}
							<tr><td colspan="9">No items.</td></tr>
						{/each}
					</tbody>
				</table>
			</div>
		</details>
	{/each}
</section>

<style>
	.scroll { max-height: 26rem; overflow: auto; }
	th { position: sticky; top: 0; background: var(--panel); }
</style>
