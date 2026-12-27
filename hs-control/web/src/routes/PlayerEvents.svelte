<script lang="ts">
	import { playerEventDetails } from '../lib/playerEventDetails';
	import { onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { validReason } from '../lib/definitions';
	import ServerReloads from '../components/ServerReloads.svelte';
	import { filterEventSettings, retentionChoices, emptyFilters, eventChange, eventIds, eventQuery, eventTime, shorterRetention, validRetention, validEventWebhook, eventSettingsChanged, discordWarning, eventWebhookConfirmation } from '../lib/playerEvents';
	import type { DefinitionPage, EventSetting, PlayerEvent, WebhookInventory, WebhookRow } from '../lib/api-types';
	import { webhookLabel, validDestination } from '../lib/logSettings';
	import { etlDestination, eventRefreshPause, refreshIntervals, type EtlRoutes } from '../lib/playerEvents';

	type EventDetail = PlayerEvent & { account_id: string; x: string; y: string; z: string; heading: string;
		payload: unknown; payload_error?: string; truncated: boolean };
	const inspect = $derived(can('events.inspect'));
	let expanded = $state('');
	let detail = $state<EventDetail | null>(null);
	let detailError = $state('');
	let raw = $state(false);
	let detailRequest = 0;
	function closeDetail() {
		++detailRequest;
		expanded = detailError = '';
		detail = null;
		raw = false;
	}
	async function openDetail(id: string) {
		const wasOpen = expanded === id;
		closeDetail();
		if (wasOpen || !inspect) return;
		expanded = id;
		const request = detailRequest;
		try {
			const result = await api.call<EventDetail>('GET player-events/{id}', { params: { id } });
			if (request === detailRequest && !disposed && inspect) detail = result;
		} catch (e) {
			if (request === detailRequest && !disposed) detailError = errorText(e);
		}
	}
	const manage = $derived(can('cluster.manage') && can('logs.read'));
	let settingsFilter = $state('');
	let settings = $state(false);
	let filters = $state({ ...emptyFilters });
	let applied = $state({ ...emptyFilters });
	let events = $state<DefinitionPage<PlayerEvent>>({ rows: [], more: false });
	let offset = $state(0);
	let rows = $state<EventSetting[]>([]);
	let selected = $state<EventSetting | null>(null);
	let enabled = $state(false);
	let routes = $state<EtlRoutes>();
	let etl = $state(false);
	let webhookId = $state('0');
	let webhooks = $state<WebhookRow[]>([]);
	let webhookNames = $state(false);
	function routeLabel(id: string) {
		return webhookNames || id === '0' ? webhookLabel(id, webhooks) : 'Webhook #' + id;
	}
	const destination = $derived(selected ? etlDestination(routes, selected.id) : '');
	const routingChanged = $derived(!!destination && etl !== (selected?.etl_enabled === '1'));
	const pauseWarning = 'Disabling ETL pauses retention cleanup of existing detail table rows until ETL is enabled again.';
	let days = $state<number | undefined>();
	let reason = $state('');
	let error = $state('');
	let message = $state('');
	let busy = $state(false);
	let auto = $state(false);
	let interval = $state(5000);
	let visible = $state(false);
	let disposed = false;
	let polling = false;
	let types = $state<Pick<EventSetting, 'id' | 'event_name'>[]>();
	let typeError = $state('');
	const pause = $derived(eventRefreshPause(filters, applied, offset, error || typeError));
	const shortened = $derived(selected && shorterRetention(selected, days));
	const changed = $derived(selected && eventSettingsChanged(selected, enabled, days, routingChanged, webhookId));
	const ready = $derived(manage && !busy && changed && selected && validEventWebhook(selected, webhookId, webhooks) && validRetention(days) && validReason(reason));

	async function loadTypes() {
		if (busy || settings || disposed) return;
		busy = true;
		typeError = '';
		try {
			const result = await api.call<DefinitionPage<EventSetting>>('GET player-events', { query: { action: 'settings' } });
			if (!disposed) types = result.rows.map(({ id, event_name }) => ({ id, event_name }));
		} catch (e) {
			if (!disposed) typeError = errorText(e);
		} finally {
			busy = false;
		}
	}

	async function load(showSettings: boolean, start = 0, criteria = applied) {
		if (busy || disposed) return;
		closeDetail();
		settings = showSettings;
		busy = true;
		error = typeError = '';
		try {
			if (settings) {
				rows = [];
				routes = undefined;
				types = undefined;
				const result = await api.call<DefinitionPage<EventSetting> & { etlRoutes?: EtlRoutes }>('GET player-events', { query: { action: 'settings' } });
				rows = result.rows;
				types = rows.map(({ id, event_name }) => ({ id, event_name }));
				routes = result.etlRoutes;
				webhooks = [];
				webhookNames = false;
				if (can('admins.manage') && can('logs.read')) {
					try {
						webhooks = (await api.call<WebhookInventory>('GET webhooks')).rows;
						webhookNames = true;
					} catch (e) {
						typeError = errorText(e);
					}
				}
			} else {
				const query = eventQuery(criteria, start);
				events = await api.call<DefinitionPage<PlayerEvent>>('GET player-events', { query });
				applied = { ...criteria };
				offset = start;
			}
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
		}
	}

	onMount(() => {
		const visibility = () => { visible = !document.hidden; };
		visibility();
		document.addEventListener('visibilitychange', visibility);
		void load(false);
		return () => {
			disposed = true;
			document.removeEventListener('visibilitychange', visibility);
		};
	});

	// Let a manual search or navigation supersede a pending background read.
	// A slow response must never push an old page back into view.
	$effect(() => {
		if (!auto || settings || busy || !visible || pause || expanded) return;
		const delay = interval;
		const criteria = { ...applied };
		let current = true;
		let timer = window.setTimeout(refresh, delay);
		async function refresh() {
			if (!current || disposed) return;
			if (polling || document.hidden) {
				timer = window.setTimeout(refresh, delay);
				return;
			}
			polling = true;
			try {
				const query = eventQuery(criteria, 0);
				const result = await api.call<DefinitionPage<PlayerEvent>>('GET player-events', { query });
				if (current && !disposed && !document.hidden) events = result;
			} catch (e) {
				if (current && !disposed) error = errorText(e);
				return;
			} finally {
				polling = false;
			}
			if (current && !disposed) timer = window.setTimeout(refresh, delay);
		}
		return () => { current = false; window.clearTimeout(timer); };
	});

	function edit(row: EventSetting) {
		message = error = reason = '';
		selected = row;
		enabled = row.event_enabled === '1';
		etl = row.etl_enabled === '1';
		webhookId = row.discord_webhook_id;
		days = Number(row.retention_days);
	}

	async function save() {
		if (!ready || !selected || !validRetention(days)) return;
		const warning = shortened ? ' Shortening retention may permanently delete older records during cleanup.' : '';
		const routing = routingChanged ? (etl ? ' Enable ETL for ' : ' Disable ETL for ') + destination + '.' + (etl ? '' : ' ' + pauseWarning) : '';
		if (!confirm('Save collection settings for ' + selected.event_name + ' (#' + selected.id + ')?' + warning + routing + eventWebhookConfirmation(selected, webhookId, webhooks))) return;
		busy = true;
		error = message = '';
		try {
			const body = eventChange(selected, enabled, days, reason, routes, routingChanged ? etl : undefined, webhookId);
			message = (await api.call<{ message: string }>('POST player-events', { body })).message;
			selected = null;
			reason = '';
		} catch (e) {
			error = errorText(e);
			return;
		} finally {
			busy = false;
		}
		await load(true);
	}
</script>

<a href="#/logs">Process logs</a>
<h1>Player event logs</h1>
<div class="row">
	<button aria-pressed={!settings} disabled={busy || !!selected} onclick={() => { message = ''; filters = { ...applied }; void load(false, offset); }}>Events</button>
	<button aria-pressed={settings} disabled={busy || !!selected} onclick={() => { message = ''; void load(true); }}>Event settings</button>
</div>
{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p class="notice" role="status">{message}</p>{/if}
{#if settings}
	<p>Changes are audited. To apply them, request <strong>Logs</strong> under
		{#if can('cluster.read')}<a href="#/cluster">Cluster → Server reloads</a>{:else}Cluster → Server reloads{/if}.
		Logs reload refreshes cached event settings and re-reads webhook destinations in World, Zone, UCS and QueryServ. Deleted webhook cache entries can remain until restart. UCS and QueryServ do not report completion. Verify collection and Discord delivery after dispatch.</p>
	<p>{discordWarning} Delivery requires a Discord formatter for the event. Select None (0 or NULL in the database) to remove a route.</p>
	{#if !busy && !webhookNames}<p>Webhook names are unavailable. Existing routes are shown by ID.</p>{/if}
	{#if typeError}<p role="alert" class="error">{typeError}</p>{/if}
	<p>ETL routes future event details to a dedicated table after the Logs reload. It does not backfill history or turn on event collection.</p>
	{#if selected && manage}
		<form class="panel" onsubmit={(e) => { e.preventDefault(); void save(); }}>
			<h2>{selected.event_name} (#{selected.id})</h2>
			{#if destination}
				<label><input id="event-etl" type="checkbox" disabled={busy} bind:checked={etl} /> Enable ETL</label>
				<p>Detail table <code>{destination}</code></p>
				{#if routingChanged && !etl}<p class="notice" role="alert">{pauseWarning}</p>{/if}
			{:else}
				<p>ETL is read-only. The server supplied no supported route for this event.</p>
			{/if}
			<div class="row">
				<label><input id="event-enabled" type="checkbox" disabled={busy} bind:checked={enabled} /> Collect events</label>
				<label>Retention days (0 keeps indefinitely)
					<input id="event-retention" type="number" min="0" max="3650" required disabled={busy} bind:value={days} />
				</label>
				<label>Discord webhook
					<select aria-label="Discord webhook" disabled={busy} bind:value={webhookId}>
						<option value="0">None</option>
						{#if selected.discord_webhook_id !== '0' && !validDestination(selected.discord_webhook_id, webhooks)}
							<option value={selected.discord_webhook_id}>{routeLabel(selected.discord_webhook_id)}</option>
						{/if}
						{#each webhooks.filter(hook => validDestination(hook.id, webhooks)) as hook (hook.id)}
							<option value={hook.id}>{routeLabel(hook.id)}</option>
						{/each}
					</select>
				</label>
				<label>Reason (1–200 bytes) <input id="event-reason" disabled={busy} bind:value={reason} /></label>
			</div>
			<div class="row" role="group" aria-label="Retention presets">
				{#each retentionChoices as period}
					<button type="button" disabled={busy} aria-pressed={days === period} onclick={() => { days = period; }}>
						{period ? period + ' days' : 'No expiration'}
					</button>
				{/each}
			</div>
			{#if shortened}
				<p class="notice" role="alert">Shortening retention may permanently delete older records during cleanup.</p>
			{/if}
			<button class="primary" disabled={!ready}>Save settings</button>
			<button type="button" disabled={busy} onclick={() => { selected = null; error = reason = ''; }}>Close editor</button>
		</form>
	{:else}
		{#if message && manage && can('cluster.read')}<ServerReloads logsOnly />{/if}
		<label>Name or event ID <input type="search" bind:value={settingsFilter} placeholder="Filter settings" /></label>
		<table>
			<thead><tr><th>ID</th><th>Event</th><th>Collection</th><th>Retention</th><th>ETL</th><th>Discord webhook</th>{#if routes}<th>Detail table</th>{/if}{#if manage}<th>Action</th>{/if}</tr></thead>
			<tbody>
				{#each filterEventSettings(rows, settingsFilter) as row (row.id)}
					{@const table = etlDestination(routes, row.id)}
					<tr>
						<td>{row.id}</td><td>{row.event_name}</td><td>{row.event_enabled === '1' ? 'Enabled' : 'Disabled'}</td>
						<td>{row.retention_days === '0' ? 'No expiration' : row.retention_days + ' days'}</td>
						<td>{row.etl_enabled === '1' ? 'Enabled' : 'Disabled'}</td>
						<td>{routeLabel(row.discord_webhook_id)}</td>
						{#if routes}<td>{#if table}<code>{table}</code>{:else}—{/if}</td>{/if}
						{#if manage}<td><button disabled={busy} onclick={() => edit(row)}>Edit #{row.id}</button></td>{/if}
					</tr>
				{:else}
					<tr><td colspan={6 + Number(manage) + Number(!!routes)}>{busy ? 'Loading…' : rows.length ? 'No matching settings.' : 'No settings available.'}</td></tr>
				{/each}
			</tbody>
		</table>
	{/if}
{:else}
	<form class="row panel" onsubmit={(e) => { e.preventDefault(); void load(false, 0, { ...filters }); }}>
		<label>Character name <input id="event-character-name" type="search" bind:value={filters.character_name} disabled={busy} /></label>
		<label>Event name <input id="event-q" type="search" bind:value={filters.q} disabled={busy} /></label>
		{#each Object.entries(eventIds) as [key, label]}
			<label>{label} <input id={'event-' + key} size="10" inputmode="numeric" pattern="[0-9]+" list={key === 'event_type_id' ? 'event-types' : undefined} bind:value={filters[key as keyof typeof eventIds]} disabled={busy} /></label>
			{#if key === 'event_type_id'}
				<datalist id="event-types">
					{#each types ?? [] as type (type.id)}
						<option value={type.id} label={type.event_name}></option>
					{/each}
				</datalist>
				{#if !types?.length}
					<button type="button" disabled={busy} onclick={loadTypes}>Load event types</button>
					{#if types}<span>No event types available.</span>{/if}
				{/if}
			{/if}
		{/each}
		<label>From (UTC) <input id="event-from" type="datetime-local" step="1" bind:value={filters.from} disabled={busy} /></label>
		<label>To (UTC) <input id="event-to" type="datetime-local" step="1" bind:value={filters.to} disabled={busy} /></label>
		<button disabled={busy}>Search events</button>
		<button type="button" disabled={busy} onclick={() => { filters = { ...emptyFilters }; void load(false, 0, emptyFilters); }}>Reset filters</button>
	</form>
	{#if typeError}<p role="alert" class="error">{typeError}</p>{/if}
	<div class="row">
		<label><input id="event-auto" type="checkbox" bind:checked={auto} /> Auto refresh</label>
		<label>Refresh interval
			<select id="event-interval" bind:value={interval}>
				{#each refreshIntervals as ms}
					<option value={ms}>{ms === 60000 ? '1 minute' : ms === 1000 ? '1 second' : ms / 1000 + ' seconds'}</option>
				{/each}
			</select>
		</label>
		{#if auto && pause}<span role="status">Auto refresh paused. {pause}</span>{/if}
	</div>
	<p>Newest first. {#if inspect}Open details to inspect an event. Reads are audited.{:else}Only event metadata is shown.{/if}</p>
	<table>
		<thead><tr><th>ID</th><th>Time (UTC)</th><th>Character ID</th><th>Event</th><th>Zone ID</th><th>Instance ID</th>{#if inspect}<th>Details</th>{/if}</tr></thead>
		<tbody>
			{#each events.rows as e (e.id)}
				<tr>
					<td>{e.id}</td><td>{eventTime(e.created_at)}</td>
					<td>{e.character_id}</td><td>{e.event_type_name} (#{e.event_type_id})</td><td>{e.zone_id}</td><td>{e.instance_id}</td>
					{#if inspect}<td><button aria-expanded={expanded === e.id} aria-label={'Details for event ' + e.id} onclick={() => openDetail(e.id)}>{expanded === e.id ? 'Close' : 'View'}</button></td>{/if}
				</tr>
				{#if inspect && expanded === e.id}
					<tr><td colspan="7">
						{#if detailError}<p class="error" role="alert">{detailError}</p>
						{:else if detail}
							<p>Account #{detail.account_id}. Position {detail.x}, {detail.y}, {detail.z}. Heading {detail.heading}.</p>
							{#if detail.truncated}<p role="status">Payload was truncated.</p>{/if}
							{#if detail.payload_error}<p>{detail.payload_error}</p>{:else}
								<dl>
									{#each playerEventDetails(detail.event_type_id, detail.payload) as line}
										<dt>{line.label}</dt><dd>{#if line.link}<a href={line.link}>{line.text}</a>{:else}{line.text}{/if}</dd>
									{/each}
								</dl>
								<button aria-expanded={raw} onclick={() => raw = !raw}>{raw ? 'Hide' : 'Show'} raw JSON</button>
								{#if raw}<pre>{JSON.stringify(detail.payload, null, 2)}</pre>{/if}
							{/if}
						{:else}<p role="status">Loading details…</p>{/if}
					</td></tr>
				{/if}
			{:else}
				<tr><td colspan={6 + Number(inspect)}>{busy ? 'Loading…' : 'No matching events.'}</td></tr>
			{/each}
		</tbody>
	</table>
	<div class="row">
		<button disabled={busy || offset === 0} onclick={() => load(false, offset - 50)}>Previous</button>
		Page {offset / 50 + 1}
		<button disabled={busy || !events.more} onclick={() => load(false, offset + 50)}>Next</button>
	</div>
{/if}
