<script lang="ts">
	import { onDestroy, onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import type { StartupConfig, WebhookInventory, WebhookRow } from '../lib/api-types';
	import { startupFields, validWebhookName, validWebhookUrl, webhookFields } from '../lib/configuration';
	import { validCrashWebhookUrl } from '../lib/crashWebhook';
	import { errorText } from '../lib/format';

	const read = $derived(can('admins.manage') && can('logs.read'));
	let config = $state<StartupConfig | null>(null);
	let inventory = $state<WebhookInventory | null>(null);
	let loadingConfig = $state(false);
	let loadingInventory = $state(false);
	let webhookBusy = $state(false);
	let webhookMessage = $state('');
	let newWebhookName = $state('');
	let newWebhookUrl = $state('');
	let webhookNames = $state<Record<string, string>>({});
	let webhookUrlUpdates = $state<Record<string, string>>({});
	let clearWebhookUrls = $state<Record<string, boolean>>({});
	let previews = $state<string[]>([]);
	let notice = $state('');
	let crashWebhookUrl = $state('');
	let crashWebhookBusy = $state(false);
	let crashWebhookMessage = $state('');
	let selection = 0;

	// Match utils/control/crash_alerts.py. Keep only the redacted text in component state.
	function crashMessage(line: string, now: number) {
		// Python accepts only JSON integer tokens for pid/time/signal. Reject decimal
		// and exponent tokens consistently even in browsers without reviver source data.
		const numberText = line.replace(/"(?:\\.|[^"\\])*"/g, '');
		if (/(?:^|[^0-9])(?:0|[1-9][0-9]*)\.[0-9]+(?:[eE][+-]?[0-9]+)?|(?:^|[^0-9])(?:0|[1-9][0-9]*)[eE][+-]?[0-9]+/.test(numberText)) return;
		const row = JSON.parse(line);
		if (!row || typeof row !== 'object' || Array.isArray(row)) return;
		const { pid, time, signal, thread_kind } = row;
		if (!Number.isInteger(pid) || pid < 1 || pid > 0xffffffff ||
			!Number.isInteger(time) || time < 0 || time > now ||
			!Number.isInteger(signal) || signal < 1 || signal > 127) return;
		const thread = ['zone', 'host', 'network', 'job', 'db'].includes(thread_kind) ? thread_kind : 'unknown';
		return `Hailstone zone process crashed <t:${time}:F> (signal ${signal}, ${thread} thread).`;
	}

	function clearPreview() {
		selection++;
		previews = [];
		notice = '';
	}

	async function preview(input: HTMLInputElement) {
		clearPreview();
		const current = selection;
		const file = input.files?.length === 1 ? input.files[0] : null;
		input.value = '';
		if (!read || !file) return;
		if (!file.name.endsWith('.rec') || file.size > 65536) {
			notice = 'Choose one .rec file up to 64 KiB.';
			return;
		}
		notice = 'Reading local file…';
		try {
			const bytes = new Uint8Array(await file.arrayBuffer());
			if (current !== selection || !read) return;
			const now = Math.floor(Date.now() / 1000);
			const decoder = new TextDecoder('utf-8', { fatal: true });
			const messages: string[] = [];
			for (let start = 0; start < bytes.length;) {
				const end = bytes.indexOf(10, start);
				if (end < 0) break;
				const line = bytes.subarray(start, end);
				start = end + 1;
				if (line.length >= 4096) continue; // The terminating newline counts toward the limit.
				try {
					const message = crashMessage(decoder.decode(line), now);
					if (message) messages.push(message);
				} catch { /* Skip malformed records without exposing their contents. */ }
			}
			previews = messages;
			notice = messages.length ? '' : 'No valid complete crash records found.';
		} catch {
			if (current === selection) notice = 'Unable to read this file.';
		}
	}

	onDestroy(clearPreview);

	async function loadConfig() {
		if (!read || loadingConfig) return;
		loadingConfig = true;
		try {
			config = await api.call<StartupConfig>('GET configuration');
		} catch {
			config = null;
		} finally { loadingConfig = false; }
	}

	async function loadInventory() {
		if (!read || loadingInventory) return;
		loadingInventory = true;
		try {
			inventory = await api.call<WebhookInventory>('GET webhooks');
			webhookNames = Object.fromEntries(inventory.rows.map(row => [row.id, row.name]));
		} catch {
			inventory = null;
		} finally { loadingInventory = false; }
	}

	async function addWebhook(event: SubmitEvent) {
		event.preventDefault();
		if (webhookBusy || !validWebhookName(newWebhookName) || !validWebhookUrl(newWebhookUrl)) return;
		webhookBusy = true;
		webhookMessage = '';
		try {
			await api.call('POST webhooks', { body: { name: newWebhookName, url: newWebhookUrl } });
			newWebhookName = '';
			newWebhookUrl = '';
			webhookMessage = 'Webhook added. No delivery was attempted.';
			await loadInventory();
		} catch (e) {
			webhookMessage = errorText(e);
		} finally { webhookBusy = false; }
	}

	async function saveWebhook(row: WebhookRow) {
		const name = webhookNames[row.id] ?? row.name;
		const replacement = webhookUrlUpdates[row.id] ?? '';
		const clear = clearWebhookUrls[row.id] === true;
		if (webhookBusy || !validWebhookName(name) || (!clear && replacement && !validWebhookUrl(replacement))) return;
		const body: { expected: { name: string; fingerprint: string; deleted: boolean }; name: string; url?: string } = {
			expected: { name: row.name, fingerprint: row.fingerprint, deleted: row.deleted }, name,
		};
		if (clear) body.url = '';
		else if (replacement) body.url = replacement;
		webhookBusy = true;
		webhookMessage = '';
		try {
			await api.call('PUT webhooks/{id}', { params: { id: row.id }, body });
			webhookUrlUpdates[row.id] = '';
			clearWebhookUrls[row.id] = false;
			webhookMessage = `Webhook ${row.id} saved. Use Server reloads → Logs to apply the change to running processes.`;
			await loadInventory();
		} catch (e) {
			webhookMessage = errorText(e);
			if (e && typeof e === 'object' && 'status' in e && e.status === 409) {
				webhookUrlUpdates[row.id] = '';
				clearWebhookUrls[row.id] = false;
				await loadInventory();
			}
		} finally { webhookBusy = false; }
	}

	async function deleteWebhook(row: WebhookRow) {
		if (webhookBusy || row.categories.length || row.events.length || !window.confirm(`Delete unreferenced webhook ${row.name || '(unnamed)'} (${row.id})?`)) return;
		webhookBusy = true;
		webhookMessage = '';
		try {
			await api.call('DELETE webhooks/{id}', {
				params: { id: row.id },
				body: { expected: { name: row.name, fingerprint: row.fingerprint, deleted: row.deleted } },
			});
			webhookMessage = `Webhook ${row.id} deleted.`;
			await loadInventory();
		} catch (e) {
			webhookMessage = errorText(e);
			if (e && typeof e === 'object' && 'status' in e && e.status === 409) await loadInventory();
		} finally { webhookBusy = false; }
	}

	async function saveCrashWebhook(event: SubmitEvent) {
		event.preventDefault();
		if (crashWebhookBusy || !validCrashWebhookUrl(crashWebhookUrl)) return;
		crashWebhookBusy = true;
		crashWebhookMessage = '';
		try {
			await api.call('PUT configuration/crash-webhook', { body: { url: crashWebhookUrl } });
			crashWebhookMessage = 'Crash alert destination saved.';
		} catch (e) {
			crashWebhookMessage = errorText(e);
		} finally {
			crashWebhookUrl = '';
			await loadConfig();
			crashWebhookBusy = false;
		}
	}

	async function clearCrashWebhook() {
		if (crashWebhookBusy) return;
		crashWebhookBusy = true;
		crashWebhookMessage = '';
		try {
			await api.call('DELETE configuration/crash-webhook');
			crashWebhookMessage = 'Crash alert destination cleared.';
		} catch (e) {
			crashWebhookMessage = errorText(e);
		} finally {
			await loadConfig();
			crashWebhookBusy = false;
		}
	}

	onMount(() => {
		void loadConfig();
		void loadInventory();
	});
