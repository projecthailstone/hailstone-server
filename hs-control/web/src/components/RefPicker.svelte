<script lang="ts">
	// An id that names content (an item, faction, spell, task or NPC type): the number, a search of its table
	// (GET content/{table}?q=) to pick one by name, and a link to the row.
	import { api } from '../lib/state.svelte';
	import { href } from '../lib/router';
	import { errorText } from '../lib/format';
	import type { ContentItem } from '../lib/api-types';

	let {
		value,
		ref,
		label,
		readonly = false,
		onchange,
	}: { value: unknown; ref: string; label: string; readonly?: boolean; onchange: (v: number | undefined) => void } = $props();

	const TABLES: Record<string, string> = { item: 'items', faction: 'faction_list', spell: 'spells_new', task: 'tasks', npc_type: 'npc_types' };
	const table = $derived(TABLES[ref] ?? '');

	let open = $state(false);
	let q = $state('');
	let items = $state<ContentItem[]>([]);
	let error = $state('');

	async function search() {
		error = '';
		try {
			items = (await api.contentSearch(table, { q: q.trim(), limit: 20 })).items;
		} catch (e) {
			error = errorText(e);
			items = [];
		}
	}

	function input(e: Event) {
		const s = (e.currentTarget as HTMLInputElement).value.trim();
		onchange(s === '' ? undefined : Number(s));
	}
</script>

<span class="ref-picker">
	<input
		type="number"
		class="id"
		aria-label={label}
		value={typeof value === 'number' ? String(value) : ''}
		oninput={input}
		{readonly}
	/>
	{#if table && typeof value === 'number'}
		<a href={href(`/content/${table}/row`, { key: JSON.stringify({ id: String(value) }) })} title={`open ${ref} ${value}`}>{ref}</a>
	{/if}
	{#if table && !readonly}
		<button class="link" onclick={() => (open = !open)}>{open ? 'close' : 'find'}</button>
	{/if}
	{#if open}
		<span class="ref-search">
			<input placeholder={`search ${table}`} bind:value={q} onkeydown={(e) => e.key === 'Enter' && search()} aria-label={`search ${table}`} />
			<button onclick={search}>Search</button>
			{#if error}<span class="bad">{error}</span>{/if}
			{#each items as it (JSON.stringify(it.key))}
				<button
					class="link"
					onclick={() => {
						onchange(Number(it.key.id));
						open = false;
					}}>{it.key.id} {it.label ?? ''}</button
				>
			{/each}
		</span>
	{/if}
</span>
