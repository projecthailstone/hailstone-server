<script lang="ts">
	import { api } from '../lib/state.svelte';
	import { ApiError } from '../lib/api';
	import { errorText } from '../lib/format';
	import { onDestroy } from 'svelte';

	let { owner, id, onChanged }: { owner: string; id: string; onChanged: (message?: string) => void } =
		$props();

	type Preview = {
		sourceName: string;
		ownerName: string;
		suspended: boolean;
		activeName: string;
		deadline: string;
		snapshot: unknown;
	};

	const MAX_UINT32 = 4294967295;

	let preview = $state.raw<Preview | null>(null);
	let confirmation = $state('');
	let reason = $state('');
	let busy = $state(false);
	let error = $state('');
	let destroyed = false;

	let editDeadline = $state(false);
	let deadlineLocal = $state('');
	let deadlineCleared = $state(false);
	let deadlineBadInput = $state(false);
	let deadlineInput = $state<HTMLInputElement>();

	onDestroy(() => {
		destroyed = true;
	});

	const trimmedReason = $derived(reason.trim());
	const reasonBytes = $derived(new TextEncoder().encode(trimmedReason).length);
	const reasonValid = $derived(
		reasonBytes >= 8 && reasonBytes <= 200 && !/\p{Cc}/u.test(trimmedReason)
	);

	const editing = $derived(preview?.suspended === true && editDeadline);
	// null means the preview did not contain a canonical uint32.
	const oldDeadline = $derived(preview ? parseDeadline(preview.deadline) : null);
	// null means the draft is invalid; 0 means blank.
	const newDeadline = $derived.by(() => {
		if (oldDeadline === null || deadlineBadInput) return null;
		if (!deadlineLocal) return deadlineCleared || oldDeadline === 0 ? 0 : null;
		// Keep the original seconds if the local time is unchanged (repeated DST hour).
		if (oldDeadline && normalizeLocal(deadlineLocal) === toLocal(oldDeadline)) return oldDeadline;
		return fromLocal(deadlineLocal);
	});

	const canSubmit = $derived(
		!busy &&
			preview !== null &&
			confirmation === preview.sourceName &&
			reasonValid &&
			(!editing || (newDeadline !== null && newDeadline !== oldDeadline))
	);

	function parseDeadline(value: unknown): number | null {
		if (typeof value !== 'string' || !/^(0|[1-9]\d{0,9})$/.test(value)) return null;
		const seconds = Number(value);
		return seconds <= MAX_UINT32 ? seconds : null;
	}

	function toLocal(seconds: number): string {
		const d = new Date(seconds * 1000);
		const pad = (n: number) => String(n).padStart(2, '0');
		return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}T${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`;
	}

	// Browsers may omit ":00" seconds from a datetime-local value.
	function normalizeLocal(local: string): string {
		const withSeconds = local.length === 16 ? `${local}:00` : local;
		return withSeconds.replace(/\.0{1,3}$/, '');
	}

	function fromLocal(local: string): number | null {
		const wanted = normalizeLocal(local);
		const match = wanted.match(/^(\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2}):(\d{2})$/);
		if (!match) return null;
		const [year, month, day, hour, minute, second] = match.slice(1).map(Number);
		const seconds = new Date(year, month - 1, day, hour, minute, second).getTime() / 1000;
		// 0 is reserved for blank. The round trip rejects rollover and DST gaps.
		if (!(seconds >= 1 && seconds <= MAX_UINT32) || toLocal(seconds) !== wanted) return null;
		return seconds;
	}

	function describe(seconds: number | null): string {
		if (seconds === null) return 'Invalid';
		if (seconds === 0) return 'No deadline (Unix 0)';
		const d = new Date(seconds * 1000);
		return `${d.toLocaleString()} local, ${d.toISOString()} (Unix ${seconds})`;
	}

	function resetDeadline() {
		deadlineLocal = oldDeadline ? toLocal(oldDeadline) : '';
		deadlineCleared = false;
		deadlineBadInput = false;
	}

	function readDeadline(event: Event) {
		const input = event.currentTarget as HTMLInputElement;
		if (input.value !== deadlineLocal) deadlineCleared = false;
		deadlineLocal = input.value;
		deadlineBadInput = input.validity.badInput;
	}

	function clearDeadline() {
		deadlineLocal = '';
		deadlineCleared = true;
		// Also discard partly typed segments, whose value is already ''.
		if (deadlineInput) deadlineInput.value = '';
		deadlineBadInput = false;
	}

	function reset() {
		preview = null;
		confirmation = '';
		reason = '';
		editDeadline = false;
		deadlineLocal = '';
		deadlineCleared = false;
		deadlineBadInput = false;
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
			const result = await api.call<Preview>('POST mercenary-status', {
				body: { owner, id, action: 'preview' }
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
		// Partial entry may not fire an input event, so check the field again.
		if (editing && deadlineInput?.validity.badInput) deadlineBadInput = true;
		if (!canSubmit || !preview) return;
		const change = editing
			? { action: 'deadline', deadline: String(newDeadline) }
			: { action: preview.suspended ? 'activate' : 'suspend' };
		busy = true;
		error = '';
		try {
			await api.call('POST mercenary-status', {
				body: { owner, id, ...change, confirmation, reason: trimmedReason, before: preview }
			});
		} catch (e) {
			const rejected = e instanceof ApiError && e.status >= 400 && e.status < 500;
			if (!destroyed) {
				reset();
				busy = false;
				if (rejected) error = errorText(e);
			}
			if (!rejected) {
				onChanged('Status change outcome is uncertain. Check the current status before retrying.');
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

	{#if !preview}
		<button type="button" onclick={loadPreview} disabled={busy}>Review active status</button>
	{:else}
		<dl>
			<dt>Owner</dt>
			<dd>{preview.ownerName}</dd>
			<dt>Mercenary</dt>
			<dd>{preview.sourceName}</dd>
			<dt>Change</dt>
			<dd>{editing ? 'Saving deadline' : preview.suspended ? 'Activating' : 'Suspending'}</dd>
		</dl>

		{#if preview.suspended && !editing && preview.activeName}
			<p>Activating will suspend the currently active mercenary, <strong>{preview.activeName}</strong>.</p>
		{/if}

		<p>This is standalone offline maintenance. Apply it only while the game is offline.</p>

		<form onsubmit={submit}>
			{#if preview.suspended}
				<label>
					<input type="checkbox" bind:checked={editDeadline} onchange={resetDeadline} disabled={busy} />
					Edit suspension deadline
				</label>
			{/if}

			{#if editing}
				<p>The owner-wide game cooldown is separate from this suspension deadline.</p>
				<label>
					Suspended until
					<input
						bind:this={deadlineInput}
						type="datetime-local"
						step="1"
						value={deadlineLocal}
						oninput={readDeadline}
						onchange={readDeadline}
						onkeyup={readDeadline}
						onblur={readDeadline}
						disabled={busy}
					/>
				</label>
				<button type="button" onclick={clearDeadline} disabled={busy}>Clear deadline</button>
				<dl>
					<dt>Before</dt>
					<dd>{describe(oldDeadline)}</dd>
					<dt>After</dt>
					<dd>{describe(newDeadline)}</dd>
				</dl>
				{#if oldDeadline === null}
					<p role="alert" class="error">The current deadline is unreadable, so it cannot be edited.</p>
				{:else if newDeadline === null}
					<p role="alert" class="error">
						Enter a complete local date and time that exists (not skipped by DST), no later than
						{describe(MAX_UINT32)}, or use Clear deadline.
					</p>
				{/if}
			{/if}

			<label>
				Confirm status name
				<input type="text" bind:value={confirmation} disabled={busy} autocomplete="off" />
			</label>
			<label>
				Status reason
				<input type="text" bind:value={reason} disabled={busy} autocomplete="off" />
			</label>
			<small>8–200 UTF-8 bytes after trimming, with no control characters.</small>

			<button type="submit" disabled={!canSubmit}>
				{editing ? 'Save deadline' : preview.suspended ? 'Activate mercenary' : 'Suspend mercenary'}
			</button>
			<button type="button" onclick={cancel} disabled={busy}>Cancel status</button>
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
