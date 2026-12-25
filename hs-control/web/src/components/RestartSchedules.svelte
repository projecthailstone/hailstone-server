<script lang="ts">
	import { onMount, tick } from 'svelte';
	import RestartSnapshot from './RestartSnapshot.svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import type { RestartState, RestartSchedule, RestartChange } from '../lib/api-types';
	import { activationPrompt, installation, targetLabel, scheduleBody, scheduleDraft, timing, utcTime, weekdays } from '../lib/restartSchedules';
	const timeZoneIntl = Intl as typeof Intl & { supportedValuesOf?: (key: 'timeZone') => string[] };
	const localZone = Intl.DateTimeFormat().resolvedOptions().timeZone || 'UTC';
	const timezones = [...new Set(['UTC', localZone, ...(timeZoneIntl.supportedValuesOf?.('timeZone') ?? [])])].sort();

	const manage = $derived(can('cluster.manage'));
	let data = $state<RestartState | null>(null);
	let draft = $state<ReturnType<typeof scheduleDraft> | null>(null);
	let copied = $state(false);
	let form = $state<HTMLFormElement>();
	async function copySchedule(source: ReturnType<typeof scheduleDraft>) {
		if (!manage || draft || !data || saving || readError) return;
		edit();
		copied = true;
		draft = { ...source, days: [...source.days] };
		await tick();
		form?.scrollIntoView({ block: 'center' });
	}

	let revision = $state(0);
	let saving = $state(false);
	let readError = $state('');
	let error = $state('');
	let reading = false;
	let generation = 0;
	const stale = $derived(draft && data && revision !== data.revision);
	const selected = $derived(data?.targets.find((t) => t.node === draft?.node && t.name === draft?.process));
	const available = $derived(selected && (selected.name !== installation || !!selected.members?.length));
	const targetKey = (node: string, name: string) => JSON.stringify([node, name]);

	async function refresh() {
		if (saving || reading) return;
		const current = generation;
		reading = true;
		try {
			const result = await api.restarts();
			if (generation === current) {
				data = result;
				readError = '';
			}
		} catch (e) {
			if (generation === current) readError = errorText(e);
		} finally {
			reading = false;
		}
	}

	onMount(() => {
		void refresh();
		let tick = 0;
		const interval = setInterval(() => {
			if (++tick % (document.hidden ? 15 : data?.active ? 1 : 5) === 0) void refresh();
		}, 2000);
		return () => clearInterval(interval);
	});

	function edit(schedule?: RestartSchedule) {
		if (!data) return;
		error = '';
		copied = false;
		draft = scheduleDraft(schedule);
		revision = data.revision;
	}

	async function change(change: RestartChange) {
		if (!data || saving || !manage || readError) return;
		if (change.action === 'save' && stale) return;
		if (change.action === 'cancel' && !confirm('Cancel this active countdown? Future occurrences will remain scheduled.')) return;
		if (change.action === 'delete' && !confirm('Delete this restart schedule?')) return;
		if (change.action === 'save' && change.schedule.enabled) {
			if (!available || !confirm(activationPrompt(change.schedule, selected?.members))) return;
		}
		generation++;
		saving = true;
		error = '';
		try {
			data = await api.changeRestart(change.action === 'save' ? revision : data.revision, change);
			if (change.action !== 'cancel') draft = null;
		} catch (e) {
			error = errorText(e);
		} finally {
			saving = false;
		}
		if (error) void refresh();
	}

	function save() {
		if (!draft || !data) return;
		try {
			void change({ action: 'save', schedule: scheduleBody(draft, data.now) });
		} catch (e) {
			error = errorText(e);
		}
	}

	function choose(key: string) {
		const target = data?.targets.find((t) => targetKey(t.node, t.name) === key);
		if (draft && target) {
			draft.node = target.node;
			draft.process = target.name;
		}
	}
</script>

