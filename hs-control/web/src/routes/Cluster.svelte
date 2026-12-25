<script lang="ts">
	import HostConsole from '../components/HostConsole.svelte';
	import ServerReloads from '../components/ServerReloads.svelte';
	import RestartSchedules from '../components/RestartSchedules.svelte';
	// The Cluster section's first page (slice H5-7, zone-hosts.md 7.4): the zone hosts and their zones, read-only plus
	// drain, undrain and zone stop, isolate and clear (cluster.manage). Live through the "cluster" WebSocket topic.
	import { onMount } from 'svelte';
	import { api, can, socket } from '../lib/state.svelte';
	import { ApiError } from '../lib/api';
	import { errorText, when } from '../lib/format';
	import type { ClusterAnswer, ClusterHost, ClusterZone } from '../lib/api-types';
	import { canRestartDynamicZone, clusterPollIntervalMs, zoneText, drainText, hostSummary } from '../lib/cluster';

	let data = $state<ClusterAnswer | null>(null);
	let error = $state('');
	let note = $state('');
	let busy = $state(false);
	let deadline = $state(900);
	let startZoneName = $state('');
	let zoneStatus = $state('');
	let zoneStatusResult = $state<{ host: string; zone: string; instance_id: number; token?: string; status: string; active?: boolean; occupied?: boolean; static?: boolean; retained?: boolean; remaining_ms?: number } | null>(null);
	let timer: ReturnType<typeof setTimeout> | null = null;
	let pollTimer: ReturnType<typeof setTimeout> | null = null;
	let loadInFlight: Promise<void> | null = null;
	let loadQueued: Promise<void> | null = null;
	let pollGeneration = 0;
	let keepTimer: ReturnType<typeof setInterval> | null = null;
	let keepKey = '';
	let keepRenewing = $state(false);
	let keepInFlight = false;

	function stopKeepRenewals() {
		if (keepTimer) clearInterval(keepTimer);
		keepTimer = null;
		keepKey = '';
		keepRenewing = false;
	}

	function runLoad(): Promise<void> {
		let tracked: Promise<void>;
		tracked = (async () => {
			try {
				const result = await api.cluster();
				if (!disposed) {
					data = result;
					error = '';
				}
			} catch (e) {
				if (!disposed) error = errorText(e);
			}
		})().finally(() => { if (loadInFlight === tracked) loadInFlight = null; });
		loadInFlight = tracked;
		return tracked;
	}

	function load(): Promise<void> {
		if (disposed || document.visibilityState !== 'visible') return Promise.resolve();
		if (loadQueued) return loadQueued;
		if (!loadInFlight) return runLoad();
		const current = loadInFlight;
		let queued: Promise<void>;
		queued = current.then(() => {
			if (loadQueued === queued) loadQueued = null;
			if (disposed || document.visibilityState !== 'visible') return;
			return loadInFlight ?? runLoad();
		});
		loadQueued = queued;
		return queued;
	}

	function clearPoll() {
		if (pollTimer) clearTimeout(pollTimer);
		pollTimer = null;
	}

	function pollDelay() {
		const zones = data?.hosts.reduce((total, host) => total + host.zones.length, 0) ?? 0;
		return clusterPollIntervalMs(zones);
	}

	function clearSoon() {
		if (timer) clearTimeout(timer);
		timer = null;
	}

	let disposed = false;
	async function poll() {
		const generation = ++pollGeneration;
		clearPoll();
		if (disposed || document.visibilityState !== 'visible') return;
		await load();
		if (!disposed && generation === pollGeneration && document.visibilityState === 'visible') {
			pollTimer = setTimeout(() => void poll(), pollDelay());
		}
	}

	// events come in bursts (a drain stops many zones): one reload per second at most
	function soon() {
		if (document.visibilityState !== 'visible') return;
		if (timer) return;
		timer = setTimeout(() => {
			timer = null;
			if (!disposed && document.visibilityState === 'visible') void load();
		}, 1000);
	}

	onMount(() => {
		void poll();
		const off = socket.subscribe('cluster', () => soon());
		const onVisibility = () => {
			if (document.visibilityState !== 'visible') {
				pollGeneration++;
				clearSoon();
				clearPoll();
				stopKeepRenewals();
			} else {
				void poll();
			}
		};
		document.addEventListener('visibilitychange', onVisibility);
		return () => {
			disposed = true;
			off();
			clearSoon();
			clearPoll();
			document.removeEventListener('visibilitychange', onVisibility);
			stopKeepRenewals();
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
	function startZone() {
		const zone = startZoneName.trim().toLowerCase();
		if (!/^[a-z0-9_]{1,32}$/.test(zone)) {
			note = 'Enter a valid zone short name.';
			return;
		}
		if (!confirm(`Start base zone ${zone}? This starts instance 0 through World placement.`)) return;
		void act(() => api.startZone(zone), `${zone} start requested`);
	}
	async function checkZoneStatus(h: ClusterHost, z: ClusterZone) {
		const zone = z.zone || String(z.zone_id);
		const previous = zoneStatusResult;
		if (previous && (previous.host !== h.host || previous.zone !== zone)) stopKeepRenewals();
		busy = true;
		zoneStatus = '';
		zoneStatusResult = null;
		try {
			const r = await api.zoneControlStatus(h.host, zone);
			if (previous?.token && previous.token !== r.token) stopKeepRenewals();
			const occupied = r.occupied === undefined ? undefined : r.occupied || z.players > 0;
			const isStatic = r.static === undefined ? undefined : r.static || z.static;
			zoneStatusResult = { host: h.host, zone, instance_id: z.instance_id, ...r, occupied, static: isStatic };
			zoneStatus = `${zoneText(z)}: ${r.status}${r.active === undefined ? '' : `; active ${r.active ? 'yes' : 'no'}`}` +
				`${occupied === undefined ? '' : `; occupied ${occupied ? 'yes' : 'no'}`}` +
				`${isStatic === undefined ? '' : `; static ${isStatic ? 'yes' : 'no'}`}` +
				`${r.retained === undefined ? '' : `; retained ${r.retained ? 'yes' : 'no'}`}`;
		} catch (e) {
			zoneStatus = errorText(e);
		} finally {
			busy = false;
		}
	}
	async function keepActive() {
		const current = zoneStatusResult;
		if (!current?.token || current.status !== 'ok' || !current.active || current.static) return;
		const key = `${current.host}/${current.zone}/${current.token}`;
		keepInFlight = true;
		busy = true;
		note = '';
		try {
			const result = await api.keepDynamicZone(current.host, current.zone, current.token);
			if (result.status !== 'ok' || !result.retained || result.remaining_ms <= 0) throw new Error('The host did not confirm an active hold. Check zone status.');
			if (document.visibilityState !== 'visible' || zoneStatusResult?.host !== current.host ||
				zoneStatusResult?.zone !== current.zone || zoneStatusResult?.token !== current.token) {
				note = 'Keep active succeeded; this page is not renewing it.';
				return;
			}
			stopKeepRenewals();
			keepKey = key;
			keepRenewing = true;
			keepTimer = setInterval(() => {
				if (busy || keepInFlight || document.visibilityState !== 'visible' || keepKey !== key) return;
				keepInFlight = true;
				void api.keepDynamicZone(current.host, current.zone, current.token!).then((renewed) => {
					if (renewed.status !== 'ok' || !renewed.retained) {
						stopKeepRenewals();
						note = 'Hold renewal was not confirmed. Check zone status before retrying.';
					}
				}).catch((error) => {
					if (error instanceof ApiError && ['stale', 'static', 'inactive', 'not_logged_in', 'forbidden'].includes(error.code)) {
						stopKeepRenewals();
					}
					note = `Hold renewal outcome is unknown: ${errorText(error)}; status is checked before any manual restart.`;
				}).finally(() => { keepInFlight = false; });
			}, 5000);
			note = `Keeping ${current.zone} active; renewal stops when this page is hidden or closed.`;
		} catch (e) {
			note = `Keep outcome is unknown or refused: ${errorText(e)} Check zone status before retrying.`;
		} finally {
			busy = false;
			keepInFlight = false;
		}
	}
	function releaseHold() {
		stopKeepRenewals();
		note = 'This page stopped renewing the hold; the lease expires within 20 seconds unless another editor renews it.';
	}
	function stopDynamicZone() {
		const current = zoneStatusResult;
		if (!current?.token || current.status !== 'ok' || !current.active || current.static || current.occupied) return;
		if (!confirm(`Stop empty dynamic base zone ${current.zone} on ${current.host}? Players are saved and returned to World.`)) return;
		stopKeepRenewals();
		zoneStatusResult = null;
		void act(() => api.stopDynamicZone(current.host, current.zone, current.token!), `${current.zone} stopped`);
	}
	function restartDynamicZone() {
		const current = zoneStatusResult;
		if (!current || !canRestartDynamicZone(current)) return;
		if (!confirm(`Restart empty dynamic base zone ${current.zone} on ${current.host}? It may stop before starting again.`)) return;
		stopKeepRenewals();
		zoneStatusResult = null;
		busy = true;
		note = '';
		void (async () => {
			try {
				const result = await api.restartDynamicZone(current.host, current.zone, current.token!);
				note = result.previous_stopped
					? `Restart incomplete for ${current.zone}: ${result.message ?? result.status}. Inspect zone status before retrying.`
					: `${current.zone} restart started: replacement status=${result.status}.`;
				await load();
			} catch (e) {
				note = `Restart outcome unknown: ${errorText(e)}. Inspect zone status before retrying.`;
			} finally {
				busy = false;
			}
		})();
	}

	const isolatedRows = $derived((data?.placement ?? []).filter((p) => p.isolated));
	const pinnedRows = $derived((data?.placement ?? []).filter((p) => !p.isolated && (p.pinned || p.static)));
	const read = $derived(can('cluster.read'));
	const manage = $derived(can('cluster.manage'));
</script>

<h1>Cluster</h1>
{#if error}<p class="error">{error}</p>{/if}
{#if note}<p class={note.startsWith('Restart incomplete') || note.startsWith('Restart outcome unknown') ? 'error' : 'muted'}>{note}</p>{/if}
{#if data}
	<div class="row">
		<button onclick={load} disabled={busy}>Refresh</button>
		{#if manage}
			<label>Drain deadline <input type="number" min="1" max="86400" bind:value={deadline} class="deadline" /> s</label>
			<label>Base zone <input bind:value={startZoneName} placeholder="qeynos" maxlength="32" /></label>
			<button onclick={startZone} disabled={busy}>Start zone</button>
		{/if}
		{#if zoneStatus}<span class="muted">{zoneStatus}</span>{/if}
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
			{#if h.connected}
				<p class="muted">
					{#if h.pid}PID {h.pid}{/if}
					{#if h.build} · build {h.build}{/if}
					{#if h.threads} · {h.threads} threads{/if}
					{#if h.metrics_age_s != null} · metrics {h.metrics_age_s} s old{/if}
				</p>
			{/if}
			{#if manage && h.connected}
				{#key h.pid}
					<HostConsole host={h} disabled={busy} />
				{/key}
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
					{#if read && z.instance_id === 0}
							<button class="link" onclick={() => checkZoneStatus(h, z)} disabled={busy}>status</button>
					{/if}
					{#if manage}
									{#if z.instance_id !== 0 || z.static}
								<button class="link" onclick={() => stopZone(h, z)} disabled={busy}>stop</button>
							{:else}
								<span class="muted">check status to stop</span>
							{/if}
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

	{#if manage && zoneStatusResult?.token && zoneStatusResult.status === 'ok' && zoneStatusResult.active && !zoneStatusResult.static}
		<p>
			{#if zoneStatusResult.retained !== undefined}
				<button onclick={keepRenewing ? releaseHold : keepActive} disabled={busy}>
					{keepRenewing ? 'Release hold' : 'Keep active'} {zoneStatusResult.zone}
				</button>
			{:else}
				<span class="muted">Keep active requires a newer zone host.</span>
			{/if}
			{#if !zoneStatusResult.occupied}
				<button onclick={stopDynamicZone} disabled={busy}>Stop empty dynamic zone {zoneStatusResult.zone}</button>
				{#if canRestartDynamicZone(zoneStatusResult)}
					<button onclick={restartDynamicZone} disabled={busy}>Restart empty dynamic zone {zoneStatusResult.zone}</button>
				{/if}
			{/if}
		</p>
	{/if}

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

{#if can('cluster.read')}
	<ServerReloads />
	<RestartSchedules />
{/if}

<style>
	.deadline { width: 6em; }
</style>
