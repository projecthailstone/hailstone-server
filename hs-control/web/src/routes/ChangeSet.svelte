<script lang="ts">
	import EmoteGroups from '../components/EmoteGroups.svelte';
	// One change set (slices M7 and M8): its rows' diffs, the last validation, conflicts with "take theirs, reapply
	// mine", and the review rule's buttons (review.ts): content developers submit, an admin or owner approves and
	// publishes, admins and owners may publish their own directly.
	import { onMount } from 'svelte';
	import { api, app, can, contentTables, setDraft, socket, who } from '../lib/state.svelte';
	import { ApiError } from '../lib/api';
	import { go, href } from '../lib/router';
	import { diffLines } from '../lib/diff';
	import { errorText, keyText, when } from '../lib/format';
	import { offers, type ButtonId } from '../lib/review';
	import { conflictOf, diffSummary, insertAsUpdatePut, rebasePut, rebaseRow, type Rebased } from '../lib/rowdiff';
	import { keyParam, valuesOf } from '../lib/rowform';
	import RowDiff from '../components/RowDiff.svelte';
	import type { ChangeSet, ChangeSetRow, ContentRow, TableDesc, Validation } from '../lib/api-types';

	let { id }: { id: number } = $props();

	let cs = $state<ChangeSet | null>(null);
	let tables = $state<TableDesc[]>([]);
	let error = $state('');
	let message = $state('');
	let busy = $state(false);
	let note = $state('');
	let validation = $state<(Validation & { ok?: boolean; message?: string }) | null>(null);
	let resetTimers = $state(false);
	let spawns = $state<'next_boot' | 'repop'>('next_boot');
	let allColumns = $state(false);
	// a conflicting row compared with the row as it is now
	let compare = $state<Record<string, { theirs: ContentRow | null; merged: Rebased | null; error?: string }>>({});

	const SPAWN_TABLES = ['spawn2', 'spawngroup', 'spawnentry'];

	async function load() {
		try {
			cs = await api.changeset(id);
			validation = cs.validation;
			error = '';
		} catch (e) {
			error = errorText(e);
		}
	}

	onMount(() => {
		void load();
		contentTables().then((t) => (tables = t), () => (tables = []));
		return socket.subscribe('changesets', (d) => {
			const e = d as { id?: number; ids?: number[] };
			if (e.id === id || e.ids?.includes(id)) void load();
		});
	});

	const holdsScripts = $derived(!!cs?.rows?.some((r) => r.table === 'quest_scripts'));
	const holdsSpawns = $derived(!!cs?.rows?.some((r) => SPAWN_TABLES.includes(r.table)));
	const info = $derived(cs ? { state: cs.state, created_by: cs.created_by_id, scripts: holdsScripts } : null);
	const offered = $derived(info ? offers(info, who()) : { buttons: [], waiting: '' });
	const editableRows = $derived(!!cs && ['draft', 'rejected', 'failed'].includes(cs.state) && can('changes.edit'));
	const rowId = (r: Pick<ChangeSetRow, 'table' | 'key'>) => r.table + ' ' + keyParam(r.key);
	const tableOf = (name: string) => tables.find((t) => t.name === name);

	async function act(what: () => Promise<unknown>, done: string) {
		busy = true;
		error = '';
		message = '';
		try {
			const r = await what();
			message = done;
			const m = (r as { message?: string } | null)?.message;
			if (m) message += ` ${m}`;
			const w = (r as { warnings?: { message: string }[] } | null)?.warnings;
			if (w?.length) message += ` Warnings: ${w.map((x) => x.message).join('; ')}`;
			note = '';
			await load();
			return r;
		} catch (e) {
			error = errorText(e);
			const d = (e as ApiError).details as Validation | null;
			if (d && typeof d === 'object' && 'problems' in d) validation = d;
			return null;
		} finally {
			busy = false;
		}
	}

	const publishOpts = () => ({ reset_quest_timers: resetTimers, ...(holdsSpawns ? { spawns } : {}) });

	async function run(b: ButtonId) {
		switch (b) {
			case 'validate': {
				const r = await act(() => api.validate(id), 'Validated.');
				if (r) validation = r as Validation;
				return;
			}
			case 'publish':
			case 'publish-approved':
				return act(() => api.publish(id, publishOpts()), 'Published.');
			case 'submit-review':
				return act(() => api.publish(id, publishOpts()), 'Submitted for review.');
			case 'submit':
				return act(() => api.transition(id, 'submit', note), 'Submitted for review.');
			case 'approve':
				return act(() => api.transition(id, 'approve', note), 'Approved.');
			case 'approve-publish': {
				const r = await act(() => api.transition(id, 'approve', note), 'Approved.');
				if (r) await act(() => api.publish(id, publishOpts()), 'Approved and published.');
				return;
			}
			case 'reject':
				return act(() => api.transition(id, 'reject', note), 'Rejected.');
			case 'abandon':
				if (!confirm(`Abandon change set #${id}?`)) return;
				return act(() => api.transition(id, 'abandon', note), 'Abandoned.');
			case 'revert': {
				busy = true;
				try {
					const r = await api.revert(id);
					go('/changesets/' + r.id);
				} catch (e) {
					error = errorText(e);
				} finally {
					busy = false;
				}
				return;
			}
		}
	}

	async function removeRow(r: ChangeSetRow) {
		await act(() => api.deleteRow(id, r.table, r.key), 'Row taken out of the draft.');
	}

	async function compareRow(r: ChangeSetRow) {
		try {
			const theirs = await api.contentRow(r.table, r.key);
			const t = tableOf(r.table);
			const merged = r.op === 'update' && r.after ? rebaseRow(r.before, r.after, t ? valuesOf(t, theirs.row) : theirs.row) : null;
			compare = { ...compare, [rowId(r)]: { theirs, merged } };
		} catch (e) {
			const gone = e instanceof ApiError && e.status === 404;
			compare = { ...compare, [rowId(r)]: { theirs: null, merged: null, error: gone ? 'The row no longer exists.' : errorText(e) } };
		}
	}

	async function takeTheirsReapplyMine(r: ChangeSetRow) {
		const c = compare[rowId(r)];
		if (!c?.theirs) return;
		const t = tableOf(r.table);
		const put = rebasePut(r, c.theirs.base_hash, c.merged, t?.key ?? Object.keys(r.key));
		const done = await act(() => api.putRow(id, put), 'Rebased on the row as it is now: validate again.');
		if (done) {
			const { [rowId(r)]: _, ...rest } = compare;
			compare = rest;
		}
	}

	// an insert whose key exists now: the draft's row as an update of the existing one, in one put (the server keeps
	// the drafted insert as it was when the put fails, e.g. 409 when the row moved again since Compare)
	async function insertToUpdate(r: ChangeSetRow) {
		const c = compare[rowId(r)];
		if (!c?.theirs || !r.after) return;
		const t = tableOf(r.table);
		const put = insertAsUpdatePut(r, c.theirs.base_hash, t?.key ?? Object.keys(r.key));
		const done = await act(() => api.putRow(id, put), 'The insert is now an update of the existing row: validate again.');
		if (done) {
			const { [rowId(r)]: _, ...rest } = compare;
			compare = rest;
		}
	}
