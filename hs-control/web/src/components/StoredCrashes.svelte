<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import { ApiError } from '../lib/api';
	import type { CrashRow } from '../lib/crashArchive';

	let { rows }: { rows: CrashRow[] } = $props();

	type Stored = CrashRow & { revision: number };

	let busy = $state(false);
	let error = $state('');
	let notice = $state('');
	let reason = $state('');
	let fingerprint = $state('');
	let version = $state('');
	let appliedVersion = $state('');
	let offset = $state(0);
	let more = $state(false);
	let incomplete = $state(false);
	let stored = $state.raw<Stored[] | null>(null);
	let group = $state.raw<Stored[] | null>(null);
	let picked = $state.raw<{ rows: CrashRow[]; start: number } | null>(null);

	const starts = $derived(Array.from({ length: Math.ceil(rows.length / 100) }, (_, i) => i * 100));
	const start = $derived(picked?.rows === rows ? picked.start : -1);
	const reasonOk = $derived(
		reason.trim() !== '' && new TextEncoder().encode(reason.trim()).length <= 200
	);
	const actionable = $derived(
		fingerprint !== '' &&
			!incomplete &&
			!!group?.length &&
			group.every((r) => r.fingerprint === fingerprint)
	);

	async function run(task: () => Promise<void>) {
		if (busy) return;
		busy = true;
		error = '';
		notice = '';
		try {
			await task();
		} catch (e) {
			error = e instanceof ApiError ? e.message : 'Stored crash request failed';
		} finally {
			busy = false;
		}
	}

	function load(next: number, release = appliedVersion) {
		return run(async () => {
			stored = null;
			group = null;
			const query: Record<string, string | number> = { offset: next };
			if (release.trim() !== '') query.server_version = release.trim();
			const page = await api.call<{rows: Stored[]; more: boolean}>('GET crash-archive', { query });
			stored = page.rows;
			more = page.more;
			offset = next;
			appliedVersion = release.trim();
		});
	}

	function decide(row: Stored) {
		if (busy || !can('cluster.manage') || !reasonOk) return;
		const action = row.resolved ? 'reopen' : 'resolve';
		if (!confirm(`${action} crash ${row.id} from release ${row.server_version}?`)) return;
		const body = { action, reason: reason.trim(), id: row.id, before: row };
			const wantPage = stored !== null;
			const wantGroup = group !== null;
			stored = null;
			group = null;
		return run(async () => {
			await api.call('POST crash-archive', { body });
			notice = action === 'resolve' ? 'Crash resolved' : 'Crash reopened';
			reason = '';
			if (wantPage) {
				const query: Record<string, string | number> = { offset };
					if (appliedVersion !== '') query.server_version = appliedVersion;
				const page = await api.call<{rows: Stored[]; more: boolean}>('GET crash-archive', { query });
				stored = page.rows;
				more = page.more;
			}
			if (wantGroup) {
				const page = await api.call<{rows: Stored[]; more: boolean}>('GET crash-archive', { query: { fingerprint } });
				group = page.rows;
				incomplete = page.more;
			}
		});
	}

	function lookup() {
		if (fingerprint === '') return;
		return run(async () => {
			group = null;
			const page = await api.call<{rows: Stored[]; more: boolean}>('GET crash-archive', { query: { fingerprint } });
			group = page.rows;
			incomplete = page.more;
		});
	}

	function write(send: () => Promise<unknown>, done: string) {
		return run(async () => {
			try {
				await send();
				notice = done;
				reason = '';
			} finally {
				stored = null;
				group = null;
				picked = null;
			}
		});
	}

	function importChunk() {
		if (busy || !can('cluster.manage') || !reasonOk || start < 0) return;
		const chunk = rows
			.slice(start, start + 100)
			.map(({ id, server_version, fingerprint, resolved, created_at }) => ({
				id,
				server_version,
				fingerprint,
				resolved,
				created_at
			}));
		if (!chunk.length || !confirm(`Import rows ${start + 1} to ${start + chunk.length} of ${rows.length}?`))
			return;
		const body = { action: 'import' as const, reason: reason.trim(), rows: chunk };
		return write(() => api.call('POST crash-archive', { body }), 'Chunk imported');
	}

	function change(action: 'resolve' | 'reopen') {
		if (busy || !can('cluster.manage') || !reasonOk || !actionable || !group) return;
		const releases = [...new Set(group.map((r) => r.server_version))].join(', ');
		if (!confirm(`${action} all ${group.length} records for ${fingerprint} in releases ${releases}?`))
			return;
		const body = { action, reason: reason.trim(), before: group, fingerprint };
		return write(() => api.call('POST crash-archive', { body }), 'Fingerprint group updated');
	}
