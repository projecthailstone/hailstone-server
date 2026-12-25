<script lang="ts">
	import { ApiError } from '../lib/api';
	import { validReason } from '../lib/definitions';
	import { utf8Bytes } from '../lib/columns';
	import NewBucket from '../components/NewBucket.svelte';
	import { onMount, onDestroy } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import BucketHistory from '../lib/BucketHistory.svelte';
	import ServerReloads from '../components/ServerReloads.svelte';
	import { errorText } from '../lib/format';
	import { toLocal, fromLocal, expiryProblem, keyProblem, questExpiry, questScopes, questSources, questStates, type QuestSource } from '../lib/questState';
	import type { QuestStatePage, QuestStateRow } from '../lib/api-types';

	const read = $derived(can('players.read') && can('logs.read') && can('quests.edit'));
	const empty = { q: '', scope: '', state: '' };
	let mode = $state<QuestSource>('player');
	let filters = $state({ ...empty });
	let applied = $state({ ...empty });
	let offset = $state(0);
	let page = $state<QuestStatePage | null>(null);
	let busy = $state(false);
	const canInspect = $derived(read && can('players.manage'));
	let selected = $state.raw<QuestStateRow | null>(null);
	import { comparisons } from '../lib/botSpells';
	type UsageData = Record<'merchantlist' | 'spell_buckets' | 'bot_spells_entries',
		{ total: string; samples: { label: string; comparison: string; value: string }[] }>;
	const usageSources: [keyof UsageData, string][] = [
		['merchantlist', 'Merchant'], ['spell_buckets', 'Spell'], ['bot_spells_entries', 'Bot spell']];
	const mayReadContent = $derived(can('content.read'));
	const compareLabel = (raw: string) => comparisons.find((_, i) => String(i) === raw) ?? raw;
	let shown = $state<{ value: string | null; usage: UsageData | null } | null>(null);
	let inspectErr = $state('');
	const pending = $derived(!!selected && !shown && !inspectErr);
	let seq = 0;
	let timer: ReturnType<typeof setTimeout> | undefined;

	const mayPublish = $derived(can('changes.publish'));
	let draft = $state('');
	let reason = $state('');
	let saving = $state(false);
	let refCounts = $state<Record<string, number> | null>(null);
	let allowReferenced = $state(false);
	let saveErr = $state('');
	let deadline = 0;

	const hasCR = $derived(!!shown?.value?.includes('\r'));
	const editable = $derived(
		canInspect && mayPublish && mode === 'runtime' &&
		(selected?.scope === 'global' || selected?.scope === 'npc') &&
		selected.state !== 'expired' && typeof shown?.value === 'string'
	);
	const canEdit = $derived(editable && !hasCR);

	let expiredSeq = -1;
	let destroyed = false;
	function expire() {
		const current = seq;
		hideValue();
		expiredSeq = current;
	}

	const draftBytes = $derived(utf8Bytes(draft));
	let expires = $state<string | null>(null); // null = untouched, '' = invalid
	let expiresLocal = $state('');
	let dateInput = $state<HTMLInputElement>();
	const valueChanged = $derived(draft !== shown?.value);
	const expiresChanged = $derived(expires !== null && expires !== (selected?.expires || '0'));
	const expiresErr = $derived(expiresChanged ? expiryProblem(expires) : '');
	const canSave = $derived(
		canEdit && !saving && !saveErr && draftBytes <= 16384 &&
		(valueChanged ? draft !== '' : expiresChanged) &&
		!expiresErr && validReason(reason.trim())
	);
	const presets = [['+1 hour', 3600], ['+1 day', 86400], ['+7 days', 604800], ['+30 days', 2592000]] as const;

	const canDelete = $derived(
		canEdit && !saving && !saveErr && (!refCounts || allowReferenced) && !valueChanged && !expiresChanged && validReason(reason.trim())
	);

	function preset(seconds: number) {
		expires = String(Math.floor(Date.now() / 1000) + seconds);
		expiresLocal = toLocal(expires);
	}
	function permanent() {
		expires = '0';
		expiresLocal = '';
		if (dateInput) dateInput.value = ''; // also clears a half-typed date
	}
	function typed(e: Event & { currentTarget: HTMLInputElement }) {
		expiresLocal = e.currentTarget.value;
		expires = fromLocal(expiresLocal);
	}

	function hideValue() {
		refCounts = null;
		allowReferenced = false;
		seq++;
		clearTimeout(timer);
		selected = null;
		shown = null;
		inspectErr = '';
		expires = null;
		expiresLocal = '';
		draft = '';
		reason = '';
		saveErr = '';
	}

	async function inspectValue(row: QuestStateRow) {
		if (!canInspect || busy || pending) return;
		hideValue();
		expiredSeq = -1;
		const current = seq;
		selected = row;
		try {
			const res = await api.call<{ value: string | null; usage?: UsageData | null }>('POST quest-state/value', { body: { mode, row } });
			if (current !== seq) return;
			shown = { value: res.value, usage: mayReadContent ? (res.usage ?? null) : null };
			draft = res.value ?? '';
			expires = null;
			expiresLocal = toLocal(row.expires);
			deadline = Date.now() + 60_000;
			timer = setTimeout(expire, 60_000);
		} catch (e) {
			if (current === seq) inspectErr = errorText(e);
		}
	}

	async function saveValue(remove = false) {
		if (saving || !selected || typeof shown?.value !== 'string') return;
		if (!(remove ? canDelete : canSave)) return;
		const current = seq;
		const sentPage = page;
		if (!remove && dateInput?.validity.badInput) { expires = ''; return; }
		const expiry = !remove && expiresChanged && expires !== null ? expires : undefined;
		const body = remove
			? { mode: 'runtime', row: selected, before: shown.value, reason: reason.trim(), confirmDelete: true,
				...(refCounts && allowReferenced ? { allowReferencedKey: true } : {}) }
			: { mode, row: selected, before: shown.value, after: draft, reason: reason.trim(),
				...(expiry !== undefined ? { expires: expiry } : {}) };
		const note = expiry === undefined ? '' :
			`\nExpiry: ${expiry === '0' ? 'Permanent' : `${questExpiry(expiry)} UTC`}`;
		if (!confirm(`${remove ? 'Delete' : 'Change'} ${selected.key} (ID ${selected.id})?${note}`)) return;
		if (Date.now() >= deadline) return hideValue();
		if (expiry !== undefined && expiryProblem(expiry)) {
			saveErr = 'Expiry passed while confirming. Inspect again.';
			return;
		}
		saving = true;
		saveErr = '';
		try {
			const res = await api.call<{ ok: true }>('POST quest-state/update', { body });
			if (res.ok !== true) throw new Error('Unexpected response.');
			const currentOk = current === seq;
			const lateOk = expiredSeq === current && !destroyed && page === sentPage &&
				canInspect && mayPublish && !dirty;
			if (!currentOk && !lateOk) return;
			hideValue();
			await load(mode, applied, offset);
		} catch (e) {
			allowReferenced = false;
			if (remove && current === seq && e instanceof ApiError && e.code === 'referenced') {
				refCounts = (e.details as { counts: Record<string, number> }).counts;
				saveErr = '';
				return;
			}
			const message = `${remove ? 'Delete' : 'Save'} not confirmed. ${errorText(e)} Inspect again before retrying.`;
			if (current === seq) saveErr = message;
			else error = message;
		} finally {
			saving = false;
		}
	}

	$effect(() => {
		void [mode, filters.q, filters.scope, filters.state, busy, page, canInspect, mayPublish, mayReadContent];
		hideValue();
	});
	onDestroy(() => { destroyed = true; hideValue(); });

	let error = $state('');
	const problem = $derived(keyProblem(filters.q));
	const dirty = $derived(filters.q !== applied.q || filters.scope !== applied.scope || filters.state !== applied.state);

	let inflight: Promise<unknown> = Promise.resolve();

	async function created(key: string) {
		await inflight.catch(() => {});
		if (mode === 'runtime') await load('runtime', { ...empty, q: key });
	}

	async function load(source: QuestSource, criteria = empty, start = 0) {
		if (!read || busy || keyProblem(criteria.q)) return;
		busy = true;
		error = '';
		page = null;
		mode = source;
		offset = start;
		filters = { ...criteria };
		applied = { ...criteria };
		try {
			const request = api.call<QuestStatePage>('GET quest-state', { query: { mode, ...applied, offset: String(offset) } });
			inflight = request;
			page = await request;
		} catch (e) {
			error = errorText(e);
		} finally { busy = false; }
	}

	onMount(() => { void load('player'); });
