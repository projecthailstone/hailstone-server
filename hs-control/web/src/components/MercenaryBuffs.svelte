<script lang="ts">
	import MercenaryReference from './MercenaryReference.svelte';
	import { api } from '../lib/state.svelte';
	import { ApiError } from '../lib/api';
	import { errorText } from '../lib/format';
	import { onDestroy } from 'svelte';

	let { owner, id, onChanged }: { owner: string; id: string; onChanged: (message?: string) => void } =
		$props();

	type BuffRecord = { id: string; fields: Record<string, string> };
	type Preview = {
		sourceName: string;
		ownerName: string;
		limit: number;
		defaults: Record<string, string>;
		records: BuffRecord[];
		snapshot: unknown;
	};
	type Mode = 'add' | 'update' | 'remove';

	let preview = $state.raw<Preview | null>(null);
	let mode = $state<Mode | null>(null);
	let selected = $state.raw<BuffRecord | null>(null);
	let draft = $state<Record<string, string>>({});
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
	const atCap = $derived(preview !== null && preview.records.length >= preview.limit);
	const confirmationValid = $derived(
		mode !== 'remove' || (selected !== null && confirmation === selected.fields.SpellId)
	);
	const canSubmit = $derived(
		!busy &&
			preview !== null &&
			mode !== null &&
			!(mode === 'add' && atCap) &&
			reasonValid &&
			confirmationValid
	);

	function clearSelection() {
		mode = null;
		selected = null;
		draft = {};
		confirmation = '';
		reason = '';
	}

	function reset() {
		preview = null;
		clearSelection();
	}

	function cancel() {
		if (busy) return;
		clearSelection();
		error = '';
	}

	function close() {
		if (busy) return;
		reset();
		error = '';
	}

	function startAdd() {
		if (busy || !preview || atCap) return;
		clearSelection();
		mode = 'add';
		draft = structuredClone(preview.defaults);
		error = '';
	}

	function start(next: 'update' | 'remove', record: BuffRecord) {
		if (busy) return;
		clearSelection();
		mode = next;
		selected = record;
		if (next === 'update') draft = structuredClone(record.fields);
		error = '';
	}

	async function loadPreview() {
		if (busy) return;
		busy = true;
		error = '';
		reset();
		try {
			const result = await api.call<Preview>('POST mercenary-buff', {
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
		if (!canSubmit || !preview || !mode) return;
		busy = true;
		error = '';
		try {
			await api.call('POST mercenary-buff', {
				body: {
					owner,
					id,
					action: mode,
					before: preview,
					reason: trimmedReason,
					...(mode !== 'remove' ? { fields: $state.snapshot(draft) } : {}),
					...(mode !== 'add' && selected ? { buffId: String(selected.id) } : {}),
					...(mode === 'remove' ? { confirmation } : {})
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
				onChanged('Buff change outcome is uncertain. Check the saved buffs before retrying.');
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

<section class="mercenary-buff">
	{#if error}
		<p role="alert" class="error">{error}</p>
	{/if}

	<p>This is standalone offline maintenance. Apply it only while the game is offline.</p>

	{#if !preview}
		<button type="button" onclick={loadPreview} disabled={busy}>Manage saved buffs</button>
	{:else}
		<dl>
			<dt>Mercenary</dt>
			<dd>{preview.sourceName} ({id})</dd>
			<dt>Owner</dt>
			<dd>{preview.ownerName} ({owner})</dd>
			<dt>Saved buffs</dt>
			<dd>{preview.records.length} / {preview.limit}</dd>
		</dl>

		<p class="warning">Only saved buffs are shown. Loaded effects are consumed.</p>

		<ul>
			{#each preview.records as record (record.id)}
				<li>
					ID {record.id}, spell {record.fields.SpellId}, ticks {record.fields.TicsRemaining}
					<button type="button" onclick={() => start('update', record)} disabled={busy}>
						Edit buff #{record.id}
					</button>
					<button type="button" onclick={() => start('remove', record)} disabled={busy}>
						Remove buff #{record.id}
					</button>
				</li>
			{/each}
		</ul>

		<button type="button" onclick={startAdd} disabled={busy || atCap}>Add saved buff</button>

		{#if mode}
			<form onsubmit={submit}>
				{#if mode === 'remove' && selected}
					<p>Remove buff #{selected.id}, spell {selected.fields.SpellId}.</p>
					<label>
						Confirm spell ID
						<input type="text" bind:value={confirmation} disabled={busy} autocomplete="off" />
					</label>
				{:else}
					{#key draft}
						<MercenaryReference kind="spell" label="Find buff spell" disabled={busy}
							onPick={row => {
								draft.SpellId = row.id;
								if (!Number(draft.DurationFormula)) draft.DurationFormula = row.duration_formula || '0';
							}} />
					{/key}
					<table>
						<thead>
							<tr><th>Field</th><th>Before</th><th>After</th></tr>
						</thead>
						<tbody>
							{#each Object.keys(draft) as key (key)}
								<tr class:changed={draft[key] !== selected?.fields[key]}>
									<td><label for={`buff-${id}-${key}`}>{key}</label></td>
									<td>{selected?.fields[key] ?? '—'}</td>
									<td>
										<input
											id={`buff-${id}-${key}`}
											type="text"
											inputmode="numeric"
											bind:value={draft[key]}
											disabled={busy}
											autocomplete="off"
										/>
									</td>
								</tr>
							{/each}
						</tbody>
					</table>
				{/if}

				<label>
					Buff reason
					<input type="text" bind:value={reason} disabled={busy} autocomplete="off" />
				</label>
				<small>8–200 UTF-8 bytes after trimming, with no control characters.</small>

				<button type="submit" disabled={!canSubmit}>
					{mode === 'remove' ? 'Delete buff' : 'Save buff'}
				</button>
				<button type="button" onclick={cancel} disabled={busy}>Cancel</button>
			</form>
		{/if}

		<button type="button" onclick={close} disabled={busy}>Close</button>
	{/if}
</section>

<style>
	.error {
		color: var(--color-error, crimson);
	}
	.warning {
		color: var(--color-warning, darkorange);
	}
	label,
	small {
		display: block;
		margin-block: 0.5rem;
	}
	.changed {
		font-weight: bold;
	}
</style>
