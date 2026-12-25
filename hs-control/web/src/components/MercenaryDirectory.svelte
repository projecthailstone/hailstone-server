<script lang="ts">
	import MercenaryCreate from './MercenaryCreate.svelte';
	import MercenaryHistory from './MercenaryHistory.svelte';
	import MercenaryMove from './MercenaryMove.svelte';
	import MercenaryBuffs from './MercenaryBuffs.svelte';
	import MercenaryEdit from './MercenaryEdit.svelte';
	import MercenaryStatus from './MercenaryStatus.svelte';
	import MercenaryDelete from './MercenaryDelete.svelte';
	import MercenaryCopy from './MercenaryCopy.svelte';
	import { onDestroy, onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import type { StoragePage } from '../lib/api-types';
	import { mercenaryTabs, storageCell, storageHeading, storageTime, validId } from '../lib/storage';
	import { errorText } from '../lib/format';
	import { utf8Bytes } from '../lib/columns';
	import { keyParam } from '../lib/rowform';
	import { href } from '../lib/router';
	import { counterFields, inspectMercenary, mercenaryGender, mercenaryState, pageSize, pageStats, type Mercenary, type MercenaryPage } from '../lib/mercenaries';

	let text = $state('');
	let statusFilter = $state('');
	let start = $state(0);
	let page = $state.raw<MercenaryPage>();
	let selected = $state.raw<Mercenary>();
	let detail = $state.raw<Awaited<ReturnType<typeof inspectMercenary>>>();
	let busy = $state(false);
	let error = $state('');
	let request = 0;
	const invalid = $derived(utf8Bytes(text.trim()) > 80 || /[\x00-\x1f\x7f]/.test(text));
	const [overview, model, effects] = mercenaryTabs;

	function clear() {
		request++;
		busy = false;
		error = '';
		detail = selected = page = undefined;
	}

	let disposed = false;
	let changeWarning = $state('');

	onDestroy(() => {
	  disposed = true;
	  request++;
	});

	function refreshAfterChange(message = ''): void {
	  if (disposed) return;
	  changeWarning = message;
	  void search(start);
	}
	onMount(() => { void search(); });

	async function search(offset = 0) {
		clear();
		if (invalid) return;
		const active = request;
		busy = true;
		try {
			const result = await api.call<MercenaryPage>('GET storage', {
				query: { mode: 'merc-directory', q: text.trim(), state: statusFilter, offset },
			});
			if (request === active) {
				page = result;
				start = offset;
			}
		} catch (e) {
			if (request === active) error = errorText(e);
		} finally {
			if (request === active) busy = false;
		}
	}

	async function open(row: Mercenary) {
		const active = ++request;
		selected = row;
		detail = undefined;
		error = '';
		busy = row.ownerState === 'active';
		if (!busy) return;
		try {
			const result = await inspectMercenary(row, (mode, character, offset) =>
				api.call<StoragePage>('GET storage', { query: { mode, character, offset } }), () => active === request);
			if (active === request) detail = result;
		} catch (e) {
			if (active === request) {
				selected = undefined;
				error = errorText(e);
			}
		} finally {
			if (active === request) busy = false;
		}
	}
</script>

<section aria-label="Mercenary directory">
	<h2>Mercenary directory</h2>
	{#if can('players.manage')}
		<MercenaryCreate onChanged={refreshAfterChange} />
	{/if}
	{#if can('audit.read')}
		{#key selected}
			<MercenaryHistory initial={selected?.id ?? ''} />
		{/key}
	{/if}
	{#if changeWarning}<p role="alert">{changeWarning}</p>{/if}
	<p>Search saved records across all owners. Active means the mercenary is not suspended. It may be offline.</p>
	<form class="panel row" onsubmit={e => { e.preventDefault(); void search(); }}>
		<label>Search mercenaries
			<input type="search" placeholder="Mercenary, owner or either ID" autocomplete="off" bind:value={text} oninput={clear} />
		</label>
		<label>Mercenary state
			<select bind:value={statusFilter} onchange={clear}>
				<option value="">All</option><option value="active">Active</option><option value="suspended">Suspended</option>
			</select>
		</label>
		<button disabled={busy || invalid}>Search</button>
		<button type="button" onclick={() => { statusFilter = text = ''; void search(); }}>Clear mercenary search</button>
	</form>
	{#if invalid}<p role="alert">Use up to 80 UTF-8 bytes without control characters.</p>{/if}
	{#if page}
		{@const stats = pageStats(page)}
		<p>{page.total} records · {stats.active} active on page · {stats.buffs} buffs on page</p>
		<div class="scroll">
			<table>
				<thead><tr><th>Mercenary</th><th>Owner</th><th>State</th><th>Stance</th><th>Saved buffs</th></tr></thead>
				<tbody>
					{#each page.rows as row (row.id)}
						<tr>
							<td><button class="link" aria-pressed={selected?.id === row.id} onclick={() => open(row)}>{row.mercenary || 'Unnamed'} #{row.id}</button></td>
							<td>{row.ownerState === 'active' ? row.ownerName : row.ownerState === 'deleted' ? 'Deleted owner' : 'Missing owner'} (#{row.owner})</td>
							<td>{mercenaryState(row.suspended)}</td>
							<td>{storageCell('mercs','stance',row.stance)}</td><td>{row.buffs}</td>
						</tr>
					{:else}
						<tr><td colspan="5">No matching mercenaries.</td></tr>
					{/each}
				</tbody>
			</table>
		</div>
		<div class="row">
			<button disabled={!start} onclick={() => search(start-pageSize)}>Previous mercenaries</button>
			Page {start / pageSize + 1}
			<button disabled={!page.more} onclick={() => search(start+pageSize)}>Next mercenaries</button>
		</div>
	{/if}
	{#if busy}<p role="status">Loading mercenaries…</p>{/if}
	{#if error}<p class="error" role="alert">{error}</p>{/if}
	{#if selected}
		<h3>{selected.mercenary || 'Unnamed'} #{selected.id} · {mercenaryState(selected.suspended)}</h3>
		{#if selected.ownerState !== 'active'}
			<p class="notice">Appearance and saved buffs require an active owner.</p>
		{:else}
			<p>Owner · {selected.ownerName} (#{selected.owner})</p>
			{#if can('players.manage') && detail}
				{#key selected}
					<MercenaryCopy owner={selected.owner} id={selected.id} onCopied={() => void search(start)} />
					<MercenaryMove owner={selected.owner} id={selected.id} onChanged={refreshAfterChange} />
					<MercenaryBuffs owner={selected.owner} id={selected.id} onChanged={refreshAfterChange} />
					<MercenaryEdit owner={selected.owner} id={selected.id} onChanged={refreshAfterChange} />
					<MercenaryStatus owner={selected.owner} id={selected.id} onChanged={refreshAfterChange} />
					<MercenaryDelete owner={selected.owner} id={selected.id} onDeleted={refreshAfterChange} />
				{/key}
			{/if}
		{/if}
		<dl>
			{#each overview.keys.slice(1) as key}
				<dt>{storageHeading(overview,key)}</dt><dd>{storageCell(overview.mode,key,selected[key])}</dd>
			{/each}
			{#if selected.suspended === '1'}
				<dt>Suspension time (UTC)</dt><dd>{Number(selected.suspendedTime) > 0 ? storageTime(selected.suspendedTime) : 'No saved timestamp'}</dd>
			{/if}
		</dl>
		{#if detail}
			<h4>Appearance</h4>
			<dl>
				{#each model.keys.slice(2) as key}
					<dt>{storageHeading(model,key)}</dt>
					<dd>{key === 'gender' ? mercenaryGender(detail.appearance[key]) : storageCell(model.mode,key,detail.appearance[key])}</dd>
				{/each}
			</dl>
			<h4>Saved buffs ({detail.buffs.length})</h4>
			<p>Saved buffs may be consumed when the game loads the mercenary.</p>
			{#each detail.buffs as buff}
				<details>
					<summary>
						{buff.spellName || 'Missing spell'} #{buff.spell} · Buff #{buff.id} · {buff.ticks} ticks left
					</summary>
					{#if can('content.read') && buff.spellName && validId(buff.spell)}
						<a href={href('/content/spells_new/row', { key: keyParam({ id: buff.spell }) })}>Open spell #{buff.spell}</a>
					{/if}
					<dl>
						{#each effects.keys.slice(5) as key}
							<dt>{storageHeading(effects,key)}</dt><dd>{storageCell(effects.mode,key,buff[key])}</dd>
						{/each}
						{#each Object.entries(counterFields) as [field, label]}
							{#if buff[field] !== undefined}<dt>{label}</dt><dd>{buff[field]}</dd>{/if}
						{/each}
					</dl>
				</details>
			{/each}
		{/if}
	{/if}
</section>
<style>
	.scroll { overflow-x: auto; }
	dl { display: grid; grid-template-columns: repeat(auto-fit, minmax(9rem, 1fr) minmax(5rem, 1fr)); gap: .5rem; }
	dt { color: var(--muted); }
	dd { margin: 0; overflow-wrap: anywhere; }
	button[aria-pressed="true"] { font-weight: bold; }
</style>
