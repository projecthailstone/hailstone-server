<script lang="ts">
	import { onMount } from 'svelte';
	import { api } from '../lib/state.svelte';
	import { errorText, when } from '../lib/format';
	import type { ClusterAnswer, ClusterResume } from '../lib/api-types';
	import { population, reconnects } from '../lib/live';

	let cluster = $state<ClusterAnswer>();
	let resume = $state<ClusterResume>();
	let previous = $state<ClusterResume>();
	let hostError = $state('');
	let resumeError = $state('');
	let loading = $state(false);
	let filter = $state('');
	const needle = $derived(filter.trim().toLowerCase());
	const zones = $derived(population(cluster?.hosts ?? []).filter(z => z.name.toLowerCase().includes(needle)));
	const reports = $derived(reconnects(resume?.zones ?? [], previous?.zones ?? [])
		.filter(r => r.name.toLowerCase().includes(needle)));

	async function load() {
		if (loading) return;
		loading = true;
		try {
			const [hosts, metrics] = await Promise.allSettled([api.cluster(), api.clusterResume()]);
			hostError = hosts.status === 'rejected' ? errorText(hosts.reason) : '';
			cluster = hosts.status === 'fulfilled' ? hosts.value : undefined;
			resumeError = metrics.status === 'rejected' ? errorText(metrics.reason) : '';
			previous = resume;
			resume = metrics.status === 'fulfilled' ? metrics.value : undefined;
		} finally {
			loading = false;
		}
	}

	onMount(() => {
		void load();
		const timer = setInterval(load, 10000);
		return () => clearInterval(timer);
	});
</script>

<h1>Live ops</h1>
<div class="row">
	<label>Zone or instance <input type="search" placeholder="qeynos or @5" bind:value={filter} /></label>
	<button onclick={load} disabled={loading}>Refresh</button>
	<span class="muted">{loading ? 'Refreshing…' : 'Refreshes every 10 seconds'}</span>
</div>
<section class="panel">
	<h2>Zone population</h2>
	{#if hostError}<p class="error">{hostError}</p>{/if}
	{#if cluster}
		<p class="muted">Reported at {when(cluster.at)}. {cluster.loaded ? '' : 'Placement is still loading.'}</p>
		<table>
			<thead><tr><th>Zone</th><th>Players</th><th>Host</th><th>Backup</th><th>Activity</th></tr></thead>
			<tbody>
				{#each zones as z}
					<tr>
						<td>{z.name}</td><td>{z.connected ? z.players : '—'}</td><td>{z.host}</td><td>{z.backup || '—'}</td>
						<td class:warn={!z.connected || z.busy}>{!z.connected ? 'Disconnected' : z.busy ? 'Busy' : 'Normal'}</td>
					</tr>
				{:else}
					<tr><td colspan="5">{needle ? 'No matching zones.' : 'No zones reported.'}</td></tr>
				{/each}
			</tbody>
		</table>
	{/if}
</section>
<section class="panel">
	<h2>Reconnect attempts</h2>
	{#if resumeError}<p class="error">{resumeError}</p>{/if}
	{#if resume}
		<p class="muted">As of {when(resume.at)}. Counts include retries since each zone started.
			New refusals compare consecutive reports from the same zone process. A dash means no comparison is available.</p>
		{#if resume.skipped}<p class="warn">Skipped reports — {resume.skipped}</p>{/if}
		<table>
			<thead><tr><th>Zone</th><th>Server ID</th><th>Accepted</th><th>Refused</th><th>New refusals</th><th>Reasons since boot</th><th>Report age</th></tr></thead>
			<tbody>
				{#each reports as r}
					<tr>
						<td>{r.name}</td><td>{r.id}</td><td>{r.accepted}</td><td>{r.refused}</td>
						<td class:warn={!!r.change}>{r.change ?? '—'}</td><td>{r.reasons || '—'}</td>
						<td class:warn={r.stale}>{r.age} s{r.stale ? ' (stale)' : ''}</td>
					</tr>
				{:else}
					<tr><td colspan="7">{needle ? 'No matching reports.' : 'No reconnect reports yet.'}</td></tr>
				{/each}
			</tbody>
		</table>
	{/if}
</section>
