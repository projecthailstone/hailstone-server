<script lang="ts">
	import { api } from '../lib/state.svelte';
	import { ApiError } from '../lib/api';
	import { errorText } from '../lib/format';
	import { onDestroy } from 'svelte';

	let { owner, id, onChanged }: { owner: string; id: string; onChanged: (message?: string) => void } = $props();

	type Preview = {
		sourceName: string;
		ownerName: string;
		fields: Record<string, string>;
		snapshot: unknown;
	};

	const LABELS: Record<string, string> = {
		Name: 'Name',
		MercSize: 'Merc Size',
		Gender: 'Gender',
		HP: 'HP',
		Mana: 'Mana',
		Endurance: 'Endurance',
		TimerRemaining: 'Timer Remaining',
		Face: 'Face',
		LuclinHairStyle: 'Luclin Hair Style',
		LuclinHairColor: 'Luclin Hair Color',
		LuclinEyeColor: 'Luclin Eye Color',
		LuclinEyeColor2: 'Luclin Eye Color 2',
		LuclinBeardColor: 'Luclin Beard Color',
		LuclinBeard: 'Luclin Beard',
		DrakkinHeritage: 'Drakkin Heritage',
		DrakkinTattoo: 'Drakkin Tattoo',
		DrakkinDetails: 'Drakkin Details',
		TemplateID: 'Template ID',
		StanceID: 'Stance'
	};

	import { STANCES } from '../lib/mercenary-stances';
	const FIELD_KEYS = Object.keys(LABELS);

	let preview = $state<Preview | null>(null);
	let draft = $state<Record<string, string>>({});
	let reason = $state('');
	let loading = $state(false);
	let submitting = $state(false);
	let localError = $state('');
	let destroyed = false;

	onDestroy(() => {
		destroyed = true;
	});

	function findStance(value: string) {
		return STANCES.find((s) => String(s.value) === value);
	}

	function displayValue(key: string, value: string): string {
		if (key !== 'StanceID') return value;
		return findStance(value)?.label ?? `Legacy (${value || 'blank'})`;
	}

	async function loadPreview() {
		if (loading || destroyed) return;
		loading = true;
		localError = '';
		try {
			const result = await api.call<Preview>('POST mercenary-edit', {
				body: { owner, id, action: 'preview' }
			});
			if (destroyed) return;
			preview = result;
			draft = {};
			for (const key of FIELD_KEYS) {
				draft[key] = result.fields[key] ?? '';
			}
		} catch (e) {
			if (!destroyed) localError = errorText(e);
		} finally {
			if (!destroyed) loading = false;
		}
	}

	const changedFields = $derived.by(() => {
		if (!preview) return {} as Record<string, string>;
		const out: Record<string, string> = {};
		for (const key of FIELD_KEYS) {
			const original = preview.fields[key] ?? '';
			if ((draft[key] ?? '') !== original) {
				out[key] = draft[key] ?? '';
			}
		}
		return out;
	});

	const hasChanges = $derived(Object.keys(changedFields).length > 0);

	// Only a changed TemplateID is validated, so an untouched legacy value does not block other edits.
	const templateValid = $derived(
		changedFields.TemplateID === undefined || /^[1-9][0-9]*$/.test(changedFields.TemplateID)
	);

	const reasonBytes = $derived(new TextEncoder().encode(reason.trim()).length);

	const reasonValid = $derived.by(() => {
		const trimmed = reason.trim();
		if (trimmed.length === 0) return false;
		const bytes = new TextEncoder().encode(trimmed);
		if (bytes.length < 8 || bytes.length > 200) return false;
		return !/\p{Cc}/u.test(trimmed);
	});

	const canSubmit = $derived(hasChanges && templateValid && reasonValid && !submitting);

	async function save() {
		if (!preview || !canSubmit || destroyed) return;
		submitting = true;
		localError = '';

		let failed = false;
		let failure: unknown;
		try {
			await api.call('POST mercenary-edit', {
				body: { owner, id, action: 'edit', reason: reason.trim(), changes: changedFields, before: preview }
			});
		} catch (e) {
			failed = true;
			failure = e;
		}

		const rejected = failure instanceof ApiError && failure.status >= 400 && failure.status < 500;
		if (!destroyed) {
			preview = null;
			draft = {};
			reason = '';
			submitting = false;
			if (rejected) localError = errorText(failure);
		}
		if (!failed) onChanged();
		else if (!rejected) onChanged('Edit may or may not have been applied. Reload to verify.');
	}

	function cancel() {
		if (destroyed) return;
		preview = null;
		draft = {};
		reason = '';
		localError = '';
	}
