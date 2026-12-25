<script lang="ts">
	import MercenaryReference from './MercenaryReference.svelte';
	import { api } from '../lib/state.svelte';
	import { ApiError } from '../lib/api';
	import { errorText } from '../lib/format';
	import { onDestroy } from 'svelte';

	let { onChanged }: { onChanged: (message?: string) => void } = $props();

	type Preview = {
		targetName: string;
		target: string;
		slot: string;
		fields: Record<string, string>;
		snapshot: unknown;
	};

	import { STANCES } from '../lib/mercenary-stances';
	let expanded = $state(false);
	let ownerId = $state('');
	let slot = $state('0');
	let name = $state('');
	let templateId = $state('');
	let stanceId = $state('0');
	let preview = $state.raw<Preview | null>(null);
	let reason = $state('');
	let busy = $state(false);
	let error = $state('');
	let createdId = $state('');
	let destroyed = false;

	onDestroy(() => {
		destroyed = true;
	});

	const trimmedReason = $derived(reason.trim());
	const reasonBytes = $derived(new TextEncoder().encode(trimmedReason).length);
	const reasonValid = $derived(
		reasonBytes >= 8 && reasonBytes <= 200 && !/\p{Cc}/u.test(trimmedReason)
	);
	const canSubmit = $derived(!busy && preview !== null && reasonValid);

	function payload() {
		return {
			owner: ownerId,
			slot,
			fields: { Name: name, TemplateID: templateId, StanceID: stanceId }
		};
	}

	function reset() {
		preview = null;
		reason = '';
	}

	function cancel() {
		if (busy) return;
		reset();
		error = '';
	}

	async function loadPreview() {
		if (busy) return;
		busy = true;
		error = '';
		createdId = '';
		reset();
		try {
			const result = await api.call<Preview>('POST mercenary-create', {
				body: { action: 'preview', ...payload() }
			});
			if (!destroyed) preview = result;
		} catch (e) {
			if (!destroyed) error = errorText(e);
		} finally {
			if (!destroyed) busy = false;
		}
	}

	async function submit(event: SubmitEvent) {
		event.preventDefault();
		if (!canSubmit || !preview) return;
		busy = true;
		error = '';
		let result: { id: string };
		try {
			result = await api.call<{ id: string }>('POST mercenary-create', {
				body: { action: 'create', ...payload(), before: preview, reason: trimmedReason }
			});
		} catch (e) {
			const rejected = e instanceof ApiError && e.status >= 400 && e.status < 500;
			if (!destroyed) {
				reset();
				busy = false;
				if (rejected) error = errorText(e);
			}
			if (!rejected) {
				onChanged('Creation outcome is uncertain. Check the current roster before retrying.');
			}
			return;
		}
		if (!destroyed) {
			createdId = result.id;
			reset();
			busy = false;
		}
		onChanged();
	}
</script>

<section>
	{#if !expanded}
		<button type="button" onclick={() => (expanded = true)}>New mercenary</button>
	{:else}
		<button type="button" disabled={busy} onclick={() => { cancel(); expanded = false; }}>Close creation</button>

		{#if error}
			<p role="alert" class="error">{error}</p>
		{/if}
		{#if createdId}
			<p role="status" class="success">Created mercenary with ID <strong>{createdId}</strong></p>
		{/if}

		<p>
			This is standalone offline maintenance. Apply it only while the game is offline. The new
			mercenary is created suspended. Edit and activate it separately afterwards.
		</p>

		{#if !preview}
		<MercenaryReference kind="owner" label="Find new owner" disabled={busy} onPick={row => { ownerId = row.id; }} />
		{/if}
		<label>
			New owner ID
			<input
				type="text"
				bind:value={ownerId}
				disabled={busy || preview !== null}
				autocomplete="off"
			/>
		</label>
		<label>
			New slot (zero-based)
			<input
				type="text"
				inputmode="numeric"
				bind:value={slot}
				disabled={busy || preview !== null}
				autocomplete="off"
			/>
		</label>
		<label>
			New name
			<input type="text" bind:value={name} disabled={busy || preview !== null} autocomplete="off" />
		</label>
		<label>
			New template ID
			<input
				type="text"
				bind:value={templateId}
				disabled={busy || preview !== null}
				autocomplete="off"
			/>
		</label>
		<label>
			New stance
			<select bind:value={stanceId} disabled={busy || preview !== null}>
				{#each STANCES as stance (stance.value)}
					<option value={String(stance.value)}>{stance.label}</option>
				{/each}
			</select>
		</label>

		{#if !preview}
			<button type="button" onclick={loadPreview} disabled={busy}>Preview creation</button>
		{:else}
			<dl>
				<dt>Owner</dt>
				<dd>{preview.targetName}</dd>
				<dt>Owner ID</dt>
				<dd>{preview.target}</dd>
				<dt>Slot</dt>
				<dd>{preview.slot}</dd>
				{#each Object.entries(preview.fields) as [key, value] (key)}
					<dt>{key}</dt>
					<dd>{value}</dd>
				{/each}
			</dl>

			<form onsubmit={submit}>
				<label>
					Creation reason
					<input type="text" bind:value={reason} disabled={busy} autocomplete="off" />
				</label>
				<small>8–200 UTF-8 bytes after trimming, with no control characters.</small>

				<button type="submit" disabled={!canSubmit}>Create mercenary</button>
				<button type="button" onclick={cancel} disabled={busy}>Cancel creation</button>
			</form>
		{/if}
	{/if}
</section>

<style>
	.error {
		color: var(--color-error, crimson);
	}
	.success {
		color: var(--color-success, green);
	}
	label,
	small {
		display: block;
		margin-block: 0.5rem;
	}
</style>
