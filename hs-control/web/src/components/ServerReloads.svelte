<script lang="ts">
	import { ApiError } from '../lib/api';
	import { onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { validReason } from '../lib/definitions';
	import { errorText } from '../lib/format';
	import type { ReloadOptions, ReloadStatus } from '../lib/api-types';

	let { logsOnly = false, bucketOnly = false }: { logsOnly?: boolean; bucketOnly?: boolean } = $props();
	const visible = $derived(!bucketOnly || can('cluster.read'));
	const manage = $derived(can('cluster.read') && can('cluster.manage'));
	let options = $state<ReloadOptions | null>(null);
	let id = $state<number | null>(null);
	let reason = $state('');
	let busy = $state(false);
	let error = $state('');
	let message = $state('');
	let pollError = $state('');
	let reloadStatus = $state<ReloadStatus | null>(null);
	let latestTrackedGeneration = $state(0);
	let pollingGeneration = $state(0);
	const selected = $derived(options?.types.find((t) => t.id === id));
	const statusType = $derived(options?.types.find((t) => t.id === reloadStatus?.type)?.name ?? 'Reload');
	const outcomeText = (outcome: string) => statusType === 'Logs' && outcome === 'succeeded' ? 'handler completed' : outcome;
	const ready = $derived(manage && options?.available && selected && !busy && validReason(reason));

	async function refresh() {
		if (busy) return;
		busy = true;
		error = message = '';
		pollError = '';
		reloadStatus = null;
		latestTrackedGeneration = 0;
		pollingGeneration = 0;
		id = null;
		reason = '';
		try {
			options = await api.call<ReloadOptions>('GET reloads');
			const only = logsOnly ? 'Logs' : bucketOnly ? 'Data Buckets Cache' : null;
			if (only) {
				options.types = options.types.filter(t => t.name === only);
				id = options.types[0]?.id ?? null;
			}
		} catch (e) {
			options = null;
			error = errorText(e);
		} finally {
			busy = false;
		}
	}

	async function reload() {
		if (!ready || !selected) return;
		const handlerReceipts = selected.name === 'Rules' || selected.name === 'Logs';
		const warning = bucketOnly
			? ' reload across all zones? Zones do not confirm completion. Quest globals are unaffected.'
			: handlerReceipts ? ' reload across the cluster? World and zone handler results will appear here when available.'
				: ' reload across the cluster? Zone completion is not tracked for this type.';
		if (!confirm('Request ' + selected.name + warning)) return;
		busy = true;
		error = message = '';
		pollError = '';
		latestTrackedGeneration = 0;
		pollingGeneration = 0;
		reloadStatus = null;
		try {
			const body = { id: selected.id, reason: reason.trim() };
			const result = await api.call<{ message: string; generation: number; tracked: boolean }>('POST reloads', { body });
			message = result.message;
			reloadStatus = null;
			if (result.tracked && result.generation > 0) {
				latestTrackedGeneration = result.generation;
				reloadStatus = { found: true, generation: result.generation, type: body.id, outcome: 'pending', zones: [] };
				void pollReload(result.generation);
			} else {
				latestTrackedGeneration = 0;
			}
			reason = '';
			if (!bucketOnly) id = null;
		} catch (e) {
			error = errorText(e);
			if (!(e instanceof ApiError) || e.status === 0 || e.status >= 500) {
				error += ' The reload may have been dispatched. Check the affected zones before requesting it again.';
			}
		} finally {
			busy = false;
		}
	}

	async function pollReload(generation: number) {
		if (pollingGeneration === generation) return;
		pollingGeneration = generation;
		pollError = '';
		try {
			for (let attempt = 0; attempt < 180; attempt++) {
				if (latestTrackedGeneration !== generation) return;
				try {
					const status = await api.call<ReloadStatus>('GET reloads/status', { query: { generation } });
					if (latestTrackedGeneration !== generation) return;
					reloadStatus = status;
					pollError = '';
					if (status.settled) return;
				} catch (e) {
					if (latestTrackedGeneration !== generation) return;
					pollError = errorText(e);
					if (reloadStatus) reloadStatus = { ...reloadStatus, outcome: 'unknown', settled: true };
					return;
				}
				await new Promise<void>((resolve) => setTimeout(resolve, 1000));
			}
			if (latestTrackedGeneration === generation && reloadStatus?.outcome === 'pending') {
				reloadStatus = { ...reloadStatus, outcome: 'unknown', settled: true };
				pollError = 'No completion result arrived before the wait limit.';
			}
		} finally {
			if (pollingGeneration === generation) pollingGeneration = 0;
		}
	}

	onMount(() => { if (visible) void refresh(); });
</script>

{#if visible}
<section class="panel" aria-label={bucketOnly ? 'Bucket cache reload' : 'Server reloads'}>
	<div class="row">
		<h2>{logsOnly ? 'Apply log settings' : bucketOnly ? 'Data Buckets Cache' : 'Server reloads'}</h2>
		{#if manage}<button disabled={busy} onclick={refresh}>Refresh reload types</button>{/if}
	</div>
	{#if bucketOnly}
		<p>This affects all zones. Zones do not confirm completion. Quest globals are unaffected.</p>
	{:else}
		<p>World dispatches reloads to zones. Rules and Logs show handler outcomes when compatible peers support receipts. Logs also notifies UCS and QueryServ without tracked receipts; Logs handler completion does not confirm that database settings loaded. Other reload types still require operator verification.</p>
	{/if}
	{#if error}<p class="error" role="alert">{error}</p>{/if}
	{#if message}<p class="notice" role="status">{message}</p>{/if}
	{#if reloadStatus}
		<div class="reload-status" aria-live="polite">
			<strong>{statusType} reload generation {reloadStatus.generation}: {outcomeText(reloadStatus.outcome)}</strong>
			{#if statusType === 'Logs'}
				<p class="notice">World and zone results mean their Logs handler returned. The loaders do not report database read results.</p>
			{/if}
			{#if pollError}<p class="error" role="alert">Reload status unavailable: {pollError}</p>{/if}
			{#if reloadStatus.world_outcome}<p>World: {outcomeText(reloadStatus.world_outcome)}</p>{/if}
			{#if reloadStatus.zones?.length}
				<ul>{#each reloadStatus.zones as zone (zone.zone_server_id)}<li>Zone server {zone.zone_server_id}: {outcomeText(zone.outcome)}</li>{/each}</ul>
			{/if}
			{#if reloadStatus.outcome === 'unknown'}
				<button disabled={busy || pollingGeneration === reloadStatus.generation} onclick={() => { if (reloadStatus) void pollReload(reloadStatus.generation); }}>Check result again</button>
			{/if}
		</div>
	{/if}
	{#if options}
		{#if !options.available}<p class="notice">World is unavailable. Reload requests are disabled.</p>{/if}
		<div class="row">
			{#if logsOnly || bucketOnly}
				{#if !options.types.length}
					<p>{logsOnly ? 'Logs' : 'Data Buckets Cache'} reload unavailable.</p>
				{:else}
					<strong>{options.types[0].name}</strong>
				{/if}
			{:else}
				<label>Reload type
					<select id="reload-type" bind:value={id} disabled={busy}>
						<option value={null}>Choose a type</option>
						{#each options.types as t}
							<option value={t.id}>{t.name}</option>
						{/each}
					</select>
				</label>
			{/if}
			{#if manage}
				<label>Reason (1–200 bytes) <input id="server-reload-reason" disabled={busy} bind:value={reason} /></label>
				<button class="primary" disabled={!ready} onclick={reload}>Request reload</button>
			{/if}
		</div>
	{/if}
</section>
{/if}
