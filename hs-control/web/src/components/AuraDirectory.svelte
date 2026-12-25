<script lang="ts">
	import { onMount, untrack } from 'svelte';
	import { api } from '../lib/state.svelte';
	import { href, replace } from '../lib/router';
	import { errorText } from '../lib/format';
	import { keyParam } from '../lib/rowform';
	import { auraTypes } from '../lib/auras';
	import { auraGroups, matchesAura, effectiveIcon, type AuraSummary } from '../lib/auraDirectory';

	let { query, editable, fallback }: { query: Record<string, string>; editable: boolean; fallback: () => void } = $props();
	const pageSize = 25;
	let q = $state(untrack(() => query.q ?? ''));
	let group = $state(untrack(() => Object.hasOwn(auraGroups, query.group) ? query.group : 'all'));
	let behavior = $state(untrack(() => query.aura_type ?? ''));
	let page = $state(untrack(() => /^\d{1,4}$/.test(query.page) ? Math.max(1, Number(query.page)) : 1));
	let rows = $state.raw<AuraSummary[]>([]);
	let loading = $state(true);
	let error = $state('');
	const matches = $derived(rows.filter(row => matchesAura(row, q, group, behavior)));
	const pages = $derived(Math.max(1, Math.ceil(matches.length / pageSize)));
	const current = $derived(Math.min(page, pages));
	const shown = $derived(matches.slice((current - 1) * pageSize, current * pageSize));
	const byKey = (row: AuraSummary) => keyParam({ type: row.type });

	async function load() {
		loading = true;
		error = '';
		try {
			rows = (await api.call<{ rows: AuraSummary[] }>('GET aura-directory')).rows;
		} catch (cause) {
			error = errorText(cause);
		} finally {
			loading = false;
		}
	}
	onMount(() => { void load(); });
	function navigate(next: number) {
		page = next;
		replace('/content/auras', { q, group: group === 'all' ? undefined : group, aura_type: behavior, page: next > 1 ? next : undefined });
	}
</script>

<form class="row panel" onsubmit={e => { e.preventDefault(); navigate(1); }}>
	<input class="grow" placeholder="Aura, behavior, spell or NPC name or ID" aria-label="search" value={q}
		oninput={e => { q = e.currentTarget.value; navigate(1); }} />
	<select aria-label="Aura group" value={group} onchange={e => { group = e.currentTarget.value; behavior = ''; navigate(1); }}>
		{#each Object.entries(auraGroups) as [value, label]}<option {value}>{label}</option>{/each}
	</select>
	<select aria-label="Aura type filter" value={behavior} onchange={e => { behavior = e.currentTarget.value; navigate(1); }}>
		<option value="">All aura types</option>
		{#each auraTypes as label, i}<option value={String(i)}>{label}</option>{/each}
	</select>
	<button type="submit">Search</button>
	<button type="button" onclick={() => { q = behavior = ''; group = 'all'; navigate(1); }}>Reset filters</button>
	{#if editable}<a href={href('/content/auras/row', { new: 1, aura_type: behavior || (group === 'world' ? '3' : group === 'scripted' ? '6' : '') })}>New row</a>{/if}
</form>
{#if error}
	<p role="alert" class="error">{error}</p><button onclick={load}>Retry</button>
	<button onclick={fallback}>Use paged content search</button>
{:else if loading}
	<p role="status">Loading auras…</p>
{:else}
	<p role="status">{matches.length} of {rows.length} auras · {rows.filter(a => a.spell_name != null).length} linked effects · {rows.filter(a => a.npc_name != null).length} linked NPCs</p>
	<table>
		<thead><tr><th>Aura and casting spell</th><th>Behavior</th><th>Effect spell</th><th>NPC</th><th>Radius</th><th>Icon</th></tr></thead>
		<tbody>
			{#each shown as row (row.type)}
				<tr>
					<td><a href={href('/content/auras/row', { key: byKey(row) })}>type={row.type} · {row.name}</a>
						<div>{row.casting_name ?? 'Missing casting spell'}</div>
						{#if row.cast_persistent === '0'}<div class="notice">Casting spell lacks Persistent Effect (351).</div>{/if}
						{#if editable}<a href={href('/content/auras/row', { new: 1, like: byKey(row) })}>Copy aura</a>{/if}
					</td>
					<td>{auraTypes[Number(row.aura_type)] ?? row.aura_type}</td>
					<td>{row.spell_name ?? 'Missing spell'} (#{row.spell_id})
						{#if row.effect_persistent === '1'}<div class="notice">Effect spell also triggers an aura (351).</div>{/if}</td>
					<td>{row.npc_name ?? 'Missing NPC'} (#{row.npc_type})</td>
					<td>{row.distance} units</td>
					<td>{effectiveIcon(row, row.new_icon) || '—'}{row.icon === '-1' ? ' (inherited)' : ''}</td>
				</tr>
			{:else}
				<tr><td colspan="6">No matching auras.</td></tr>
			{/each}
		</tbody>
	</table>
	<div class="row">
		<button disabled={current <= 1} onclick={() => navigate(current - 1)}>Previous</button>
		<span>Page {current} of {pages}</span>
		<button disabled={current >= pages} onclick={() => navigate(current + 1)}>Next</button>
	</div>
{/if}
