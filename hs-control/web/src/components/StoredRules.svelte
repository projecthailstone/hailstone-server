<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import { catalogPageSize, catalogProblem, catalogRows, worldStatus, type RuleCatalog } from '../lib/storedRules';
	import { ruleProblem } from '../lib/runtimeRules';

	let { active }: { active?: number } = $props();
	let q = $state('');
	let set = $state('');
	let sets = $state.raw<string[]>([]);
	let rows = $state.raw<ReturnType<typeof catalogRows> | null>(null);
	let offset = $state(0);
	let more = $state(false);
	let busy = $state(false);
	let error = $state('');
	let editing = $state<ReturnType<typeof catalogRows>[number] | null>(null);
	let editValue = $state('');
	let reason = $state('');
	const problem = $derived(catalogProblem(q, set));
	const editProblem = $derived(editing ? ruleProblem(editing.type, editValue) : '');

	function invalidate() {
		rows = null;
		error = '';
	}

	async function load(start = 0) {
		if (busy || problem || !can('rules.read')) return;
		invalidate();
		busy = true;
		try {
			const page = await api.call<RuleCatalog>('GET rule-catalog', { query: { q, set, offset: start } });
			rows = catalogRows(page, set);
			sets = page.sets;
			offset = start;
			more = page.more;
		} catch {
			error = 'Stored rules unavailable. Search again to retry.';
		} finally {
			busy = false;
		}
	}

	function reset() {
		q = set = '';
		void load();
	}

	function beginEdit(row: ReturnType<typeof catalogRows>[number]) {
		if (!can('cluster.manage') || active === undefined || row.id === String(active) || row.value === 'Hidden') return;
		editing = row;
		editValue = row.type === 'bool' && row.value === '1' ? 'true' : row.type === 'bool' && row.value === '0' ? 'false' : row.value;
		reason = '';
		error = '';
	}

	async function saveEdit() {
		if (!editing || busy || !can('cluster.manage') || !reason.trim() || editProblem || editValue === editing.value) return;
		if (!confirm(`Store ${editing.name} = ${editValue} in inactive ruleset ${editing.id}? This does not reload the running rules.`)) return;
		busy = true;
		error = '';
		let saved = false;
		try {
			await api.call('POST rules', { body: {
				id: Number(editing.id), name: editing.name, before: editing.value, value: editValue,
				reason: reason.trim(), confirm: true,
			} });
			editing = null;
			saved = true;
		} catch (e) {
			error = e instanceof Error ? e.message : 'Stored rule could not be saved. Refresh and review the current value.';
		} finally {
			busy = false;
		}
		if (saved) await load(offset);
	}
</script>

{#if can('rules.read')}
	<details class="panel" ontoggle={e => { if (e.currentTarget.open && !rows) void load(); }}>
		<summary>Stored rules</summary>
		<section aria-label="Stored rule catalog">
			<p>Database entries across rulesets. Search names and visible stored notes.
				Entries unknown to this build are excluded. Oversized string values and some notes are hidden.</p>
			<p class="muted">Stored edits apply only to inactive rulesets. World status follows the runtime snapshot below. Individual zones can use a different ruleset. Reload rules separately to apply a change.</p>
			<form class="row" onsubmit={e => { e.preventDefault(); void load(); }}>
				<label>Stored rule name or notes
					<input type="search" maxlength="80" bind:value={q} disabled={busy} oninput={invalidate} />
				</label>
				<label>Ruleset ID
					<select bind:value={set} disabled={busy} onchange={invalidate}>
						<option value="">All rulesets</option>
						{#if set && !sets.includes(set)}<option value={set}>#{set} (unavailable)</option>{/if}
						{#each sets as id}<option value={id}>#{id}{id === String(active) ? ' · Active in world' : ''}</option>{/each}
					</select>
				</label>
				<button disabled={busy || !!problem}>Search stored rules</button>
				<button type="button" disabled={busy} onclick={reset}>Reset catalog</button>
			</form>
			{#if busy}
				<p role="status">Loading stored rules…</p>
			{:else if problem || error}
				<p class="error" role="alert">{problem || error}</p>
			{:else if rows}
				<table>
					<thead><tr><th>Ruleset ID</th><th>World status</th><th>Rule</th><th>Type</th><th>Stored value</th><th>Stored notes</th><th>Action</th></tr></thead>
					<tbody>
						{#each rows as row}
							<tr>
								<td>{row.id}</td><td>{worldStatus(row.id, active)}</td><td>{row.name}</td>
								<td>{row.type}</td><td>{row.value}</td><td>{row.notes}</td>
								<td>{#if can('cluster.manage') && active !== undefined && row.id !== String(active) && row.value !== 'Hidden'}<button type="button" disabled={busy} onclick={() => beginEdit(row)}>Edit stored value</button>{:else}—{/if}</td>
							</tr>
						{:else}
							<tr><td colspan="7">No matching stored rules.</td></tr>
						{/each}
					</tbody>
				</table>
				<div class="row">
					<button disabled={!offset} onclick={() => load(offset - catalogPageSize)}>Previous stored rules</button>
					Page {offset / catalogPageSize + 1}
					<button disabled={!more} onclick={() => load(offset + catalogPageSize)}>Next stored rules</button>
				</div>
				{#if editing}
					<form class="panel" aria-label="Edit stored rule" onsubmit={e => { e.preventDefault(); void saveEdit(); }}>
						<h3>Edit {editing.name} in inactive ruleset {editing.id}</h3>
						<label>Stored value
							{#if editing.type === 'bool'}
								<select bind:value={editValue} disabled={busy}><option value="true">true</option><option value="false">false</option></select>
			{:else if editing.type === 'string'}
								<textarea bind:value={editValue} maxlength="65535" rows="4" disabled={busy}></textarea>
							{:else}
								<input bind:value={editValue} maxlength="48" disabled={busy} />
							{/if}
						</label>
						{#if editing.type === 'string'}<p class="muted">World does not return free-form string values. Enter the value to store; the editor checks the stored baseline when you save.</p>{/if}
						<label>Reason <input bind:value={reason} maxlength="200" disabled={busy} /></label>
						{#if editProblem}<p class="error" role="alert">{editProblem}</p>{/if}
						<button disabled={busy || !!editProblem || !reason.trim() || editValue === editing.value}>Save stored value</button>
						<button type="button" disabled={busy} onclick={() => editing = null}>Cancel</button>
					</form>
				{/if}
			{:else}
				<p>Search to apply the catalog filters.</p>
			{/if}
		</section>
	</details>
{/if}