</script>

<div class="mercenary-edit">
	{#if localError}
		<p class="error">{localError}</p>
	{/if}

	{#if !preview && !loading}
		<button onclick={loadPreview}>Edit saved fields</button>
	{:else if loading}
		<p>Loading preview…</p>
	{:else if preview}
		{@const originalStance = preview.fields.StanceID ?? ''}
		<p class="meta">Source: {preview.sourceName} · Owner: {preview.ownerName}</p>

		<div class="fields">
			{#each FIELD_KEYS as key (key)}
				<div>
					<label class="field-row">
						<span class="label">{LABELS[key]}</span>
						{#if key === 'TemplateID'}
							<input
								disabled={submitting}
								type="text"
								inputmode="numeric"
								aria-invalid={!templateValid}
								bind:value={draft[key]}
							/>
						{:else if key === 'StanceID'}
							<select disabled={submitting} bind:value={draft[key]}>
								{#if !findStance(originalStance)}
									<option value={originalStance}>{displayValue(key, originalStance)}</option>
								{/if}
								{#each STANCES as stance (stance.value)}
									<option value={String(stance.value)}>{stance.label}</option>
								{/each}
							</select>
						{:else}
							<input disabled={submitting} type="text" bind:value={draft[key]} />
						{/if}
					</label>

					{#if key === 'TemplateID' && !templateValid}
						<small class="hint error">Template ID must be a positive whole number.</small>
					{:else if key === 'StanceID'}
						<small class="hint">
							{findStance(draft[key])?.description ?? 'Unrecognized legacy stance value.'}
						</small>
					{/if}
				</div>
			{/each}
		</div>

		{#if hasChanges}
			<div class="diff">
				<h4>Changed fields (before → after)</h4>
				<ul>
					{#each Object.entries(changedFields) as [key, val] (key)}
						<li>
							<strong>{LABELS[key]}</strong>:
							<del>{displayValue(key, preview.fields[key] ?? '')}</del> → <ins>{displayValue(key, val)}</ins>
						</li>
					{/each}
				</ul>
			</div>
		{/if}

		<p class="offline-notice">⚠ Offline maintenance is required before saving.</p>

		<label class="reason-row">
			<span>Edit reason</span>
			<input disabled={submitting} type="text" bind:value={reason} />
			<small>{reasonBytes} / 8–200 bytes</small>
		</label>

		<div class="actions">
			<button disabled={!canSubmit} onclick={save}>Save changes</button>
			<button disabled={submitting} onclick={cancel}>Cancel edit</button>
		</div>
	{/if}
</div>

<style>
	.mercenary-edit {
		display: flex;
		flex-direction: column;
		gap: 0.5rem;
	}

	.error {
		color: var(--bad);
		white-space: pre-wrap;
	}

	.meta {
		font-size: 0.85em;
		color: var(--muted);
	}

	.fields {
		display: grid;
		grid-template-columns: 1fr 1fr;
		gap: 0.25rem 1rem;
	}

	.field-row {
		display: flex;
		align-items: center;
		gap: 0.4rem;
	}

	.label {
		min-width: 9rem;
		font-size: 0.85em;
		text-align: right;
	}

	.field-row input,
	.field-row select {
		flex: 1;
		min-width: 0;
	}

	.hint {
		display: block;
		padding-left: 9.4rem;
	}

	.diff {
		margin-top: 0.5rem;
		background: var(--inset);
		padding: 0.5rem;
		border-radius: 4px;
	}

	.diff del {
		color: var(--bad);
	}

	.diff ins {
		color: var(--ok);
		text-decoration: none;
		font-weight: 600;
	}

	.offline-notice {
		font-size: 0.85em;
		color: var(--warn);
	}

	.reason-row {
		display: flex;
		flex-direction: column;
		gap: 0.2rem;
		margin-top: 0.5rem;
	}

	.actions {
		display: flex;
		gap: 0.5rem;
		margin-top: 0.5rem;
	}
</style>
