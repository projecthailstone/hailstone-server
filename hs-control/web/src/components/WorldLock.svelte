<script lang="ts">
	import { untrack } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { lockRequest, readLock } from '../lib/worldLock';

	let { connected = true }: { connected?: boolean } = $props();
	const visible = $derived(can('status.read'));
	const manage = $derived(visible && can('cluster.manage'));
	let locked = $state<boolean | null>(null);
	let reason = $state('');
	let busy = $state(false);
	let error = $state('');
	let message = $state('');
	let generation = 0;
	const request = $derived(lockRequest(locked, reason));

	async function refresh() {
		if (!visible || !connected || busy) return;
		const ticket = generation;
		busy = true;
		error = message = reason = '';
		locked = null;
		try {
			const reply = await api.call<unknown>('GET world-lock');
			if (ticket === generation) locked = readLock(reply);
		} catch (e) {
			if (ticket === generation) error = errorText(e);
		} finally {
			if (ticket === generation) busy = false;
		}
	}

	$effect(() => {
		if (visible && connected) untrack(() => void refresh());
		return () => {
			generation++;
			busy = false;
			locked = null;
			reason = message = error = '';
		};
	});

	async function change() {
		const body = request;
		if (!manage || !connected || busy || !body) return;
		const prompt = body.locked
			? 'Lock world now? New logins will require lock bypass privileges. Existing players stay connected.'
			: 'Unlock world now? Normal login restrictions will apply.';
		if (!confirm(prompt + ' This affects the running world only.')) return;
		const ticket = generation;
		error = message = '';
		busy = true;
		try {
			const reply = await api.call<unknown>('POST world-lock', { body });
			if (ticket !== generation) return;
			locked = readLock(reply, body.locked);
			message = locked ? 'World locked.' : 'World unlocked.';
		} catch (e) {
			if (ticket !== generation) return;
			locked = null;
			const rejected = e && typeof e === 'object' && 'status' in e && e.status === 409;
			error = errorText(e) + (rejected ? ' Lock change refused.' : ' Lock change unconfirmed.') +
				' Refresh world lock before taking further action.';
		} finally {
			if (ticket === generation) {
				reason = '';
				busy = false;
			}
		}
	}
</script>

{#if visible}
	<section class="panel" aria-label="World lock">
		<div class="row">
			<h2>World lock</h2>
			{#if connected && locked !== null}
				<strong class:warn={locked}>{locked ? 'Locked' : 'Unlocked'}</strong>
			{:else}
				<span class="muted">{!connected ? 'World disconnected' : busy ? 'Checking…' : 'Unknown'}</span>
			{/if}
			<button disabled={!connected || busy} onclick={refresh}>Refresh world lock</button>
		</div>
		<p>Locking restricts new logins to accounts that meet the bypass rule. Existing players stay connected. Startup configuration stays unchanged.</p>
		{#if error}<p role="alert" class="error">{error}</p>{/if}
		{#if message}<p role="status">{message}</p>{/if}
		{#if connected && manage && locked !== null}
			<div class="row">
				<label>World lock reason <input id="world-lock-reason" bind:value={reason} disabled={busy} autocomplete="off" /></label>
				<button onclick={change} disabled={busy || !request}>{locked ? 'Unlock world' : 'Lock world'}</button>
				<span class:warn={reason && !request}>1–200 UTF-8 bytes, single line</span>
			</div>
		{/if}
	</section>
{/if}
