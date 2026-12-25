<script lang="ts">
	import { onDestroy } from 'svelte';
	import { api } from '../lib/state.svelte';
	import { validReason } from '../lib/definitions';
	import { utf8Bytes } from '../lib/columns';
	import { errorText } from '../lib/format';
	import { toLocal, fromLocal, expiryProblem } from '../lib/questState';

	let { oncreated }: { oncreated: (key: string) => Promise<void> } = $props();

	const presets = [['+1 hour', 3600], ['+1 day', 86400], ['+7 days', 604800], ['+30 days', 2592000]] as const;

	let open = $state(false);
	let busy = $state(false);
	let error = $state('');
	let refreshError = $state('');
	let key = $state('');
	let value = $state('');
	let npc = $state('');
	let reason = $state('');
	let expires = $state('0');
	let expiresLocal = $state('');
	let dateInput = $state<HTMLInputElement>();
	let alive = true;
	onDestroy(() => { alive = false; });

	const trimmed = $derived(key.trim());
	const keyOk = $derived(trimmed !== '' && utf8Bytes(trimmed) <= 100 && !/[\p{Cc}.]/u.test(trimmed));
	const valueBytes = $derived(utf8Bytes(value));
	const npcOk = $derived(npc === '' || (/^[1-9]\d*$/.test(npc) && Number(npc) <= 4294967295));
	const expiresErr = $derived(expiryProblem(expires));
	const canSave = $derived(
		!busy && !error && keyOk && valueBytes <= 16384 && npcOk && !expiresErr && validReason(reason.trim())
	);

	function preset(seconds: number) {
		expires = String(Math.floor(Date.now() / 1000) + seconds);
		expiresLocal = toLocal(expires);
		if (dateInput) dateInput.value = expiresLocal;
		error = '';
	}

	function permanent() {
		expires = '0';
		expiresLocal = '';
		if (dateInput) dateInput.value = ''; // also clears a half-typed date
		error = '';
	}

	function readDate() {
		if (!dateInput) return;
		const { value: text, validity } = dateInput;
		if (!validity.badInput && text === expiresLocal && expires !== '') return;
		expiresLocal = text;
		expires = validity.badInput ? '' : text ? fromLocal(text) : '0';
	}

	function reset() {
		key = value = npc = reason = expiresLocal = error = '';
		expires = '0';
		busy = open = false;
	}

	async function save() {
		readDate();
		if (!canSave) return;
		const body = { key: trimmed, value, npc: npc || '0', expires, reason: reason.trim() };
		const scope = npc ? `NPC ${npc}` : 'global';
		if (!confirm(`Create runtime bucket "${body.key}" (${scope})?`)) return;
		error = expiryProblem(body.expires);
		if (error) return;
		busy = true;
		try {
			await api.call<{ id: string }>('POST quest-state/create', { body });
		} catch (e) {
			error = errorText(e);
			busy = false;
			return;
		}
		if (!alive) return;
		reset();
		try {
			await oncreated(body.key);
		} catch (e) {
			refreshError = `Bucket created, but refresh failed: ${errorText(e)}`;
		}
	}
</script>

{#if !open}
	<button onclick={() => { refreshError = ''; open = true; }}>New bucket</button>
	{#if refreshError}<p class="error">{refreshError}</p>{/if}
{:else}
	<form class="panel" oninput={() => { error = ''; }} onsubmit={(e) => { e.preventDefault(); void save(); }}>
		<h2>New bucket</h2>

		<label>Bucket key <input autocomplete="off" bind:value={key} disabled={busy} /></label>
		{#if key && !keyOk}<p class="error">Key must be 1–100 UTF-8 bytes, without control characters or dots.</p>{/if}

		<label>Value <textarea rows="4" autocomplete="off" spellcheck="false" bind:value disabled={busy}></textarea></label>
		<p class:error={valueBytes > 16384}>{valueBytes} / 16384 bytes</p>

		<label>NPC ID <input inputmode="numeric" placeholder="Blank for global" autocomplete="off" bind:value={npc} disabled={busy} /></label>
		{#if !npcOk}<p class="error">Enter an ID from 1 to 4294967295, or leave blank.</p>{/if}

		<fieldset disabled={busy}>
			<legend>Expiry</legend>
			<div class="row">
				<button type="button" onclick={permanent}>Permanent</button>
				{#each presets as [label, seconds]}
					<button type="button" onclick={() => preset(seconds)}>{label}</button>
				{/each}
			</div>
			<label>Local time
				<input type="datetime-local" step="1" bind:this={dateInput} value={expiresLocal}
					oninput={readDate} onchange={readDate} onkeyup={readDate} onblur={readDate} />
			</label>
		</fieldset>
		{#if expiresErr}<p class="error">{expiresErr}</p>{/if}

		<label>Reason <input autocomplete="off" bind:value={reason} disabled={busy} /></label>
		{#if error}<p class="error">{error}</p>{/if}

		<div class="row">
			<button type="submit" disabled={!canSave}>{busy ? 'Saving…' : 'Save'}</button>
			<button type="button" onclick={reset} disabled={busy}>Cancel</button>
		</div>
	</form>
{/if}