<section class="panel" aria-label="Scheduled restarts">
	<h2>Scheduled restarts</h2>
	<p>Restart a linked zone host or all running game processes on one node. Disable any matching Spire schedule before enabling one here.</p>
	{#if readError}<p class="error" role="alert">Schedule status unavailable. {readError}</p>{/if}
	{#if error}<p class="error" role="alert">{error}</p>{/if}
	{#if data}
		{@const active = data.active}
		{#if active}
			<div class="notice">
				<strong>{active.name} · {active.status}</strong> · {active.node} / {targetLabel(active.process)} · {utcTime(active.restart_at)} UTC
				{#if active.status === 'countdown'}
					({Math.max(0, active.restart_at - data.now)} s left at last refresh)
					{#if manage}
						<button disabled={saving || !!readError} onclick={() => change({ action: 'cancel', id: active.id })}>Cancel countdown</button>
					{/if}
				{/if}
				{#if active.members?.length}
					<p>Selected processes · {active.members.map((m) => m.name).join(', ')}</p>
				{/if}
				{active.message}
			</div>
		{/if}
		<table>
			<thead><tr><th>Schedule</th><th>Node / target</th><th>Timing</th><th>Warning</th><th>Next run (UTC)</th>{#if manage}<th>Actions</th>{/if}</tr></thead>
			<tbody>
				{#each data.schedules as s (s.id)}
					<tr>
						<td>{s.name}</td>
						<td>
							{s.node} / {targetLabel(s.process)}
							{#if s.process === installation}
								{@const members = data.targets.find((t) => t.node === s.node && t.name === installation)?.members}
								<div class="muted">Running now · {members?.join(', ') || 'Unavailable'}</div>
							{/if}
						</td>
						<td>{timing(s)}</td><td>{s.warning_minutes} min</td>
						<td>{!s.enabled ? 'Paused' : s.next_run === null ? 'Pending' : utcTime(s.next_run).replace('T', ' ')}</td>
						{#if manage}
							<td>
								{#if active?.schedule_id === s.id}
									In progress
								{:else}
									<button disabled={saving || !!draft || !!readError} onclick={() => edit(s)}>Edit</button>
									<button disabled={saving || !!draft || !!readError}
										onclick={() => change({ action: 'delete', id: s.id })}>Delete schedule</button>
								{/if}
							</td>
						{/if}
					</tr>
				{:else}
					<tr><td colspan={manage ? 6 : 5}>No restarts scheduled.</td></tr>
				{/each}
			</tbody>
		</table>
		{#if manage && draft}
			<form bind:this={form} onsubmit={(e) => { e.preventDefault(); save(); }}>
				{#if copied}<p class="notice">Copied from Spire. Choose a target and save paused. Verify the timing and disable the matching Spire schedule before enabling here.</p>{/if}
				{#if stale}<p class="notice">Schedule data changed. Close the editor and reopen the schedule to review the latest values.</p>{/if}
				<fieldset disabled={saving || !!stale || !!readError}>
					<legend>{draft.id ? 'Edit schedule' : 'New schedule'}</legend>
					<div class="row">
						<label>Name <input required maxlength="80" bind:value={draft.name} /></label>
						<label>Restart target
							<select required value={draft.node ? targetKey(draft.node, draft.process) : ''} onchange={(e) => choose(e.currentTarget.value)}>
								<option value="" disabled>Choose a target</option>
								{#if draft.node && !selected}
									<option value={targetKey(draft.node, draft.process)}>{draft.node} / {targetLabel(draft.process)} (unavailable)</option>
								{/if}
								{#each data.targets as t}
									<option value={targetKey(t.node, t.name)}>{t.node} / {targetLabel(t.name)}</option>
								{/each}
							</select>
						</label>
						<label>Warning minutes <input type="number" min="0" max="60" required bind:value={draft.warning_minutes} /></label>
					</div>
					{#if draft.process === installation}
						<p class="notice">Whole game server · Running now · {selected?.members?.join(', ') || 'Unavailable'}.
							Each run targets the game processes running at that time.</p>
					{/if}
					{#if !data.targets.length}<p>No restart targets available.</p>{/if}
					<div class="row">
						<label><input type="checkbox" bind:checked={draft.once} /> One-time restart</label>
						{#if draft.once}
							<label>Local restart date and time <input type="datetime-local" required step="1" bind:value={draft.deadline} /></label>
							<label>IANA time zone <input required list="restart-timezones" placeholder="America/Chicago" bind:value={draft.timezone} /></label>
						{:else}
							<label>Local time <input type="time" required bind:value={draft.time} /></label>
							<label>IANA time zone <input required list="restart-timezones" placeholder="America/Chicago" bind:value={draft.timezone} /></label>
							{#each weekdays as day, i}
								<label><input type="checkbox" value={i} bind:group={draft.days} /> {day}</label>
							{/each}
						{/if}
						<datalist id="restart-timezones">{#each timezones as timezone}<option value={timezone}></option>{/each}</datalist>
					</div>
					<div class="row">
						<label><input type="checkbox" disabled={copied} bind:checked={draft.enabled} /> Enabled</label>
						<button type="submit" class="primary" disabled={draft.enabled && !available}>Save schedule</button>
						{#if !draft.enabled}<span class="muted">This schedule will be paused.</span>{/if}
					</div>
				</fieldset>
				<button type="button" disabled={saving} onclick={() => { draft = null; error = ''; }}>Close editor</button>
			</form>
		{:else if manage}
			<button disabled={saving || !!readError} onclick={() => edit()}>New restart schedule</button>
		{/if}
		<details>
			<summary>Restart history ({data.history.length})</summary>
			<ul>
				{#each data.history as r}
					<li>{utcTime(r.restart_at)} UTC · {r.name} · {r.node} / {targetLabel(r.process)} · {r.status} {r.message}</li>
				{:else}
					<li>No results yet.</li>
				{/each}
			</ul>
		</details>
	{:else if !readError}
		<p>Loading schedules…</p>
	{/if}
</section>

<RestartSnapshot copy={manage && data && !draft && !saving && !readError ? copySchedule : undefined} />
