<script lang="ts">
	import { onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { utf8Bytes } from '../lib/columns';
	import { validReason } from '../lib/definitions';
	import type { DefinitionPage, TitleGrant } from '../lib/api-types';

	let { set, select, locked, granting = $bindable(false) }: { set: number; select: (id: string) => void; locked: boolean; granting: boolean } = $props();
	const publish = $derived(can('changes.publish'));
	const manage = $derived(publish && can('players.manage'));
	let grants = $state<DefinitionPage<TitleGrant>>({ rows: [], more: false });
	let characters = $state<DefinitionPage<Pick<TitleGrant, 'char_id' | 'name'>>>({ rows: [], more: false });
	let search = $state('');
	let filter = $state('');
	let offset = $state(0);
	let find = $state('');
	let query = $state('');
	let position = $state(0);
	let character = $state<number | undefined>();
	let reason = $state('');
	let busy = $state(false);
	let message = $state('');
	let error = $state('');

	async function load(text: string, start: number, picker = false) {
		if (busy) return;
		busy = true;
		error = '';
		try {
			if (picker) {
				characters = await api.titleCharacters(text, start);
				query = text;
				position = start;
			} else {
				grants = await api.titleGrants(set, text, start);
				filter = text;
				offset = start;
			}
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
		}
	}

	onMount(() => { if (set > 0) void load('', 0); });

	async function apply(action: 'grant' | 'revoke', id: number) {
		if (!manage || !set || locked || busy || !validReason(reason) || !Number.isInteger(id) || id < 1) return;
		if (!confirm((action === 'grant' ? 'Grant' : 'Revoke') + ' title set #' + set + ' for character #' + id + '? This affects all titles in this set.')) return;
		granting = busy = true;
		error = message = '';
		try {
			message = (await api.changeGrant(action, set, id, reason.trim())).message;
			character = undefined;
			reason = '';
		} catch (e) {
			error = errorText(e);
			return;
		} finally {
			granting = busy = false;
		}
		await load(filter, 0);
	}
</script>

{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p role="status">{message}</p>{/if}
{#if publish}
	<form class="panel" onsubmit={(e) => { e.preventDefault(); void load(find, 0, true); }}>
		<div class="row">
			<label>Find character <input aria-label="Find character" placeholder="Name or ID" bind:value={find} /></label>
			<button disabled={locked || busy || !find.trim() || utf8Bytes(find) > 100}>Search characters</button>
		</div>
		{#each characters.rows as c}
			<div class="row">
				<button type="button" disabled={locked || busy} onclick={() => select(c.char_id)}>Select {c.name} (#{c.char_id})</button>
				{#if manage && set > 0}
					<button type="button" disabled={locked || busy} onclick={() => character = Number(c.char_id)}>Use {c.name} (#{c.char_id}) for grant</button>
				{/if}
			</div>
		{:else}
			{#if query}
			<p>No matching characters.</p>{/if}
		{/each}
		{#if position}<button type="button" disabled={locked || busy} onclick={() => load(query, position - 50, true)}>Previous characters</button>{/if}
		{#if characters.more}<button type="button" disabled={locked || busy} onclick={() => load(query, position + 50, true)}>Next characters</button>{/if}
	</form>
{/if}
{#if set > 0}
	<section class="panel">
		<h3>Grants for title set #{set}</h3>
		<p>Grants affect every title in this set. Other requirements still apply. Log the character out before granting or revoking. Reload titles to refresh online quest checks. Revoking a grant leaves worn title text unchanged.</p>
		<form class="row" onsubmit={(e) => { e.preventDefault(); void load(search, 0); }}>
			<label>Filter grants <input bind:value={search} /></label>
			<button disabled={locked || busy || utf8Bytes(search) > 100}>Search grants</button>
		</form>
		{#if manage}
			<div class="row">
				<label>Character ID <input id="grant-character" type="number" min="1" bind:value={character} disabled={locked || busy} /></label>
				<label>Grant or revoke reason <input id="grant-reason" bind:value={reason} disabled={locked || busy} /></label>
				<button disabled={locked || busy || !validReason(reason) || !character || character < 1 || !Number.isInteger(character)}
					onclick={() => apply('grant', Number(character))}>Grant set</button>
			</div>
		{/if}
		<ul>
			{#each grants.rows as g}
				<li>{g.name} (#{g.char_id})
					{#if manage}
						<button disabled={locked || busy || !validReason(reason)} onclick={() => apply('revoke', Number(g.char_id))}>Revoke #{g.char_id}</button>
					{/if}
				</li>
			{:else}
				<li>{busy ? 'Loading…' : 'No matching grants.'}</li>
			{/each}
		</ul>
		{#if offset}<button disabled={locked || busy} onclick={() => load(filter, offset - 50)}>Previous grants</button>{/if}
		{#if grants.more}<button disabled={locked || busy} onclick={() => load(filter, offset + 50)}>Next grants</button>{/if}
	</section>
{/if}
