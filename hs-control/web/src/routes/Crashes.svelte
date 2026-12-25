<script lang="ts">
	import { onMount } from 'svelte';
	import StackGroups from '../components/StackGroups.svelte';
	import CrashFrames from '../components/CrashFrames.svelte';
	import CrashLogReport from '../components/CrashLogReport.svelte';
	import CrashArchive from '../components/CrashArchive.svelte';
	import CrashReport from '../components/CrashReport.svelte';
	import { api, can } from '../lib/state.svelte';
	import { ApiError } from '../lib/api';
	import type { CrashPage, CrashRow } from '../lib/api-types';
	import { utf8Bytes } from '../lib/columns';
	import { errorText, when } from '../lib/format';
	import { cause, crashChange, crashQuery, occurrences, type CrashFilters } from '../lib/crashes';

	const read = $derived(can('logs.read') && can('cluster.read'));
	const manage = $derived(read && can('cluster.manage'));
	let q = $state('');
	let filter = $state('');
	let release = $state('');
	const all = { q: '', state: '', release: '' };
	let applied = $state<CrashFilters>(all);
	let offset = $state(0);
	let page = $state.raw<CrashPage>({ rows: [], more: false });
	let selected = $state.raw<CrashRow | null>(null);
	let busy = $state(false);
	let stale = $state(false);
	let error = $state('');
	let message = $state('');
	let reason = $state('');
	let disposed = false;
	const counts = $derived(occurrences(page.rows));
	const change = $derived(selected && manage && !busy && !stale ? crashChange(selected, reason) : null);

	onMount(() => {
		void list();
		return () => { disposed = true; };
	});

	function select(row: CrashRow | null) {
		if (busy && row) return;
		selected = row;
		stale = false;
		reason = error = message = '';
	}

	async function list(start = 0, criteria = applied, id = '', notice = '') {
		if (disposed || !read || busy) return;
		if (utf8Bytes(criteria.q) > 64) {
			error = 'Process name is limited to 64 UTF-8 bytes.';
			return;
		}
		select(null);
		busy = true;
		message = notice;
		page = { rows: [], more: false };
		q = criteria.q;
		filter = criteria.state;
		release = criteria.release;
		applied = { ...criteria };
		offset = start;
		try {
			const result = await api.call<CrashPage>('GET crashes', { query: crashQuery(criteria, offset) });
			if (criteria.exact !== undefined && result.rows.some(row => row.release !== criteria.exact))
				throw new Error('Unexpected release in crash results. Check server support for exact releases.');
			page = result;
			if (id) {
				selected = page.rows.find(row => row.id === id) ?? null;
				if (!selected) {
					let selectionMessage = 'The selected crash is no longer available in this view.';
					try {
						const one = await api.call<CrashPage>('GET crashes', { query: { id } });
						if (!one || !Array.isArray(one.rows) || typeof one.more !== 'boolean') {
							selectionMessage = 'Could not verify the selected crash. Check server support.';
						} else if (!one.rows.length && !one.more) {
							selectionMessage = 'The selected crash is no longer available in this view.';
						} else if (one.rows.length === 1 && one.rows[0].id === id && !one.more) {
							const row = one.rows[0];
							if (!criteria.state || row.state === criteria.state) selected = row;
							else selectionMessage = 'The selected crash no longer matches this state filter.';
						} else selectionMessage = 'Could not verify the selected crash. Check server support.';
					} catch (e) {
						selectionMessage = 'Could not reload the selected crash. ' + errorText(e);
					}
					if (!selected) message = [notice, selectionMessage].filter(Boolean).join(' ');
				}
			}
		} catch (e) {
			error = errorText(e);
		} finally { busy = false; }
	}

	function close() {
		if (stale) void list(offset);
		else select(null);
	}

	async function save() {
		const body = change;
		if (!body || disposed) return;
		const verb = body.action === 'resolve' ? 'Resolve' : 'Reopen';
		if (!confirm(verb + ' crash #' + body.before.id + ' for ' + body.before.process + '?')) return;
		busy = true;
		error = '';
		let notice: string;
		try {
			notice = (await api.call<{ message: string }>('POST crashes', { body })).message;
		} catch (e) {
			const status = e instanceof ApiError ? e.status : 0;
			stale = !status || status === 404 || status === 409 || status >= 500;
			error = status === 409 ? 'Crash changed. Refresh before acting again.'
				: errorText(e) + (stale ? ' Refresh before acting again.' : '');
			return;
		} finally { busy = false; }
		const back = applied.state && body.before.state === applied.state &&
			page.rows.length === 1 && page.rows[0].id === body.before.id && !page.more;
		const keepSelected = applied.state ? '' : body.before.id;
		await list(back ? Math.max(0, offset - 50) : offset, applied, keepSelected, notice || 'Crash updated.');
	}
