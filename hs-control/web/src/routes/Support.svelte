<script lang="ts">
	import { onMount } from 'svelte';
	import { api, app, can } from '../lib/state.svelte';
	import { ApiError } from '../lib/api';
	import { utf8Bytes } from '../lib/columns';
	import { validReason } from '../lib/definitions';
	import { errorText, when } from '../lib/format';
	import { actions, categories, ageLabel, canTriage, supportChange, type Action } from '../lib/support';
	import type { Petition, PetitionDetail, SupportHistory, SupportStaff } from '../lib/api-types';

	const read = $derived(can('players.read') && can('logs.read'));
	const manage = $derived(read && can('players.manage'));
	const actor = $derived(app.session?.admin.name ?? '');
	const ownerActions: Action[] = ['note', 'wait', 'escalate', 'reopen', 'release'];
	let q = $state('');
	let queue = $state('');
	let applied = $state({ q: '', state: '' });
	let offset = $state(0);
	let rows = $state<Petition[]>([]);
	let more = $state(false);
	let selected = $state<PetitionDetail | null>(null);
	let history = $state<SupportHistory[]>([]);
	let reason = $state('');
	let category = $state('');
	let staff = $state<SupportStaff[]>([]);
	let assigneeId = $state('');
	let staffError = $state('');
	const assignee = $derived(staff.find(person => person.id === assigneeId));
	let now = $state(Date.now() / 1000);
	let error = $state('');
	let message = $state('');
	let busy = $state(false);
	let stale = $state(false);
	const ready = $derived(manage && !busy && !stale && validReason(reason));

	onMount(() => {
		void list();
		const timer = setInterval(() => { now = Date.now() / 1000; }, 30000);
		return () => clearInterval(timer);
	});

	async function list(start = 0, criteria = applied) {
		if (!read || busy) return;
		if (utf8Bytes(criteria.q) > 64) {
			error = 'Search is limited to 64 UTF-8 bytes.';
			return;
		}
		busy = true;
		selected = null;
		staff = [];
		assigneeId = staffError = '';
		history = [];
		rows = [];
		more = false;
		reason = error = message = '';
		try {
			const result = await api.call<{ rows: Petition[]; more: boolean }>('GET support', { query: { ...criteria, offset: start } });
			applied = { ...criteria };
			q = criteria.q;
			queue = criteria.state;
			offset = start;
			rows = result.rows;
			more = result.more;
		} catch (e) {
			error = errorText(e);
		} finally { busy = false; }
	}

	async function detail(dib: string, notice = '') {
		if (!read || busy) return;
		error = '';
		message = notice;
		busy = stale = true;
		try {
			const result = await api.call<{ rows: PetitionDetail[]; history: SupportHistory[] }>('GET support', { query: { dib } });
			const row = result.rows[0];
			if (!row || row.dib !== dib || result.rows.length !== 1) throw new Error('Petition no longer available. Refresh the queue.');
			selected = row;
			category = row.category;
			history = result.history;
			stale = false;
			reason = assigneeId = staffError = '';
			staff = [];
			if (manage && row.ischeckedout === '0' && (!row.owner || row.owner === actor)) {
				try {
					const result = await api.call<{ staff: SupportStaff[] }>('GET support', { query: { staff: 1 } });
					staff = result.staff.filter(person => person.name !== row.owner);
				} catch (e) {
					staffError = errorText(e);
				}
			}
		} catch (e) {
			error = errorText(e);
		} finally { busy = false; }
	}

	async function act(action: Action) {
		if (!ready || !selected || !canTriage(selected, actor, action, category, assignee)) return;
		if (action === 'takeover' && !confirm(`Take over petition #${selected.petid} from ${selected.owner}? You will become its owner.`)) return;
		const dib = selected.dib;
		busy = true;
		message = error = '';
		try {
			const body = supportChange(selected, actor, action, reason, category, assignee);
			message = (await api.call<{ message: string }>('POST support', { body })).message;
			reason = '';
		} catch (e) {
			error = errorText(e);
			stale = !(e instanceof ApiError) || e.status === 0 || e.status === 409 || e.status === 404 || e.status >= 500;
			return;
		} finally { busy = false; }
		await detail(dib, message);
	}
</script>

