<script lang="ts">
	import { onMount } from 'svelte';
	import { api, can, socket } from '../lib/state.svelte';
	import { errorText, when } from '../lib/format';
	import type { BackupRun, BackupsAnswer, ClusterResume, Status } from '../lib/api-types';
	import { latest, type Run } from '../lib/deploy';
	let deployment = $state<Run | undefined>();
	let deployIssue = $state('');
	import { clusterTile } from '../lib/cluster';

	let status = $state<Status | null>(null);
	let error = $state('');
	let events = $state<string[]>([]);
	let reloading = $state(false);
	let reloadNote = $state('');

	// the backups' summary (slices D5-10, D5-11): alerts, the last dump, LAN copy and restore test
	let backups = $state<BackupsAnswer['summary'] | null>(null);
	let backupsError = $state('');
	let backupNote = $state('');

	// the resume metrics (slice C5-8): the zones' counters and their sum
	let resume = $state<ClusterResume | null>(null);
	let resumeError = $state('');
	// the zone hosts' tile (slice H5-7)
	let hosts = $state<ReturnType<typeof clusterTile> | null>(null);

	async function load() {
		if (can('deploy.read')) {
			try {
				deployment = latest((await api.call<{deploys: Run[]}>('GET deploys')).deploys);
				deployIssue = '';
			} catch (e) { deployIssue = errorText(e); }
		}
		try {
			status = await api.status();
			error = '';
		} catch (e) {
			error = errorText(e);
		}
		if (can('cluster.read')) {
			try {
				resume = await api.clusterResume();
				resumeError = '';
			} catch (e) {
				resume = null;
				resumeError = errorText(e);
			}
			try {
				hosts = clusterTile(await api.cluster());
			} catch {
				hosts = null;
			}
		}
		if (can('backups.read')) {
			try {
				backups = (await api.backups({ limit: 1 })).summary;
				backupsError = '';
			} catch (e) {
				backupsError = errorText(e);
			}
		}
	}

	async function runRestoreTest(from: 'disk' | 'lan') {
		backupNote = '';
		try {
			const r = await api.backupRun('restore_test', from);
			backupNote = `Restore test requested (run ${r.id}); the backup container starts it within 15 s.`;
			void load();
		} catch (e) {
			backupNote = errorText(e);
		}
	}

	function runText(r: BackupRun | null): string {
		if (!r) return 'never';
		const at = when(r.ended_at ?? r.started_at ?? r.requested_at);
		const state = r.state !== 'done' ? r.state : r.ok ? 'good' : 'FAILED';
		return `run ${r.id}, ${state}, ${at}`;
	}

	function note(text: string) {
		events = [`${new Date().toLocaleTimeString()} ${text}`, ...events].slice(0, 20);
	}

	onMount(() => {
		void load();
		const offWorld = socket.subscribe('world', (d) => {
			const w = d as { connected: boolean; zones?: number };
			note(w.connected ? `world connected, ${w.zones ?? 0} zone servers` : 'world disconnected');
			void load();
		});
		const offVersion = socket.subscribe('content.version', (d) => {
			const v = d as { version: number; by?: string; changeset?: number };
			note(`content version ${v.version}${v.changeset ? ` (change set #${v.changeset})` : ''}${v.by ? ` by ${v.by}` : ''}`);
			void load();
		});
		return () => {
			offWorld();
			offVersion();
		};
	});

	async function reloadQuests() {
		reloading = true;
		reloadNote = '';
		try {
			const r = await api.questsReload('*');
			reloadNote = `Quests reloaded on ${r.sent} zone servers.`;
		} catch (e) {
			reloadNote = errorText(e);
		} finally {
			reloading = false;
		}
	}

	const zones = $derived(status?.zones ?? []);
	const players = $derived(zones.reduce((n, z) => n + (z.players ?? 0), 0));
</script>

<h1>Status</h1>
{#if can('deploy.read')}
	<div class="panel">
		<a href="#/deploy">Deploy</a>
		{#if deployIssue}<span class="error">{deployIssue}</span>
		{:else if deployment} #{deployment.id} · {deployment.state} · {deployment.from.slice(0,12)} → {deployment.to.slice(0,12)}
		{:else} No deployments recorded{/if}
	</div>
{/if}
{#if error}<p class="error">{error}</p>{/if}
{#if status}
	<div class="panel">
		<table>
			<tbody>
				<tr><th>hs-control build</th><td class="mono">{status.build}</td></tr>
				<tr>
					<th>World</th>
					<td>
						{#if status.world.connected}
							<span class="ok">connected</span> since {when(status.world.since ?? null)}, build
							<span class="mono">{status.world.build}</span>
						{:else}
							<span class="bad">not connected</span>
						{/if}
					</td>
				</tr>
				{#if status.feed}
					<tr>
						<th>Content</th>
						<td>
							version <strong>{status.feed.version}</strong>, set <span class="mono">{status.feed.set}</span>
							{status.feed.on ? '' : '(feed off)'}
							{#if status.feed.applying}<span class="warn">applying</span>{/if}
							{#if status.feed.last_by}<span class="muted">last by {status.feed.last_by}</span>{/if}
							{#if !status.feed.current}<span class="muted">(as world last said)</span>{/if}
							{#if status.feed.error}<span class="bad">{status.feed.error}</span>{/if}
						</td>
					</tr>
				{/if}
				<tr><th>Spire</th><td>{status.spire_running ? 'running' : 'not running'}</td></tr>
				<tr><th>Zones</th><td>{zones.length} zone servers, {players} players</td></tr>
			</tbody>
		</table>
		<div class="row">
			<button onclick={load}>Refresh</button>
			{#if can('quests.reload')}
				<button onclick={reloadQuests} disabled={reloading || !status.world.connected}>Reload quests everywhere</button>
			{/if}
			<span class="muted">{reloadNote}</span>
		</div>
	</div>

	{#if can('backups.read')}
		<h2>Backups</h2>
		{#if backupsError}<p class="error">{backupsError}</p>{/if}
		{#if backups}
			<div class="panel">
				<table>
					<tbody>
						<tr><th>Binary log stream</th><td>{backups.stream.state}{backups.stream.file ? `, ${backups.stream.file}` : ''}</td></tr>
						<tr><th>Last good dump</th><td>{runText(backups.last_good_dump)}</td></tr>
						<tr><th>Last good LAN copy</th><td>{runText(backups.last_good_archive)}</td></tr>
						<tr><th>Last restore test</th><td>{runText(backups.last_restore_test)}</td></tr>
						<tr><th>Last good restore test</th><td>{runText(backups.last_good_restore_test)}</td></tr>
					</tbody>
				</table>
				{#each backups.alerts as a (a.code + a.message)}
					<p class={a.severity === 'error' ? 'bad' : 'warn'}>{a.message}</p>
				{:else}
					<p class="ok">No backup alerts.</p>
				{/each}
				{#if can('backups.run')}
					<div class="row">
						<button onclick={() => runRestoreTest('disk')}>Restore test now</button>
						<button onclick={() => runRestoreTest('lan')}>Restore test from the LAN copy</button>
						<span class="muted">{backupNote}</span>
					</div>
				{/if}
			</div>
		{/if}
	{/if}

	{#if can('cluster.read') && hosts}
		<h2>Zone hosts</h2>
		<p>
			<a href="#/cluster">{hosts.hosts} hosts</a>: {hosts.up} up, {hosts.draining} draining, {hosts.down} down;
			{hosts.zones} zones running, {hosts.isolated} isolated
		</p>
	{/if}

	{#if can('cluster.read')}
		<h2>Resume</h2>
		{#if resumeError}<p class="error">{resumeError}</p>{/if}
		{#if resume}
			<table>
				<thead>
					<tr>
						<th>Zone</th><th>Offers</th><th>Hellos</th><th>Accepted</th><th>Refused</th><th>Resyncs</th>
						<th>Resync bytes</th><th>Holds (ran out)</th><th>Buffer overflows</th><th>Silence p50/p99 ms</th>
						<th>Report age</th>
					</tr>
				</thead>
				<tbody>
					{#each [...resume.zones.map((z) => ({ name: `${z.zone}/${z.instance_id}`, key: String(z.zone_server_id), c: z.counters, age: `${z.age_s} s` })), { name: 'Total', key: 'total', c: resume.total, age: '' }] as r (r.key)}
						<tr>
							<td>{r.name}</td>
							<td>{r.c.offers?.total ?? 0}</td>
							<td>{r.c.hellos?.total ?? 0}{r.c.hellos?.dropped ? ` (+${r.c.hellos.dropped} dropped)` : ''}</td>
							<td>{r.c.accepted?.total ?? 0}</td>
							<td>{r.c.refused?.total ?? 0}</td>
							<td>{r.c.resyncs?.total ?? 0}</td>
							<td>{r.c.resyncs?.bytes ?? 0}</td>
							<td>{r.c.holds?.started ?? 0} ({r.c.holds?.ran_out ?? 0})</td>
							<td>{r.c.buffer?.overflows ?? 0}</td>
							<td>{r.c.silence_to_resync_end?.p50_ms ?? 0}/{r.c.silence_to_resync_end?.p99_ms ?? 0}</td>
							<td>{r.age}</td>
						</tr>
					{/each}
				</tbody>
			</table>
			<p class="muted">Counted since each zone started; zones report at most every 5 s after a change.</p>
		{/if}
	{/if}

	<h2>Zone servers</h2>
	<table>
		<thead><tr><th>Id</th><th>Zone</th><th>Instance</th><th>Players</th><th>Port</th><th></th></tr></thead>
		<tbody>
			{#each zones as z (z.id)}
				<tr>
					<td>{z.id}</td>
					<td>{z.short_name || '(idle)'}</td>
					<td>{z.instance || ''}</td>
					<td>{z.players}</td>
					<td>{z.port}</td>
					<td>{z.booting ? 'booting' : ''}</td>
				</tr>
			{:else}
				<tr><td colspan="6" class="muted">none</td></tr>
			{/each}
		</tbody>
	</table>

	{#if events.length}
		<h2>Live events</h2>
		<ul class="muted">
			{#each events as e, i (i)}<li>{e}</li>{/each}
		</ul>
	{/if}
{/if}