</script>

<h1>Configuration</h1>
{#if !read}
	<p>Administrator management and log access required.</p>
{:else}
	<section class="panel" aria-label="Startup configuration">
		<h2>Startup configuration</h2>
		<p>Read-only settings captured when HS Control started. Running processes may have different settings.</p>
		{#if loadingConfig}
			<p role="status">Loading settings…</p>
		{:else if config}
			<dl>
				{#each startupFields(config) as [label, value]}
					<div><dt>{label}</dt><dd>{value}</dd></div>
				{/each}
			</dl>
		{:else}
			<p class="error" role="alert">Startup configuration unavailable.</p>
			<button onclick={loadConfig}>Retry configuration</button>
		{/if}
	</section>
	<section class="panel" aria-label="Webhook inventory">
		<div class="row">
			<h2 class="grow">Webhook inventory</h2>
			<button disabled={loadingInventory} onclick={loadInventory}>Refresh inventory</button>
		</div>
		<p>Log category and player event IDs include disabled routes. Configured means a destination is stored.
			This view does not contact destinations or check delivery.</p>
		<p class="muted">Webhook URLs remain hidden. Updates compare the current name and fingerprint. Replacing or clearing a URL is explicit; a blank replacement field keeps the current URL. Delete is blocked while a log category or player event refers to the webhook. Crash alert destination management is separate from this inventory; see Zone crash alerts below.</p>
		<form class="row" onsubmit={addWebhook}>
			<label>New webhook name <input bind:value={newWebhookName} maxlength="100" disabled={webhookBusy} /></label>
			<label>Discord webhook URL <input type="password" autocomplete="off" spellcheck="false" bind:value={newWebhookUrl} disabled={webhookBusy} /></label>
			<button disabled={webhookBusy || !validWebhookName(newWebhookName) || !validWebhookUrl(newWebhookUrl)}>Add webhook</button>
		</form>
		{#if webhookMessage}<p role="status">{webhookMessage}</p>{/if}
		{#if loadingInventory}
			<p role="status">Loading inventory…</p>
		{:else if inventory}
			<div class="results">
				<table>
					<thead><tr><th>ID</th><th>Name</th><th>Destination</th><th>Record</th><th>Range</th><th>Log category IDs</th><th>Player event IDs</th><th>Replace or clear destination</th><th>Actions</th></tr></thead>
					<tbody>
						{#each inventory.rows as hook (hook.id)}
							{@const fields = webhookFields(hook)}
							<tr>
								<td>{fields.id}</td>
									<td><input aria-label={`Webhook name ${hook.id}`} bind:value={webhookNames[hook.id]} maxlength="100" disabled={webhookBusy || hook.missing || hook.deleted} /></td>
								<td>{fields.destination}</td>
								<td class:warn={hook.missing || hook.deleted}>{fields.record}</td>
								<td class:warn={!hook.inRange}>{fields.range}</td>
								<td>{fields.categories}</td><td>{fields.events}</td>
								<td>
									<input aria-label={`Replacement Discord webhook URL ${hook.id}`} type="password" autocomplete="off" spellcheck="false" placeholder="Blank keeps current URL" bind:value={webhookUrlUpdates[hook.id]} disabled={webhookBusy || hook.missing || hook.deleted} />
									<label><input type="checkbox" bind:checked={clearWebhookUrls[hook.id]} disabled={webhookBusy || hook.missing || hook.deleted} /> Clear URL</label>
								</td>
								<td><button disabled={webhookBusy || hook.missing || hook.deleted || !validWebhookName(webhookNames[hook.id] ?? hook.name) || (!!webhookUrlUpdates[hook.id] && !validWebhookUrl(webhookUrlUpdates[hook.id]))} onclick={() => saveWebhook(hook)}>Save</button>
									<button disabled={webhookBusy || hook.missing || !!hook.categories.length || !!hook.events.length} title={hook.categories.length || hook.events.length ? 'Reassign all references before deleting.' : 'Delete unreferenced webhook'} onclick={() => deleteWebhook(hook)}>Delete</button></td>
							</tr>
						{:else}
							<tr><td colspan="9">No webhooks or references found.</td></tr>
						{/each}
					</tbody>
				</table>
			</div>
		{:else}
			<p class="error" role="alert">Inventory unavailable. Refresh to try again.</p>
		{/if}
	</section>
	<section class="panel" aria-label="Crash alert preview">
		<h2>Crash alert preview</h2>
		<p>Preview redacted messages locally. No files are uploaded or alerts sent.
			This preview ignores activation time and delivery receipts, so it may include older or previously delivered alerts.</p>
		<p class="muted">Choose a .rec file up to 64 KiB. Only valid records ending in a newline and at most 4,096 bytes are shown.</p>
		<div class="row">
			<label>Local crash record <input type="file" accept=".rec" onchange={e => preview(e.currentTarget)} /></label>
			<button disabled={!notice && !previews.length} onclick={clearPreview}>Clear preview</button>
		</div>
		{#if notice}<p role="status">{notice}</p>{/if}
		{#if previews.length}
			<ol>{#each previews as message}<li>{message}</li>{/each}</ol>
		{/if}
	</section>
	<section class="panel" aria-label="Crash alert destination">
		<h2>Crash alert destination</h2>
		<p>The URL is stored in the configured private file. It is never returned to the browser or written to the audit log. Delivery still requires the local crash-alert poller.</p>
		<p role="status">{!config ? 'Destination status unavailable.' : !config.crashWebhookManagementEnabled ? 'Destination management is disabled. It is unsupported on Windows; elsewhere, configure control.crash_alert_destination_file locally.' : config.crashWebhookConfigured ? 'A usable destination is configured.' : 'No usable destination is configured.'}</p>
		<form class="row" onsubmit={saveCrashWebhook}>
			<label>Discord webhook URL <input type="password" autocomplete="off" spellcheck="false" bind:value={crashWebhookUrl} disabled={crashWebhookBusy} /></label>
			<button disabled={crashWebhookBusy || !config?.crashWebhookManagementEnabled || !validCrashWebhookUrl(crashWebhookUrl)}>Save destination</button>
			<button type="button" disabled={crashWebhookBusy || !config?.crashWebhookManagementEnabled} onclick={clearCrashWebhook}>Clear destination</button>
		</form>
		{#if crashWebhookMessage}<p role="status">{crashWebhookMessage}</p>{/if}
		<p class="muted">The destination file path must be configured in hailstorm.json. Keep its parent directory owned by the HS Control user with mode 0700.</p>
	</section>
{/if}

<style>
	h2 { margin-top: 0; }
	dl { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(100%, 14rem), 1fr)); gap: 1rem; }
	dt { color: var(--muted); }
	dd { margin: .25rem 0 0; font-weight: 600; }
	.results { overflow-x: auto; }
</style>
