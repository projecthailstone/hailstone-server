<script lang="ts">
	import { onMount } from 'svelte';
	import { api, can, socket } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import type { AuditFilter, AuditRow, AuditVerify } from '../lib/api-types';

	let f = $state<AuditFilter>({ actor: '', action: '', target: '', since: '', until: '' });
	let items = $state<AuditRow[]>([]);
	let next = $state<string | null>(null);
	let error = $state('');
	let fresh = $state(0); // rows written since this page was read (the audit topic)
	let open = $state<Record<number, boolean>>({});
	let verify = $state<AuditVerify | null>(null);

	async function load(more = false) {
		try {
			const page = await api.audit({ ...f, limit: 100, after: more ? (next ?? undefined) : undefined });
			items = more ? [...items, ...page.items] : page.items;
			next = page.next;
			if (!more) fresh = 0;
			error = '';
		} catch (e) {
			error = errorText(e);
		}
	}

	onMount(() => {
		void load();
		return socket.subscribe('audit', (d) => {
			const latest = (d as { latest?: number }).latest ?? 0;
			const top = items[0]?.id ?? 0;
			fresh = Math.max(0, latest - top);
		});
	});

	function search(e: Event) {
		e.preventDefault();
		void load();
	}

	async function runVerify() {
		try {
			verify = await api.auditVerify();
		} catch (e) {
			error = errorText(e);
		}
	}

	function pretty(text: string | null): string {
		if (!text) return '';
		try {
			return JSON.stringify(JSON.parse(text), null, 2);
		} catch {
			return text;
		}
	}
</script>

<h1>Audit log</h1>
<form class="row" onsubmit={search}>
	<input placeholder="actor (exact name)" bind:value={f.actor} />
	<input placeholder="action (changeset.* or exact)" bind:value={f.action} />
	<input placeholder="target (type or type:key)" bind:value={f.target} />
	<input placeholder="since (1h, 2d, 2026-12-12 10:00)" bind:value={f.since} />
	<input placeholder="until" bind:value={f.until} />
	<button type="submit">Search</button>
	{#if can('audit.verify')}<button type="button" onclick={runVerify}>Verify the chain</button>{/if}
</form>
{#if error}<p class="error">{error}</p>{/if}
{#if fresh > 0}
	<p class="notice">{fresh} new rows. <button class="link" onclick={() => load()}>Show them</button></p>
{/if}
{#if verify}
	<p class={verify.ok ? 'ok' : 'bad'}>
		{verify.ok ? 'The chain is intact' : `Broken: ${verify.problem}`}: {verify.checked} rows checked up to seal
		{verify.head_seq}{verify.old_unsealed.length ? `; ${verify.old_unsealed.length} rows unsealed for over 10 minutes` : ''}.
	</p>
{/if}

<table>
	<thead>
		<tr><th>#</th><th>At</th><th>Who</th><th>Action</th><th>Result</th><th>Target</th><th>Message</th></tr>
	</thead>
	<tbody>
		{#each items as r (r.id)}
			<tr>
				<td><button class="link" onclick={() => (open[r.id] = !open[r.id])}>{r.id}</button></td>
				<td>{r.at}</td>
				<td>{r.admin_name ?? ''} <span class="muted">{r.source}{r.role ? `, ${r.role}` : ''}</span></td>
				<td class="mono">{r.action}</td>
				<td class={r.result === 'ok' ? 'ok' : 'bad'}>{r.result}</td>
				<td class="mono">{r.target_type} {r.target_key}
					{#if r.changeset_id}<a href={'#/changesets/' + r.changeset_id}>#{r.changeset_id}</a>{/if}</td>
				<td>{r.message}</td>
			</tr>
			{#if open[r.id]}
				<tr>
					<td></td>
					<td colspan="6">
						<p class="muted">request {r.request_id}, content version {r.content_version ?? '-'}, seal {r.seal_seq ?? 'not yet'}</p>
						{#if r.before}<h2>Before</h2><pre>{pretty(r.before)}</pre>{/if}
						{#if r.after}<h2>After</h2><pre>{pretty(r.after)}</pre>{/if}
					</td>
				</tr>
			{/if}
		{:else}
			<tr><td colspan="7" class="muted">No rows.</td></tr>
		{/each}
	</tbody>
</table>
{#if next}<button onclick={() => load(true)}>Older</button>{/if}
