<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { utf8Bytes } from '../lib/columns';
	import { validReason } from '../lib/definitions';
	import type { RepairPetitionActionAnswer, RepairPetitionRow, RepairPetitionsListAnswer } from '../lib/api-types';

	let { character }: { character: number } = $props();
	const manage = $derived(can('players.manage'));

	let rows = $state<RepairPetitionRow[]>([]);
	let selected = $state<RepairPetitionRow | null>(null);
	let replyText = $state('');
	let reason = $state('');
	let loading = $state(false);
	let busy = $state(false);
	let message = $state('');
	let error = $state('');
	let loadSeq = 0;

	const disabled = $derived(busy || loading);
	const selectedCheckedOut = $derived(selected !== null && Number(selected.checkouts) > 0);
	const replyReady = $derived(
		manage && selected !== null && validReason(reason) &&
		replyText !== '' && utf8Bytes(replyText) <= 1024 && !/[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]/.test(replyText));
	const closeReady = $derived(manage && selected !== null && !selectedCheckedOut && validReason(reason));

	function formatTime(senttime: string): string {
		const seconds = Number(senttime);
		if (!Number.isFinite(seconds) || seconds <= 0) return senttime;
		return new Date(seconds * 1000).toISOString().replace('T', ' ').replace('.000Z', ' UTC');
	}

	async function load(id: number, preserveMessage = false) {
		if (!Number.isInteger(id) || id < 1) return;
		const seq = ++loadSeq;
		loading = true;
		error = '';
		if (!preserveMessage) message = '';
		try {
			const answer = await api.call<RepairPetitionsListAnswer>('GET repair/petitions', { query: { character: id } });
			if (seq !== loadSeq) return;
			rows = answer.rows;
			if (selected) {
				selected = rows.find((r) => r.dib === selected?.dib) ?? null;
			}
		} catch (e) {
			if (seq !== loadSeq) return;
			error = errorText(e);
		} finally {
			if (seq === loadSeq) loading = false;
		}
	}

	$effect(() => {
		const id = character;
		selected = null;
		rows = [];
		replyText = '';
		reason = '';
		message = '';
		error = '';
		if (Number.isInteger(id) && id >= 1) void load(id);
	});

	async function answerPetition() {
		if (!replyReady || disabled || !selected || !Number.isInteger(character) || character < 1) return;
		if (!confirm(`Send a Support mail reply to character #${character} for petition #${selected.petid}?`)) return;
		busy = true;
		error = message = '';
		try {
			const answer = await api.call<RepairPetitionActionAnswer>('POST repair/petitions/answer', {
				body: {
					character,
					petid: Number(selected.petid),
					senttime: Number(selected.senttime),
					message: replyText,
					reason: reason.trim(),
				},
			});
			message = answer.message;
			replyText = '';
			reason = '';
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
		}
	}

	async function closePetition() {
		if (!closeReady || disabled || !selected || !Number.isInteger(character) || character < 1) return;
		if (!confirm(`Close and delete petition #${selected.petid} for character #${character}? This cannot be undone.`)) return;
		busy = true;
		error = message = '';
		try {
			const answer = await api.call<RepairPetitionActionAnswer>('POST repair/petitions/close', {
				body: {
					character,
					petid: Number(selected.petid),
					senttime: Number(selected.senttime),
					reason: reason.trim(),
				},
			});
			message = answer.message;
			replyText = '';
			reason = '';
			selected = null;
		} catch (e) {
			error = errorText(e);
			return;
		} finally {
			busy = false;
		}
		await load(character, true);
	}
</script>

{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p role="status">{message}</p>{/if}
<section class="panel">
	<div class="row">
		<h3>Open petitions for character #{character}</h3>
		<button type="button" disabled={disabled} onclick={() => load(character)}>Refresh petitions</button>
	</div>
	<p>Replies are delivered as Support mail and leave the petition open. Closing removes the petition row and asks
		world to refresh zone petition caches; petitions checked out in game must be closed in game.</p>
	{#if loading && rows.length === 0}
		<p>Loading…</p>
	{:else if rows.length === 0}
		<p>No open petitions for this character.</p>
	{:else}
		<ul>
			{#each rows as row (row.dib)}
				<li>
					<div class="row">
						<strong>#{row.petid}</strong>
						<span>Zone: {row.zone || 'unknown'}</span>
						<span>Sent: {formatTime(row.senttime)}</span>
						<span>Checkouts: {row.checkouts}</span>
						{#if manage}
							<button type="button" disabled={disabled} onclick={() => { selected = row; error = message = ''; }}>
								{selected?.dib === row.dib ? 'Selected' : 'Select'}
							</button>
						{/if}
					</div>
					<p>{row.text}</p>
				</li>
			{/each}
		</ul>
	{/if}
	{#if !manage}
		<p>Player management permission is required to reply to or close a petition.</p>
	{:else if selected}
		<div class="panel">
			<h4>Petition #{selected.petid}</h4>
			<div class="row">
				<label>Reason <input bind:value={reason} disabled={disabled} /></label>
			</div>
			<form onsubmit={(e) => { e.preventDefault(); void answerPetition(); }}>
				<div class="row">
					<label>Reply message <textarea bind:value={replyText} disabled={disabled}></textarea></label>
					<button disabled={disabled || !replyReady}>Send reply</button>
				</div>
			</form>
			<div class="row">
				{#if selectedCheckedOut}
					<p>This petition has been checked out in game and cannot be closed here.</p>
				{/if}
				<button type="button" disabled={disabled || !closeReady} onclick={closePetition}>Close petition</button>
			</div>
		</div>
	{/if}
</section>
