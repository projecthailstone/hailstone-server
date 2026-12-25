<script lang="ts">
	import { onDestroy } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText, keyText } from '../lib/format';
	import { choiceLimit, lootPlan, lootTerm, stageLoot, type Action, type LootChoice, type LootChoices, type LootPlan, type LootTable } from '../lib/loot';

	let { card, action, nextId, nextDrop, close, lock }: {
		card: LootTable; action: Action; nextId: string; nextDrop: string; close: () => void; lock: (busy: boolean) => void;
	} = $props();
	const op = $derived(action.op);
	const drop = $derived(card.drops.find(d => d.entry.lootdrop_id === action.source));
	const kind = $derived(op === 'Add item' ? 'item' : op === 'Link drop' ? 'drop' : '');
	const create = $derived(op === 'Clone table' || op === 'Clone drop' || op === 'Add drop');
	let id = $derived(op === 'Clone table' ? nextId : nextDrop);
	let name = $derived(op === 'Add drop' ? card.loottable.name + ' - Drop ' + (card.drops.length + 1)
		: (op === 'Clone table' ? card.loottable.name : drop?.lootdrop?.name) + ' (Clone)');
	let q = $state('');
	let offset = $state(0);
	let result = $state.raw<Promise<LootChoices>>();
	let choice = $state<LootChoice>();
	let plan = $state.raw<LootPlan>();
	let error = $state('');
	let busy = $state(false);
	let draft = $state(0);
	let count = $state(0);
	let failed = $state(false);
	let disposed = false;
	onDestroy(() => { disposed = true; });

	function reset() {
		plan = choice = result = undefined;
		error = '';
	}
	function search(start: number) {
		reset();
		try {
			offset = start;
			result = api.call<LootChoices>('GET loot-choices', { query: { kind, q: lootTerm(q, kind === 'item'), offset, limit: choiceLimit } });
		} catch (e) { error = errorText(e); }
	}
	function preview() {
		error = '';
		try { plan = lootPlan(card, action, id, name, choice); }
		catch (e) { error = errorText(e); }
	}
	async function stage() {
		if (!plan || busy || draft || failed || !can('changes.edit') || !confirm(plan.title + ' in a separate draft?')) return;
		busy = true;
		lock(true);
		try {
			await stageLoot(api, card, plan, (value, n) => { draft = value; count = n; }, () => disposed);
		} catch (e) {
			failed = true;
			error = errorText(e);
		} finally {
			busy = false;
			if (!disposed) lock(false);
		}
	}
</script>

<section class="panel" aria-label="Loot draft preview">
	<h3>{op}{action.source ? ' #' + action.source : ''}</h3>
	<p>Stage in a separate draft. Your current draft stays selected. Stay here until all rows are confirmed.</p>
	{#if op === 'Clone table'}<p>The copy links to the same drops. NPC assignments stay on the original table.</p>
	{:else if op === 'Remove table'}<p class="notice">Remove the table, unlink all {card.npcs.length} NPCs and keep the drop definitions.</p>
	{:else if op === 'Delete drop'}<p class="notice">Delete this drop, its item entries and its table link.</p>
	{:else if op === 'Unlink drop'}<p>Keep the drop and items. Remove only this table link.</p>
	{:else if op === 'Add item'}<p>This changes all {drop?.uses} linked tables. New items start at chance 10, one charge and multiplier 1.</p>
	{/if}
	{#if !busy && !draft && !failed}
		{#if create}
			<p>Suggested IDs come from published data and are not reserved.</p>
			<div class="row">
				<label>Target ID <input bind:value={id} oninput={reset} /></label>
				<label>Target name <input bind:value={name} oninput={reset} /></label>
			</div>
		{:else if kind}
			<form class="row" onsubmit={e => { e.preventDefault(); search(0); }}>
				<label>Choice name or ID <input type="search" bind:value={q} oninput={reset} /></label>
				<button>Find choices</button>
			</form>
			{#if result}
				{#await result}
					<p role="status">Loading choices…</p>
				{:then page}
					{#each page.items as row}
						<div class="row">
							<button onclick={() => { reset(); choice = row; }}>Use #{row.id}</button>
							{row.name} · {row.uses} linked {kind === 'item' ? 'drops' : 'tables'}
						</div>
					{:else}
						<p>No matching choices.</p>
					{/each}
					<div class="row">
						<button disabled={!offset} onclick={() => search(offset - choiceLimit)}>Previous choices</button>
						<button disabled={offset + choiceLimit >= page.total} onclick={() => search(offset + choiceLimit)}>Next choices</button>
					</div>
				{:catch e}
					<p role="alert" class="error">{errorText(e)}</p>
				{/await}
			{/if}
			{#if choice}<p>Selected #{choice.id} {choice.name}</p>{/if}
		{/if}
		<button disabled={!!kind && !choice} onclick={preview}>Preview loot changes</button>
	{/if}
	{#if plan}
		<ol>
			{#each plan.changes as change}
				<li>{change.put.op} {change.put.table} {keyText(change.put.key)}</li>
			{/each}
		</ol>
		{#if !draft && !failed}<button disabled={busy} onclick={stage}>Stage loot draft</button>{/if}
		{#if draft}
			<p role="status">Confirmed {count} of {plan.changes.length} rows in <a href={'#/changesets/' + draft}>draft #{draft}</a>.</p>
		{:else if busy}
			<p role="status">Checking published loot…</p>
		{/if}
	{/if}
	{#if error}<p class="error" role="alert">{error} {failed ? 'Check for an incomplete draft and refresh the table before retrying.' : ''}</p>{/if}
	<button disabled={busy} onclick={close}>{draft || failed ? 'Close preview' : 'Cancel preview'}</button>
</section>

<style>
	ol { max-height: 15rem; overflow: auto; }
</style>