<h1>Support</h1>
<p>Staff triage is internal. It does not send messages, check out petitions in game or modify player data.</p>
{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p class="notice" role="status">{message}</p>{/if}
{#if !read}
	<p>Player and log access required.</p>
{:else if selected}
	<div class="row">
		<button disabled={busy} onclick={() => list(offset)}>Back to queue</button>
		<button disabled={busy} onclick={() => detail(selected!.dib)}>Refresh petition</button>
	</div>
	{#if stale && !busy}<p class="notice">Refresh this petition before making another change.</p>{/if}
	<section class="panel" aria-label="Petition details">
		<h2>Petition #{selected.petid} · {selected.charname}</h2>
		<p>{selected.state} · {selected.category || 'Uncategorized'} · {selected.owner || 'Unclaimed'} · Revision {selected.revision}</p>
		<p>Sent {when(Number(selected.senttime))} · {ageLabel(selected.senttime, now)} · Zone {selected.zone} · Urgency {selected.urgency} · Checkouts {selected.checkouts}</p>
		{#if selected.ischeckedout !== '0'}<p class="notice">Checked out in game. Staff triage is paused.</p>{/if}
		<h3>Petition text</h3>
		<pre class="preview">{selected.petitiontext || 'No petition text.'}</pre>
		<h3>GM text</h3>
		<pre class="preview">{selected.gmtext || 'No GM text.'}</pre>
	</section>
	{#if manage && selected.ischeckedout === '0'}
		<section class="panel" aria-label="Internal triage">
			<h2>Internal triage</h2>
			<p class="muted">Reasons are retained in staff history.</p>
			<label>Reason <input size="32" placeholder="1–200 UTF-8 bytes" disabled={busy || stale} bind:value={reason} /></label>
			{#if selected.owner && selected.owner !== actor}
				<button disabled={!ready} onclick={() => act('takeover')}>Take over</button>
			{:else if !selected.owner}
				<button disabled={!ready} onclick={() => act('claim')}>Claim</button>
			{:else}
				<div class="row">
					{#each ownerActions as action}
						<button disabled={!ready || !canTriage(selected, actor, action, category)} onclick={() => act(action)}>{actions[action]}</button>
					{/each}
				</div>
				<label>Category
					<select bind:value={category} disabled={busy || stale}>
						<option value="" disabled>Choose a category</option>
						{#each categories as option}<option value={option}>{option}</option>{/each}
					</select>
				</label>
				<button disabled={!ready || !canTriage(selected, actor, 'category', category)} onclick={() => act('category')}>Set category</button>
			{/if}
			{#if !selected.owner || selected.owner === actor}
				{#if staffError}
					<p class="error" role="alert">Cannot load assignees. {staffError}</p>
				{:else if staff.length}
					<div class="row">
						<label>Assignee
							<select disabled={busy || stale} bind:value={assigneeId}>
								<option value="">Choose staff</option>
								{#each staff as person (person.id)}
									<option value={person.id}>{person.name}</option>
								{/each}
							</select>
						</label>
						<button disabled={!ready || !canTriage(selected, actor, 'assign', category, assignee)} onclick={() => act('assign')}>Assign</button>
					</div>
				{:else if !busy && !stale}
					<p class="muted">No eligible staff available for assignment.</p>
				{/if}
			{/if}
		</section>
	{/if}
	<section aria-label="Staff history">
		<h2>Staff history</h2>
		<p>Latest 100 actions, newest first. Times are local.</p>
		<table>
			<thead><tr><th>Revision</th><th>When</th><th>Staff</th><th>Action</th><th>Owner</th><th>Reason</th></tr></thead>
			<tbody>
				{#each history as event}
					<tr><td>{event.revision}</td><td>{when(Number(event.at))}</td><td>{event.actor}</td><td>{event.action}</td><td>{event.owner || 'Unclaimed'}</td><td>{event.reason}</td></tr>
				{:else}
					<tr><td colspan="6">No triage history yet.</td></tr>
				{/each}
			</tbody>
		</table>
	</section>
{:else}
	<form class="row panel" onsubmit={(e) => { e.preventDefault(); void list(0, { q: q.trim(), state: queue }); }}>
		<label>Character or petition ID <input type="search" disabled={busy} bind:value={q} /></label>
		<label>Queue
			<select disabled={busy} bind:value={queue}>
				<option value="">All petitions</option><option value="unclaimed">Unclaimed</option>
				<option value="mine">Mine</option><option value="waiting">Waiting</option><option value="escalated">Escalated</option>
			</select>
		</label>
		<button disabled={busy}>Search petitions</button>
	</form>
	<p>Times are local. Aging starts at 30 minutes and overdue at 2 hours.</p>
	<table>
		<thead><tr><th>Petition</th><th>Character</th><th>Zone</th><th>Sent</th><th>Age</th><th>Urgency</th><th>Status</th><th>Category</th><th>Owner</th><th>Action</th></tr></thead>
		<tbody>
			{#each rows as row (row.dib)}
				<tr>
					<td>#{row.petid}</td><td>{row.charname}</td><td>{row.zone}</td><td>{when(Number(row.senttime))}</td>
					<td class:warn={now - Number(row.senttime) >= 1800}>{ageLabel(row.senttime, now)}</td>
					<td>{row.urgency}</td><td>{row.state}{row.ischeckedout !== '0' ? ' · Checked out in game' : ''}</td>
					<td>{row.category || 'Uncategorized'}</td><td>{row.owner || 'Unclaimed'}</td>
					<td><button disabled={busy} onclick={() => detail(row.dib)}>Open petition</button></td>
				</tr>
			{:else}
				<tr><td colspan="10">{busy ? 'Loading…' : 'No matching petitions.'}</td></tr>
			{/each}
		</tbody>
	</table>
	<div class="row">
		<button disabled={busy || !offset} onclick={() => list(offset - 50)}>Previous</button>
		Page {offset / 50 + 1}
		<button disabled={busy || !more} onclick={() => list(offset + 50)}>Next</button>
	</div>
{/if}