</script>

<h1>Crashes</h1>
{#if read}
	<p>Times are local. Resolving a crash updates its triage status only. It leaves the process and logs unchanged.</p>
	{#if error}<p class="error" role="alert">{error}</p>{/if}
	{#if message}<p class="notice" role="status">{message}</p>{/if}
	{#if selected}
		<section class="panel">
			<h2>Crash #{selected.id} · {selected.state}</h2>
			<p>{selected.at ? when(Number(selected.at)) : 'Unknown time'} · {selected.node} · {selected.process} ({selected.kind}) · PID {selected.pid || '—'}</p>
			<p>{cause(selected)} · Zone {selected.zone || '—'} · Release {selected.release || '—'}</p>
			<p>The report below loads when retained and only for authorized crash readers. For other server logs, use the link below.</p>
			<a href="#/logs">Open local logs</a>
			<p>Revision {selected.revision}{selected.actor ? ' · ' + selected.actor : ''}{selected.changedAt ? ' · ' + when(Number(selected.changedAt)) : ''}</p>
			{#if selected.reason}<p>Last reason · {selected.reason}</p>{/if}
			{#if manage}
				<form class="row" onsubmit={e => { e.preventDefault(); void save(); }}>
					<label>Reason <input bind:value={reason} disabled={busy || stale} required /></label>
					<span class="muted">{utf8Bytes(reason.trim())} of 200 UTF-8 bytes</span>
					<button disabled={!change}>{selected.state === 'open' ? 'Resolve crash' : 'Reopen crash'}</button>
				</form>
			{/if}
			<div class="row">
				<button disabled={busy} onclick={() => list(offset, applied, selected?.id)}>Refresh crash</button>
				<button disabled={busy} onclick={close}>Close</button>
			</div>
		</section>
		{#key selected}
			{#if !stale}<CrashReport id={selected.id} />{/if}
			{#if !stale}<CrashLogReport id={selected.id} />{/if}
			<CrashFrames />
		{/key}
	{:else}
		{#if applied.exact !== undefined}
			<div class="panel row">
				<strong>Exact release · {applied.exact || 'Unknown release'}</strong>
				<button disabled={busy} onclick={() => list(0, all)}>All crashes</button>
			</div>
		{:else}
			<form class="panel row" onsubmit={e => { e.preventDefault(); void list(0, { q: q.trim(), state: filter, release: release.trim() }); }}>
				<label>Process name <input type="search" disabled={busy} bind:value={q} /></label>
				<label>Release prefix <input type="search" maxlength="109" disabled={busy} bind:value={release} /></label>
				<label>Crash state
					<select disabled={busy} bind:value={filter}>
						<option value="">All</option><option value="open">Open</option><option value="resolved">Resolved</option>
					</select>
				</label>
				<button disabled={busy}>Search</button>
			</form>
		{/if}
		{#if !busy}<CrashReport drill={exact => void list(0, { ...all, exact })} />{/if}
		{#if !busy}<StackGroups {select} changed={() => void list(offset, applied, '', 'Stack updated')} />{/if}
		<CrashArchive />
		<p class="muted">Occurrences count crashes on this page with the same process, kind, release, zone and exit cause.</p>
		<div class="scroll">
			<table>
				<thead><tr><th>ID</th><th>Time</th><th>Node</th><th>Process</th><th>Zone</th><th>Release</th><th>Cause</th><th>Occurrences</th><th>State</th><th>Details</th></tr></thead>
				<tbody>
					{#each page.rows as row (row.id)}
						<tr>
							<td>{row.id}</td><td>{row.at ? when(Number(row.at)) : '—'}</td><td>{row.node}</td><td>{row.process}</td>
							<td>{row.zone || '—'}</td><td>{row.release || '—'}</td><td>{cause(row)}</td><td>{counts.get(row.id)}</td>
		<td>{row.state}</td><td><button disabled={busy} onclick={() => select(row)}>View crash</button></td>
						</tr>
					{:else}
						<tr><td colspan="10">{busy ? 'Loading…' : error ? 'No results available.' : 'No matching crashes.'}</td></tr>
					{/each}
				</tbody>
			</table>
		</div>
		<div class="row">
			<button disabled={busy || !offset} onclick={() => list(offset - 50)}>Previous</button>
			Page {offset / 50 + 1}
			<button disabled={busy || !page.more} onclick={() => list(offset + 50)}>Next</button>
		</div>
	{/if}
{:else}
	<p>Log and cluster access required.</p>
{/if}

<style>
	.scroll { overflow-x: auto; }
	section { overflow-wrap: anywhere; }
</style>
