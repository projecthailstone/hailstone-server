<script lang="ts">
	// The Cluster section's first page (slice H5-7, zone-hosts.md 7.4): the zone hosts and their zones, read-only plus
	// drain, undrain and zone stop, isolate and clear (cluster.manage). Live through the "cluster" WebSocket topic.
	import { onMount } from 'svelte';
	import { api, can, socket } from '../lib/state.svelte';
	import { errorText, when } from '../lib/format';
	import type { ClusterAnswer, ClusterHost, ClusterZone } from '../lib/api-types';
	import { zoneText, drainText, hostSummary } from '../lib/cluster';

	let data = $state<ClusterAnswer | null>(null);
	let error = $state('');
	let note = $state('');
	let busy = $state(false);
	let deadline = $state(900);
	let timer: ReturnType<typeof setTimeout> | null = null;

	async function load() {
		try {
			data = await api.cluster();
			error = '';
		} catch (e) {
			error = errorText(e);
		}
	}

	// events come in bursts (a drain stops many zones): one reload per second at most
	function soon() {
		if (timer) return;
		timer = setTimeout(() => {
			timer = null;
			void load();
		}, 1000);
	}

	onMount(() => {
		void load();
		const off = socket.subscribe('cluster', () => soon());
		const every = setInterval(() => void load(), 10000);
		return () => {
			off();
			clearInterval(every);
			if (timer) clearTimeout(timer);
		};
	});

	async function act(what: () => Promise<{ note?: string } | unknown>, done: string) {
		busy = true;
		note = '';
		try {
			const r = (await what()) as { note?: string };
			note = r?.note ? `${done}: ${r.note}` : done;
			await load();
		} catch (e) {
			note = errorText(e);
		} finally {
			busy = false;
		}
	}

	function drain(h: ClusterHost) {
		if (!confirm(`Drain ${h.host}? No new zones go there; its players are warned and the zones left stop in ${deadline} s.`)) return;
		void act(() => api.hostDrain(h.host, deadline), `${h.host} draining`);
	}
	function undrain(h: ClusterHost) {
		void act(() => api.hostAction(h.host, 'undrain'), `${h.host} takes zones again`);
	}
	function stopZone(h: ClusterHost, z: ClusterZone) {
		if (!confirm(`Stop ${zoneText(z)} on ${h.host}? Its players are saved and sent back to world.`)) return;
		void act(() => api.zoneAction(z.zone || String(z.zone_id), z.instance_id, 'stop'), `${zoneText(z)} stopped`);
	}
	function isolate(z: ClusterZone, stop: boolean) {
		if (!confirm(`Isolate ${zoneText(z)}? From now on it boots only on an isolation host${stop ? '; it stops now' : ''}.`)) return;
		void act(() => api.zoneAction(z.zone || String(z.zone_id), z.instance_id, 'isolate', { stop }), `${zoneText(z)} isolated`);
	}
	function clear(z: { zone: string; zone_id: number; instance_id: number }) {
		void act(() => api.zoneAction(z.zone || String(z.zone_id), z.instance_id, 'clear'), `${zoneText(z)} no longer isolated`);
	}

	const isolatedRows = $derived((data?.placement ?? []).filter((p) => p.isolated));
	const pinnedRows = $derived((data?.placement ?? []).filter((p) => !p.isolated && (p.pinned || p.static)));
	const manage = $derived(can('cluster.manage'));
</script>

