<script lang="ts">
	// One content row (slice M8): the row form grouped by the descriptor, checked as you type, saved into the current
	// draft as one change set row; references as links, and the rows that refer to this one.
	import { onMount } from 'svelte';
	import { api, app, can, contentTables, setDraft } from '../lib/state.svelte';
	import { ApiError, ConflictError } from '../lib/api';
	import { go, href } from '../lib/router';
	import { errorText, keyText } from '../lib/format';
	import { describe, isLongText } from '../lib/columns';
	import { putIntoDraft } from '../lib/drafts';
	import { rebaseRow } from '../lib/rowdiff';
	import {
		buffNote,
		buildPut,
		changedColumns,
		copyAsNew,
		defaultsOf,
		deletePut,
		fieldProblems,
		groupColumns,
		keyOf,
		keyParam,
		liveText,
		parseKeyParam,
		refLink,
		refOf,
		staleBase,
		valuesOf,
		type Mode,
	} from '../lib/rowform';
	import type { ChangeSet, ChangeSetRow, ColumnDesc, ContentRow, Problem, RowRefs, RowValues, TableDesc } from '../lib/api-types';

	let { table, query }: { table: string; query: Record<string, string> } = $props();

	let tables = $state<TableDesc[]>([]);
	let t = $state<TableDesc | null>(null);
	let mode = $state<Mode>('update');
	let stored = $state<ContentRow | null>(null);
	let refs = $state<RowRefs | null>(null);
	let draftSet = $state<ChangeSet | null>(null);
	let draftRow = $state<ChangeSetRow | null>(null);
	let values = $state<RowValues>({});
	let original = $state<RowValues | null>(null);
	let baseHash = $state<string | null>(null);
	let error = $state('');
	let message = $state('');
	let warnings = $state<Problem[]>([]);
	let serverProblems = $state<Record<string, string>>({});
	let clashes = $state<string[]>([]);
	let busy = $state(false);
	let conflict = $state(false);

	const editable = $derived(!!t && t.editable && can('changes.edit'));
	const deleted = $derived(draftRow?.op === 'delete');
	const problems = $derived(t ? { ...fieldProblems(t, values, mode), ...serverProblems } : {});
	const changed = $derived(t ? changedColumns(t, original, values) : []);
	const groups = $derived(t ? groupColumns(t) : []);
	const rowKey = $derived(t ? (mode === 'insert' ? keyOf(t, values) : original ? keyOf(t, original) : null) : null);

	function sameKey(a: RowValues, b: RowValues) {
		const ka = Object.keys(a);
		return ka.length === Object.keys(b).length && ka.every((k) => (a[k] ?? null) === (b[k] ?? null));
	}

	let loadedFor: number | null = null; // the draft the page was read with

	async function load() {
		loadedFor = app.draft;
		error = '';
		conflict = false;
		serverProblems = {};
		try {
			tables = await contentTables();
			t = tables.find((x) => x.name === table) ?? null;
			if (!t) throw new Error(`${table} is not a content table`);
			stored = null;
			refs = null;
			draftRow = null;
			draftSet = null;
			if (query.new) {
				mode = 'insert';
				const like = parseKeyParam(t, query.like);
				values = like ? copyAsNew(t, (await api.contentRow(t.name, like)).row) : defaultsOf(t);
				original = null;
				baseHash = null;
				return;
			}
			const key = parseKeyParam(t, query.key);
			if (!key) throw new Error(`the address names no ${t.name} key (${t.key.join(', ')})`);
			try {
				stored = await api.contentRow(t.name, key);
			} catch (e) {
				if (!(e instanceof ApiError && e.status === 404)) throw e;
			}
			if (stored && !t.document) refs = await api.contentRefs(t.name, stored.key).catch(() => null);
			if (app.draft) {
				try {
					draftSet = await api.changeset(app.draft);
					draftRow = draftSet.rows?.find((r) => r.table === t!.name && sameKey(r.key, stored?.key ?? key)) ?? null;
				} catch {
					draftSet = null;
				}
			}
			mode = 'update';
			if (draftRow && draftRow.op !== 'delete' && draftRow.after) {
				values = valuesOf(t, draftRow.after);
				baseHash = draftRow.base_hash;
			} else if (stored) {
				values = valuesOf(t, stored.row);
				baseHash = draftRow ? draftRow.base_hash : stored.base_hash;
			} else {
				throw new Error(`no ${t.name} ${keyText(key)}`);
			}
			original = { ...values };
		} catch (e) {
			error = errorText(e);
		}
	}

	onMount(load);

	// another draft chosen in the header: read the row again against it (a put of this page reloads by itself)
	$effect(() => {
		if (app.draft !== loadedFor && !busy && mode === 'update') void load();
	});

	function setValue(c: ColumnDesc, v: string | null) {
		values = { ...values, [c.name]: v };
		if (serverProblems[c.name]) {
			const { [c.name]: _, ...rest } = serverProblems;
			serverProblems = rest;
		}
	}

	// The 422 answer's problems ("npc_types.hp: 'x' is not a whole number") by column.
	function byColumn(details: unknown): Record<string, string> {
		const out: Record<string, string> = {};
		if (!Array.isArray(details)) return out;
		for (const p of details as Problem[]) {
			const m = /^[A-Za-z0-9_]+\.([A-Za-z0-9_]+): (.*)$/.exec(p?.message ?? '');
			if (m) out[m[1]] = m[2];
		}
		return out;
	}

	async function put(build: () => ReturnType<typeof buildPut>, done: string) {
		if (!t) return;
		const b = build();
		if (!b.ok) {
			error = b.error;
			return;
		}
		busy = true;
		error = '';
		message = '';
		warnings = [];
		try {
			const r = await putIntoDraft(api, app.draft, b.put, `edit ${t.name} ${keyText(b.put.key)}`, setDraft);
			warnings = r.answer.warnings ?? [];
			message = `${done} change set #${r.id}${r.created ? ' (a new draft)' : ''}.`;
			if (mode === 'insert') {
				go(`/content/${t.name}/row`, { key: keyParam(r.answer.key ?? b.put.key) });
				return;
			}
			await load();
		} catch (e) {
			if (e instanceof ConflictError && !draftRow && staleBase(mode, e.code, e.message)) {
				conflict = true;
				error = `${e.message}. Someone published a newer version of this row after you opened it: "Rebase my edits" reads it and keeps the columns you changed.`;
			} else {
				error = errorText(e);
				if (e instanceof ApiError) serverProblems = byColumn(e.details);
			}
		} finally {
			busy = false;
		}
	}

	const save = () => put(() => buildPut(t!, mode, values, { original, baseHash }), 'Saved to');
	const remove = () => {
		if (!t || !original || !confirm(`Delete ${t.name} ${keyText(keyOf(t, original))} in the draft?`)) return;
		void put(() => ({ ok: true, put: deletePut(t!, keyOf(t!, original!), baseHash) }), 'Deletion added to');
	};

	async function unset() {
		if (!draftSet || !draftRow) return;
		busy = true;
		try {
			await api.deleteRow(draftSet.id, draftRow.table, draftRow.key);
			message = `Taken out of change set #${draftSet.id}.`;
			await load();
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
		}
	}

	// take theirs, reapply mine: the row as it is now, with the columns this form changed
	async function rebase() {
		if (!t || !original) return;
		try {
			const theirs = await api.contentRow(t.name, keyOf(t, original));
			const merged = rebaseRow(original, values, valuesOf(t, theirs.row));
			values = merged.row;
			original = valuesOf(t, theirs.row);
			baseHash = theirs.base_hash;
			stored = theirs;
			clashes = merged.clashes.map((c) => c.column);
			conflict = false;
			error = '';
			message = merged.clashes.length
				? `Rebased: ${merged.clashes.length} column(s) were changed by both (kept yours, marked below). Save again.`
				: 'Rebased on the newer row: save again.';
		} catch (e) {
			error = errorText(e);
		}
	}

	function link(c: ColumnDesc): string {
		if (!t) return '';
		const r = refOf(t, c.name);
		const l = r ? refLink(r, values[c.name], tables) : null;
		if (!l) return '';
		return 'key' in l ? href(`/content/${l.table}/row`, { key: keyParam(l.key) }) : href(`/content/${l.table}`, l.filters);
	}

	function inputDisabled(c: ColumnDesc, readOnly?: boolean) {
		return !editable || !!readOnly || deleted || (mode === 'update' && !!t?.key.includes(c.name));
	}
