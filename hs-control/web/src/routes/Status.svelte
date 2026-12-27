<script lang="ts">
	import { onMount } from 'svelte';
	import { api, can, socket } from '../lib/state.svelte';
	import { errorText, when } from '../lib/format';
	import type { BackupRun, BackupsAnswer, ClusterAnswer, ClusterResume, Status } from '../lib/api-types';
	import { latest, type Run } from '../lib/deploy';
	let deployment = $state<Run | undefined>();
	let deployIssue = $state('');
	import WorldLock from '../components/WorldLock.svelte';
	import ZoneDashboard from '../components/ZoneDashboard.svelte';
	import { clusterTile } from '../lib/cluster';
	import { sameZones, statusSummary } from '../lib/statusSummary';

	let status = $state<Status | null>(null);
	let error = $state('');
	let disconnected = $state(false);
	let worldRevision = 0;
	const summary = $derived(statusSummary(status, !!error || disconnected));
	let events = $state<string[]>([]);
	let reloading = $state(false);
	let reloadNote = $state('');

	// the backups' summary (slices D5-10, D5-11): alerts, the last dump, LAN copy and restore test
	let backups = $state<BackupsAnswer['summary'] | null>(null);
	let backupsError = $state('');
	let backupNote = $state('');
	let exportBusy = $state(false);
	let exportProgress = $state('');
	let exportJobId = $state<number | undefined>();
	let exportOptions = $state({ all_tables: true, content: false, player: false, bots: false, state: false, system: false, login: false, compress: true });

	// the resume metrics (slice C5-8): the zones' counters and their sum
	let resume = $state<ClusterResume | null>(null);
	let resumeError = $state('');
	// the zone hosts' tile (slice H5-7)
	let cluster = $state.raw<ClusterAnswer | null>(null);
	const hosts = $derived(cluster ? clusterTile(cluster) : null);

	// Socket notifications may arrive while a manual refresh is still in flight.
	let refreshing = false;
	let queued = false;
	async function load(statusOnly = false) {
		if (refreshing) {
			if (!statusOnly) queued = true;
			return;
		}
		refreshing = true;
		try {
			do {
				queued = false;
				await refresh(statusOnly);
				statusOnly = false;
			} while (queued);
		} finally {
			refreshing = false;
		}
	}

	async function refresh(statusOnly: boolean) {
		if (!statusOnly && can('deploy.read')) {
			try {
				deployment = latest((await api.call<{deploys: Run[]}>('GET deploys')).deploys);
				deployIssue = '';
			} catch (e) { deployIssue = errorText(e); }
		}
		const revision = worldRevision;
		try {
			const next = await api.status();
			if (revision !== worldRevision) return;
			if (statusOnly && status && sameZones(status, next)) next.zones = status.zones;
			status = next;
			disconnected = false;
			if (!statusOnly) cluster = null;
			error = '';
		} catch (e) {
			if (revision !== worldRevision) return;
			error = errorText(e);
		}
		if (statusOnly) return;
		if (can('cluster.read')) {
			try {
				resume = await api.clusterResume();
				resumeError = '';
			} catch (e) {
				resume = null;
				resumeError = errorText(e);
			}
			try {
				cluster = await api.cluster();
			} catch {
				cluster = null;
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

	async function exportDatabase(source: 'database' | 'quests' | 'maps') {
		type Writable = { write(data: Blob): Promise<void>; close(): Promise<void>; abort(): Promise<void> };
		type Picker = (options: { suggestedName: string }) => Promise<{ name: string; createWritable(): Promise<Writable> }>;
		const picker = (window as unknown as { showSaveFilePicker?: Picker }).showSaveFilePicker;
		let writable: Writable | undefined;
		let finishedWriting = false;
		let savedName = '';
		exportBusy = true;
		exportProgress = picker ? 'Choose where to save the export…' : 'Starting database export…';
		try {
			if (picker) {
				const suffix = source === 'database' && !exportOptions.compress ? '.sql' : '.tar.gz';
				const handle = await picker({ suggestedName: `hailstone-${source}-export${suffix}` });
				savedName = handle.name;
				writable = await handle.createWritable();
			}
			exportProgress = 'Starting database export…';
			const started = await api.backupExport(source === 'database' ? { ...exportOptions, source } : { source });
			exportJobId = started.id;
			let job;
			for (;;) {
				job = await api.call<import('../lib/api-types').Job>('GET jobs/{id}', { params: { id: started.id } });
				if (job.finished) break;
				exportProgress = `Export ${job.state}…`;
				await new Promise((resolve) => setTimeout(resolve, 1000));
			}
			if (job.state !== 'passed') throw new Error('Database export failed.');
			const parts: Blob[] = [];
			let offset = 0;
				let filename = `hailstone-${source}-export-${started.id}.tar.gz`;
			let total = 0;
			do {
				const chunk = await api.backupExportChunk(started.id, offset);
				if (writable) await writable.write(chunk.blob);
				else parts.push(chunk.blob);
				offset = chunk.next;
				total = chunk.size;
				filename = chunk.filename;
				if (!writable && total > 128 * 1024 * 1024) {
					throw new Error('This archive is too large for a buffered download. Use a browser that can save directly to a file.');
				}
				exportProgress = `Downloading ${Math.min(offset, total)} / ${total} bytes…`;
			} while (offset < total);
			if (writable) {
				await writable.close();
				finishedWriting = true;
			} else {
				const url = URL.createObjectURL(new Blob(parts, { type: 'application/octet-stream' }));
				const link = document.createElement('a');
				link.href = url;
				link.download = filename;
				link.click();
				URL.revokeObjectURL(url);
			}
			exportProgress = `Downloaded ${savedName || filename}.`;
		} catch (e) {
			if (writable && !finishedWriting) await writable.abort().catch(() => {});
			if (exportJobId !== undefined) await api.backupExportCancel(exportJobId).catch(() => {});
			exportProgress = errorText(e);
		} finally {
			exportBusy = false;
			exportJobId = undefined;
		}
	}

	async function cancelDatabaseExport() {
		if (exportJobId === undefined) return;
		try {
			await api.backupExportCancel(exportJobId);
			exportProgress = 'Cancellation requested.';
		} catch (e) {
			exportProgress = errorText(e);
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
		const timer = setInterval(() => {
			if (!document.hidden) void load(true);
		}, 10000);
		const offWorld = socket.subscribe('world', (d) => {
			const w = d as { connected: boolean; zones?: number };
			worldRevision++;
			if (!w.connected) disconnected = true;
			note(w.connected ? `world connected, ${w.zones ?? 0} zone servers` : 'world disconnected');
			void load();
		});
		const offVersion = socket.subscribe('content.version', (d) => {
			const v = d as { version: number; by?: string; changeset?: number };
			note(`content version ${v.version}${v.changeset ? ` (change set #${v.changeset})` : ''}${v.by ? ` by ${v.by}` : ''}`);
			void load();
		});
		return () => {
			clearInterval(timer);
			worldRevision++;
			queued = false;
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
{#if error}<p class="error">{error} {#if !status}<button onclick={() => load()}>Refresh</button>{/if}</p>{/if}
{#if status}
	<div class="tiles">
		<div class="tile" role="group" aria-label="World"><span>World</span>
			{#if error}<strong class="warn">Unknown</strong>
			{:else if summary.connected}<strong class="ok">Up</strong>
			{:else}<strong class="bad">Down</strong>{/if}</div>
		<div class="tile" role="group" aria-label="World uptime"><span>World uptime</span><strong>{summary.uptime}</strong></div>
		<div class="tile" role="group" aria-label="Online clients"><span>Online clients</span><strong>{summary.online ?? '—'}</strong></div>
		<div class="tile" role="group" aria-label="Players in zones"><span>Players in zones</span><strong>{summary.zones ? (summary.players ?? '—') : '—'}</strong></div>
		<div class="tile" role="group" aria-label="Zone servers"><span>Zone servers</span><strong>{summary.zones?.length ?? '—'}</strong></div>
	</div>
	<div class="panel">
		<table>
			<tbody>
				<tr><th>hs-control build</th><td class="mono">{status.build}</td></tr>
				<tr>
					<th>World</th>
					<td>
						{#if error}
							<span class="warn">Status unavailable</span>
						{:else if summary.connected}
							<span class="ok">connected</span>
							{#if status.world.since} since {when(status.world.since)}{/if}
							{#if status.world.build} · build <span class="mono">{status.world.build}</span>{/if}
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
			</tbody>
		</table>
		<p class="muted">World status refreshes every 10 seconds while visible. Online clients include character selection and zoning. A dash means unavailable.</p>
		<div class="row">
			<button onclick={() => load()}>Refresh</button>
			{#if can('quests.reload')}
				<button onclick={reloadQuests} disabled={reloading || !summary.connected}>Reload quests everywhere</button>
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
					<p class="muted">The export below is a copy of selected tables, not a server backup. It uses the stock table
					lists: the player category leaves out newer hs_ tables, and when Content has its own schema, "All tables" holds
					no Content rows. Restore from the backup runs above.</p>
					<div class="row">
						<label><input type="checkbox" bind:checked={exportOptions.all_tables} disabled={exportBusy}/> All tables</label>
						{#each ['content', 'player', 'bots', 'state', 'system', 'login'] as category}
							<label><input type="checkbox" bind:checked={exportOptions[category as keyof typeof exportOptions]} disabled={exportBusy || exportOptions.all_tables}/> {category}</label>
						{/each}
						<label><input type="checkbox" bind:checked={exportOptions.compress} disabled={exportBusy}/> Compress</label>
						<button onclick={() => exportDatabase('database')} disabled={exportBusy}>Export database selection</button>
						<button onclick={() => exportDatabase('quests')} disabled={exportBusy}>Download quest archive</button>
						<button onclick={() => exportDatabase('maps')} disabled={exportBusy}>Download map archive</button>
						{#if exportBusy}<button onclick={cancelDatabaseExport}>Cancel export</button>{/if}
						<button onclick={() => runRestoreTest('disk')}>Restore test now</button>
						<button onclick={() => runRestoreTest('lan')}>Restore test from the LAN copy</button>
						<span class="muted">{backupNote}</span>
						<span class="muted">{exportProgress}</span>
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

	<WorldLock connected={summary.connected} />
	<ZoneDashboard zones={summary.zones ?? []} {cluster} connected={summary.connected} />

	{#if events.length}
		<h2>Live events</h2>
		<ul class="muted">
			{#each events as e, i (i)}<li>{e}</li>{/each}
		</ul>
	{/if}
{/if}