<h1>Cluster</h1>
{#if error}<p class="error">{error}</p>{/if}
{#if note}<p class="muted">{note}</p>{/if}
{#if data}
	<div class="row">
		<button onclick={load} disabled={busy}>Refresh</button>
		{#if manage}
			<label>Drain deadline <input type="number" min="1" max="86400" bind:value={deadline} class="deadline" /> s</label>
		{/if}
		<span class="muted">as of {when(data.at)}{data.loaded ? '' : ' (placement still loading)'}</span>
	</div>

	{#each data.hosts as h (h.host)}
		<div class="panel">
			<h2>
				Host {h.host}
				<span class="muted">{h.process}{h.machine ? ` on ${h.machine}` : ''}</span>
				<span class={h.state === 'up' ? 'ok' : h.state === 'draining' ? 'warn' : 'bad'}>{h.state}</span>
				{#if h.isolation}<span class="warn">isolation host</span>{/if}
			</h2>
			<p>
				{hostSummary(h)}
				{#if h.state === 'draining'}<span class="warn">{drainText(h.drain_left_s)}</span>{/if}
				{#if h.process_state}<span class="muted">hs-node: {h.process_state}</span>{/if}
			</p>
			{#if manage && h.connected}
				<div class="row">
					{#if h.accepting}
						<button onclick={() => drain(h)} disabled={busy}>Drain</button>
					{:else}
						<button onclick={() => undrain(h)} disabled={busy}>Undrain</button>
					{/if}
				</div>
			{/if}
			<table>
				<thead>
					<tr><th>Zone</th><th>Port</th><th>Players</th><th>Weight</th><th>Backup</th><th></th><th></th></tr>
				</thead>
				<tbody>
					{#each h.zones as z (z.zone_id + '@' + z.instance_id)}
						<tr>
							<td>{zoneText(z)}</td>
							<td>{z.port ?? ''}</td>
							<td>{z.players}</td>
							<td>{z.weight.toFixed(1)}{z.busy ? ' busy' : ''}</td>
							<td>{z.backup || '-'}</td>
							<td>
								{z.static ? 'static ' : ''}{z.pinned ? 'pinned ' : ''}{#if z.isolated}<span class="warn">isolated</span>{/if}
							</td>
							<td>
								{#if manage}
									<button class="link" onclick={() => stopZone(h, z)} disabled={busy}>stop</button>
									{#if z.isolated}
										<button class="link" onclick={() => clear(z)} disabled={busy}>clear</button>
									{:else if !h.isolation}
										<button class="link" onclick={() => isolate(z, false)} disabled={busy}>isolate</button>
										<button class="link" onclick={() => isolate(z, true)} disabled={busy}>isolate now</button>
									{/if}
								{/if}
							</td>
						</tr>
					{:else}
						<tr><td colspan="7" class="muted">no zones</td></tr>
					{/each}
				</tbody>
			</table>
		</div>
	{:else}
		<p class="muted">No zone host has said hello.</p>
	{/each}

	<h2>Isolated zones</h2>
	<table>
		<thead><tr><th>Zone</th><th>Isolation host</th><th></th></tr></thead>
		<tbody>
			{#each isolatedRows as p (p.zone_id + '@' + p.instance_id)}
				<tr>
					<td>{zoneText(p)}</td>
					<td>{p.primary || '(none free)'}</td>
					<td>{#if manage}<button class="link" onclick={() => clear(p)} disabled={busy}>clear</button>{/if}</td>
				</tr>
			{:else}
				<tr><td colspan="3" class="muted">none</td></tr>
			{/each}
		</tbody>
	</table>
	{#if data.isolation_hosts.length}
		<p class="muted">
			Isolation hosts:
			{#each data.isolation_hosts as i (i.host)}
				{i.host} ({i.process}, {i.connected ? 'connected' : i.starting ? 'starting' : 'not running'})
			{/each}
		</p>
	{/if}
	{#if data.pending_stops?.length}
		<p class="muted">
			Waiting for their isolation host to stop:
			{#each data.pending_stops as p (p.zone_id + '@' + p.instance_id)}
				{zoneText(p)} (host {p.host})
			{/each}
		</p>
	{/if}

	{#if pinnedRows.length}
		<h2>Pinned and static zones</h2>
		<table>
			<thead><tr><th>Zone</th><th>Primary</th><th>Backup</th></tr></thead>
			<tbody>
				{#each pinnedRows as p (p.zone_id + '@' + p.instance_id)}
					<tr><td>{zoneText(p)}</td><td>{p.primary}</td><td>{p.backup || '-'}</td></tr>
				{/each}
			</tbody>
		</table>
	{/if}

	<h2>Rebalancing</h2>
	{#if data.rebalance.move}
		<p>
			Advice: move {data.rebalance.move.zone} from {data.rebalance.move.from} to {data.rebalance.move.to}
			({data.rebalance.move.reason}, weight {data.rebalance.move.weight}).
			<span class="muted">Advice only until planned moves exist: new zones already boot on the least-loaded host.</span>
		</p>
	{:else}
		<p class="muted">{data.rebalance.note || 'Balanced.'}</p>
	{/if}
{/if}

<style>
	.deadline { width: 6em; }
</style>
