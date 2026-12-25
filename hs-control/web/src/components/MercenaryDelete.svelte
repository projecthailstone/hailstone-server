<script lang="ts">
	import { ApiError } from '../lib/api';
	import { api } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { onDestroy } from 'svelte';

	type Preview = {
		sourceName: string;
		ownerName: string;
		buffs: number;
		snapshot: unknown;
	};

	let { owner, id, onDeleted }: { owner: string; id: string; onDeleted: (message?: string) => void } = $props();

	let preview = $state<Preview | null>(null);
	let confirmation = $state('');
	let reason = $state('');
	let busy = $state(false);
	let error = $state('');

	let alive = true;
	onDestroy(() => {
		alive = false;
	});

	const ccPattern = /[\u0000-\u001F\u007F-\u009F]/;

	function reasonBytes(s: string): number {
		return new TextEncoder().encode(s).length;
	}

	let confirmationValid = $derived(
		preview !== null && confirmation === preview.sourceName && confirmation.trim().length > 0
	);

	let reasonValid = $derived.by(() => {
		const trimmed = reason.trim();
		if (reasonBytes(trimmed) < 8 || reasonBytes(trimmed) > 200) return false;
		if (ccPattern.test(trimmed)) return false;
		return true;
	});

	let canDelete = $derived(confirmationValid && reasonValid);

	function reset() {
		preview = null;
		confirmation = '';
		reason = '';
		error = '';
	}

	async function loadPreview() {
		if (busy) return;
		busy = true;
		error = '';
		try {
			const result = await api.call<Preview>('POST mercenary-delete', {
				body: { owner, id, action: 'preview' }
			});
			if (!alive) return;
			preview = result;
		} catch (e) {
			if (!alive) return;
			error = errorText(e);
			preview = null;
		} finally {
			if (alive) busy = false;
		}
	}

	async function handleDelete() {
		if (busy || !canDelete || !preview) return;
		busy = true;
		error = '';
		const confirmationValue = confirmation;
		const reasonValue = reason.trim();
		const previewSnapshot = preview;
		try {
			await api.call('POST mercenary-delete', {
				body: {
					owner,
					id,
					action: 'delete',
					reason: reasonValue,
					confirmation: confirmationValue,
					before: previewSnapshot
				}
			});
		} catch (e: unknown) {
		  if (e instanceof ApiError && e.status >= 400 && e.status < 500) {
		    if (alive) {
		      reset();
		      error = errorText(e);
		    }
		  } else {
		    onDeleted('Deletion status is uncertain. Check the refreshed list before retrying.');
		  }
		  return;
		} finally {
		  if (alive) busy = false;
		}
		onDeleted();
	}

	function handleCancel() {
		reset();
	}
</script>

{#if error}
	<p role="alert">{error}</p>
{/if}

{#if preview === null}
	<button onclick={loadPreview} disabled={busy}>Review deletion</button>
{:else}
	<div>
		<p><strong>Permanent deletion</strong></p>
		<p>This removes the mercenary and all saved buffs from this owner. Standalone offline maintenance is required.</p>

		<dl>
			<dt>Source name</dt>
			<dd>{preview.sourceName}</dd>
			<dt>ID</dt>
			<dd>{id}</dd>
			<dt>Owner</dt>
			<dd>{preview.ownerName}</dd>
			<dt>Buffs</dt>
			<dd>{preview.buffs}</dd>
		</dl>

		<label>
			Exact mercenary name
			<input type="text" bind:value={confirmation} disabled={busy} />
		</label>

		<label>
			Deletion reason
			<input type="text" bind:value={reason} disabled={busy} />
		</label>

		<button onclick={handleDelete} disabled={!canDelete || busy}>Delete permanently</button>
		<button onclick={handleCancel} disabled={busy}>Cancel deletion</button>
	</div>
{/if}
