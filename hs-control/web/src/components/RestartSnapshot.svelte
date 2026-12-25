<script lang="ts">
	import { restartSnapshot } from '../lib/restartSnapshot';

	type Draft = ReturnType<typeof restartSnapshot>['schedules'][number]['draft'];
	let { copy }: { copy?: (draft: Draft) => void } = $props();

	async function inspect(file: File) {
		if (file.size > 1024 * 1024) throw new Error('Choose a schedule snapshot up to 1 MiB.');
		return restartSnapshot(await file.text());
	}
	let report = $state<ReturnType<typeof inspect> | null>(null);
	const utc = (ms: number) => new Date(ms).toISOString();
</script>

<details class="panel" ontoggle={(e) => { if (!e.currentTarget.open) report = null; }}>
	<summary>Check Spire restart schedules</summary>
	<p>Choose a copy of <code>spire-restart-schedules.json</code> from the beta installation.
		This browser reads the snapshot locally. HS Control cannot run or cancel Spire schedules.
		{#if copy}Copy timing to a paused draft, then choose a target. Only saving sends the reviewed fields to HS Control.{/if}</p>
	<input type="file" accept=".json,application/json" aria-label="Restart schedule snapshot"
		onchange={(e) => {
			const file = e.currentTarget.files?.[0];
			report = file ? inspect(file) : null;
			e.currentTarget.value = '';
		}} />
	{#if report}
		<button type="button" onclick={() => report = null}>Clear snapshot</button>
		{#await report}
			<p>Reading schedules…</p>
		{:then data}
			{#if data.active}
				<p class="notice" role="alert">Active restart in snapshot · {data.active.name} · {data.active.status}
					at {utc(data.active.at)}{data.active.cancelling ? ' · cancellation requested' : ''}.
					Keep Spire running and check the outcome.</p>
			{/if}
			<p>{data.enabled} enabled of {data.schedules.length} schedules. Confirm current status in Spire before making changes.</p>
			{#if data.enabled}
				<p class="notice">Keep Spire running until these schedules have been replaced or retired.</p>
			{/if}
			{#if data.schedules.length}
				<table>
					<thead><tr><th>Name</th><th>Timing</th><th>Zone</th><th>Warning</th><th>Saved next run (UTC)</th>{#if copy && !data.active}<th>Transfer</th>{/if}</tr></thead>
					<tbody>
						{#each data.schedules as s}
							<tr><td>{s.name}</td><td>{s.timing}</td><td>{s.timezone}</td><td>{s.warning} min</td>
								<td>{s.next === null ? 'Disabled' : utc(s.next)}</td>
								{#if copy && !data.active}
									<td><button type="button" onclick={() => copy?.(s.draft)}>Copy to paused draft</button></td>
								{/if}
							</tr>
						{/each}
					</tbody>
				</table>
			{/if}
			{#if data.history.length}
				<details>
					<summary>Recent results ({data.history.length})</summary>
					<ul>{#each data.history as r}<li>{utc(r.at)} · {r.name} · {r.status}</li>{/each}</ul>
				</details>
			{/if}
		{:catch error}
			<p class="error" role="alert">{error instanceof Error ? error.message : 'Could not read the schedule snapshot.'} Treat restart status as unknown.</p>
		{/await}
	{/if}
</details>
