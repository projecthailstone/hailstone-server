<script lang="ts" module>
	// A message for the page made by the navigation that follows a save (the route's change set is part of its key).
	let flash = '';
</script>

<script lang="ts">
	import { onMount, untrack } from 'svelte';
	import { api, can, socket } from '../lib/state.svelte';
	import { ApiError, ConflictError } from '../lib/api';
	import { createLuaEditor, createMergeView, type LuaEditor } from '../lib/editor';
	import { followJob, type JobProgress } from '../lib/jobs';
	import { go, href, replace } from '../lib/router';
	import { errorText, when } from '../lib/format';
	import { gitDiffKind } from '../lib/diff';
	import { dataScript } from '../lib/questedit';
	import { nameProblem } from '../lib/questdoc';
	import type { ChangeSet, History, HistoryVersion, Problem, QuestFile } from '../lib/api-types';

	// `data`: a new script for that quest data (the quest data editor's "Make its script", slice M9)
	let { path, changeset, data }: { path: string; changeset?: string; data?: string } = $props();

	const editable = can('quests.edit');
	let file = $state<QuestFile | null>(null); // as published
	let exists = $state(false);
	let baseHash = $state<string | null>(null); // what an edit is based on (the draft's base when one holds it)
	let draft = $state<ChangeSet | null>(null);
	let saved = $state(''); // the text last saved (or loaded)
	let text = $state('');
	let problems = $state<Problem[]>([]);
	let attach = $state('');
	let error = $state('');
	let message = $state(flash);
	flash = '';
	let busy = $state(false);
	let drafts = $state<ChangeSet[]>([]);
	let setId = $state<string | undefined>(untrack(() => changeset)); // the draft this page edits in
	let target = $state<string>(untrack(() => changeset ?? 'new')); // the page is remade when the route's changeset changes
	let conflict = $state<{ theirs: QuestFile } | null>(null);
	let history = $state<History | null>(null);
	let version = $state<HistoryVersion | null>(null);
	let job = $state<{ id: number; p: JobProgress } | null>(null);

	let host: HTMLDivElement;
	let mergeHost = $state<HTMLDivElement | null>(null);
	let editor: LuaEditor | null = null;
	let merge: ReturnType<typeof createMergeView> | null = null;
	let stopJob: (() => void) | null = null;
	let checkTimer: ReturnType<typeof setTimeout> | null = null;

	const dirty = $derived(text !== saved);

	const header = (p: string) => {
		const stem = p.split('/').pop()?.replace(/\.lua$/, '') ?? 'script';
		return `-- ${p}\n-- quest.npc({zone = "${p.split('/')[0]}", name = "${stem}"})\n\nfunction event_say(e)\nend\n`;
	};

	async function load() {
		error = '';
		try {
			file = await api.questFile(path);
			exists = true;
			baseHash = file.base_hash;
			saved = file.body;
		} catch (e) {
			if (e instanceof ApiError && e.status === 404) {
				file = null;
				exists = false;
				baseHash = null;
				saved = '';
			} else {
				error = errorText(e);
				return;
			}
		}
		if (setId) {
			try {
				draft = await api.changeset(Number(setId));
				const row = draft.rows?.find((r) => r.table === 'quest_scripts' && r.key.path === path);
				if (row) {
					baseHash = row.base_hash;
					if (row.op === 'delete') message = `Change set #${draft.id} deletes this script.`;
					else saved = row.after?.body ?? saved;
				}
			} catch (e) {
				error = errorText(e);
			}
		}
		if (!exists && !saved) saved = data && !nameProblem(data) ? dataScript(data) : header(path);
		text = saved;
		editor?.setText(text);
		scheduleCheck(0);
	}

	async function loadDrafts() {
		if (!editable) return;
		try {
			const page = await api.changesets('');
			drafts = page.items.filter((c) => c.state === 'draft' || c.state === 'rejected' || c.state === 'failed');
		} catch {
			drafts = [];
		}
	}

	function scheduleCheck(ms = 500) {
		if (checkTimer) clearTimeout(checkTimer);
		checkTimer = setTimeout(check, ms);
	}

	async function check() {
		const body = text;
		try {
			const r = await api.questCheck(path, body);
			if (body !== text) return; // typed meanwhile: the next check answers
			problems = r.problems;
			attach = r.attach;
			editor?.showProblems(r.problems);
		} catch (e) {
			problems = [{ path, line: 0, kind: 'check', message: errorText(e), error: true }];
		}
	}

	onMount(() => {
		editor = createLuaEditor(host, '', !editable, (t) => {
			text = t;
			scheduleCheck();
		});
		void load();
		void loadDrafts();
		return () => {
			editor?.destroy();
			merge?.destroy();
			stopJob?.();
			if (checkTimer) clearTimeout(checkTimer);
		};
	});

	// One row of quest_scripts into a change set: `id` an existing draft, or a new one titled `title`.
	async function putInto(id: number | null, title: string): Promise<number> {
		const set = id ?? (await api.createChangeset(title, `edited in the GUI: ${path}`)).id;
		await api.putRow(set, {
			table: 'quest_scripts',
			key: { path },
			op: exists || baseHash ? 'update' : 'insert',
			base_hash: baseHash,
			row: { path, body: text },
		});
		return set;
	}

	function showFailure(e: unknown) {
		if (e instanceof ConflictError && e.code !== 'busy') {
			void openConflict();
			error = `${e.message}: someone published this script after you opened it. Merge below.`;
			return;
		}
		error = errorText(e);
		const d = (e as ApiError).details as { problems?: Problem[] } | null;
		if (d && Array.isArray(d.problems) && d.problems.length) {
			problems = d.problems;
			editor?.showProblems(d.problems);
		}
	}

	async function saveDraft() {
		busy = true;
		error = '';
		message = '';
		try {
			const id = await putInto(target === 'new' ? null : Number(target), `edit ${path}`);
			saved = text;
			if (draft && draft.id === id) message = `Saved to draft change set #${id}.`;
			else {
				flash = `Saved to draft change set #${id}.`;
				go('/quests/edit', { path, changeset: id });
			}
		} catch (e) {
			showFailure(e);
		} finally {
			busy = false;
		}
	}

	async function saveAndPublish() {
		busy = true;
		error = '';
		message = '';
		try {
			const id = await putInto(draft ? draft.id : null, `edit ${path}`);
			const r = await api.publish(id);
			saved = text;
			if (r.state === 'published') {
				message = `Published as content version ${r.version} (change set #${id}).`;
				draft = null;
				setId = undefined;
				target = 'new';
				replace('/quests/edit', { path });
				await load();
				void loadDrafts();
			} else {
				message = r.message ?? `Change set #${id} was submitted for review.`;
			}
		} catch (e) {
			showFailure(e);
		} finally {
			busy = false;
		}
	}

	async function runTest() {
		busy = true;
		error = '';
		stopJob?.();
		try {
			let set: number | undefined = draft?.id;
			if (dirty && editable) {
				const made = !draft;
				set = await putInto(draft ? draft.id : null, `test ${path}`);
				saved = text;
				if (made) {
					// stay on this page (a navigation would remake it and drop the job): the URL and the draft follow
					draft = await api.changeset(set);
					setId = String(set);
					target = String(set);
					replace('/quests/edit', { path, changeset: set });
				}
			}
			const r = await api.questTests([path], set);
			job = { id: r.job, p: { state: r.state, output: '', finished: false, truncated: false, result: null } };
			stopJob = followJob(api, socket, r.job, (p) => {
				job = { id: r.job, p };
			});
		} catch (e) {
			showFailure(e);
		} finally {
			busy = false;
		}
	}

	async function openConflict() {
		try {
			const theirs = await api.questFile(path);
			conflict = { theirs };
			queueMicrotask(() => {
				if (!mergeHost) return;
				merge?.destroy();
				merge = createMergeView(mergeHost, theirs.body, text);
			});
		} catch (e) {
			error = errorText(e);
		}
	}

	function takeMerged() {
		if (!conflict || !merge) return;
		const merged = merge.mine();
		baseHash = conflict.theirs.base_hash; // rebased on what is published now
		exists = true;
		file = conflict.theirs;
		text = merged;
		editor?.setText(merged);
		merge.destroy();
		merge = null;
		conflict = null;
		error = '';
		message = 'Rebased on the newer publish: save again.';
	}

	function takeTheirs() {
		if (!conflict) return;
		baseHash = conflict.theirs.base_hash;
		file = conflict.theirs;
		saved = conflict.theirs.body;
		text = saved;
		editor?.setText(text);
		merge?.destroy();
		merge = null;
		conflict = null;
		error = '';
	}

	async function showHistory() {
		error = '';
		try {
			history = await api.questHistory(path);
		} catch (e) {
			error = errorText(e);
		}
	}

	async function showVersion(sha: string) {
		try {
			version = await api.questVersion(path, sha);
		} catch (e) {
			error = errorText(e);
		}
	}

	async function restore(sha: string) {
		busy = true;
		try {
			const r = await api.questRestore(path, sha, draft?.id);
			go('/changesets/' + r.changeset);
		} catch (e) {
			showFailure(e);
		} finally {
			busy = false;
		}
	}
