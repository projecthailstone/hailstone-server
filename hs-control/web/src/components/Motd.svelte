<script lang="ts">
	import { onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { utf8Bytes } from '../lib/columns';
	import { validReason } from '../lib/definitions';
	import { errorText } from '../lib/format';
	import { motdChange, motdProblem } from '../lib/motd';
	import type { MotdState } from '../lib/api-types';

	const manage = $derived(can('rules.read') && can('cluster.manage'));
	let snapshot = $state<MotdState | null>(null);
	let value = $state('');
	let reason = $state('');
	let busy = $state(false);
	let error = $state('');
	let message = $state('');
	const dirty = $derived(snapshot !== null && value !== snapshot.stored);
	const problem = $derived(motdProblem(value));
	const ready = $derived(manage && dirty && !busy && !problem && validReason(reason));

	async function refresh() {
		if (busy) return;
		busy = true;
		error = '';
		try {
			snapshot = await api.call<MotdState>('GET motd');
			value = snapshot.stored;
			reason = '';
		} catch (e) {
			snapshot = null;
			error = errorText(e);
		} finally {
			busy = false;
		}
	}

	async function save() {
		if (!ready || !snapshot) return;
		const warning = snapshot.available && snapshot.rule ? ' World:MOTD will still override this message.' : '';
		if (!confirm((value ? 'Save the stored login message?' : 'Clear the stored login message?') + warning)) return;
		busy = true;
		message = error = '';
		try {
			const body = motdChange(snapshot, value, reason);
			message = (await api.call<{ message: string }>('POST motd', { body })).message;
		} catch (e) {
			error = errorText(e);
			return;
		} finally {
			busy = false;
		}
		await refresh();
	}

	onMount(() => { void refresh(); });
</script>

<section class="panel" aria-label="Message of the day">
	<div class="row">
		<h2>Message of the day</h2>
		<button disabled={busy} onclick={() => {
			if (!dirty || confirm('Discard the edited message and refresh?')) {
				message = '';
				void refresh();
			}
		}}>Refresh MOTD</button>
	</div>
	{#if error}<p class="error" role="alert">{error}</p>{/if}
	{#if message}<p class="notice" role="status">{message}</p>{/if}
	{#if snapshot}
		{#if snapshot.available}
			{#if snapshot.rule}
				<p class="notice">World:MOTD overrides the stored message. Changes to the variable take effect only when the rule is empty.</p>
			{/if}
			<p>Effective login message</p>
			<div class="preview">{snapshot.effective || 'No login message'}</div>
			<details>
				<summary>World values</summary>
				<p>World:MOTD</p>
				<div class="preview">{snapshot.rule || 'Empty'}</div>
				<p>MOTD variable</p>
				<div class="preview">{snapshot.variable || 'Empty'}</div>
			</details>
			{#if snapshot.variable !== snapshot.stored}
				<p class="notice">World’s variable differs from the stored value. Verify the effective message after a refresh.</p>
			{/if}
		{:else}
			<p class="notice">World is unavailable. The current login message and rule override are unknown.</p>
		{/if}
		{#if !snapshot.id}<p>No MOTD variable is stored yet.</p>{/if}
		<label for="motd-value">Stored MOTD · {utf8Bytes(value)} / 512 UTF-8 bytes</label>
		<textarea id="motd-value" rows="3" disabled={busy || !manage} bind:value></textarea>
		{#if problem}<p class="error">{problem}</p>{/if}
		{#if manage}
			<div class="row">
				<label>Reason (1–200 bytes) <input id="motd-reason" disabled={busy} bind:value={reason} /></label>
				<button class="primary" disabled={!ready} onclick={save}>Save MOTD</button>
			</div>
		{/if}
	{/if}
</section>

<style>
	.preview { white-space: pre-wrap; overflow-wrap: anywhere; }
	textarea { display: block; width: 100%; margin: .5rem 0; }
</style>
