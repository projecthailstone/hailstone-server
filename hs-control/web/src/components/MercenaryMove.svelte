
<script lang="ts">
	import MercenaryReference from './MercenaryReference.svelte';
	import { api } from '../lib/state.svelte';
	import { ApiError } from '../lib/api';
	import { errorText } from '../lib/format';
	import { onDestroy, untrack } from 'svelte';

	let { owner, id, onChanged }: { owner: string; id: string; onChanged: (message?: string) => void } =
		$props();

	type Preview = {
		sourceName: string;
		ownerName: string;
		targetName: string;
		target: string;
		slot: string;
		buffs: number;
		snapshot: unknown;
	};

	let preview = $state.raw<Preview | null>(null);
	let destinationId = $state(untrack(() => owner));
	let destinationSlot = $state('0');
	let confirmation = $state('');
	let reason = $state('');
	let busy = $state(false);
	let error = $state('');
	let destroyed = false;

	onDestroy(() => {
		destroyed = true;
	});

	const trimmedReason = $derived(reason.trim());
	const reasonBytes = $derived(new TextEncoder().encode(trimmedReason).length);
	const reasonValid = $derived(
		reasonBytes >= 8 && reasonBytes <= 200 && !/\p{Cc}/u.test(trimmedReason)
	);
	const canSubmit = $derived(
		!busy && preview !== null && confirmation === preview.sourceName && reasonValid
	);

	function reset() {
		preview = null;
		confirmation = '';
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
		reset();
		try {
			const result = await api.call<Preview>('POST mercenary-move', {
				body: { owner, id, target: destinationId, slot: destinationSlot, action: 'preview' }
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
		try {
			await api.call('POST mercenary-move', {
				body: {
					owner,
					id,
					target: destinationId,
					slot: destinationSlot,
					action: 'move',
					reason: trimmedReason,
					before: preview
				}
			});
		} catch (e) {
			const rejected = e instanceof ApiError && e.status >= 400 && e.status < 500;
			if (!destroyed) {
				reset();
				busy = false;
				if (rejected) error = errorText(e);
			}
			if (!rejected) {
				onChanged('Move outcome is uncertain. Check the current roster before retrying.');
			}
			return;
		}
		if (!destroyed) {
			reset();
			busy = false;
		}
		onChanged();
	}
</script>

<section>
	{#if error}
		<p role="alert" class="error">{error}</p>
	{/if}

	<p>
		This is standalone offline maintenance. Apply it only while the game is offline. Suspend the
		mercenary before moving it.
	</p>

	{#if !preview}
		<MercenaryReference kind="owner" label="Find destination owner" disabled={busy} onPick={row => { destinationId = row.id; }} />
		{/if}
		<label>
		Destination character ID
		<input
			type="text"
			bind:value={destinationId}
			disabled={busy || preview !== null}
			autocomplete="off"
		/>
	</label>
	<label>
		Destination slot (0-based)
		<input
			type="text"
			inputmode="numeric"
			bind:value={destinationSlot}
			disabled={busy || preview !== null}
			autocomplete="off"
		/>
	</label>

	{#if !preview}
		<button type="button" onclick={loadPreview} disabled={busy}>Review move</button>
	{:else}
		<dl>
			<dt>Mercenary</dt>
			<dd>{preview.sourceName} ({id})</dd>
			<dt>From</dt>
			<dd>{preview.ownerName} ({owner})</dd>
			<dt>To</dt>
			<dd>{preview.targetName} ({preview.target}), slot {preview.slot}</dd>
			<dt>Buffs</dt>
			<dd>{preview.buffs}</dd>
		</dl>

		<form onsubmit={submit}>
			<label>
				Confirm move name
				<input type="text" bind:value={confirmation} disabled={busy} autocomplete="off" />
			</label>
			<label>
				Move reason
				<input type="text" bind:value={reason} disabled={busy} autocomplete="off" />
			</label>
			<small>8–200 UTF-8 bytes after trimming, with no control characters.</small>

			<button type="submit" disabled={!canSubmit}>Move mercenary</button>
			<button type="button" onclick={cancel} disabled={busy}>Cancel move</button>
		</form>
	{/if}
</section>

<style>
	.error {
		color: var(--color-error, crimson);
	}
	label,
	small {
		display: block;
		margin-block: 0.5rem;
	}
</style>
