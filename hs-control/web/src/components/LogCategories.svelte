<script lang="ts">
	import { ApiError } from '../lib/api';
	import { api, can } from '../lib/state.svelte';
	import { validReason } from '../lib/definitions';
	import { errorText } from '../lib/format';
import { levels, outputs, levelLabel, logChange, validLogChange, webhookLabel } from '../lib/logSettings';
import type { LogCategory, ReloadOptions, WebhookInventory, WebhookRow } from '../lib/api-types';

	const manage = $derived(can('logs.read') && can('cluster.manage'));
	let categories = $state<LogCategory[] | null>(null);
	let webhooks = $state<WebhookRow[]>([]);
	let original = $state<LogCategory | null>(null);
	let edited = $state<LogCategory | null>(null);
	let filter = $state('');
	let reason = $state('');
	let busy = $state(false);
	let error = $state('');
	let message = $state('');
	const matches = $derived(categories?.filter(row => row.log_category_description.toLowerCase().includes(filter.trim().toLowerCase())));
	const ready = $derived(manage && !busy && original && edited && validLogChange(original, edited, webhooks) && validReason(reason));

	async function load() {
		if (busy) return;
		busy = true;
		error = '';
		try {
			const [settings, inventory] = await Promise.all([
				api.call<{ rows: LogCategory[] }>('GET log-settings'),
				api.call<WebhookInventory>('GET webhooks'),
			]);
			categories = settings.rows;
			webhooks = inventory.rows;
		} catch (e) {
			categories = null;
			webhooks = [];
			error = errorText(e);
		} finally {
			busy = false;
		}
	}

	function select(category: LogCategory | null) {
		reason = message = error = '';
		original = category;
		edited = category ? { ...category } : null;
	}

	async function save() {
		if (!ready || !original || !edited) return;
		const body = logChange(original, edited, reason, webhooks);
		const changes = outputs.filter(({ field }) => body.row[field] !== body.before[field])
			.map(({ field, label }) => label + ' → ' + levelLabel(body.row[field]));
		if (body.row.discord_webhook_id !== body.before.discord_webhook_id)
			changes.push('Discord webhook → ' + webhookLabel(body.row.discord_webhook_id, webhooks));
		if (!confirm('Save logging for ' + original.log_category_description + ' and request a Logs reload?\n' + changes.join('\n'))) return;
		busy = true;
		error = message = '';
		let saved = false;
		let reloadError = '';
		try {
			await api.call<{ message: string }>('POST log-settings', { body });
			saved = true;
			select(null);
			if (!can('cluster.read')) {
				message = 'Settings saved. Ask a cluster operator to apply the Logs reload.';
			} else {
				const reloads = await api.call<ReloadOptions>('GET reloads');
				const logs = reloads.types.find(type => type.name === 'Logs');
				if (!reloads.available || !logs) {
					message = 'Settings saved. World is unavailable; request a Logs reload when it reconnects.';
				} else {
					const result = await api.call<{ message: string }>('POST reloads', {
						body: { id: logs.id, reason: body.reason },
					});
					message = 'Settings saved. ' + result.message;
				}
			}
		} catch (e) {
			if (!saved) {
				error = errorText(e);
				return;
			}
			reloadError = errorText(e);
			const unknown = !(e instanceof ApiError) || e.status === 0 || e.status >= 500;
			message = unknown
				? 'Settings saved. The Logs reload may have been dispatched; check Cluster before retrying.'
				: 'Settings saved, but World did not accept the Logs reload.';
		} finally {
			busy = false;
		}
		await load();
		if (reloadError) error = 'Logs reload: ' + reloadError;
	}
</script>

<details class="panel" ontoggle={(e) => { if (e.currentTarget.open && !categories) void load(); }}>
	<summary>Log categories</summary>
	<p>Detail can generate high log volume. Changes are audited. To apply them, request Logs under
		{#if can('cluster.read')}<a href="#/cluster">Cluster → Server reloads</a>{:else}Cluster → Server reloads{/if}.</p>
	{#if error}<p role="alert" class="error">{error}</p>{/if}
	{#if message}<p role="status" class="notice">{message}</p>{/if}
	{#if original && edited && manage}
		<h2>{original.log_category_description} (#{original.log_category_id})</h2>
		<form class="row" onsubmit={(e) => { e.preventDefault(); void save(); }}>
			{#each outputs as output}
				<label>{output.label}
					<select aria-label={output.label} disabled={busy} bind:value={edited[output.field]}>
						{#each Object.entries(levels) as [value, text]}<option {value}>{text}</option>{/each}
						{#if original[output.field] === '3'}<option value="3">{levelLabel('3')}</option>{/if}
					</select>
				</label>
			{/each}
			<label>Discord webhook
				<select aria-label="Discord webhook" disabled={busy} bind:value={edited.discord_webhook_id}>
					<option value="0">None</option>
					{#each webhooks as hook (hook.id)}
						<option value={hook.id} disabled={hook.missing || !hook.inRange || hook.deleted || !hook.configured}>
							{webhookLabel(hook.id, webhooks)}
						</option>
					{/each}
				</select>
			</label>
			{#if edited.log_to_discord !== '0' && edited.discord_webhook_id === '0'}
				<p role="alert" class="error">Choose a configured webhook before enabling Discord logging.</p>
			{/if}
			<label>Reason <input bind:value={reason} disabled={busy} placeholder="1–200 bytes" /></label>
			<button disabled={!ready}>Save category</button>
			<button type="button" disabled={busy} onclick={() => select(null)}>Close editor</button>
		</form>
	{:else}
		<div class="row">
			<label>Category name <input type="search" bind:value={filter} /></label>
			<button disabled={busy} onclick={() => { message = ''; void load(); }}>Refresh categories</button>
		</div>
		{#if busy}
			<p>Loading categories…</p>
		{:else if matches}
			<table>
				<thead><tr><th>Category</th>{#each outputs as output}<th>{output.label}</th>{/each}<th>Discord webhook</th>{#if manage}<th>Action</th>{/if}</tr></thead>
				<tbody>
					{#each matches as row (row.log_category_id)}
						<tr>
							<td>{row.log_category_description} (#{row.log_category_id})</td>
							{#each outputs as output}<td>{levelLabel(row[output.field])}</td>{/each}
							<td>{webhookLabel(row.discord_webhook_id, webhooks)}</td>
							{#if manage}<td><button onclick={() => select(row)}>Edit category</button></td>{/if}
						</tr>
					{:else}
						<tr><td colspan={manage ? 7 : 6}>No matching categories.</td></tr>
					{/each}
				</tbody>
			</table>
		{/if}
	{/if}
</details>