</script>

<p>
	<a href="#/content">Content</a> / <a href={'#/content/' + table}>{table}</a> /
	{#if mode === 'insert'}new row{:else if rowKey}<span class="mono">{keyText(rowKey)}</span>{/if}
</p>
{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p class="notice">{message}</p>{/if}
{#each warnings as w, i (i)}<p class="warn">{w.message}</p>{/each}

{#if t}
	<h1>
		<span class="mono">{t.name}</span>
		{#if mode === 'insert'}: new row{:else if t.label && values[t.label]}: {values[t.label]}{/if}
	</h1>
	<p class="muted">{liveText(t)}</p>
	{#if buffNote(t)}<p class="notice" data-testid="buff-note">{buffNote(t)}</p>{/if}
	{#if !t.editable}<p class="notice">Read-only: {t.read_only_why}</p>{/if}
	{#if draftRow && draftSet}
		<p class="notice">
			Change set <a href={'#/changesets/' + draftSet.id}>#{draftSet.id}</a> {draftRow.op === 'delete' ? 'deletes' : draftRow.op === 'insert' ? 'inserts' : 'changes'} this row.
			{#if editable}<button class="link" onclick={unset} disabled={busy}>take it out of the draft</button>{/if}
		</p>
	{:else if stored && draftSet}
		<p class="muted">Saving adds this row to change set #{draftSet.id}.</p>
	{/if}

	{#if t.document}
		<div class="panel">
			<p class="muted">A document row: edited whole by the quest data editors or <span class="mono">hsctl cs doc</span>.</p>
			<pre>{stored?.row.document ?? ''}</pre>
		</div>
	{:else}
		<form class="form" onsubmit={(e) => { e.preventDefault(); void save(); }}>
			{#each groups as g (g.title)}
				<fieldset class="panel">
					<legend>{g.title}</legend>
					<div class="fields">
						{#each g.columns as c (c.name)}
							{@const v = g.readOnly ? (stored?.row[c.name] ?? null) : (values[c.name] ?? null)}
							{@const p = g.readOnly ? '' : (problems[c.name] ?? '')}
							<div class="field" class:changed={!g.readOnly && changed.includes(c.name) && mode === 'update'} class:clash={clashes.includes(c.name)} class:long={isLongText(c)}>
								<label for={'f-' + c.name}>
									<span class="mono">{c.name}</span>
									<span class="muted hint">{describe(c)}</span>
								</label>
								{#if c.data_type === 'enum' && !g.readOnly}
									<select id={'f-' + c.name} value={v ?? ''} disabled={inputDisabled(c, g.readOnly) || v === null} onchange={(e) => setValue(c, e.currentTarget.value)}>
										{#each c.values ?? [] as m (m)}<option value={m}>{m}</option>{/each}
									</select>
								{:else if isLongText(c)}
									<textarea id={'f-' + c.name} rows="4" value={v ?? ''} disabled={inputDisabled(c, g.readOnly) || v === null} oninput={(e) => setValue(c, e.currentTarget.value)}></textarea>
								{:else}
									<input id={'f-' + c.name} value={v ?? ''} placeholder={v === null ? 'NULL' : ''} disabled={inputDisabled(c, g.readOnly) || v === null} aria-invalid={p ? 'true' : undefined} oninput={(e) => setValue(c, e.currentTarget.value)} />
								{/if}
								{#if c.nullable && !g.readOnly}
									<label class="null"><input type="checkbox" checked={v === null} disabled={inputDisabled(c, g.readOnly)} onchange={(e) => setValue(c, e.currentTarget.checked ? null : '')} /> NULL</label>
								{/if}
								{#if link(c)}<a class="ref" href={link(c)}>open {refOf(t, c.name)?.table}</a>{/if}
								{#if p}<span class="bad problem" role="alert">{p}</span>{/if}
							</div>
						{/each}
					</div>
				</fieldset>
			{/each}

			{#if editable}
				<div class="row">
					{#if !deleted}
						<button type="submit" class="primary" disabled={busy || Object.keys(problems).length > 0 || (mode === 'update' && changed.length === 0)}>
							{app.draft ? `Save to draft #${app.draft}` : 'Save to a new draft'}
						</button>
					{/if}
					{#if conflict}<button type="button" onclick={rebase}>Rebase my edits</button>{/if}
					{#if mode === 'update' && stored && !deleted}
						<button type="button" class="danger" onclick={remove} disabled={busy}>Delete in the draft</button>
						<button type="button" onclick={() => go(`/content/${table}/row`, { new: 1, like: keyParam(stored!.key) })}>Copy as a new row</button>
					{/if}
					{#if mode === 'update'}<span class="muted">{changed.length} column(s) changed</span>{/if}
				</div>
			{/if}
		</form>
	{/if}

	{#if refs}
		<h2>Refers to this row</h2>
		{#each refs.refs as g (g.table + '.' + g.column)}
			<div class="panel">
				<p><span class="mono">{g.table}.{g.column} = {g.value}</span>: {g.count}{g.at_least ? ' or more' : ''} row(s)
					{#if g.count > g.items.length}(<a href={href('/content/' + g.table, { [g.column]: g.value })}>all</a>){/if}</p>
				<ul>
					{#each g.items as it (keyParam(it.key))}
						<li><a href={href(`/content/${g.table}/row`, { key: keyParam(it.key) })}>{keyText(it.key)}</a> {it.label ?? ''}{it.zone ? ` (${it.zone})` : ''}</li>
					{/each}
				</ul>
			</div>
		{:else}
			<p class="muted">Nothing refers to it.</p>
		{/each}
	{/if}
{/if}
