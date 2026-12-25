<script lang="ts">
	import { untrack } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import type { ClusterAnswer, ZoneServer } from '../lib/api-types';
	import { bytes, errorText, when } from '../lib/format';
	import {
		currentSamples, describePlayer, duration, filterZones, hostPercent, hostRate, hostUsage, inGroup, loadRoster, nodeSystems,
		processCounts, sampleAge, samples, zoneDashboard, type NodeTable, type Occupant, type Sample
	} from '../lib/zoneDashboard';

	let { zones, cluster, connected }: { zones: ZoneServer[]; cluster: ClusterAnswer | null; connected: boolean } = $props();
	let search = $state('');
	let filter = $state('');
	let sort = $state('players');
	let players = $state(false);
	let processes = $state(false);
	let roster = $state.raw<Occupant[]>([]);
	let total = $state(0);
	let offset = $state(0);
	let loading = $state(false);
	let rosterError = $state('');
	let generation = 0;
	let rosterRefreshQueued = false;
	let rosterInFlight = false;
	let reports = $state.raw<ReturnType<typeof samples> | null>(null);
	let systems = $state.raw<ReturnType<typeof nodeSystems>>([]);
	let now = $state(Math.floor(Date.now() / 1000));
	const metrics = $derived(reports && currentSamples(reports, now));
	const utilization = $derived(hostUsage(systems, now));
	let expanded = $state('');
	let processError = $state('');
	const showRoster = $derived(players && connected && can('players.read'));
	const showMetrics = $derived(processes && can('cluster.read'));
	const dashboard = $derived(zoneDashboard(zones, connected && can('cluster.read') ? cluster?.hosts ?? [] : [],
		showRoster ? roster : [], showMetrics ? metrics ?? [] : []));
	const peaks = $derived(dashboard.peaks);
	const visible = $derived(filterZones(dashboard.rows, search, filter, sort));
	const unmatched = $derived(dashboard.unmatched.filter(p => p.name.toLowerCase().includes(search.trim().toLowerCase())));

	let depth = 1;
	async function more(refresh = false) {
		if (rosterInFlight) {
			if (refresh) rosterRefreshQueued = true;
			return;
		}
		rosterInFlight = true;
		const ticket = generation;
		loading = true;
		rosterError = '';
		try {
			const result = await loadRoster(refresh ? 0 : offset, roster, refresh ? depth : 1,
				start => api.call('GET players', { query: { q: '', offset: start } }), () => ticket === generation, refresh);
			if (!result || ticket !== generation) return;
			roster = result.rows;
			total = result.total;
			offset = result.offset;
			depth = offset / 50;
		} catch (e) {
			if (ticket === generation) rosterError = errorText(e);
		} finally {
			rosterInFlight = false;
			if (ticket === generation) loading = false;
			if (rosterRefreshQueued && showRoster) {
				rosterRefreshQueued = false;
				untrack(() => void more(true));
			} else rosterRefreshQueued = false;
		}
	}

	$effect(() => {
		// Roster refresh is independent of the much faster world report stream.
		if (!showRoster) {
			generation++;
			rosterRefreshQueued = false;
			loading = false;
			rosterError = '';
			roster = [];
			offset = total = 0;
			depth = 1;
			return;
		}
		untrack(() => void more(true));
		const timer = setInterval(() => {
			if (rosterInFlight) rosterRefreshQueued = true;
			else untrack(() => void more(true));
		}, 10000);
		return () => clearInterval(timer);
	});
	$effect(() => {
		let active = true;
		processError = '';
		if (showMetrics) {
			async function refresh() {
				try {
					const result = await api.call<NodeTable>('GET processes');
					if (active) {
						now = Math.floor(Date.now() / 1000);
						reports = samples(result);
						systems = nodeSystems(result);
						processError = '';
					}
				} catch (e) {
					if (active) {
						reports = null;
						processError = errorText(e);
					}
				}
				if (active) timer = setTimeout(refresh, 10000);
			}
			let timer: ReturnType<typeof setTimeout>;
			const clock = setInterval(() => { now = Math.floor(Date.now() / 1000); }, 5000);
			void refresh();
			return () => { active = false; clearTimeout(timer); clearInterval(clock); };
		}
	});
	function reset() {
		search = filter = expanded = '';
		sort = 'players';
		players = processes = false;
	}
</script>

