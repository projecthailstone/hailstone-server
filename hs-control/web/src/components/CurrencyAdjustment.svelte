<script lang="ts">
	import { onDestroy } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { ApiError } from '../lib/api';
	import { errorText } from '../lib/format';
	import { validCharacter } from '../lib/storage';
	import {
		adjustedBalance, requestId, sameAccount, validAdjustmentReason, validReceipt,
		type AdjustmentRequest, type BalanceAccount, type BalanceOperation,
	} from '../lib/currencyAdjustment';

	let { currency, item, refresh }: { currency: string; item: string; refresh: () => void } = $props();
	const manage = $derived(can('players.manage') && can('players.read') && can('content.read') && can('logs.read'));
	let search = $state('');
	let account = $state.raw<BalanceAccount | null>(null);
	let operation = $state<BalanceOperation>('add');
	let amount = $state('');
	let reason = $state('');
	let name = $state('');
	let error = $state('');
	let message = $state('');
	let busy = $state(false);
	let stale = $state(false);
	let uncertain = $state.raw<AdjustmentRequest | null>(null);
	let generation = 0;
	let section: HTMLElement;
	const after = $derived(account ? adjustedBalance(account.amount, operation, amount) : null);
	const ready = $derived(manage && account && !busy && !stale && after !== null &&
		name === account.name && validAdjustmentReason(reason));
	onDestroy(() => { generation++; });

	function clear() {
		generation++;
		account = null;
		error = message = name = reason = amount = '';
		operation = 'add';
		stale = false;
		uncertain = null;
	}

	export async function lookup(character = search.trim()) {
		if (busy || !manage || !validCharacter(character)) return;
		if (uncertain) {
			section.scrollIntoView({ block: 'nearest' });
			return;
		}
		clear();
		search = character;
		section.scrollIntoView({ block: 'nearest' });
		busy = true;
		const current = generation;
		try {
			const data = await api.call<BalanceAccount>('GET currency-account', { query: { currency, character } });
			if (current !== generation) return;
			if (!sameAccount(data, currency, item, character)) throw new Error('Character or token changed. Refresh the currency and try again.');
			account = data;
		} catch (e) {
			if (current === generation) error = errorText(e);
		} finally { busy = false; }
	}

	async function queue() {
		if (!ready || !account) return;
		if (!confirm('Queue currency #' + currency + ' for ' + name + ' (#' + account.character + '), changing ' + account.amount + ' to ' + after + ' at the next eligible zone entry?')) return;
		let request: string;
		try {
			request = requestId();
		} catch {
			error = 'This browser cannot create a unique request ID.';
			return;
		}
		await submit({ currency, character: account.character, item, name, expected: account.amount, operation,
			amount, reason: reason.trim(), request });
	}

	async function retry() {
		if (!uncertain || busy || !manage) return;
		if (!confirm('Retry the same adjustment for ' + uncertain.name + '? If the server already recorded it, this returns the existing receipt.')) return;
		await submit(uncertain);
	}

	async function submit(body: AdjustmentRequest) {
		const current = generation;
		busy = true;
		error = '';
		try {
			const result = await api.call<{ id: string; state: string }>('POST currency-adjustments', { body });
			if (current !== generation) return;
			if (!validReceipt(result)) throw new Error('Invalid adjustment receipt.');
			clear();
			message = 'Adjustment #' + result.id + (result.state === 'pending' ? ' queued.' : ' · ' + result.state);
			refresh();
		} catch (e) {
			if (current !== generation) return;
			stale = true;
			if (e instanceof ApiError && [400, 401, 403, 409].includes(e.status)) {
				uncertain = null;
				error = errorText(e) + ' Check adjustment history before retrying. Look up the balance again.';
			} else {
				// A lost reply may follow a successful commit. Reuse the entire original request.
				uncertain = body;
				error = 'Outcome unknown. ' + errorText(e) + ' Check history below. Retrying the same request cannot queue a second adjustment.';
			}
			refresh();
		} finally { busy = false; }
	}
</script>

<section class="panel" aria-label="Balance adjustment" bind:this={section}>
	<h2>Balance adjustment</h2>
	<p>Queued changes expire after 24 hours. Delivery requires currency_delivery enabled on all zone hosts, LeaseMode 2 and UnitMode 3. A new confirmed character lease can apply the adjustment even if login is interrupted.
		A changed name, token or balance invalidates the request. Only one pending adjustment is allowed per character and currency.</p>
	<form class="row" onsubmit={e => { e.preventDefault(); void lookup(); }}>
		<label>Adjustment character <input placeholder="Exact name or ID" disabled={busy || !!uncertain} bind:value={search} oninput={clear} /></label>
		<button disabled={busy || !!uncertain || !manage || !validCharacter(search.trim())}>Look up balance</button>
	</form>
	{#if error}<p role="alert" class="error">{error}</p>{/if}
	{#if message}<p role="status" class="notice">{message}</p>{/if}
	{#if uncertain}
		<div class="row">
			<button disabled={busy || !manage} onclick={retry}>Retry same request</button>
			<button disabled={busy} onclick={clear}>I checked history. Clear request</button>
		</div>
	{/if}
	{#if account}
		<h3>{account.name} (#{account.character}) · Currency #{currency} · Token #{item}</h3>
		<form class="form" onsubmit={e => { e.preventDefault(); void queue(); }}>
			<div class="row">
				<label>Balance operation
					<select bind:value={operation} disabled={busy || stale}>
						<option value="add">Add</option><option value="subtract">Subtract</option><option value="set">Set</option>
					</select>
				</label>
				<label>Amount <input inputmode="numeric" bind:value={amount} disabled={busy || stale} /></label>
				<span>Before · {account.amount} → After · {after ?? '—'}</span>
			</div>
			{#if amount && after === null}<p class="error">Enter whole units that change the balance and keep it between 0 and 4294967295.</p>{/if}
			<label>Reason <input bind:value={reason} disabled={busy || stale} /></label>
			<p class="muted">Use 8–240 UTF-8 bytes without control characters. Type {account.name} exactly to confirm.</p>
			<label>Confirm character name <input autocomplete="off" bind:value={name} disabled={busy || stale} /></label>
			<button disabled={!ready}>Apply adjustment</button>
		</form>
	{/if}
</section>
