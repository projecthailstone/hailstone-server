<script lang="ts">
	import StackDecision from './StackDecision.svelte';
	import { onDestroy } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import type { CrashRow } from '../lib/api-types';
	import { errorText, when } from '../lib/format';

	type Group = { stack: string; total: string; open: string; resolved: string; firstAt: string; lastAt: string };
	type Groups = { rows: Group[]; more: boolean };
	type Members = { stack: string; rows: CrashRow[]; more: boolean };

	const groupFields = ['total', 'open', 'resolved', 'firstAt', 'lastAt'];
	const crashFields = [
		'id', 'at', 'node', 'process', 'kind', 'pid', 'exitCode', 'signal',
		'zone', 'release', 'revision', 'state', 'actor', 'reason', 'changedAt'
	];

	let { select, changed }: { changed: () => void; select: (row: CrashRow) => void } = $props();
	let open = $state(false);
	let offset = $state(0);
	let groups = $state.raw<Groups | null>(null);
	let error = $state('');
	let key = $state('');
	let memberOffset = $state(0);
	let members = $state.raw<Members | null>(null);
	let memberError = $state('');
	let generation = 0;

	const isRecord = (v: unknown): v is Record<string, unknown> => v !== null && typeof v === 'object';
	const hasStrings = (v: unknown, fields: string[]) =>
		isRecord(v) && fields.every(field => typeof v[field] === 'string');
	const isKey = (v: unknown) => typeof v === 'string' && /^[0-9a-f]{64}$/.test(v);

	function resetMembers() {
		key = '';
		memberOffset = 0;
		members = null;
		memberError = '';
	}

	function back() {
		generation++;
		resetMembers();
	}

	function close() {
		generation++;
		open = false;
		groups = null;
		error = '';
		resetMembers();
	}
	onDestroy(close);

	async function load(start: number) {
		if (!can('logs.read') || !can('cluster.read')) return;
		const ticket = ++generation;
		open = true;
		offset = start;
		groups = null;
		error = '';
		resetMembers();
		try {
			const page = await api.call<Groups>('GET crashes', { query: { group: 'stack', offset: start } });
			if (
				!Array.isArray(page?.rows) || typeof page.more !== 'boolean' ||
				!page.rows.every(row => hasStrings(row, groupFields) && isKey(row.stack))
			) throw new Error('Unexpected report format. Refresh and check server support.');
			if (ticket === generation) groups = page;
		} catch (e) {
			if (ticket === generation) error = errorText(e);
		}
	}

	async function inspect(stack: string, start: number) {
		if (!can('logs.read') || !can('cluster.read')) return;
		const ticket = ++generation;
		key = stack;
		memberOffset = start;
		members = null;
		memberError = '';
		try {
			const page = await api.call<Members>('GET crashes', { query: { exact_stack: stack, offset: start } });
			if (
				page?.stack !== stack || !Array.isArray(page.rows) || typeof page.more !== 'boolean' ||
				!page.rows.every(row => hasStrings(row, crashFields) && (row.state === 'open' || row.state === 'resolved'))
			) throw new Error('Unexpected member format. Refresh and check server support.');
			if (ticket === generation) members = page;
		} catch (e) {
			if (ticket === generation) memberError = errorText(e);
		}
	}
</script>

{#if !open}
	<button onclick={() => load(0)}>Stack groups</button>
{:else}
	<section class="panel" aria-label={key ? 'Stack members' : 'Crash stack groups'}>
		<div class="row">
			<h2>{key ? 'Stack members' : 'Crash stack groups'}</h2>
			{#if key}<button onclick={back}>Back to groups</button>{/if}
			<button onclick={close}>Close stack groups</button>
		</div>

		{#if !key}
			<p>Totals cover retained crashes with stack frames, across all releases. Crashes without frames are not grouped.</p>
			{#if error}
				<p class="error" role="alert">{error}</p>
				<button onclick={() => load(offset)}>Retry groups</button>
			{:else if groups}
				<div class="scroll">
					<table>
						<thead><tr>
							<th>Stack key</th><th>Total</th><th>Open</th><th>Resolved</th><th>First seen</th><th>Last seen</th><th>Details</th>
						</tr></thead>
						<tbody>
							{#each groups.rows as group}
								<tr>
									<td class="key">{group.stack}</td>
									<td>{group.total}</td><td>{group.open}</td><td>{group.resolved}</td>
									<td>{group.firstAt ? when(Number(group.firstAt)) : '—'}</td>
									<td>{group.lastAt ? when(Number(group.lastAt)) : '—'}</td>
									<td>
										<button aria-label={'Inspect stack ' + group.stack} onclick={() => inspect(group.stack, 0)}>Inspect stack</button>
									</td>
								</tr>
							{:else}
								<tr><td colspan="7">No stack groups recorded.</td></tr>
							{/each}
						</tbody>
					</table>
				</div>
				<div class="row">
					<button disabled={!offset} onclick={() => load(offset - 50)}>Previous groups</button>
					Page {offset / 50 + 1}
					<button disabled={!groups.more} onclick={() => load(offset + 50)}>Next groups</button>
				</div>
			{:else}
				<p role="status">Loading stack groups…</p>
			{/if}
		{:else}
			<p class="key">Stack: {key}</p>
			{#if memberError}
				<p class="error" role="alert">{memberError}</p>
				<button onclick={() => inspect(key, memberOffset)}>Retry stack members</button>
			{:else if members}
				{#key members.stack}<StackDecision stack={members.stack} {changed} />{/key}
				<div class="scroll">
					<table>
						<thead><tr>
							<th>Release</th><th>Process</th><th>Time</th><th>ID</th><th>State</th><th>Details</th>
						</tr></thead>
						<tbody>
							{#each members.rows as row}
								<tr>
									<td>{row.release || 'Unknown release'}</td>
									<td>{row.process || '—'}</td>
									<td>{row.at ? when(Number(row.at)) : '—'}</td>
									<td>{row.id}</td>
									<td>{row.state}</td>
									<td><button aria-label={'View crash ' + row.id} onclick={() => select(row)}>View crash</button></td>
								</tr>
							{:else}
								<tr><td colspan="6">No crashes on this page.</td></tr>
							{/each}
						</tbody>
					</table>
				</div>
				<div class="row">
					<button disabled={!memberOffset} onclick={() => inspect(key, memberOffset - 50)}>Previous stack members</button>
					Page {memberOffset / 50 + 1}
					<button disabled={!members.more} onclick={() => inspect(key, memberOffset + 50)}>Next stack members</button>
				</div>
			{:else}
				<p role="status">Loading stack members…</p>
			{/if}
		{/if}
	</section>
{/if}

<style>
	.scroll { overflow-x: auto; }
	td, .key { overflow-wrap: anywhere; }
	.key { font-family: monospace; }
	td.key { min-width: 12rem; }
</style>
