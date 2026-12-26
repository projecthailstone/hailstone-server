<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { validReason } from '../lib/definitions';
	import type {
		RepairItemAddAnswer,
		RepairItemRemoveAnswer,
		RepairKeyRow,
		RepairKeysAnswer,
		RepairKeysList,
	} from '../lib/api-types';

	let { character }: { character: number } = $props();
	const manage = $derived(can('players.manage'));

	// Keyring state.
	let keys = $state<RepairKeyRow[]>([]);
	let loadingKeys = $state(false);
	let keyItemId = $state<number | undefined>();
	let keyReason = $state('');

	// Remove inventory item form.
	let removeSlot = $state<number | undefined>();
	let expectedItemId = $state<number | undefined>();
	let removeReason = $state('');

	// Add inventory item form.
	let addItemId = $state<number | undefined>();
	let addCharges = $state<number | undefined>(1);
	let addReason = $state('');

	let busy = $state(false);
	let message = $state('');
	let error = $state('');

	const validChar = $derived(Number.isInteger(character) && character >= 1);
	const keyReasonOk = $derived(manage && validChar && validReason(keyReason));
	const keyAddReady = $derived(
		keyReasonOk && keyItemId !== undefined && Number.isInteger(keyItemId) && keyItemId >= 1);
	const removeReady = $derived(
		manage && validChar && validReason(removeReason) &&
		removeSlot !== undefined && Number.isInteger(removeSlot) && removeSlot >= 0 && removeSlot <= 32767 &&
		expectedItemId !== undefined && Number.isInteger(expectedItemId) && expectedItemId >= 1);
	const addReady = $derived(
		manage && validChar && validReason(addReason) &&
		addItemId !== undefined && Number.isInteger(addItemId) && addItemId >= 1 &&
		addCharges !== undefined && Number.isInteger(addCharges) && addCharges >= -1 && addCharges <= 32766);

	async function loadKeys(id: number) {
		if (!Number.isInteger(id) || id < 1) {
			keys = [];
			return;
		}
		loadingKeys = true;
		error = '';
		try {
			const res = await api.call<RepairKeysList>('GET repair/keys', { query: { character: id } });
			if (character === id) keys = res.keys;
		} catch (e) {
			if (character === id) {
				keys = [];
				error = errorText(e);
			}
		} finally {
			if (character === id) loadingKeys = false;
		}
	}

	$effect(() => {
		const id = character;
		void loadKeys(id);
	});

	async function changeKey(action: 'add' | 'remove', itemId: number) {
		if (!keyReasonOk || busy || !Number.isInteger(itemId) || itemId < 1) return;
		const verb = action === 'add' ? 'Add' : 'Remove';
		if (!confirm(`${verb} keyring item #${itemId} for offline character #${character}?`)) return;
		busy = true;
		error = message = '';
		try {
			const answer = await api.call<RepairKeysAnswer>('POST repair/keys', {
				body: { character, action, item_id: itemId, reason: keyReason.trim() },
			});
			message = answer.message;
			keyReason = '';
			if (action === 'add') keyItemId = undefined;
		} catch (e) {
			error = errorText(e);
			return;
		} finally {
			busy = false;
		}
		await loadKeys(character);
	}

	async function removeItem() {
		if (!removeReady || busy || removeSlot === undefined || expectedItemId === undefined) return;
		if (!confirm(`Remove item #${expectedItemId} from slot ${removeSlot} of offline character #${character}?`)) return;
		busy = true;
		error = message = '';
		try {
			const answer = await api.call<RepairItemRemoveAnswer>('POST repair/item/remove', {
				body: {
					character,
					slot: removeSlot,
					expected_item_id: expectedItemId,
					reason: removeReason.trim(),
				},
			});
			message = answer.message;
			removeReason = '';
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
		}
	}

	async function addItem() {
		if (!addReady || busy || addItemId === undefined || addCharges === undefined) return;
		if (!confirm(`Add item #${addItemId} (charges ${addCharges}) to the first empty general slot of offline character #${character}?`)) return;
		busy = true;
		error = message = '';
		try {
			const answer = await api.call<RepairItemAddAnswer>('POST repair/item/add', {
				body: {
					character,
					item_id: addItemId,
					charges: addCharges,
					reason: addReason.trim(),
				},
			});
			message = answer.message;
			addReason = '';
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
	<h3>Keyring and offline inventory repairs for character #{character}</h3>
	<p>The character must be offline. Changes are refused while world reports the character in a zone or its online
		lease is live.</p>

	<div class="panel">
		<div class="row">
			<h4>Keyring</h4>
			<button type="button" disabled={busy || loadingKeys || !validChar} onclick={() => void loadKeys(character)}>
				Refresh keys
			</button>
		</div>
		{#if manage}
			<form class="row" onsubmit={(e) => { e.preventDefault(); if (keyItemId !== undefined) void changeKey('add', keyItemId); }}>
				<label>Item ID <input type="number" min="1" bind:value={keyItemId} disabled={busy} /></label>
				<label>Keyring reason <input bind:value={keyReason} disabled={busy} /></label>
				<button disabled={busy || !keyAddReady}>Add key</button>
			</form>
		{/if}
		<ul>
			{#each keys as k (k.id)}
				<li>
					#{k.item_id} {k.name || '(unknown item)'}
					{#if manage}
						<button type="button" disabled={busy || !keyReasonOk} onclick={() => void changeKey('remove', k.item_id)}>
							Remove #{k.item_id}
						</button>
					{/if}
				</li>
			{:else}
				<li>{loadingKeys ? 'Loading…' : 'No keyring entries.'}</li>
			{/each}
		</ul>
	</div>

	{#if !manage}
		<p>Player management permission is required to modify keys or inventory items.</p>
	{:else}
		<form class="panel" onsubmit={(e) => { e.preventDefault(); void removeItem(); }}>
			<h4>Remove inventory item</h4>
			<div class="row">
				<label>Slot <input type="number" min="0" max="32767" bind:value={removeSlot} disabled={busy} /></label>
				<label>Expected item ID <input type="number" min="1" bind:value={expectedItemId} disabled={busy} /></label>
				<label>Reason <input bind:value={removeReason} disabled={busy} /></label>
				<button disabled={busy || !removeReady}>Remove item</button>
			</div>
		</form>

		<form class="panel" onsubmit={(e) => { e.preventDefault(); void addItem(); }}>
			<h4>Add inventory item (first empty general slot)</h4>
			<div class="row">
				<label>Item ID <input type="number" min="1" bind:value={addItemId} disabled={busy} /></label>
				<label>Charges <input type="number" min="-1" max="32766" bind:value={addCharges} disabled={busy} /></label>
				<label>Reason <input bind:value={addReason} disabled={busy} /></label>
				<button disabled={busy || !addReady}>Add item</button>
			</div>
		</form>
	{/if}
</section>