{#snippet usage(s?: Sample)}
	<td>{#if s?.issue}<span class:warn={s.issue === 'Stale'}>{s.issue}</span>{:else}{s?.cpu == null ? '—' : s.cpu + '%'}{/if}</td>
	<td>{s?.rss == null ? '—' : bytes(s.rss * 1024)}</td>
	<td>{duration(s?.uptime)}</td>
{/snippet}

<section aria-label="Zone servers">
	<h2>Zone servers</h2>
	{#if !connected}<p class="warn">World disconnected. Zone information may be stale.</p>{/if}
	<p>
		{visible.length} of {zones.length} shown · {visible.reduce((n,z) => n + z.players, 0)} players shown
	</p>
	<p class="muted">
		All servers
		{#each ['occupied', 'sleeping', 'ready', 'booting', ...(cluster && connected ? ['static','dynamic'] : [])] as label}
			· {dashboard.rows.filter(z => inGroup(z, label)).length} {label === 'ready' ? 'ready to boot' : label}
		{/each}
	</p>
	{#if dashboard.byHost.length}
		<p>Servers by host · {dashboard.byHost.map(([name,n]) => name + ' × ' + n).join(', ')}</p>
	{/if}
	{#if dashboard.duplicates.length}
		<p>Multiple servers for {dashboard.duplicates.map(([name,n]) => name + ' × ' + n).join(', ')}</p>
	{/if}
	<div class="row">
		<label>Zone search <input type="search" placeholder={showRoster ? 'Zone or loaded player' : 'Zone, #ID or @instance'} bind:value={search} /></label>
		<label>Zone filter <select bind:value={filter}>
			<option value="">All servers</option>
			<option value="occupied">Occupied</option><option value="sleeping">Sleeping</option>
			<option value="ready">Ready to boot</option><option value="booting">Booting</option>
			{#if can('cluster.read')}<option value="static">Static</option><option value="dynamic">Dynamic</option>{/if}
		</select></label>
		<label>Sort zones <select bind:value={sort}>
			<option value="players">Most players</option><option value="name">Zone name</option>
			{#if showMetrics}
				<option value="cpu">Highest CPU</option><option value="rss">Highest memory</option><option value="uptime">Longest uptime</option>
			{/if}
		</select></label>
		{#if can('players.read')}<label><input type="checkbox" bind:checked={players} disabled={!connected} /> Show players</label>{/if}
		{#if can('cluster.read')}<label><input type="checkbox" bind:checked={processes} onchange={() => sort = 'players'} /> Show processes</label>{/if}
		<button onclick={reset}>Reset filters</button>
	</div>
	{#if showRoster}
		<p>{roster.length} of {total} players loaded. Search includes loaded names only. World updates refresh up to four loaded pages.
			{#if loading} Loading…
			{:else if rosterError}<span class="error">{rosterError}</span> <button onclick={() => more()}>Retry players</button>
			{:else if offset < total}<button onclick={() => more()}>More players</button>{/if}
		</p>
		{#if unmatched.length}<p>Zoning or unmatched
			{#each unmatched as p} · {describePlayer(p)} (#{p.zone}@{p.instance}, {p.state}){/each}
		</p>{/if}
	{/if}
	{#if showMetrics}
		<p class="muted">CPU, resident memory and uptime are shared by all zones in a host process. CPU may exceed 100% across cores. Process samples refresh every 10 seconds. Peaks exclude incomplete reports and samples more than 30 seconds from the current time.</p>
		{#if metrics}
			<p>Highest zone host CPU {peaks.cpu < 0 ? '—' : peaks.cpu + '%'}
				· Highest RSS {peaks.rss < 0 ? '—' : bytes(peaks.rss * 1024)}
				· Longest uptime {peaks.uptime < 0 ? '—' : duration(peaks.uptime)}</p>
		{/if}
		{#if processError}<p class="error">{processError}</p>{:else if !metrics}<p>Loading processes…</p>{/if}
	{/if}
	<div class="scroll">
		<table>
			<thead><tr><th>Server</th><th>Zone</th><th>Zone ID</th><th>Instance</th><th>Players</th><th>Port</th><th>Activity</th>
				{#if can('cluster.read')}<th>Host</th><th>Mode</th>{/if}
				{#if showMetrics}<th>CPU</th><th>RSS</th><th>Uptime</th>{/if}
			</tr></thead>
			<tbody>
				{#each visible as z (z.id)}
					<tr>
						<td>{z.id}</td><td>{z.short_name || '(idle)'}{#if z.long_name}<div class="muted">{z.long_name}</div>{/if}</td><td>{z.zone_id}</td><td>{z.instance}</td>
						<td>{z.players}
							{#if showRoster}{#each z.occupants as p}<div>{describePlayer(p)}</div>{/each}{/if}
						</td>
						<td>{z.port}</td><td>{z.activity === 'ready' ? 'ready to boot' : z.activity}{z.booting ? ' · booting' : ''}</td>
						{#if can('cluster.read')}
							<td>{z.host?.host ?? '—'} {z.host?.process ?? ''}{#if z.host?.pid} · PID {z.host.pid}{/if}</td>
							<td>{z.mode || '—'}</td>
						{/if}
						{#if showMetrics}{@render usage(z.sample)}{/if}
					</tr>
				{:else}
					<tr><td colspan="12" class="muted">No matching zones.</td></tr>
				{/each}
			</tbody>
		</table>
	</div>
	{#if showMetrics && metrics}
		{#if systems.length}
			<h3>Node systems</h3>
			<div class="scroll">
				<table>
					<thead><tr><th>Node</th><th>OS</th><th>Platform</th><th>Architecture</th><th>Kernel</th><th>Logical CPUs</th><th>Visible processes</th><th>Host uptime</th></tr></thead>
					<tbody>
						{#each systems as n}
							<tr><td>{n.node}</td><td>{n.os}</td>
								<td>{n.platform ? n.platform + (n.platform_version ? ' ' + n.platform_version : '') : '—'}</td>
								<td>{n.arch ?? '—'}</td><td>{n.kernel ?? '—'}</td><td>{n.cpu_count ?? '—'}</td>
								<td>{n.process_count ?? '—'}</td>
								<td>{sampleAge(n.at, now) || duration(n.uptime_s)}</td></tr>
						{/each}
					</tbody>
				</table>
			</div>
		{/if}
		{#if utilization.length}
			<h3>Host utilization</h3>
			<p class="muted">Linux /proc samples cover the host. Disk rates use the first available whole disk.
				Network totals include all visible interfaces, including loopback. Rates average bytes per second
				over the last sampling interval, normally 10 seconds. A dash means unavailable.</p>
			<div class="scroll">
				<table aria-label="Host utilization">
					<thead><tr><th>Node</th><th>CPU</th><th>Memory</th><th>Disk read</th><th>Disk write</th><th>Network receive</th><th>Network send</th></tr></thead>
					<tbody>
						{#each utilization as {node, usage, issue} (node)}
							<tr>
								<td>{node}</td>
								{#if usage}
									<td>{hostPercent(usage.cpu)}</td><td>{hostPercent(usage.memory)}</td>
									<td>{hostRate(usage.read)}</td><td>{hostRate(usage.write)}</td>
									<td>{hostRate(usage.receive)}</td><td>{hostRate(usage.send)}</td>
								{:else}
									<td colspan="6" class="warn">{issue}</td>
								{/if}
							</tr>
							{#if usage?.cores.length}
								<tr><td colspan="7">
									<details name="node-cpus" ontoggle={e => {
										if (e.currentTarget.open) expanded = node;
										else if (expanded === node) expanded = '';
									}}>
										<summary>Logical CPU usage for {node}</summary>
										{#if expanded === node}
											<div class="cores">
												{#each usage.cores as percent, index}
													<div>#{index}
														{#if percent != null}<meter aria-label={'CPU ' + index} max="100" value={percent}></meter>{/if}
														{hostPercent(percent)}
													</div>
												{/each}
											</div>
										{/if}
									</details>
								</td></tr>
							{/if}
						{/each}
					</tbody>
				</table>
			</div>
		{/if}
		<h3>Supervised processes</h3>
		<p>Last reported on connected compatible nodes · {processCounts(metrics) || 'No running processes reported'}</p>
		<div class="scroll">
			<table>
				<thead><tr><th>Node</th><th>Process</th><th>State</th><th>PID</th><th>Release</th><th>CPU</th><th>RSS</th><th>Uptime</th><th>Sample</th></tr></thead>
				<tbody>
					{#each metrics as s}
						<tr><td>{s.node}</td><td>{s.name}</td><td>{s.state}</td><td>{s.pid || '—'}</td><td>{s.release}</td>
							{@render usage(s)}<td>{when(s.at) || '—'}</td></tr>
					{/each}
				</tbody>
			</table>
		</div>
	{/if}
</section>

<style>
	.scroll { overflow-x: auto; }
	.cores { display: grid; grid-template-columns: repeat(auto-fit, minmax(14rem, 1fr)); gap: .5rem; max-height: 20rem; overflow-y: auto; margin-top: .5rem; }
	.cores > div { display: flex; align-items: center; justify-content: space-between; font-variant-numeric: tabular-nums; }
</style>