</script>

<h1>Quest state</h1>
{#if !read}
	<p>Player, log and quest editor permissions required.</p>
{:else}
	<p>Value sizes are shown in bytes. {canInspect ? 'Value inspection is audited.' : 'Stored values stay private.'}</p>
	<div class="row">
		{#each questSources as source}
			<button aria-pressed={mode === source.mode} disabled={busy} onclick={() => load(source.mode)}>{source.label}</button>
		{/each}
	</div>
	{#if mode === 'runtime' && canInspect && mayPublish}
		<NewBucket oncreated={created} />
	{/if}
	<form class="panel" onsubmit={(e) => { e.preventDefault(); void load(mode, filters); }}>
		<div class="row">
			<label>Key contains <input type="search" placeholder="Literal text" autocomplete="off" bind:value={filters.q} disabled={busy} /></label>
			<label>Scope
				<select bind:value={filters.scope} disabled={busy}>
					<option value="">All scopes</option>
					{#each questScopes as scope}
						<option value={scope}>{scope === 'npc' ? 'NPC' : scope[0].toUpperCase() + scope.slice(1)}</option>
					{/each}
				</select>
			</label>
			<label>State
				<select bind:value={filters.state} disabled={busy}>
					<option value="">All states</option>
					{#each questStates as status}
						<option value={status}>{status[0].toUpperCase() + status.slice(1)}</option>
					{/each}
				</select>
			</label>
			<button disabled={busy || !!problem}>Search</button>
			<button type="button" disabled={busy} onclick={() => load(mode)}>Reset filters</button>
		</div>
		{#if problem}<p class="error" role="alert">{problem}</p>{/if}
		<p class="muted">Composite scope has multiple IDs. Active includes permanent and expiring entries. Expiry is evaluated when you search.</p>
	</form>
	{#if error}<p class="error" role="alert">{error}</p>{/if}
	{#if busy}
		<p role="status">Loading records…</p>
	{:else if page}
		<div class="row" role="group" aria-label="Summary">
			<button disabled={dirty} onclick={() => load(mode, { q: applied.q, scope: '', state: '' })}>Total {page.summary.total}</button>
			<button disabled={dirty} onclick={() => load(mode, { ...applied, scope: 'global' })}>Global {page.summary.global}</button>
			{#if mode === 'globals'}
				<button disabled={dirty} onclick={() => load(mode, { ...applied, state: 'active' })}>Active {page.summary.active}</button>
			{:else}
				<button disabled={dirty} onclick={() => load(mode, { ...applied, state: 'expiring' })}>Expiring {page.summary.expiring}</button>
			{/if}
			<button disabled={dirty} onclick={() => load(mode, { ...applied, state: 'expired' })}>Expired {page.summary.expired}</button>
		</div>
		{#if dirty}<p class="notice">Search to apply the changed filters.</p>{/if}
		<div class="results">
			<table>
				<thead>
					<tr>
						<th>ID</th><th>Key</th><th>Scope</th><th>Account</th><th>Character</th><th>NPC</th>
						<th>Bot</th><th>Zone</th><th>Instance</th><th>State</th><th>Expires (UTC)</th><th>Bytes</th>
					</tr>
				</thead>
				<tbody>
					{#each page.rows as row}
						<tr>
							<td>{row.id}</td>
							<td class="mono">{row.key}
								{#if canInspect}
									<button type="button" disabled={pending && selected !== row} onclick={() => selected === row ? hideValue() : inspectValue(row)}>{selected === row ? 'Hide' : 'Inspect'}</button>
									{#if selected === row}
										{#if shown}<pre>{#if shown.value === null}<em>(null)</em>{:else if shown.value === ''}<em>(empty)</em>{:else}{shown.value}{/if}</pre>
											{#if shown?.usage && mayReadContent && mode !== 'globals'}
												{#each usageSources as [key, title]}
													{@const entry = shown.usage[key]}
													<details>
														<summary>{title} ({entry.total})</summary>
														{#each entry.samples.slice(0, 6) as s}
															<div><span class="mono">{s.label}</span> · <span>{compareLabel(s.comparison)}</span> · <span class="mono">{s.value}</span></div>
														{/each}
													</details>
												{/each}
											{:else if mayReadContent && mode !== 'globals'}
												<p>Bucket references unavailable.</p>
											{/if}
											{#if canEdit}
												<form onsubmit={(e) => { e.preventDefault(); void saveValue(); }}>
													<p class="notice">The value and your edits clear 60 seconds after inspection.</p>
													<label>New value <textarea bind:value={draft} disabled={saving} autocomplete="off" spellcheck="false"></textarea></label>
													<p class="muted">{draftBytes} / 16384 bytes</p>
													{#if draftBytes > 16384}<p class="error" role="alert">Value exceeds 16384 bytes.</p>{/if}
													<label>Expiry (local time)
														<input type="datetime-local" step="1" bind:this={dateInput} value={expiresLocal} oninput={typed} disabled={saving} />
													</label>
													<div class="row">
														<button type="button" disabled={saving} onclick={permanent}>Permanent</button>
														{#each presets as [label, seconds]}
															<button type="button" disabled={saving} onclick={() => preset(seconds)}>{label}</button>
														{/each}
													</div>
													<p class="muted">UTC: {expires === '0' ? 'Permanent' : expires === '' ? 'Invalid' : questExpiry(expires ?? row.expires)}</p>
													{#if expiresErr}<p class="error" role="alert">{expiresErr}</p>{/if}
													<label>Reason <input bind:value={reason} disabled={saving} autocomplete="off" /></label>
													{#if saveErr}<p class="error" role="alert">{saveErr}</p>{/if}
													<button disabled={!canSave}>{saving ? 'Saving…' : 'Save value'}</button>
													{#if refCounts}
														<p>Content conditions use this key. Deleting the bucket leaves these conditions in place.</p>
														<ul>{#each Object.entries(refCounts) as [table, count]}<li>{table}: {count}</li>{/each}</ul>
														<label><input type="checkbox" bind:checked={allowReferenced} disabled={saving} /> Delete referenced key anyway</label>
													{/if}
													<button type="button" disabled={!canDelete} onclick={() => void saveValue(true)}>Delete bucket</button>
												</form>
											{/if}
											{#if editable && hasCR}
												<p>This value contains carriage returns. Editing is disabled to preserve line endings.</p>
											{/if}
										{:else if inspectErr}<p class="error" role="alert">{inspectErr}</p>
										{:else}<p role="status">Loading value…</p>{/if}
									{/if}
								{/if}
							</td><td>{row.scope}</td>
							<td>{row.account || '—'}</td><td>{row.character || '—'}</td><td>{row.npc || '—'}</td>
							<td>{row.bot || '—'}</td><td>{row.zone || '—'}</td><td>{row.instance || '—'}</td>
							<td class:warn={row.state === 'expired'}>{row.state}</td><td>{questExpiry(row.expires)}</td><td>{row.bytes}</td>
						</tr>
					{:else}
						<tr><td colspan="12">No matching records.</td></tr>
					{/each}
				</tbody>
			</table>
		</div>
		<div class="row">
			<button disabled={dirty || !offset} onclick={() => load(mode, applied, offset - 50)}>Previous</button>
			Page {offset / 50 + 1}
			<button disabled={dirty || !page.more} onclick={() => load(mode, applied, offset + 50)}>Next</button>
		</div>
		{#if (mode === 'player' || mode === 'runtime') && can('audit.read')}
			<BucketHistory {mode} rows={page.rows} />
		{/if}
	{/if}
	{#if mode === 'player' || mode === 'runtime'}
		<ServerReloads bucketOnly />
	{/if}
{/if}

<style>
	pre { white-space: pre-wrap; overflow-wrap: anywhere; max-height: 20rem; overflow: auto; }
	.results { overflow-x: auto; }
	.mono { white-space: pre-wrap; overflow-wrap: anywhere; min-width: 9rem; }
	button[aria-pressed="true"] { border-color: var(--accent); color: var(--accent); font-weight: bold; }
</style>
