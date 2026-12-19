<script lang="ts">
	import { onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { when, errorText } from '../lib/format';

	type Section = 'players' | 'rules' | 'logs' | 'accounts';
	type Player = { id: number; name: string; zone: number; instance: number; level: number; state: string; selection: string };
	type Account = { id: number; name: string; status: string; action: 'ban' | 'unban' | '' };
	type Event = { id: string; at: string; node: string; process: string; kind: string; pid: string; exit: string; signal: string; zone: string };
	type Rules = { id: number; name: string; values: Record<string, string>; stored: Record<string, string> };
	let { page }: {page: Section} = $props();
	const titles = { players: 'Online players', rules: 'Runtime rules', logs: 'Process logs', accounts: 'Game accounts' };
	let filter = $state('');
	let hours = $state(24);
	let offset = $state(0);
	let more = $state(false);
	let error = $state('');
	let note = $state('');
	let busy = $state(false);
	let different = $state(false);
	let players = $state<Player[]>([]);
	let accounts = $state<Account[]>([]);
	let events = $state<Event[]>([]);
	let rules = $state<Rules>();
	let applied = $state('');
	const names = $derived.by(() => {
		const snapshot = rules;
		return snapshot ? Object.keys(snapshot.values).filter(name =>
		name.toLowerCase().includes(applied.toLowerCase()) &&
		(!different || (snapshot.stored[name] !== undefined && snapshot.values[name] !== snapshot.stored[name]))).sort() : [];
	});

	async function load(start = 0) {
		if (busy) return;
		busy = true;
		error = '';
		more = false;
		offset = start;
		applied = filter.trim();
		const query = { q: applied, offset };
		players = []; accounts = []; events = []; rules = undefined;
		try {
			if (page === 'players') {
				const result = await api.call<{rows: Player[]; total: number}>('GET players', {query});
				players = result.rows;
				more = start + 50 < result.total;
			} else if (page === 'accounts') {
				const result = await api.call<{rows: Account[]; more: boolean}>('GET accounts', {query});
				accounts = result.rows;
				more = result.more;
			} else if (page === 'logs') {
				const result = await api.call<{rows: Event[]; more: boolean}>('GET logs', {query: {...query, hours}});
				events = result.rows;
				more = result.more;
			} else rules = await api.call<Rules>('GET rules');
		} catch (e) { error = errorText(e); }
		finally { busy = false; }
	}

	async function act(row: Player | Account, action: string) {
		if (busy) return;
		const message = action === 'message' ? prompt('Message for ' + row.name + ' (up to 200 bytes)')?.trim() : '';
		if (action === 'message' ? !message : !confirm(action + ' ' + row.name + ' (#' + row.id + ')?')) return;
		busy = true;
		error = note = '';
		try {
			const result = 'selection' in row
				? await api.call<{message: string}>('POST players/action', {body: {id:row.id, selection:row.selection, action, message}})
				: await api.call<{message: string}>('POST accounts/moderate', {body: {id:row.id, action}});
			note = row.name + ' — ' + result.message;
		} catch (e) { error = errorText(e); return; }
		finally { busy = false; }
		await load(offset);
	}
	onMount(() => { void load(); });
</script>

<h1>{titles[page]}</h1>
<form class="row" onsubmit={(e) => { e.preventDefault(); note = ''; void load(); }}>
	<label>{page === 'logs' ? 'Process' : page === 'rules' ? 'Rule name' : 'Name'}
		<input type="search" maxlength="64" bind:value={filter} disabled={busy} />
	</label>
	{#if page === 'logs'}
		<label>Window <select bind:value={hours} disabled={busy}>
			<option value={1}>Last hour</option><option value={24}>Last day</option>
			<option value={168}>Last week</option><option value={720}>Last 30 days</option>
		</select></label>
	{/if}
	<button disabled={busy}>{busy ? 'Loading…' : 'Search / refresh'}</button>
</form>
{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if note}<p class="notice" role="status">{note}</p>{/if}
{#if page === 'players'}
	<p class="muted">Refresh before acting. Only ordinary players with an active session can receive a message or be kicked.</p>
	<table><thead><tr><th>Character</th><th>Level</th><th>Zone ID</th><th>Instance</th><th>State</th><th>Actions</th></tr></thead>
	<tbody>{#each players as p}
		<tr><td>{p.name} (#{p.id})</td><td>{p.level}</td><td>{p.zone}</td><td>{p.instance}</td><td>{p.state}</td>
			<td>{#if can('players.manage') && p.selection}
				<button disabled={busy} onclick={() => act(p,'message')}>Message</button>
				<button disabled={busy} onclick={() => act(p,'kick')}>Kick</button>
			{/if}</td></tr>
	{/each}</tbody></table>
{:else if page === 'accounts'}
	<p class="muted">Bans block future logins. To end a current session, use Players. Staff and linked accounts are protected.</p>
	<table><thead><tr><th>ID</th><th>Account</th><th>Status</th><th>Actions</th></tr></thead>
	<tbody>{#each accounts as a}
		<tr><td>{a.id}</td><td>{a.name}</td><td>{a.status}</td><td>
			{#if can('accounts.manage') && a.action}
				<button disabled={busy} onclick={() => act(a,a.action)}>{a.action === 'ban' ? 'Ban' : 'Unban'}</button>
			{/if}
		</td></tr>
	{/each}</tbody></table>
{:else if page === 'logs'}
	<p class="muted">Process lifecycle events, newest first. Raw log messages and command arguments are excluded.</p>
	<table><thead><tr><th>Time</th><th>Node</th><th>Process</th><th>PID</th><th>Event</th><th>Exit</th><th>Signal</th><th>Zone</th></tr></thead>
	<tbody>{#each events as e}
		<tr><td>{when(Number(e.at))}</td><td>{e.node}</td><td>{e.process}</td><td>{e.pid}</td><td>{e.kind}</td><td>{e.exit}</td><td>{e.signal}</td><td>{e.zone}</td></tr>
	{/each}</tbody></table>
{:else if rules}
	<p>World ruleset {rules.name} (#{rules.id})</p>
	<p class="muted">Numeric and boolean rules. Stored text may differ in formatting. Reload rules on each affected process after changes and verify any startup-only settings after restart.</p>
	<label><input type="checkbox" bind:checked={different} /> Only stored values with different text</label>
	<table><thead><tr><th>Rule</th><th>World now</th><th>Stored override</th></tr></thead>
	<tbody>{#each names as name}
		<tr><td>{name}</td><td>{rules.values[name]}</td><td class:warn={rules.stored[name] !== undefined && rules.stored[name] !== rules.values[name]}>{rules.stored[name] ?? 'Inherited or default'}</td></tr>
	{/each}</tbody></table>
{/if}
{#if !busy && !error && !(players.length || accounts.length || events.length || names.length)}<p>No matching records.</p>{/if}
{#if page !== 'rules'}
	<div class="row">
		<button disabled={busy || !offset} onclick={() => load(offset-50)}>Previous</button>
		Page {offset / 50 + 1}
		<button disabled={busy || !more} onclick={() => load(offset+50)}>Next</button>
	</div>
{/if}