</script>

<h1 class="mono">{path}</h1>
<p class="muted">
	{#if exists && file}
		Published: {file.bytes} bytes, updated {when(file.updated_at ?? null)} by {file.updated_by ?? '?'}.
	{:else}
		A new script (not published yet).
	{/if}
	Attaches to <span class="mono">{attach || file?.attach || '?'}</span>.
	{#if draft}Editing in change set <a href={'#/changesets/' + draft.id}>#{draft.id}</a> ({draft.state}).{/if}
	{#if !editable}<strong>Read-only</strong>: editing scripts needs quests.edit.{/if}
</p>

{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p class="notice">{message}</p>{/if}

{#if conflict}
	<div class="panel">
		<h2>Newer publish: theirs (left) and yours (right)</h2>
		<p class="muted">Edit the right side (the arrows copy their lines over), then use it. It is saved against their version.</p>
		<div class="merge" bind:this={mergeHost}></div>
		<div class="row">
			<button class="primary" onclick={takeMerged}>Use my side</button>
			<button onclick={takeTheirs}>Take theirs, drop mine</button>
		</div>
	</div>
{/if}

<div class="editor" bind:this={host}></div>

<div class="row">
	{#if editable}
		<select bind:value={target} aria-label="draft change set">
			<option value="new">a new change set</option>
			{#each drafts as d (d.id)}<option value={String(d.id)}>#{d.id} {d.title} ({d.state})</option>{/each}
		</select>
		<button onclick={saveDraft} disabled={busy || problems.some((p) => p.error)}>Save to draft</button>
		<button class="primary" onclick={saveAndPublish} disabled={busy || problems.some((p) => p.error)}>Save and publish</button>
	{/if}
	{#if can('quests.test')}
		<button onclick={runTest} disabled={busy || (dirty && !editable)}>{dirty && editable ? 'Save to draft and test' : 'Test'}</button>
	{/if}
	<button onclick={showHistory}>History</button>
	{#if dirty}<span class="warn">unsaved changes</span>{/if}
</div>

{#if problems.length}
	<div class="panel">
		<h2>Check</h2>
		<ul>
			{#each problems as p, i (i)}
				<li class={p.error ? 'bad' : 'warn'}>
					{#if p.line}<button class="link" onclick={() => editor?.goToLine(p.line)}>line {p.line}</button>:{/if}
					{p.message} <span class="muted">({p.kind})</span>
				</li>
			{/each}
		</ul>
	</div>
{:else}
	<p class="ok">Check: no problems.</p>
{/if}

{#if job}
	<div class="panel">
		<h2>Test job #{job.id}: {job.p.state}</h2>
		<pre class="output" data-testid="job-output">{job.p.output}</pre>
		{#if job.p.error}
			<p class="bad" data-testid="job-error">{job.p.error}</p>
		{:else if job.p.finished}
			{@const r = job.p.result as { passed?: boolean; totals?: unknown } | null}
			<p class={r?.passed ? 'ok' : 'bad'}>{r?.passed ? 'Passed' : 'Failed'}</p>
		{/if}
	</div>
{/if}

{#if history}
	<div class="panel">
		<h2>History</h2>
		{#if !history.repository}<p class="muted">{history.reason}</p>{/if}
		<table>
			<thead><tr><th>Commit</th><th>When</th><th>Author</th><th>Subject</th><th></th></tr></thead>
			<tbody>
				{#each history.items as h (h.sha)}
					<tr>
						<td class="mono"><button class="link" onclick={() => showVersion(h.sha)}>{h.sha.slice(0, 10)}</button></td>
						<td>{h.date}</td>
						<td>{h.author}</td>
						<td>{h.subject} {#if h.changeset}<a href={'#/changesets/' + h.changeset}>#{h.changeset}</a>{/if}</td>
						<td>{#if editable}<button onclick={() => restore(h.sha)} disabled={busy}>Restore this version</button>{/if}</td>
					</tr>
				{:else}
					<tr><td colspan="5" class="muted">No commits.</td></tr>
				{/each}
			</tbody>
		</table>
	</div>
{/if}

{#if version}
	<div class="panel">
		<h2>Commit <span class="mono">{version.sha.slice(0, 10)}</span>: {version.subject}</h2>
		<table class="diff">
			<tbody>
				{#each version.diff.split('\n') as line, i (i)}
					<tr class={gitDiffKind(line)}><td>{line}</td></tr>
				{/each}
			</tbody>
		</table>
		<button onclick={() => (version = null)}>Close</button>
		<a href={href('/quests/edit', { path })}>back to the published script</a>
	</div>
{/if}
