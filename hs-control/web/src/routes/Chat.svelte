<script lang="ts">
	import { onMount, tick, untrack } from 'svelte';
	import { setLeaveGuard, replace } from '../lib/router';
	import { api, can, app } from '../lib/state.svelte';
	import { ApiError } from '../lib/api';
	import { utf8Bytes } from '../lib/columns';
	import { statusGroups, statusLabel, presetValue, parseChatQuery, serializeChatQuery, chatConflict, validChatReason } from '../lib/chat';
	import { errorText } from '../lib/format';
	import { chatModes, chatFields, chatFilters, chatProblem, chatChanged, chatWrite, ownerLabel, validOwnerSearch, type ChatMode } from '../lib/chat';
	import ChatHistory from '../lib/ChatHistory.svelte';
	import type { ChatPage, ChatRow } from '../lib/api-types';

	const read = $derived(can('players.read') && can('logs.read'));
	const manage = $derived(read && can('admins.manage'));
	const canAccounts = $derived(manage && can('accounts.read'));
	let mode = $state<ChatMode>('channels');
	const noun = $derived(chatModes.find(tab => tab.mode === mode)!.noun);
	let q = $state('');
	let applied = $state('');
	let filter = $state('');
	let appliedFilter = $state('');
	const pendingSearch = $derived(q.trim() !== applied || filter !== appliedFilter);
	let ownerSearch = $state('');
	type OwnerPage = {
		rows: { id: string; name: string; accountId?: string | null; accountName?: string | null }[];
		more: boolean;
		withAccounts?: boolean; // set by the client to record which route answered
	};
	let owners = $state<OwnerPage | null>(null);
	let ownerOffset = $state(0);
	let ownerError = $state('');
	let finding = $state(false);
	let lookup = 0;
	let offset = $state(0);
	let page = $state<ChatPage>({ rows: [], more: false });
	let editing = $state(false);
	let deleting = $state(false);
	let confirmSystemDelete = $state(false);
	let original = $state<ChatRow | null>(null);
	const systemDelete = $derived(deleting && mode === 'channels' && original?.owner === '*System*');
	let confirmProtectedDelete = $state(false);
	const protectedDelete = $derived(deleting && mode === 'channels' && !!original?.protected);
	let fields = $state(chatFields(null));
	let reason = $state('');
	let error = $state('');
	let message = $state('');
	let busy = $state(false);
	let stale = $state(false);
	let conflict = $state<{ original: ChatRow; current: ChatRow; draftProtected: boolean; passwordReset: boolean } | null>(null);
	let listStale = false;
	const comparison = $derived.by(() => {
		if (!conflict) return [];
		const before = chatFields(conflict.original);
		const now = chatFields(conflict.current);
		const keys = mode === 'saylinks' ? ['phrase'] as const
			: mode === 'channels' ? ['name', 'owner', 'minstatus'] as const
			: ['name'] as const;
		const rows = keys.map(key => ({
			label: { phrase: 'Phrase', name: 'Name', owner: 'Owner', minstatus: 'Minimum status' }[key],
			original: String(before[key] ?? ''),
			draft: String(fields[key] ?? ''),
			current: String(now[key] ?? '')
		}));
		if (mode === 'channels') rows.push({
			label: 'Password protected',
			original: conflict.original.protected ? 'Yes' : 'No',
			draft: conflict.draftProtected ? 'Yes' : 'No',
			current: conflict.current.protected ? 'Yes' : 'No'
		});
		return rows;
	});

	function resolveConflict(keep: boolean) {
		if (!conflict || !manage || busy) return;
		const { current, passwordReset } = conflict;
		const draft = { ...fields };
		const draftReason = reason;
		edit(current);
		if (keep) {
			fields = draft;
			reason = draftReason;
		}
		if (passwordReset) error = 'The password choice was reset. Select it and reenter any new password before saving.';
	}
	let openCopy = $state(false);
	let copyAck = $state(false);
	let disposed = false;
	const problem = $derived(deleting ? '' : chatProblem(mode, fields));
	let pwMode = $state<'omit' | 'replace' | 'clear'>('omit');
	let newPassword = $state('');
	let initial = $state.raw(chatFields(null));
	const dirty = $derived(editing && (
		reason.trim() !== '' || pwMode !== 'omit' ||
		(Object.keys(fields) as (keyof typeof fields)[]).some(k => String(fields[k] ?? '') !== String(initial[k] ?? ''))
	));

	function onPresetChange(e: Event) {
		const select = e.currentTarget as HTMLSelectElement;
		if (select.value) fields.minstatus = select.value; // no request
		else select.value = presetValue(fields.minstatus);
	}

	function reset() {
		if (!manage || busy || stale || deleting) return;
		if (dirty && !confirm('Discard unsaved changes and reset the form?')) return;
		edit(original);
	}

	function cancel() {
		if (!dirty || !manage || confirm('Discard unsaved changes?')) close();
	}
	const secureCtx = globalThis.isSecureContext === true;
	const pwError = $derived.by(() => {
		if (pwMode !== 'replace') return '';
		if (!secureCtx) return 'Password change requires a secure context.';
		const bytes = utf8Bytes(newPassword);
		if (bytes < 1 || bytes > 64) return 'Password must be 1 to 64 UTF-8 bytes.';
		if (/[\p{Cc}\p{Cs}\s]/u.test(newPassword)) return 'Password cannot contain spaces or control characters.';
		if (reason.includes(newPassword)) return 'Reason must not contain the password.';
		return '';
	});

	function clearPwState() {
		pwMode = 'omit';
		newPassword = '';
	}

	$effect(() => { void mode; clearPwState(); });
	type DraftCheck = { channels: number; reserved: number; saylinks: number; ownerValid: boolean };
	let checked = $state<DraftCheck | null>(null);
	const nameConflict = $derived(mode !== 'saylinks' && !deleting && !!checked &&
		(checked.channels > 0 || checked.reserved > 0));
	const ready = $derived(editing && manage && !busy && !stale && !nameConflict && validChatReason(reason) && !problem &&
		(!systemDelete || confirmSystemDelete) && (!protectedDelete || confirmProtectedDelete) &&
		(!openCopy || copyAck) &&
		(pwMode === 'omit' || (mode === 'channels' && !deleting && !pwError &&
			(pwMode === 'replace' || !!original?.protected))) &&
		(deleting ? !!original && (!original.protected || mode === 'channels')
			: pwMode !== 'omit' || chatChanged(mode, original, fields)));

	let checking = $state(false);
	let checkError = $state('');
	let checkGeneration = 0;
	let checkTimer: ReturnType<typeof setTimeout> | undefined;
	let editSession = $state(0);
	const canCheck = $derived(editing && manage && !deleting && !busy && !stale && !problem && !checking);
	const draftKey = $derived(editing && manage && !deleting && !busy && !stale && !problem
		? JSON.stringify([editSession, mode, original?.id ?? '',
			mode === 'saylinks' ? fields.phrase : fields.name,
			mode === 'channels' ? fields.owner : ''])
		: '');

	function clearCheck() {
		clearTimeout(checkTimer);
		checkGeneration++;
		checked = null;
		checkError = '';
		checking = false;
	}

	$effect(() => {
		const key = draftKey;
		untrack(() => {
			clearCheck();
			if (key && mode !== 'saylinks') checkTimer = setTimeout(() => void checkDraft(), 220);
		});
	});

	async function checkDraft() {
		if (!canCheck) return;
		clearCheck();
		const ticket = checkGeneration;
		const key = draftKey;
		const current = () => ticket === checkGeneration && key === draftKey;
		checking = true;
		try {
			const result = await api.call<DraftCheck>('GET chat/validate', {
				query: {
					mode, id: original?.id ?? '',
					name: mode === 'saylinks' ? fields.phrase : fields.name,
					owner: mode === 'channels' ? fields.owner : '',
				},
			});
			if (current()) checked = result;
		} catch (e) {
			if (current()) checkError = errorText(e);
		} finally {
			if (ticket === checkGeneration) checking = false;
		}
	}

	function resetOwners() {
		lookup++;
		finding = false;
		owners = null;
		ownerError = '';
	}

	async function findOwners(start = 0) {
		if (!editing || !manage || deleting || stale || busy || !validOwnerSearch(ownerSearch)) return;
		resetOwners();
		const ticket = lookup;
		finding = true;
		ownerOffset = start;
		try {
			const withAccounts = canAccounts;
			const page = withAccounts
				? await api.call<OwnerPage>('GET chat/owner-accounts', {
						query: { q: ownerSearch.trim(), offset: start },
					})
				: await api.call<OwnerPage>('GET chat', {
						query: { mode: 'owners', filter: '', q: ownerSearch.trim(), offset: start },
					});
			const result: OwnerPage = { ...page, withAccounts };
			if (ticket === lookup && !disposed && manage) owners = result;
		} catch (e) {
			if (ticket === lookup && !disposed) ownerError = errorText(e);
		} finally {
			if (ticket === lookup) finding = false;
		}
	}

	type Totals = Record<'channels' | 'secured' | 'system' | 'reserved' | 'saylinks', string>;
	let totals = $state<Totals | null>(null);
	async function summarize() {
		if (!read || editing || busy) return;
		busy = true;
		error = '';
		totals = null;
		try {
			totals = await api.call<Totals>('GET chat', { query: { mode: 'summary' } });
		} catch (e) {
			error = errorText(e);
		} finally { busy = false; }
	}

	let restoreRecord = '';
	let highlighted = $state('');

	function syncUrl(record: string) {
		if (disposed || window.location.hash.split('?')[0] !== '#/chat') return;
		replace('/chat', serializeChatQuery({ mode, q: applied, filter: appliedFilter, offset, record }));
	}

	function parseTotal(value: unknown) {
		if (typeof value !== 'string' || !/^\d+$/.test(value)) return null;
		const n = Number(value);
		return Number.isSafeInteger(n) ? n : null;
	}
	const count = $derived(parseTotal(page.total));

	async function load(nextMode: ChatMode, search = '', start = 0, selection = '', notice = '') {
		if (disposed || !read || busy || editing) return;
		totals = null;
		message = notice;
		if (utf8Bytes(search) > 64) {
			error = 'Search is limited to 64 UTF-8 bytes.';
			return;
		}
		busy = true;
		error = '';
		mode = nextMode;
		filter = appliedFilter = selection;
		q = applied = search;
		offset = start;
		page = { rows: [], more: false };
		const startHash = window.location.hash;
		const outdated = () => disposed || window.location.hash !== startHash;
		const fetchPage = () => api.call<ChatPage>('GET chat', { query: { mode, q: applied, offset, filter: appliedFilter } });
		try {
			let result = await fetchPage();
			if (outdated()) return;
			const n = parseTotal(result.total);
			if (n !== null && !result.rows.length && offset > 0 && offset >= n) {
				offset = n ? Math.floor((n - 1) / 50) * 50 : 0;
				result = await fetchPage();
				if (outdated()) return;
			}
			page = result;
			highlighted = '';
			syncUrl(restoreRecord);
			return true;
		} catch (e) {
			if (outdated()) return;
			error = errorText(e);
			syncUrl(restoreRecord);
		} finally { busy = false; }
	}

	let searchInput = $state<HTMLInputElement | null>(null);
	let editorForm = $state<HTMLFormElement | null>(null);
	let modeButtons = $state<(HTMLButtonElement | null)[]>([]);

	function onShortcut(e: KeyboardEvent) {
		if (e.defaultPrevented || e.isComposing) return;
		if ((e.ctrlKey || e.metaKey) && !e.altKey && !e.shiftKey && e.key.toLowerCase() === 's') {
			if (!editing || !manage) return;
			e.preventDefault();
			if (!e.repeat && ready && !deleting) editorForm?.requestSubmit();
			return;
		}
		if (e.key !== '/' || e.ctrlKey || e.metaKey || e.altKey) return;
		const t = e.target;
		if (t instanceof HTMLElement && (t.isContentEditable || t.matches('input, textarea, select'))) return;
		if (!searchInput || searchInput.disabled) return;
		e.preventDefault();
		searchInput.focus();
	}

	async function onModeKey(e: KeyboardEvent, i: number) {
		if (e.altKey || e.ctrlKey || e.metaKey || e.shiftKey) return;
		const n = chatModes.length;
		const next = e.key === 'ArrowRight' ? (i + 1) % n
			: e.key === 'ArrowLeft' ? (i + n - 1) % n
			: e.key === 'Home' ? 0
			: e.key === 'End' ? n - 1 : -1;
		if (next < 0) return;
		e.preventDefault();
		if (busy || editing) return;
		const target = chatModes[next].mode;
		if (target !== mode && !(await load(target))) return;
		await tick();
		const active = document.activeElement;
		if (!disposed && (active === document.body || active === modeButtons[i])) modeButtons[next]?.focus();
	}

	onMount(() => {
		const removeGuard = setLeaveGuard((newHash) => {
			const path = newHash.replace(/^#/, '').split('?')[0];
			if (!dirty || !manage || path === '/login') return true;
			return confirm('Discard unsaved changes?');
		});
		const onUnload = (e: BeforeUnloadEvent) => { if (dirty && manage) e.preventDefault(); };
		window.addEventListener('beforeunload', onUnload);
		const wanted = parseChatQuery(app.route.query);
		if (!wanted) {
			void load('channels');
		} else {
			restoreRecord = wanted.record;
			void load(wanted.mode, wanted.q, wanted.offset, wanted.filter).then((ok) => {
				const record = restoreRecord;
				restoreRecord = '';
				if (!ok || disposed || !record) return;
				const row = page.rows.find((r) => String(r.id) === record);
				if (!row) syncUrl('');
				else if (manage) edit(row);
				else highlighted = record;
			});
		}
		return () => {
			removeGuard();
			window.removeEventListener('beforeunload', onUnload);
			disposed = true; lookup++; clearCheck();
		};
	});

	function editAsCopy(row: ChatRow) {
		if (!manage || busy) return;
		edit(null);
		if (mode === 'saylinks') fields.phrase = row.phrase ?? '';
		else fields.name = (row.name ?? '') + 'Copy';
		if (mode === 'channels') {
			fields.owner = row.owner ?? '';
			fields.minstatus = row.minstatus ?? '';
			openCopy = !!row.protected;
		}
	}
	function edit(row: ChatRow | null, remove = false) {
		if (!manage || busy || (remove && (!row || (row.protected && mode !== 'channels')))) return;
		original = row;
		editSession++;
		clearPwState();
		clearCheck();
		ownerSearch = '';
		resetOwners();
		fields = chatFields(row);
		initial = chatFields(row);
		deleting = remove;
		confirmSystemDelete = false;
		confirmProtectedDelete = false;
		openCopy = false;
		copyAck = false;
		error = message = reason = '';
		stale = false;
		conflict = null;
		editing = true;
		syncUrl(row && !remove ? String(row.id) : '');
	}

	function refreshDirectory() {
		if (!read || busy || editing || pendingSearch) return;
		void load(mode, applied, offset, appliedFilter);
	}

	async function reloadRecord() {
		const target = original;
		if (!manage || busy || !editing || deleting || !target) return;
		if (dirty && !confirm('Discard unsaved changes and reload this record?')) return;
		clearPwState();
		clearCheck();
		conflict = null;
		busy = true;
		listStale = true;
		error = '';
		let row: ChatRow | undefined;
		try {
			const result = await api.call<ChatPage>('GET chat', { query: { mode, exactId: target.id } });
			if (disposed || !editing || original !== target) return;
			if (result.rows.length !== 1 || result.rows[0].id !== target.id)
				throw new Error('The record was not uniquely found.');
			row = result.rows[0];
		} catch (e) {
			if (disposed || !editing || original !== target) return;
			stale = true;
			error = `${errorText(e)} Retry reload or cancel.`;
		} finally {
			busy = false;
		}
		if (row) edit(row); // clears passwords, checks and stale
	}

	function close(notice = '', reload = true) {
		clearPwState();
		clearCheck();
		resetOwners();
		editing = false;
		syncUrl('');
		original = null;
		reason = error = '';
		conflict = null;
		if (reload && (stale || listStale || notice)) void load(mode, applied, offset, appliedFilter, notice);
		listStale = false;
	}

	async function viewChannelsFromCheck() {
		const result = checked;
		if (disposed || !read || busy || !editing || deleting || mode !== 'reserved' || !result?.channels) return;
		const name = fields.name;
		if (dirty && !confirm('Discard unsaved changes and view matching channels?')) return;
		if (checked !== result) return;
		close('', false);
		await load('channels', name); // page 1, no filter; one request, no retry
	}

	async function save() {
		if (!ready || conflict) return;
		const sent = original;
		const wasDeleting = deleting;
		const attemptedPw = pwMode;
		const action = deleting ? 'Delete' : original ? 'Update' : 'Create';
		const target = original ? ' #' + original.id : '';
		const change = pwMode === 'replace' ? ' and change the password'
			: pwMode === 'clear' ? ' and remove the password' : '';
		if (!confirm(action + ' ' + noun + target + ' “' + (mode === 'saylinks' ? fields.phrase : fields.name) + '”' + change + '?')) return;
		const hadPwChange = pwMode !== 'omit';
		clearCheck();
		resetOwners();
		busy = true;
		error = '';
		try {
			const body = chatWrite(mode, original, deleting ? null : fields, reason, confirmSystemDelete, confirmProtectedDelete);
			if (mode === 'channels' && !deleting) {
				if (pwMode === 'replace') {
					Object.assign(body, { passwordMode: 'replace', newPassword });
				} else if (pwMode === 'clear' && original?.protected) {
					Object.assign(body, { passwordMode: 'clear' });
				}
			}
			clearPwState();
			message = (await api.call<{ message: string }>('POST chat', { body })).message;
		} catch (e) {
			error = errorText(e);
			stale = e instanceof ApiError && ([0, 404, 409].includes(e.status) || e.status >= 500);
			clearPwState();
			if (hadPwChange) {
				error += ' The password choice was reset. Select it again before retrying.';
				copyAck = false;
			}
			const current = !disposed && sent && !wasDeleting
				&& e instanceof ApiError && e.status === 409 && e.code === 'conflict'
				? chatConflict(mode, sent, e.details) : null;
			if (sent && current) {
				conflict = {
					original: sent,
					current,
					draftProtected: attemptedPw === 'replace' || (attemptedPw === 'omit' && !!sent.protected),
					passwordReset: hadPwChange
				};
				listStale = true;
			}
			return;
		} finally { busy = false; }
		if (disposed) return;
		if (deleting && page.rows.length === 1) offset = Math.max(0, offset - 50);
		close(message || 'Change saved.');
	}
</script>

<svelte:window onkeydown={onShortcut} />

<h1>Chat</h1>
{#if read}
	<div class="row">
		{#each chatModes as tab, i}
			<button bind:this={modeButtons[i]} aria-pressed={tab.mode === mode} disabled={busy || editing}
				onclick={() => load(tab.mode)} onkeydown={e => void onModeKey(e, i)}>{tab.label}</button>
		{/each}
		<button disabled={busy || editing} onclick={summarize}>Show totals</button>
	</div>
	{#if totals}
		<div class="row" role="group" aria-label="Directory totals">
			<button disabled={busy || editing} onclick={() => load('channels')}>All channels {totals.channels}</button>
			<button disabled={busy || editing} onclick={() => load('channels', '', 0, 'secured')}>Protected {totals.secured}</button>
			<button disabled={busy || editing} onclick={() => load('channels', '', 0, 'system')}>System owned {totals.system}</button>
			<button disabled={busy || editing} onclick={() => load('reserved')}>Reserved names {totals.reserved}</button>
			<button disabled={busy || editing} onclick={() => load('saylinks')}>Saylinks {totals.saylinks}</button>
		</div>
	{/if}
	{#if mode === 'saylinks'}
		<p class="notice">Existing saylinks can refer to a phrase by ID. Editing changes what those links say. Deleting may break links already in use.</p>
	{:else}
		<p class="notice">Restart UCS to apply stored changes. Actions in memory may overwrite them before restart.
			Channel names and reserved names cannot overlap.</p>
		{#if mode === 'channels'}
			<p>Stored channel passwords are never shown. Saving can set, change or remove a password. Setting or changing one requires a secure context. Deleting a protected channel requires explicit confirmation.</p>
			<p class="muted">A missing owner means the name has no unique, exact match among active characters.</p>
		{/if}
	{/if}
	{#if error}<p class="error" role="alert">{error}</p>{/if}
	{#if message}<p class="notice" role="status">{message}</p>{/if}
	{#if editing && manage}
		{#if mode === 'channels' && !deleting}
			<form id="owner-search" onsubmit={e => { e.preventDefault(); void findOwners(); }}></form>
		{/if}
		<form class="panel form" bind:this={editorForm}
			onsubmit={(e) => { e.preventDefault(); void save(); }}>
			<h2>{deleting ? 'Delete' : original ? 'Edit' : 'New'} {noun}{original ? ' #' + original.id : ''}</h2>
			{#if openCopy}
				<p class="notice">The source channel is password protected. The password is not copied.</p>
				<label><input type="checkbox" disabled={busy || stale} bind:checked={copyAck} oninput={e => e.stopPropagation()} /> I understand the source password is not copied{pwMode === 'replace' ? '' : ' and this copy will have no password'}</label>
			{/if}
			{#if conflict}
				<div class="notice" role="alert">
					<p>This {noun} changed after you opened it. Keeping your draft and saving will replace the current values with yours.</p>
					<table>
						<thead>
							<tr><th scope="col">Field</th><th scope="col">Original</th><th scope="col">Draft</th><th scope="col">Current</th></tr>
						</thead>
						<tbody>
							{#each comparison as row (row.label)}
								<tr><th scope="row">{row.label}</th><td>{row.original || '—'}</td><td>{row.draft || '—'}</td><td>{row.current || '—'}</td></tr>
							{/each}
						</tbody>
					</table>
					{#if conflict.passwordReset}<p>Your password choice was cleared. You must select it and reenter any new password.</p>{/if}
					<button type="button" disabled={busy || !manage} onclick={() => resolveConflict(false)}>Use current</button>
					<button type="button" disabled={busy || !manage} onclick={() => resolveConflict(true)}>Keep draft</button>
				</div>
			{:else if stale}
				<p class="notice">Cancel to refresh the list and review the stored row before trying again.</p>
			{/if}
			{#if mode === 'saylinks'}
				<label>Phrase <input disabled={busy || deleting || stale} bind:value={fields.phrase} /></label>
				<p class="muted">{utf8Bytes(fields.phrase)} of 64 UTF-8 bytes</p>
			{:else}
				<label>Name <input disabled={busy || deleting || stale} bind:value={fields.name} /></label>
				{#if mode === 'channels'}
					<label>Owner <input disabled={busy || deleting || stale} bind:value={fields.owner} oninput={resetOwners} /></label>
					<p class="muted">Use *System* or the exact name of an active character.{#if canAccounts}{' '}Character search also accepts an account name or ID.{/if}</p>
					{#if !deleting}
						<div class="row">
							<label>Character search <input form="owner-search" type="search" disabled={busy || stale}
								bind:value={ownerSearch} oninput={resetOwners} /></label>
							<button form="owner-search" disabled={busy || stale || finding || !validOwnerSearch(ownerSearch)}>Find owner</button>
						</div>
						{#if ownerSearch.trim() && !validOwnerSearch(ownerSearch)}
							<p class="error">Use up to 64 UTF-8 bytes without control characters.</p>
						{/if}
						{#if ownerError}<p class="error" role="alert">{ownerError}</p>{/if}
						{#if finding}<p role="status">Searching active characters…</p>{/if}
						{#if owners}
							<div class="row">
								{#each owners.rows as character (character.id)}
									<span>
										<button type="button" onclick={() => { fields.owner = character.name; resetOwners(); }}>Use {character.name} #{character.id}</button>
										{#if canAccounts && owners.withAccounts}
											<span class="muted">{#if character.accountId}{character.accountName || 'name unavailable'} #{character.accountId}{:else}(no account){/if}</span>
										{/if}
									</span>
								{:else}
									<p>No matching characters.</p>
								{/each}
							</div>
							<div class="row">
								<button type="button" disabled={!ownerOffset} onclick={() => findOwners(ownerOffset - 50)}>Previous owners</button>
								<button type="button" disabled={!owners.more} onclick={() => findOwners(ownerOffset + 50)}>Next owners</button>
							</div>
						{/if}
					{/if}
					<label>Status preset
						<select aria-label="Status preset" disabled={busy || deleting || stale}
							value={presetValue(fields.minstatus)} onchange={onPresetChange}>
							<option value="">Custom</option>
							{#each statusGroups() as group (group.label)}
								<optgroup label={group.label}>
									{#each group.options as option (option.value)}
										<option value={String(option.value)}>{option.value} — {option.label}</option>
									{/each}
								</optgroup>
							{/each}
						</select>
					</label>
					<label>Minimum status <input disabled={busy || deleting || stale} bind:value={fields.minstatus} /></label>
					<span data-testid="status-human-label">{statusLabel(fields.minstatus) ?? 'Unknown status'}</span>
					{#if original?.protected}<p>Protected channel</p>{/if}
					{#if mode === 'channels' && !deleting}
						<fieldset>
							<legend>Password</legend>
							{#if pwMode === 'replace'}
								<label>New password <input type="password" autocomplete="new-password" disabled={busy || stale} bind:value={newPassword} /></label>
								{#if pwError}<p class="error">{pwError}</p>{/if}
								<p class="muted">{utf8Bytes(newPassword)} of 64 UTF-8 bytes</p>
								<button type="button" disabled={busy || stale} onclick={clearPwState}>Cancel password change</button>
							{:else if pwMode === 'clear'}
								<p class="notice">The channel password will be removed on save.</p>
								<button type="button" disabled={busy || stale} onclick={clearPwState}>Cancel password removal</button>
							{:else}
								<button type="button" disabled={busy || stale || !secureCtx} onclick={() => { pwMode = 'replace'; }}>{original?.protected ? 'Change password' : 'Set password'}</button>
								{#if original?.protected}
									<button type="button" disabled={busy || stale} onclick={() => { pwMode = 'clear'; }}>Remove password</button>
								{/if}
								{#if !secureCtx}<p class="muted">Setting a password requires a secure context.</p>{/if}
							{/if}
						</fieldset>
					{/if}
					{#if protectedDelete}
						<label><input type="checkbox" required disabled={busy || stale} bind:checked={confirmProtectedDelete} />
							I confirm deletion of this protected channel.</label>
					{/if}
					{#if systemDelete}
						<label><input type="checkbox" required disabled={busy || stale} bind:checked={confirmSystemDelete} />
							I confirm deletion of this system-owned channel.</label>
					{/if}
				{/if}
			{/if}
			{#if problem}<p class="error">{problem}</p>{/if}
			{#if !deleting}
				<section aria-label="Draft check">
					<button type="button" disabled={!canCheck} onclick={checkDraft}>Check draft</button>
					<span class="muted">{mode === 'saylinks' ? 'Check phrases manually.' : 'Names are checked automatically.'} The server checks again when you save.</span>
					{#if checkError}<p class="error" role="alert">{checkError}</p>{/if}
					<div role="status">
						{#if checking}
							Checking draft…
						{:else if checked}
							{#if checked.channels}<p class="error">Matching channels: {checked.channels}</p>{/if}
							{#if mode === 'reserved' && checked?.channels}
								<button type="button" disabled={busy || !read} onclick={viewChannelsFromCheck}>View channels</button>
							{/if}
							{#if checked.reserved}<p class="error">Matching reserved names: {checked.reserved}</p>{/if}
							{#if nameConflict}<p class="error">Choose a different name to save.</p>{/if}
							{#if checked.saylinks}<p class="error">Matching saylinks: {checked.saylinks}</p>{/if}
							{#if mode === 'channels' && !checked.ownerValid}
								<p class="error">Owner must match one active character.</p>
							{:else if !checked.channels && !checked.reserved && !checked.saylinks}
								No conflicts found.
							{/if}
						{/if}
					</div>
				</section>
			{/if}
			<label>Reason <input placeholder="1–240 UTF-8 bytes" disabled={busy || stale} bind:value={reason} /></label>
			<p class="muted">This audited change writes directly to the database.</p>
			<div class="row">
				<button class:danger={deleting} class:primary={!deleting} disabled={!ready}>{deleting ? 'Delete' : 'Save'}</button>
				{#if original && !deleting}
					<button type="button" disabled={!manage || busy} onclick={reloadRecord}>Reload record</button>
				{/if}
				<button type="button" disabled={busy || stale || deleting} onclick={reset}>Reset</button>
				<button type="button" disabled={busy} onclick={cancel}>Cancel</button>
			</div>
		</form>
	{:else}
		<form class="panel row" onsubmit={(e) => { e.preventDefault(); void load(mode, q.trim(), 0, filter); }}>
			<label>Search chat <input type="search" bind:this={searchInput} disabled={busy} bind:value={q} /></label>
			<label>Chat filter
				<select disabled={busy} bind:value={filter}>
					<option value="">All</option>
					{#each Object.entries(chatFilters[mode]) as [value, label]}
						<option {value}>{label}</option>
					{/each}
				</select>
			</label>
			<button type="button" disabled={!read || busy || pendingSearch} onclick={refreshDirectory}>Refresh directory</button>
			<button disabled={busy}>Search</button>
			{#if manage}<button type="button" disabled={busy} onclick={() => edit(null)}>New {noun}</button>{/if}
		</form>
		{#if pendingSearch}
			<p>Choose Search to apply these filters.</p>
		{:else}
			<table>
				<thead><tr>
					<th>ID</th><th>{mode === 'saylinks' ? 'Phrase' : 'Name'}</th>
					{#if mode === 'channels'}<th>Owner</th><th>Minimum status</th><th>Protection</th>{/if}
					{#if manage}<th>Actions</th>{/if}
				</tr></thead>
				<tbody>
					{#each page.rows as row (row.id)}
						<tr aria-current={highlighted === row.id ? "true" : undefined}>
							<td>{row.id}</td>
							<td>
								{#if !manage && highlighted === String(row.id)}
									<mark>{mode === 'saylinks' ? row.phrase : row.name}</mark>
								{:else}
									{mode === 'saylinks' ? row.phrase : row.name}
								{/if}
							</td>
							{#if mode === 'channels'}<td>{ownerLabel(row)}</td><td>{row.minstatus} ({statusLabel(row.minstatus ?? '') ?? 'Unknown status'})</td><td>{row.protected ? 'Protected' : 'None'}</td>{/if}
							{#if manage}
								<td>
									<button onclick={() => edit(row)}>Edit</button>
									<button onclick={() => editAsCopy(row)}>Copy</button>
									<button disabled={!!row.protected && mode !== 'channels'} onclick={() => edit(row, true)}>Delete</button>
								</td>
							{/if}
						</tr>
					{:else}
						<tr><td colspan={(mode === 'channels' ? 5 : 2) + Number(manage)}>{busy ? 'Loading…' : 'No matching rows.'}</td></tr>
					{/each}
				</tbody>
			</table>
			<div class="row">
				<button disabled={busy || !offset} onclick={() => load(mode, applied, offset - 50, appliedFilter)}>Previous</button>
				Page {Math.floor(offset / 50) + 1}{#if count !== null}
					of {Math.max(1, Math.ceil(count / 50))} <span class="count">{count} results</span>
				{/if}
				<button disabled={busy || !page.more} onclick={() => load(mode, applied, offset + 50, appliedFilter)}>Next</button>
			</div>
			{#if read && can('audit.read')}<ChatHistory {mode} rows={page.rows} />{/if}
		{/if}
	{/if}
{:else}
	<p>Player and log access required.</p>
{/if}