</script>

{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p class="notice">{message}</p>{/if}

{#if cs}
	<h1>Change set #{cs.id}: {cs.title}</h1>
	<div class="panel">
		<p>
			<span class={'badge ' + cs.state} data-testid="cs-state">{cs.state}</span>
			{#if cs.live_state !== 'none'}<span class={'badge ' + cs.live_state}>{cs.live_state}</span>{/if}
			by {cs.created_by}, {when(cs.created_at)}
			{#if cs.content_version}, content version {cs.content_version}{/if}
			{#if cs.git_commit}, commit <span class="mono">{cs.git_commit.slice(0, 10)}</span>{/if}
			{#if cs.reverts_id}, reverts <a href={'#/changesets/' + cs.reverts_id}>#{cs.reverts_id}</a>{/if}
			{#if app.draft === cs.id}<span class="badge">current draft</span>{/if}
		</p>
		{#if cs.description}<p>{cs.description}</p>{/if}
		{#if cs.submitted_at}<p class="muted">Submitted {when(cs.submitted_at)}.</p>{/if}
		{#if cs.reviewed_by}
			<p class="muted">
				Reviewed by {cs.reviewed_by}, {when(cs.reviewed_at)}{#if cs.review_note}: "{cs.review_note}"{/if}
			</p>
		{/if}
		{#if cs.published_by}<p class="muted">Published by {cs.published_by}, {when(cs.published_at)}.</p>{/if}

		<div class="row" data-testid="cs-actions">
			{#each offered.buttons as b (b.id)}
				<button class={b.kind ?? ''} onclick={() => run(b.id)} disabled={busy}>{b.label}</button>
			{/each}
			{#if offered.waiting}<span class="muted">{offered.waiting}</span>{/if}
		</div>
		{#if ['draft', 'rejected', 'failed', 'submitted', 'approved'].includes(cs.state)}
			<div class="row">
				<input class="grow" placeholder="note (for a review step: why it was rejected, what changed)" bind:value={note} maxlength="2000" />
				{#if holdsScripts}<label><input type="checkbox" bind:checked={resetTimers} /> reset quest timers</label>{/if}
				{#if holdsSpawns}
					<label>
						spawn points
						<select bind:value={spawns} aria-label="spawns">
							<option value="next_boot">at each zone's next boot</option>
							<option value="repop">repop the zones now</option>
						</select>
					</label>
				{/if}
			</div>
			{#if holdsSpawns && spawns === 'repop'}
				<p class="warn">
					A repop despawns every NPC in the zones it names and resets their encounters, quest timers and zone timers.
					Validate first: it names the zones{validation?.spawn_zones?.length ? ` (${validation.spawn_zones.join(', ')})` : ''};
					Status shows the players in each.
				</p>
			{/if}
		{/if}
		{#if holdsScripts && !can('quests.edit')}
			<p class="muted">It holds scripts: only an owner or admin (quests.edit) may submit, approve or publish it.</p>
		{/if}
	</div>

	{#if validation}
		<div class="panel" data-testid="validation">
			<h2>Validation {validation.ok ? '(passed)' : ''}</h2>
			{#if validation.message}<p>{validation.message}</p>{/if}
			{#each validation.problems ?? [] as p, i (i)}<p class="bad">{p.path} {p.line ? `:${p.line}` : ''} {p.message}</p>{/each}
			{#each validation.warnings ?? [] as p, i (i)}<p class="warn">{p.path} {p.message}</p>{/each}
			{#each validation.conflicts ?? [] as c, i (i)}<p class="bad">conflict: {c.table} {keyText(c.key)}: {c.why}</p>{/each}
			{#if validation.direct_edit_keys?.length}
				<p class="warn">{validation.direct_edit_keys.length} rows edited outside change sets go live with it.</p>
			{/if}
			{#if validation.spawn_zones?.length}<p class="muted">Spawn zones: {validation.spawn_zones.join(', ')}</p>{/if}
		</div>
	{/if}

	<div class="row">
		<h2 class="grow">Rows ({cs.rows?.length ?? 0})</h2>
		<label><input type="checkbox" bind:checked={allColumns} /> show unchanged columns</label>
	</div>
	{#each cs.rows ?? [] as r (rowId(r))}
		{@const why = conflictOf(validation?.conflicts, r)}
		{@const cmp = compare[rowId(r)]}
		<div class="panel" class:conflict={!!why} data-testid="cs-row">
			<div class="row">
				<strong class="mono">{r.table}</strong>
				{#if r.table === 'quest_scripts'}
					<span class="mono">{keyText(r.key)}</span>
				{:else if r.table === 'hs_quest'}
					<a class="mono" href={href('/questdata/edit', { name: r.key.name ?? '' })}>{keyText(r.key)}</a>
				{:else}
					<a class="mono" href={href(`/content/${r.table}/row`, { key: keyParam(r.key) })}>{keyText(r.key)}</a>
				{/if}
				<span class="badge">{r.op}</span>
				<span class="muted">{diffSummary(r)}</span>
				{#if r.table === 'quest_scripts' && r.key.path && editableRows}
					<a href={href('/quests/edit', { path: r.key.path, changeset: cs.id })}>edit</a>
				{/if}
				{#if r.table === 'hs_quest' && r.key.name && editableRows}
					<a href={href('/questdata/edit', { name: r.key.name })} onclick={() => setDraft(cs!.id)} title="makes this change set the header's draft">edit</a>
				{/if}
				{#if editableRows}
					<button class="link" onclick={() => removeRow(r)} disabled={busy}>remove from the draft</button>
				{/if}
			</div>
			{#if why}
				<div class="notice">
					<strong>Conflict:</strong> {why}.
					{#if r.table === 'quest_scripts'}
						Open the script's editor: it shows theirs beside yours.
					{:else if r.table === 'hs_quest'}
						Open the quest's editor and save: it shows theirs beside yours and keeps yours on theirs.
					{:else if !cmp}
						<button onclick={() => compareRow(r)} disabled={busy}>Compare with the row now</button>
					{/if}
				</div>
			{/if}
			{#if cmp}
				<div class="panel" data-testid="conflict">
					{#if cmp.error}
						<p class="bad">{cmp.error}</p>
						{#if editableRows}<button onclick={() => removeRow(r)} disabled={busy}>Take it out of the draft</button>{/if}
					{:else if cmp.theirs && r.op === 'insert'}
						<p>The key exists now:</p>
						<RowDiff op="update" before={cmp.theirs.row} after={r.after} columns={tableOf(r.table)?.columns} />
						{#if editableRows}<button onclick={() => insertToUpdate(r)} disabled={busy}>Make it an update of that row</button>{/if}
					{:else if cmp.theirs && r.op === 'delete'}
						<p>The row was changed since the draft; deleting it deletes it as it is now:</p>
						<RowDiff op="update" before={r.before} after={cmp.theirs.row} columns={tableOf(r.table)?.columns} />
						{#if editableRows}<button onclick={() => takeTheirsReapplyMine(r)} disabled={busy}>Delete it as it is now</button>{/if}
					{:else if cmp.theirs && cmp.merged}
						<table>
							<thead><tr><th>Column</th><th>Draft's base</th><th>Theirs (now)</th><th>Mine</th><th>Result</th></tr></thead>
							<tbody>
								{#each [...cmp.merged.theirs, ...cmp.merged.mine] as c (c)}
									{@const clash = cmp.merged.clashes.find((x) => x.column === c)}
									<tr class:clash={!!clash}>
										<td class="mono">{c}</td>
										<td class="mono">{r.before?.[c] ?? 'NULL'}</td>
										<td class="mono">{cmp.theirs.row[c] ?? 'NULL'}</td>
										<td class="mono">{r.after?.[c] ?? 'NULL'}</td>
										<td class="mono">{cmp.merged.row[c] ?? 'NULL'}{#if clash} <span class="bad">(both changed: mine kept)</span>{/if}</td>
									</tr>
								{/each}
							</tbody>
						</table>
						{#if editableRows}
							<div class="row">
								<button class="primary" onclick={() => takeTheirsReapplyMine(r)} disabled={busy}>Take theirs, reapply mine</button>
								<button onclick={() => removeRow(r)} disabled={busy}>Drop mine (take it out of the draft)</button>
							</div>
						{/if}
					{/if}
				</div>
			{/if}
			{#if r.table === 'quest_scripts' || r.table === 'hs_quest'}
				{@const field = r.table === 'hs_quest' ? 'document' : 'body'}
				<table class="diff">
					<tbody>
						{#each diffLines(r.before?.[field] ?? '', r.after?.[field] ?? '').filter((l) => l.kind !== 'same') as l, i (i)}
							<tr class={l.kind}><td class="num">{l.a ?? ''}</td><td class="num">{l.b ?? ''}</td><td>{l.kind === 'add' ? '+' : '-'} {l.text}</td></tr>
						{:else}
							<tr><td class="muted">no changes</td></tr>
						{/each}
					</tbody>
				</table>
			{:else}
				{#if r.table === 'npc_emotes'}
					<p class="notice">This affects every NPC using the group. Check for other lines before removing the last one.</p>
					<EmoteGroups before={r.before} after={r.after} />
				{/if}
				<RowDiff op={r.op} before={r.before} after={r.after} columns={tableOf(r.table)?.columns} all={allColumns} />
			{/if}
		</div>
	{/each}
{/if}
