<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { utf8Bytes } from '../lib/columns';
	import { validReason } from '../lib/definitions';
	import type { RepairMailAnswer, RepairParcelAnswer, RouteKey } from '../lib/api-types';

	let { character }: { character: number } = $props();
	const manage = $derived(can('players.manage'));

	// Parcel form. Money is sent by platinum alone (the server stores copper); items by ID and quantity.
	let money = $state(false);
	let itemId = $state<number | undefined>();
	let quantity = $state<number | undefined>();
	let platinum = $state<number | undefined>();
	let parcelFrom = $state('');
	let parcelNote = $state('');
	let parcelReason = $state('');

	// Mail form.
	let mailFrom = $state('');
	let subject = $state('');
	let body = $state('');
	let mailReason = $state('');

	let busy = $state(false);
	let message = $state('');
	let error = $state('');

	const noControls = (text: string) => !/[\x00-\x1f\x7f]/.test(text);
	const parcelReady = $derived(
		manage && validReason(parcelReason) && parcelFrom.trim() !== '' && utf8Bytes(parcelFrom) <= 64 && noControls(parcelFrom) &&
		utf8Bytes(parcelNote) <= 1024 && noControls(parcelNote) &&
		(money
			? platinum !== undefined && Number.isInteger(platinum) && platinum >= 1 && platinum <= 2147483
			: itemId !== undefined && Number.isInteger(itemId) && itemId >= 1 &&
			  quantity !== undefined && Number.isInteger(quantity) && quantity >= 1));
	const mailReady = $derived(
		manage && validReason(mailReason) && mailFrom.trim() !== '' && utf8Bytes(mailFrom) <= 64 && noControls(mailFrom) &&
		subject.trim() !== '' && utf8Bytes(subject) <= 100 && noControls(subject) &&
		body !== '' && utf8Bytes(body) <= 1024 && !/[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]/.test(body));

	async function sendParcel() {
		if (!parcelReady || busy || !Number.isInteger(character) || character < 1) return;
		const what = money ? `${platinum} platinum` : `item #${itemId} x${quantity}`;
		if (!confirm(`Send a parcel (${what}) to character #${character}?`)) return;
		busy = true;
		error = message = '';
		try {
			const answer = await api.call<RepairParcelAnswer>('POST repair/parcel' as RouteKey, {
				body: money
					? { character, platinum, from: parcelFrom.trim(), note: parcelNote, reason: parcelReason.trim() }
					: { character, item_id: itemId, quantity, from: parcelFrom.trim(), note: parcelNote, reason: parcelReason.trim() },
			});
			message = answer.message;
			parcelReason = '';
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
		}
	}

	async function sendMail() {
		if (!mailReady || busy || !Number.isInteger(character) || character < 1) return;
		if (!confirm(`Send mail "${subject.trim()}" to character #${character}?`)) return;
		busy = true;
		error = message = '';
		try {
			const answer = await api.call<RepairMailAnswer>('POST repair/mail' as RouteKey, {
				body: { character, from: mailFrom.trim(), subject: subject.trim(), body, reason: mailReason.trim() },
			});
			message = answer.message;
			mailReason = '';
			body = '';
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
		}
	}
</script>

{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p role="status">{message}</p>{/if}
<section class="panel">
	<h3>Parcel and mail repairs for character #{character}</h3>
	<p>Parcels and mail are delivered as saved rows, so the character may be online. A parcel appears at a parcel
		merchant; mail is seen when the mailbox is next opened.</p>
	{#if !manage}
		<p>Player management permission is required to send a parcel or mail.</p>
	{:else}
		<form class="panel" onsubmit={(e) => { e.preventDefault(); void sendParcel(); }}>
			<h4>Send a parcel</h4>
			<div class="row">
				<label><input type="radio" name="parcel-kind" bind:group={money} value={false} disabled={busy} /> Item</label>
				<label><input type="radio" name="parcel-kind" bind:group={money} value={true} disabled={busy} /> Money</label>
			</div>
			{#if money}
				<div class="row">
					<label>Platinum <input type="number" min="1" max="2147483" bind:value={platinum} disabled={busy} /></label>
				</div>
			{:else}
				<div class="row">
					<label>Item ID <input type="number" min="1" bind:value={itemId} disabled={busy} /></label>
					<label>Quantity <input type="number" min="1" bind:value={quantity} disabled={busy} /></label>
				</div>
			{/if}
			<div class="row">
				<label>Sender name <input bind:value={parcelFrom} disabled={busy} /></label>
				<label>Note <input bind:value={parcelNote} disabled={busy} /></label>
				<label>Reason <input bind:value={parcelReason} disabled={busy} /></label>
				<button disabled={busy || !parcelReady}>Send parcel</button>
			</div>
		</form>
		<form class="panel" onsubmit={(e) => { e.preventDefault(); void sendMail(); }}>
			<h4>Send mail</h4>
			<div class="row">
				<label>Sender name <input bind:value={mailFrom} disabled={busy} /></label>
				<label>Subject <input bind:value={subject} disabled={busy} /></label>
				<label>Reason <input bind:value={mailReason} disabled={busy} /></label>
			</div>
			<div class="row">
				<label>Message <textarea bind:value={body} disabled={busy}></textarea></label>
				<button disabled={busy || !mailReady}>Send mail</button>
			</div>
		</form>
	{/if}
</section>
