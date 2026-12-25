<script lang="ts">
	import { onDestroy } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { href } from '../lib/router';
	import { errorText } from '../lib/format';
	import { keyParam } from '../lib/rowform';
	import { coins, merchantPlan, readOnlySlot, restrictions, stageMerchant, type Merchant, type MerchantPlan } from '../lib/merchants';

	let { card, lock }: { card: Merchant; lock: (busy: boolean) => void } = $props();
	const edit = $derived(can('changes.edit'));
	let plan = $state.raw<MerchantPlan>();
	let busy = $state(false);
	let draft = $state(0);
	let staged = $state(0);
	let error = $state('');
	let disposed = false;
	onDestroy(() => { disposed = true; });

	async function stage() {
		if (!edit || busy || draft || !plan || error || !confirm(plan.title + ' in a new draft?')) return;
		lock(true);
		busy = true;
		try {
			await stageMerchant(api, card, plan, (id, count) => { draft = id; staged = count; }, () => disposed);
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
			if (!disposed) lock(false);
		}
	}
</script>

<section class="panel" aria-label="Merchant inventory">
	<h2>Merchant #{card.id}</h2>
	<h3>Linked NPCs</h3>
	{#each card.npcs as npc}
		<div>
			<a href={href('/content/npc_types/row', { key: keyParam({ id: npc.id }) })}>{npc.name} (#{npc.id})</a>
			· {npc.zones.join(', ') || 'No spawns'}
		</div>
	{:else}
		<p>No linked NPCs</p>
	{/each}
	<h3>Inventory ({card.items.length})</h3>
	<p class="muted">Prices are base item values. In-game prices and availability depend on the character and server settings.</p>
	{#if edit && !busy}
		<div class="row">
			{#if card.nextSlot}
				<a href={href('/content/merchantlist/row', { new: 1, merchantid: card.id, slot: card.nextSlot })}>Add slot</a>
			{:else}
				<span>No next slot available.</span>
			{/if}
			<button disabled={!!draft || !!error || card.items.some(readOnlySlot)} onclick={() => plan = merchantPlan(card)}>Remove merchant list</button>
		</div>
	{/if}
	{#if plan}
		<section class="panel" aria-label="Merchant draft preview">
			<h3>{plan.title}</h3>
			{#if plan.rows[0].op === 'delete'}
				<p class="notice">Remove all {plan.rows.length} slots. Linked NPCs keep their merchant ID and will have no inventory from this list.</p>
			{:else}
				{#each plan.rows as put}
					<div>Slot {put.key.slot} receives item #{put.row?.item} and its restrictions.</div>
				{/each}
			{/if}
			<p>Use a separate draft. Your current draft stays selected. Stay here until staging finishes to avoid an incomplete draft.</p>
			{#if !draft && !error}
				<button disabled={busy} onclick={stage}>Stage merchant draft</button>
				<button disabled={busy} onclick={() => plan = undefined}>Cancel preview</button>
			{/if}
			{#if draft}
				<p role="status">Confirmed {staged} of {plan.rows.length} rows in <a href={'#/changesets/' + draft}>draft #{draft}</a>.</p>
			{:else if busy}
				<p role="status">Checking published slots…</p>
			{/if}
			{#if error}
				<p role="alert" class="error">{error} Inspect change sets for an incomplete draft and refresh the preview before retrying.</p>
			{/if}
		</section>
	{/if}
	<div class="inventory">
		<table aria-label="Merchant slots">
			<thead><tr><th>Slot</th><th>Item</th><th>Base price</th><th>Restrictions</th><th>Actions</th></tr></thead>
			<tbody>
				{#each card.items as entry, index (entry.row.slot)}
					{@const row = entry.row}
					<tr>
						<td>{row.slot}</td>
						<td>
							{#if entry.name && row.item}
								<a href={href('/content/items/row', { key: keyParam({ id: row.item }) })}>{entry.name} (#{row.item})</a>
								<div>Stack {entry.stacksize ?? '—'} · Icon {entry.icon ?? '—'}</div>
							{:else}
								<strong>Missing item #{row.item}</strong>
							{/if}
						</td>
						<td>{coins(entry.price)}<div>Alternate cost {row.alt_currency_cost ?? '—'}</div></td>
						<td>{restrictions(row)}</td>
						<td>
							<a href={href('/content/merchantlist/row', { key: keyParam({ merchantid: card.id, slot: row.slot }) })}>{edit && !readOnlySlot(entry) ? 'Edit' : 'View'} slot #{row.slot}</a>
							{#if readOnlySlot(entry)}
								<span>Read-only slot</span>
							{:else if edit}
								<div class="row">
									{#each [-1, 1] as delta}
										<button disabled={busy || !!draft || !!error || !card.items[index + delta] || readOnlySlot(card.items[index + delta])}
											aria-label={'Move slot #' + row.slot + (delta < 0 ? ' up' : ' down')}
											onclick={() => plan = merchantPlan(card, { index, delta: delta < 0 ? -1 : 1 })}>{delta < 0 ? '↑' : '↓'}</button>
									{/each}
								</div>
							{/if}
						</td>
					</tr>
				{/each}
			</tbody>
		</table>
	</div>
</section>

<style>
	.inventory { overflow-x: auto; max-height: 65vh; }
	td { overflow-wrap: anywhere; }
	th { position: sticky; top: 0; background: var(--panel); }
</style>
