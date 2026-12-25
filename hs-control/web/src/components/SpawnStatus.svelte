<script lang="ts">
	import { onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { validReason } from '../lib/definitions';
	import { canChange, matchesPoint, resetState, statusActions, statusLabel, validInstance, type PointStatus, type StatusAction } from '../lib/spawnStatus';
	import type { RowValues } from '../lib/api-types';

	let { point, close, writing = $bindable() }: { point: RowValues; close: () => void; writing: boolean } = $props();
	const publish = $derived(can('content.read') && can('changes.publish'));
	const actions = Object.keys(statusActions) as StatusAction[];
	let instance = $state('0');
	let reason = $state('');
	let status = $state.raw<PointStatus>();
	let error = $state('');
	let message = $state('');
	let reading = $state(false);
	let generation = 0;

	function invalidate() {
		generation++;
		reading = false;
		status = undefined;
		error = message = reason = '';
	}

	async function refresh(notice = '') {
		if (writing || reading || !validInstance(instance) || !point.id || !can('content.read')) return;
		invalidate();
		const ticket = generation;
		message = notice;
		reading = true;
		try {
			const result = await api.call<PointStatus>('GET spawn-status', { query: { point: point.id, instance } });
			if (ticket !== generation) return;
			if (!matchesPoint(result, point, instance)) throw new Error('Spawn point or instance changed. Reopen the published group.');
			status = result;
		} catch (e) {
			if (ticket === generation) error = errorText(e);
		} finally {
			if (ticket === generation) reading = false;
		}
	}

	onMount(() => {
		void refresh();
		return () => { generation++; };
	});

	async function change(action: StatusAction) {
		const before = status;
		if (!before || !publish || writing || reading || !validReason(reason) || !canChange(before, action) ||
			!matchesPoint(before, point, instance)) return;
		const scope = instance === '0' ? ' This also affects all instances without their own override.' : '';
		const reset = action === 'reset' ? ' Effective state after reset will be ' + resetState(before) + '.' : '';
		if (!confirm(statusActions[action] + ' #' + before.point + ' in ' + before.zone + ', version ' + before.version +
			', instance ' + instance + '?' + scope + reset + ' This writes to Runtime immediately outside the draft.')) return;
		const body = { before, action, reason: reason.trim() };
		invalidate();
		const ticket = generation;
		writing = true;
		let notice: string;
		try {
			const result = await api.call<{ message: string }>('POST spawn-status', { body });
			notice = result.message;
		} catch (e) {
			if (ticket === generation) error = errorText(e) + ' Refresh status before making another change.';
			return;
		} finally {
			if (ticket === generation) writing = false;
		}
		if (ticket === generation) await refresh(notice || 'Runtime status saved.');
	}
</script>

<section class="panel" aria-label={'Spawn status #' + point.id}>
	<h4>Spawn status #{point.id} · {point.zone} · Zone version {point.version}</h4>
	<form class="row" onsubmit={e => { e.preventDefault(); void refresh(); }}>
		<label>Instance ID <input size="7" inputmode="numeric" disabled={writing} bind:value={instance} oninput={invalidate} /></label>
		<button disabled={writing || reading || !validInstance(instance)}>Refresh status</button>
		<button type="button" disabled={writing} onclick={close}>Close status</button>
	</form>
	{#if !validInstance(instance)}<p class="error">Enter an instance ID from 0 to 65535 without leading zeros.</p>{/if}
	{#if error}<p role="alert" class="error">{error}</p>{/if}
	{#if message}<p role="status" class="notice">{message}</p>{/if}
	{#if writing}<p role="status">Saving runtime status…</p>
	{:else if reading}<p role="status">Loading status…</p>{/if}
	{#if status}
		<p><strong>Effective state: {status.enabled ? 'Enabled' : 'Disabled'}</strong> · Instance {instance}</p>
		<p>Instance 0: {statusLabel(status.base)}</p>
		{#if instance === '0'}
			<p>Instance 0 sets the default for all instances without a specific override.</p>
		{:else}
			<p>{status.override ? 'Instance override: ' + statusLabel(status.override) : 'Inherits instance 0'}</p>
		{/if}
		<p>Stored settings take effect the next time the zone loads spawn points, at boot or after an explicit repop.</p>
		{#if publish}
			<p class="notice">This audited change writes to Runtime immediately outside the draft.
				Enable and disable store an explicit setting even if the inherited state matches.
				Reset removes only this instance’s setting.</p>
			<div class="row">
				<label>Reason <input placeholder="1–200 UTF-8 bytes" bind:value={reason} /></label>
				{#each actions as action}
					<button disabled={!validReason(reason) || !canChange(status, action)} onclick={() => change(action)}>{statusActions[action]}</button>
				{/each}
			</div>
		{/if}
	{/if}
</section>
