<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { validReason } from '../lib/definitions';
	import type {
		RepairCharacterInfo,
		RepairCharacterMoveAnswer,
		RepairCharacterRestoreAnswer,
	} from '../lib/api-types';

	let { character }: { character: number } = $props();
	const manage = $derived(can('players.manage'));

	let info = $state<RepairCharacterInfo | null>(null);
	let loading = $state(false);
	let busy = $state(false);
	let message = $state('');
	let error = $state('');

	let zone = $state('');
	let moveReason = $state('');

	let restoreName = $state('');
	let restoreReason = $state('');

	let loadSeq = 0;

	const validZone = (text: string) => /^[A-Za-z0-9_]{1,32}$/.test(text.trim());
	const validName = (text: string) => /^[A-Za-z]{4,15}$/.test(text.trim());

	const moveReady = $derived(
		manage && info !== null && !info.deleted && validZone(zone) && validReason(moveReason));
	const restoreReady = $derived(
		manage && info !== null && info.deleted && validReason(restoreReason) &&
		(restoreName.trim() === '' || validName(restoreName)));

	async function load(id: number) {
		const seq = ++loadSeq;
		if (!Number.isInteger(id) || id < 1) {
			info = null;
			return;
		}
		loading = true;
		error = '';
		try {
			const data = await api.call<RepairCharacterInfo>('GET repair/character', {
				query: { character: id },
			});
			if (seq !== loadSeq) return;
			info = data;
		} catch (e) {
			if (seq !== loadSeq) return;
			info = null;
			error = errorText(e);
		} finally {
			if (seq === loadSeq) loading = false;
		}
	}

	$effect(() => {
		const id = character;
		message = '';
		error = '';
		restoreName = '';
		void load(id);
	});

	async function moveCharacter() {
		if (!moveReady || busy || loading || !info) return;
		const targetZone = zone.trim();
		if (!confirm(`Move ${info.name} (#${info.id}) to ${targetZone}'s safe point? The character must be offline.`)) return;
		busy = true;
		error = message = '';
		try {
			const answer = await api.call<RepairCharacterMoveAnswer>('POST repair/character/move', {
				body: { character: info.id, zone: targetZone, reason: moveReason.trim() },
			});
			message = answer.message;
			moveReason = '';
			await load(info.id);
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
		}
	}

	async function restoreCharacter() {
		if (!restoreReady || busy || loading || !info) return;
		const chosen = restoreName.trim();
		const targetName = chosen || info.original_name;
		if (!confirm(`Restore deleted character #${info.id} as ${targetName}? The character must be offline.`)) return;
		busy = true;
		error = message = '';
		try {
			const body: { character: number; name?: string; reason: string } = {
				character: info.id,
				reason: restoreReason.trim(),
			};
			if (chosen) body.name = chosen;
			const answer = await api.call<RepairCharacterRestoreAnswer>('POST repair/character/restore', {
				body,
			});
			message = answer.message;
			restoreName = '';
			restoreReason = '';
			await load(info.id);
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
	<div class="row">
		<h3>Character repair for #{character}</h3>
		<button type="button" disabled={busy || loading} onclick={() => void load(character)}>Refresh</button>
	</div>
	<p>Moving a character or restoring a soft-deleted character requires the character to be offline.</p>
	{#if loading && !info}
		<p>Loading…</p>
	{:else if info}
		<p>
			<strong>{info.name}</strong> (#{info.id}) · Account #{info.account_id} · Level {info.level} ·
			Zone {info.zone_short_name || `#${info.zone_id}`} ({info.x.toFixed(1)}, {info.y.toFixed(1)}, {info.z.toFixed(1)}) ·
			{info.deleted ? `Deleted (original name: ${info.original_name})` : 'Active'}
		</p>
		{#if !manage}
			<p>Player management permission is required to move or restore a character.</p>
		{:else if !info.deleted}
			<form class="panel" onsubmit={(e) => { e.preventDefault(); void moveCharacter(); }}>
				<h4>Move to zone safe point</h4>
				<div class="row">
					<label>Zone short name <input placeholder="e.g. poknowledge" bind:value={zone} disabled={busy || loading} /></label>
					<label>Reason <input bind:value={moveReason} disabled={busy || loading} /></label>
					<button disabled={busy || loading || !moveReady}>Move character</button>
				</div>
			</form>
		{:else}
			<form class="panel" onsubmit={(e) => { e.preventDefault(); void restoreCharacter(); }}>
				<h4>Restore soft-deleted character</h4>
				<p>Leave the name blank to restore as <strong>{info.original_name}</strong>, or enter 4–15 letters if that name is taken. Any bots owned by this character stay renamed.</p>
				<div class="row">
					<label>New name (optional) <input placeholder={info.original_name} bind:value={restoreName} disabled={busy || loading} /></label>
					<label>Reason <input bind:value={restoreReason} disabled={busy || loading} /></label>
					<button disabled={busy || loading || !restoreReady}>Restore character</button>
				</div>
			</form>
		{/if}
	{/if}
</section>
