<script lang="ts">
	import { onDestroy } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import type { CrashRow } from '../lib/api-types';
	import { errorText, when } from '../lib/format';

	type Members = { stack: string; rows: CrashRow[]; more: boolean };
	type Action = 'resolve_stack' | 'reopen_stack';
	const fields = [
		'id', 'at', 'node', 'process', 'kind', 'pid', 'exitCode', 'signal',
		'zone', 'release', 'revision', 'state', 'actor', 'reason', 'changedAt'
	];

	let { stack, changed }: { stack: string; changed: () => void } = $props();
	let rows = $state.raw<CrashRow[] | null>(null);
	let reason = $state('');
	let busy = $state(false);
	let notice = $state('');
	let destroyed = false;
	onDestroy(() => { destroyed = true; });

	const open = $derived(rows?.filter(r => r.state === 'open').length ?? 0);
	const resolved = $derived((rows?.length ?? 0) - open);
	const valid = $derived(reason.trim() !== '' && new TextEncoder().encode(reason.trim()).length <= 200);
	const releases = $derived.by(() => {
		const counts = new Map<string, { open: number; resolved: number }>();
		for (const row of rows ?? []) {
			const count = counts.get(row.release) ?? { open: 0, resolved: 0 };
			count[row.state === 'open' ? 'open' : 'resolved']++;
			counts.set(row.release, count);
		}
		return [...counts];
	});

	function validRow(value: unknown) {
		if (value === null || typeof value !== 'object') return false;
		const row = value as Record<string, unknown>;
		return Object.keys(row).length === fields.length
			&& fields.every(field => typeof row[field] === 'string')
			&& /^[0-9]+$/.test(row.id as string)
			&& (row.state === 'open' || row.state === 'resolved');
	}

	async function load() {
		if (busy || !can('cluster.manage')) return;
		busy = true;
		rows = null;
		reason = '';
		notice = '';
		try {
			if (!/^[0-9a-f]{64}$/.test(stack)) throw new Error('Invalid stack key');
			const all: CrashRow[] = [];
			for (let offset = 0; ; offset += 50) {
				const page = await api.call<Members>('GET crashes', { query: { exact_stack: stack, offset } });
				if (destroyed) return;
				if (page?.stack !== stack || typeof page.more !== 'boolean' || !Array.isArray(page.rows)
					|| page.rows.length > 50 || (page.more && page.rows.length !== 50)) {
					throw new Error('Invalid crash page');
				}
				for (const row of page.rows) {
					if (!validRow(row)) throw new Error('Invalid crash row');
					const previous = all.at(-1);
					if (previous && BigInt(row.id) >= BigInt(previous.id)) throw new Error('Invalid event order');
					all.push(row);
				}
				if (!page.more) break;
				if (all.length >= 1000) throw new Error('Group decisions are limited to 1,000 events');
			}
			if (!all.length) throw new Error('No events found');
			rows = all;
		} catch (e) {
			if (!destroyed) notice = `${errorText(e)}. Refresh and review again.`;
		} finally {
			if (!destroyed) busy = false;
		}
	}

	async function decide(action: Action) {
		const before = rows;
		const resolving = action === 'resolve_stack';
		const count = resolving ? open : resolved;
		const why = reason.trim();
		if (busy || !before || !count || !valid || !can('cluster.manage')) return;
		const scope = releases
			.map(([release, c]) => `${release || 'Unknown release'} · ${resolving ? c.open : c.resolved}`)
			.join('\n');
		if (!window.confirm(
			`${resolving ? 'Resolve' : 'Reopen'} ${count} of ${before.length} events in stack ${stack}?\n` +
			`${before.length - count} stay unchanged.\nChanges by release:\n${scope}\nReason: ${why}`
		)) return;
		busy = true;
		notice = '';
		try {
			const result = await api.call<{ message: string }>('POST crashes', {
				body: { action, stack, reason: why, before }
			});
			if (destroyed) return;
			if (typeof result?.message !== 'string') throw new Error('Unexpected response');
			notice = result.message;
		} catch (e) {
			if (!destroyed) notice = `${errorText(e)}. Outcome may be unknown. Refresh and review again.`;
			return;
		} finally {
			if (!destroyed) {
				rows = null;
				reason = '';
				busy = false;
			}
		}
		changed();
	}
</script>

{#if can('cluster.manage')}
	<section>
		<button type="button" disabled={busy} onclick={load}>Review stack decision</button>
		{#if busy}<p role="status">Working…</p>{/if}
		{#if notice}<p role="status">{notice}</p>{/if}
		{#if rows}
			<p>{rows.length} events: {open} open, {resolved} resolved. Newest event: {when(Number(rows[0].at))}.</p>
			<ul>
				{#each releases as [release, c] (release)}
					<li>{release || 'Unknown release'} · {c.open + c.resolved} total, {c.open} open, {c.resolved} resolved</li>
				{/each}
			</ul>
			<label>Reason (up to 200 UTF-8 bytes)
				<textarea bind:value={reason} disabled={busy} rows="3"></textarea>
			</label>
			{#if reason.trim() && !valid}<p role="alert">Reason is too long.</p>{/if}
			<button type="button" disabled={busy || !valid || !open} onclick={() => decide('resolve_stack')}>
				Resolve ({open})
			</button>
			<button type="button" disabled={busy || !valid || !resolved} onclick={() => decide('reopen_stack')}>
				Reopen ({resolved})
			</button>
			<button type="button" disabled={busy} onclick={() => { rows = null; reason = ''; }}>Cancel</button>
		{/if}
	</section>
{/if}