</script>

{#snippet records(list: Stored[])}
	<table>
		<thead>
			<tr><th>Source ID</th><th>Release</th><th>Fingerprint</th><th>Resolved</th><th>Created</th><th>Revision</th>{#if can('cluster.manage')}<th>Decision</th>{/if}</tr>
		</thead>
		<tbody>
			{#each list as row (row.id)}
				<tr>
					<td>{row.id}</td>
					<td>{row.server_version}</td>
					<td><code>{row.fingerprint}</code></td>
					<td>{row.resolved ? 'Yes' : 'No'}</td>
					<td>{row.created_at}</td>
					<td>{row.revision}</td>
					{#if can('cluster.manage')}<td><button type="button" disabled={busy || !reasonOk} onclick={() => decide(row)}>{row.resolved ? 'Reopen' : 'Resolve'}</button></td>{/if}
				</tr>
			{/each}
		</tbody>
	</table>
{/snippet}

<section>
	<h3>Stored crash metadata</h3>
	{#if error}<p role="alert">{error}. Load or look up again before retrying any change</p>{/if}
	{#if notice}<p role="status">{notice}</p>{/if}

	<button type="button" disabled={busy} onclick={() => load(offset)}>Load stored crash page</button>
	<label>
		Exact stored release
		<input bind:value={version} maxlength="50" disabled={busy} />
	</label>
	<button type="button" disabled={busy || version.trim() === ''} onclick={() => load(0, version.trim())}>Filter by exact release</button>
	<button type="button" disabled={busy || (version.trim() === '' && appliedVersion === '')} onclick={() => { version = ''; load(0, ''); }}>Clear release filter</button>
	{#if stored}
		<button type="button" disabled={busy || offset === 0} onclick={() => load(Math.max(0, offset - 50))}>Previous stored crash page</button>
		<button type="button" disabled={busy || !more} onclick={() => load(offset + 50)}>Next stored crash page</button>
		{#if stored.length}
			<p>Stored records {offset + 1} to {offset + stored.length}</p>
			{@render records(stored)}
		{:else}
			<p>No stored records on this page</p>
		{/if}
	{/if}

	<label>
		Stored fingerprint lookup
		<input bind:value={fingerprint} oninput={() => (group = null)} disabled={busy} />
	</label>
	<button type="button" disabled={busy || fingerprint === ''} onclick={lookup}>Look up stored fingerprint</button>
	{#if group}
		<p>{group.length} matching records across releases</p>
		{#if incomplete}<p>This group is incomplete and cannot be changed</p>{/if}
		{@render records(group)}
	{/if}

	{#if can('cluster.manage')}
		<label>
			Stored crash change reason
			<input bind:value={reason} disabled={busy} />
		</label>
		{#if reason && !reasonOk}<p>Use a nonblank reason of at most 200 UTF-8 bytes</p>{/if}

		{#if rows.length}
			<label>
				Local crash import range
				<select value={start} disabled={busy} onchange={(e) => (picked = { rows, start: Number(e.currentTarget.value) })}>
					<option value={-1}>Choose a range</option>
					{#each starts as first (first)}
						<option value={first}>Rows {first + 1} to {Math.min(first + 100, rows.length)} of {rows.length}</option>
					{/each}
				</select>
			</label>
			<button type="button" disabled={busy || !reasonOk || start < 0} onclick={importChunk}>Import chosen crash chunk</button>
		{/if}

		<button type="button" disabled={busy || !reasonOk || !actionable} onclick={() => change('resolve')}>Resolve stored fingerprint group</button>
		<button type="button" disabled={busy || !reasonOk || !actionable} onclick={() => change('reopen')}>Reopen stored fingerprint group</button>
	{/if}
</section>
