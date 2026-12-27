<script lang="ts">
	import { onDestroy, untrack } from 'svelte';
	import { api, app, can } from '../lib/state.svelte';
	import { href } from '../lib/router';
	import { keyParam } from '../lib/rowform';
	import { currencyTab, validId } from '../lib/storage';
	import { errorText } from '../lib/format';
	import { storageTabs, storageGroups, storageHeading, storageCell, validCharacter, sameCharacter, type StorageTab } from '../lib/storage';
	import type { StoragePage } from '../lib/api-types';

	import MercenaryDirectory from '../components/MercenaryDirectory.svelte';
	import RepairAchievements from '../components/RepairAchievements.svelte';
	import CharacterGuildLink from '../components/CharacterGuildLink.svelte';
	import RepairZoneAccess from '../components/RepairZoneAccess.svelte';
	import RepairCharacter from '../components/RepairCharacter.svelte';
	import RepairDelivery from '../components/RepairDelivery.svelte';
	import RepairItems from '../components/RepairItems.svelte';
	import RepairProgress from '../components/RepairProgress.svelte';
	import RepairPetitions from '../components/RepairPetitions.svelte';

	let directory = $state(false);
	const read = $derived(can('players.read') && can('logs.read'));
	let input = $state('');
	let tab = $state<StorageTab>(storageTabs[0]);
	let page = $state<StoragePage | null>(null);
	let offset = $state(0);
	let error = $state('');
	let busy = $state(false);
	let request = 0;
	const query = $derived(input.trim());
	const valid = $derived(validCharacter(query));

	function clearSelection() {
		directory = false;
		request++;
		busy = false;
		error = '';
		page = null;
		offset = 0;
		tab = storageTabs[0];
	}

	onDestroy(() => { request++; });

	$effect(() => {
		const { character, mode } = app.route.query;
		untrack(() => {
			clearSelection();
			input = '';
			if (character && validId(character)) {
				input = character;
				void inspect(undefined, 0, mode === 'currency' ? currencyTab : storageTabs[0]);
			}
		});
	});

	async function inspect(next?: StorageTab, start = 0, initial: StorageTab = storageTabs[0]) {
		if (!read || busy || !valid || (next && !page)) return;
		directory = false;
		const previous = next ? page : null;
		const character = previous?.id ?? query;
		const current = ++request;
		busy = true;
		error = '';
		tab = next ?? initial;
		page = null;
		try {
			const result = await api.call<StoragePage>('GET storage', { query: { character, mode: tab.mode, offset: start } });
			if (request !== current) return;
			if (!sameCharacter(result, character, previous)) throw new Error('Character selection changed. Inspect the character again.');
			offset = start;
			page = result;
		} catch (e) {
			if (request === current) error = errorText(e);
		} finally {
			if (request === current) busy = false;
		}
	}
</script>

<h1>Player storage</h1>
{#if !read}
	<p>Player and log access required.</p>
{:else}
	<p>Saved records. The panels below the table change them. Mail and parcels show metadata only, without private messages.</p>
	<form class="row panel" onsubmit={(e) => { e.preventDefault(); void inspect(); }}>
		<label>Character name or ID
			<input type="search" autocomplete="off" bind:value={input} oninput={clearSelection} placeholder="Exact name or ID" />
		</label>
		<button disabled={busy || !valid}>Inspect</button>
	</form>
	{#if query && !valid}
		<p class="error" role="alert">Use 1–64 ASCII letters or a character ID from 1 to 4294967295 without leading zeros.</p>
	{/if}
	{#if error}<p class="error" role="alert">{error}</p>{/if}
	<div class="panel groups">
		{#each storageGroups as group}
			<section aria-label={group.label}>
				<h2>{group.label}</h2>
				<div class="options">
					{#if group.label === 'Mercenaries'}
						<button aria-pressed={directory} onclick={() => { clearSelection(); input = ''; directory = true; }}>Mercenary directory</button>
					{/if}
					{#each group.tabs as option}
						<button aria-pressed={!directory && option.mode === tab.mode} disabled={busy || !page} onclick={() => inspect(option)}>{option.label}</button>
					{/each}
				</div>
			</section>
		{/each}
	</div>
	{#if directory}
		<MercenaryDirectory />
	{:else if busy}
		<p role="status">Loading records…</p>
	{:else if page}
		<h2>{page.name} (#{page.id}) · {tab.label}</h2>
		{#key page.id}<CharacterGuildLink character={Number(page.id)} />{/key}
		{#if tab.keys.some(key => key === 'achievement')}
			<p class="muted">Names come from current definitions. Recorded IDs and versions are preserved. A dash means no timestamp was recorded.</p>
		{:else if tab.mode === 'merc-buffs'}
			<p class="notice">Saved buffs may be consumed when the game loads the mercenary. This view only reads saved rows.</p>
		{:else if tab.mode === 'mail'}
			<p class="muted">Status is the stored numeric mail code.</p>
		{:else if tab.keys.some(key => key === 'augments')}
			<p class="muted">Augment IDs are in socket order. Zero means an empty socket.</p>
		{/if}
		<div class="results">
			<table>
				<thead><tr>{#each tab.keys as key}<th>{storageHeading(tab, key)}</th>{/each}</tr></thead>
				<tbody>
					{#each page.rows as row}
						<tr>
							{#each tab.keys as key}
								<td>
									{#if key === 'currency' && can('content.read') && validId(row.currency)}
										<a href={href('/content/alternate_currency/row', { key: keyParam({ id: row.currency }) })}>{row.currency}</a>
									{:else if key === 'name' && !row.name}
										<span class="warn">{row.achievement ? 'Missing achievement #' + row.achievement : 'Missing item #' + row.item}</span>
									{:else if key === 'spellName' && !row.spellName}
										<span class="warn">Missing spell #{row.spell}</span>
									{:else}
										{storageCell(tab.mode, key, row[key])}
									{/if}
								</td>
							{/each}
						</tr>
					{:else}
						<tr><td colspan={tab.keys.length}>No records found.</td></tr>
					{/each}
				</tbody>
			</table>
		</div>
		<div class="row">
			<button disabled={!offset} onclick={() => inspect(tab, offset - 50)}>Previous</button>
			Page {offset / 50 + 1}
			<button disabled={!page.more} onclick={() => inspect(tab, offset + 50)}>Next</button>
		</div>
	{/if}
	{#if page}
		{#key page.id}<RepairZoneAccess character={Number(page.id)} />{/key}
	{/if}
	{#if page && can('players.manage')}
		{#key page.id}
			<RepairAchievements character={Number(page.id)} />
			<RepairCharacter character={Number(page.id)} />
			<RepairDelivery character={Number(page.id)} />
			<RepairItems character={Number(page.id)} />
			<RepairProgress character={Number(page.id)} />
			<RepairPetitions character={Number(page.id)} />
		{/key}
	{/if}
{/if}

<style>
	.groups { display: grid; gap: .5rem; }
	.groups section { display: grid; grid-template-columns: 9rem 1fr; align-items: baseline; }
	.groups h2 { font-size: 1rem; margin: 0; }
	.options { display: flex; flex-wrap: wrap; gap: .35rem; }
	.results { overflow-x: auto; }
	@media (max-width: 42rem) {
		.groups section { grid-template-columns: 1fr; gap: .35rem; }
	}
</style>
