<script lang="ts" module>
	import type { QuestSchema } from '../lib/questkinds';
	// the kind registry, read once per page load (it changes only with hs-control's build)
	let schemaOnce: Promise<QuestSchema> | null = null;
</script>

<script lang="ts">
	// The conversation and turn-in editors of one data quest (management.md slice M9, quest-data.md section 9). The
	// form is the quest's canonical JSON (lib/questdoc.ts); it is saved as one hs_quest row of the header's current
	// draft (based on the base_hash it was read with: a newer publish or draft write is refused with 409 and offered
	// as a rebase), checked as you type (lib/questlint.ts here, POST quest-data/check on the server), tested with the
	// scripts that name it, and published through the change set's review rule.
	import { onMount } from 'svelte';
	import { api, app, can, setDraft, socket, who } from '../lib/state.svelte';
	import { ApiError, ConflictError } from '../lib/api';
	import { go, href } from '../lib/router';
	import { errorText, when } from '../lib/format';
	import { diffLines, gitDiffKind } from '../lib/diff';
	import { putIntoDraft } from '../lib/drafts';
	import { decide } from '../lib/review';
	import { followJob, type JobProgress } from '../lib/jobs';
	import { readSchema } from '../lib/questkinds';
	import { canonical, canonicalize, newQuest, newSayRule, newTradeRule, parseQuest, type QuestDoc, type SayRule, type TradeRule } from '../lib/questdoc';
	import { conversationGraph, hooksUsed, lint, scriptHooks, type Finding } from '../lib/questlint';
	import { dataScript, defaultScriptPath, deletedSinceDrafted, draftRowOf, historyPath, loadDocument, questDeletePut, questPut, questRebasePut, questSavePut, QUEST_TABLE } from '../lib/questedit';
	import StepList from '../components/StepList.svelte';
	import RefPicker from '../components/RefPicker.svelte';
	import type { ChangeSet, ChangeSetRow, ContentRow, History, HistoryVersion, Problem, PutRow, QuestDataCheck } from '../lib/api-types';

	let { name, query }: { name: string; query: Record<string, string> } = $props();

	type Tab = 'say' | 'trade' | 'quest' | 'graph' | 'json';
	const COINS = ['platinum', 'gold', 'silver', 'copper'] as const;

	let schema = $state<QuestSchema | null>(null);
	let doc = $state<QuestDoc | null>(null);
	let saved = $state(''); // the canonical text last loaded or saved
	let stored = $state<ContentRow | null>(null); // the draft table's row now (null: a new quest)
	let baseHash = $state<string | null>(null);
	let draftSet = $state<ChangeSet | null>(null);
	let draftRow = $state<ChangeSetRow | null>(null);
	let broken = $state('');
	let tab = $state<Tab>('say');
	let jsonText = $state('');
	let jsonError = $state('');
	let check = $state<QuestDataCheck | null>(null);
	let checkError = $state('');
	let scriptHookNames = $state<string[] | null>(null);
	let hooksFrom = $state('');
	let error = $state('');
	let message = $state('');
	let warnings = $state<Problem[]>([]);
	let busy = $state(false);
	let conflict = $state<{ theirs: ContentRow | null } | null>(null);
	// "Take theirs" over a row the draft holds: the next save rebases the row onto theirs (questSavePut)
	let rebaseNext = false;
	let history = $state<History | null>(null);
	let version = $state<HistoryVersion | null>(null);
	let job = $state<{ id: number; p: JobProgress } | null>(null);
	let advanced = $state<Record<number, boolean>>({});
	let stopJob: (() => void) | null = null;
	let loadedFor: number | null = null;

	const text = $derived.by(() => {
		if (!doc) return '';
		try {
			return canonical(doc);
		} catch {
			return '';
		}
	});
	const dirty = $derived(!!doc && text !== saved);
	const deleted = $derived(draftRow?.op === 'delete');
	const editable = $derived(can('changes.edit') && !deleted && !broken);
	const findings = $derived(doc ? lint(doc, scriptHookNames) : []);
	const graph = $derived(doc ? conversationGraph(doc) : []);
	const localErrors = $derived(findings.some((f) => f.error));
	const used = $derived(doc ? hooksUsed(doc) : []);

	function ruleFindings(event: 'say' | 'trade', rule: number): Finding[] {
		return findings.filter((f) => f.event === event && f.rule === rule);
	}

	async function loadSchema() {
		if (!schemaOnce) {
			schemaOnce = api.questDataSchema().then(readSchema, (e) => {
				schemaOnce = null;
				throw e;
			});
		}
		schema = await schemaOnce;
	}

	async function load() {
		loadedFor = app.draft;
		error = '';
		broken = '';
		conflict = null;
		rebaseNext = false;
		try {
			await loadSchema();
			stored = null;
			try {
				stored = await api.contentRow(QUEST_TABLE, { name });
			} catch (e) {
				if (!(e instanceof ApiError && e.status === 404)) throw e;
			}
			draftSet = null;
			draftRow = null;
			if (app.draft) {
				try {
					draftSet = await api.changeset(app.draft);
					draftRow = draftRowOf(draftSet, name);
				} catch {
					draftSet = null;
				}
			}
			let loaded;
			if (draftRow && draftRow.op !== 'delete' && draftRow.after) {
				loaded = loadDocument(draftRow.after);
				baseHash = draftRow.base_hash;
			} else if (stored) {
				loaded = loadDocument(stored.row);
				baseHash = draftRow ? draftRow.base_hash : stored.base_hash;
			} else if (query.new) {
				loaded = { doc: newQuest(name), text: '', broken: '' };
				baseHash = null;
			} else {
				throw new Error(`no quest data ${name}`);
			}
			if (query.new && stored) message = `${name} exists already: it is opened as it is.`;
			if (deletedSinceDrafted({ exists: !!stored, draftOp: draftRow?.op ?? null })) {
				// the draft changes a quest that was deleted since: no quiet re-create on save (Q9 stale-copy refusal)
				error = `${name} was deleted after change set #${draftSet?.id} drafted it. Compare below.`;
				conflict = { theirs: null };
			}
			broken = loaded.broken;
			doc = loaded.doc;
			saved = loaded.doc ? canonical(loaded.doc) : loaded.text;
			jsonText = loaded.doc ? saved : loaded.text;
			if (broken) tab = 'json';
		} catch (e) {
			error = errorText(e);
		}
	}

	onMount(() => {
		void load();
		return () => stopJob?.();
	});

	// another draft chosen in the header: read again against it
	$effect(() => {
		if (app.draft !== loadedFor && !busy && !dirty) void load();
	});

	// the server's check, 600 ms after typing stops
	$effect(() => {
		const t = text;
		if (!t) return;
		const timer = setTimeout(async () => {
			try {
				const r = await api.questDataCheck(t);
				if (t !== text) return;
				check = r;
				checkError = '';
			} catch (e) {
				checkError = errorText(e);
			}
		}, 600);
		return () => clearTimeout(timer);
	});

	// the hooks the first script naming this quest defines
	$effect(() => {
		const path = check?.scripts?.[0] ?? '';
		if (path === hooksFrom) return;
		hooksFrom = path;
		if (!path) {
			scriptHookNames = null;
			return;
		}
		api.questFile(path).then(
			(f) => (scriptHookNames = scriptHooks(f.body)),
			() => (scriptHookNames = null),
		);
	});

	function failure(e: unknown) {
		if (e instanceof ConflictError && e.code !== 'busy') {
			error = `${e.message}: this quest changed since you opened it. Compare below.`;
			void openConflict();
			return;
		}
		error = errorText(e);
		const d = (e as ApiError).details;
		if (Array.isArray(d)) warnings = d as Problem[];
		else if (d && typeof d === 'object' && Array.isArray((d as { problems?: Problem[] }).problems)) warnings = (d as { problems: Problem[] }).problems;
	}

	// `put`: given by a choice made in the conflict view; else the save's own (questSavePut)
	async function putDoc(put?: PutRow): Promise<number> {
		const p = put ?? questSavePut(doc!, { baseHash, exists: !!stored, draftOp: draftRow?.op ?? null, rebase: rebaseNext });
		if (!p) throw new ConflictError('conflict', `${name} was deleted after change set #${draftSet?.id} drafted it`, null, null);
		const r = await putIntoDraft(api, app.draft, p, `edit quest ${name}`, setDraft);
		rebaseNext = false;
		warnings = r.answer.warnings ?? [];
		saved = text;
		message = `Saved to change set #${r.id}${r.created ? ' (a new draft)' : ''}.`;
		return r.id;
	}

	async function save(publish = false) {
		if (!doc) return;
		busy = true;
		error = '';
		message = '';
		warnings = [];
		try {
			const id = await putDoc();
			if (publish) {
				const set = await api.changeset(id);
				const d = decide('publish', { state: set.state, created_by: set.created_by_id, scripts: !!set.rows?.some((r) => r.table === 'quest_scripts') }, who());
				if (!d.allowed) {
					message += ` Not published: ${d.message}.`;
				} else {
					const p = await api.publish(id);
					message =
						p.state === 'published'
							? `Published as content version ${p.version} (change set #${id}).`
							: (p.message ?? `Change set #${id} was submitted for review: an admin or owner approves and publishes it.`);
					if (p.state === 'published') setDraft(null);
				}
			}
			busy = false;
			await load();
		} catch (e) {
			failure(e);
		} finally {
			busy = false;
		}
	}

	async function openConflict() {
		let theirs: ContentRow | null = null;
		try {
			theirs = await api.contentRow(QUEST_TABLE, { name });
		} catch (e) {
			if (!(e instanceof ApiError && e.status === 404)) {
				error = errorText(e);
				return;
			}
		}
		conflict = { theirs };
	}

	// theirs in the canonical form too (it is stored so; a document this page cannot read is shown as it is)
	function canonicalOrAsIs(t: string): string {
		try {
			return canonicalize(t);
		} catch {
			return t;
		}
	}
	const conflictDiff = $derived(conflict ? diffLines(canonicalOrAsIs(conflict.theirs?.row.document ?? ''), text) : []);

	// take theirs, reapply mine: my document, based on the quest as it is now
	async function rebaseMine() {
		if (!conflict || !doc) return;
		busy = true;
		error = '';
		try {
			const theirs = conflict.theirs;
			if (!theirs) {
				// gone meanwhile: mine becomes a new quest (chosen here, so the insert is meant)
				stored = null;
				baseHash = null;
				await putDoc(questPut(doc, null, false));
			} else if (draftRow) {
				const r = await api.putRow(draftSet!.id, questRebasePut(doc, theirs.base_hash));
				warnings = r.warnings ?? [];
				saved = text;
				message = `Rebased onto the quest as it is now, in change set #${draftSet!.id}.`;
			} else {
				stored = theirs;
				baseHash = theirs.base_hash;
				await putDoc();
			}
			conflict = null;
			busy = false;
			await load();
		} catch (e) {
			failure(e);
		} finally {
			busy = false;
		}
	}

	function takeTheirs() {
		if (!conflict) return;
		const theirs = conflict.theirs;
		conflict = null;
		error = '';
		if (!theirs) {
			message = 'The quest is gone: nothing to take.';
			return;
		}
		const l = loadDocument(theirs.row);
		stored = theirs;
		baseHash = theirs.base_hash;
		// a plain put would keep the drafted row's old base (cc::ChooseBase) and conflict again at publish
		rebaseNext = !!draftRow;
		broken = l.broken;
		doc = l.doc;
		saved = l.doc ? canonical(l.doc) : l.text;
		jsonText = saved;
		message = draftRow ? `Their version is in the form; change set #${draftSet?.id} still holds yours until you save or take it out.` : 'Their version is in the form.';
	}

	async function removeQuest() {
		if (!confirm(`Delete quest data ${name} in the draft? Scripts calling quest.data("${name}") then fail to load once it is published.`)) return;
		busy = true;
		error = '';
		try {
			const del = questDeletePut(name, baseHash);
			const r = await putIntoDraft(api, app.draft, rebaseNext && baseHash ? { ...del, rebase: true } : del, `delete quest ${name}`, setDraft);
			message = `Deletion added to change set #${r.id}.`;
			busy = false;
			await load();
		} catch (e) {
			failure(e);
		} finally {
			busy = false;
		}
	}

	async function takeOut() {
		if (!draftSet || !draftRow) return;
		busy = true;
		try {
			await api.deleteRow(draftSet.id, QUEST_TABLE, draftRow.key);
			message = `Taken out of change set #${draftSet.id}.`;
			busy = false;
			await load();
		} catch (e) {
			failure(e);
		} finally {
			busy = false;
		}
	}

	async function runTest() {
		const scripts = check?.scripts ?? [];
		if (!scripts.length) {
			error = 'No script names this quest with quest.data(...): there is nothing to run it.';
			return;
		}
		busy = true;
		error = '';
		stopJob?.();
		try {
			let set: number | undefined = draftRow ? draftSet?.id : undefined;
			if (dirty && editable) {
				set = await putDoc();
				busy = false;
				await load();
			}
			const r = await api.questTests(scripts, set);
			job = { id: r.job, p: { state: r.state, output: '', finished: false, truncated: false, result: null } };
			stopJob = followJob(api, socket, r.job, (p) => {
				job = { id: r.job, p };
			});
		} catch (e) {
			failure(e);
		} finally {
			busy = false;
		}
	}

	function applyJson() {
		jsonError = '';
		try {
			const q = parseQuest(jsonText);
			if (q.name !== name) throw new Error(`the document names ${q.name}; this page edits ${name}`);
			doc = q;
			broken = '';
			message = 'The JSON is in the form: save it to keep it.';
		} catch (e) {
			jsonError = (e as Error).message;
		}
	}

	function openTab(t: Tab) {
		if (t === 'json') {
			jsonText = doc ? text : jsonText;
			jsonError = '';
		}
		tab = t;
	}

	async function showHistory() {
		try {
			history = await api.questHistory(historyPath(name));
		} catch (e) {
			error = errorText(e);
		}
	}

	async function showVersion(sha: string) {
		try {
			version = await api.questVersion(historyPath(name), sha);
		} catch (e) {
			error = errorText(e);
		}
	}

	// ---- editing the model (this page owns it) ----

	function moveRule<T>(list: T[], i: number, d: number) {
		const [r] = list.splice(i, 1);
		list.splice(i + d, 0, r);
	}

	function addKeyword(r: SayRule, e: KeyboardEvent) {
		if (e.key !== 'Enter') return;
		const el = e.currentTarget as HTMLInputElement;
		const t = el.value.trim();
		if (!t || r.keywords.length >= 32) return;
		r.keywords.push({ match: 'contains', text: t });
		el.value = '';
	}

	function addItem(r: TradeRule) {
		if (r.items.length < 4) r.items.push({ item: 0, count: 1 });
	}

	function intOf(v: string): number {
		const n = Number(v);
		return Number.isFinite(n) && n >= 0 ? Math.floor(n) : 0;
	}

	function gotoRule(i: number) {
		tab = 'say';
		queueMicrotask(() => document.getElementById(`say-rule-${i}`)?.scrollIntoView({ block: 'start' }));
	}
</script>

<h1 class="mono">{name}</h1>
<p class="muted">
	{#if stored}Quest data draft (base <span class="mono">{stored.base_hash.slice(0, 12)}</span>).{:else}A new quest (not stored yet).{/if}
	{#if draftRow}Editing in change set <a href={'#/changesets/' + draftSet?.id}>#{draftSet?.id}</a> ({draftSet?.state}, {draftRow.op}).
	{:else if app.draft}Saves go to change set <a href={'#/changesets/' + app.draft}>#{app.draft}</a> (the header's draft).
	{:else}The first save makes a new change set.{/if}
	{#if !can('changes.edit')}<strong>Read-only</strong>: editing needs changes.edit.{/if}
</p>

{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p class="notice">{message}</p>{/if}
{#each warnings as w, i (i)}<p class="warn">{w.message}</p>{/each}
{#if broken}<p class="bad">{broken}</p>{/if}
{#if deleted}<p class="warn">Change set #{draftSet?.id} deletes this quest. <button onclick={takeOut} disabled={busy}>Take it out of the draft</button></p>{/if}

{#if conflict}
	<div class="panel conflict">
		<h2>Changed meanwhile: theirs (−) and yours (+)</h2>
		{#if !conflict.theirs}<p class="warn">The quest was deleted meanwhile.</p>{/if}
		<table class="diff">
			<tbody>
				{#each conflictDiff as l, i (i)}
					{#if l.kind !== 'same'}<tr class={l.kind}><td class="mono">{l.kind === 'add' ? '+' : '−'} {l.text}</td></tr>{/if}
				{/each}
			</tbody>
		</table>
		<div class="row">
			<button class="primary" onclick={rebaseMine} disabled={busy}>Keep mine, based on theirs</button>
			<button onclick={takeTheirs} disabled={busy}>Take theirs, drop mine</button>
		</div>
	</div>
{/if}

{#if doc && schema}
	<div class="row">
		{#if can('changes.edit')}
			<button onclick={() => save(false)} disabled={busy || !editable || !dirty}>Save to draft</button>
			<button class="primary" onclick={() => save(true)} disabled={busy || !editable || localErrors || (check !== null && !check.ok && check.canonical === text)}>
				{who().publish ? 'Save and publish' : 'Save and submit for review'}
			</button>
		{/if}
		{#if can('quests.test')}
			<button onclick={runTest} disabled={busy || (dirty && !editable)}>{dirty && editable ? 'Save to draft and test' : 'Test'}</button>
		{/if}
		<button onclick={showHistory}>History</button>
		{#if draftRow && !deleted}<button onclick={takeOut} disabled={busy}>Take out of the draft</button>{/if}
		{#if stored && can('changes.edit') && !deleted}<button class="danger" onclick={removeQuest} disabled={busy}>Delete quest</button>{/if}
		{#if dirty}<span class="warn">unsaved changes</span>{/if}
	</div>

	<nav class="tabs">
		{#each [['say', `Conversation (${doc.say.length})`], ['trade', `Turn-ins (${doc.trade.length})`], ['quest', 'Quest'], ['graph', 'Links'], ['json', 'JSON']] as [t, label] (t)}
			<button class:active={tab === t} onclick={() => openTab(t as Tab)}>{label}</button>
		{/each}
	</nav>

	{#if tab === 'say'}
		<p class="muted">
			Say rules are looked at in order. A rule fires when any keyword is in what the player says (no keywords: anything), and all
			its conditions hold; then its actions run. With "stop", later rules are not looked at.
		</p>
		{#each doc.say as r, ri (ri)}
			{@const node = graph[ri]}
			<fieldset class="panel rule" id={`say-rule-${ri}`}>
				<legend>Say rule {ri + 1}{node?.greeting ? ' (greeting)' : ''}</legend>
				<div class="row">
					<span class="muted">Keywords</span>
					<span class="chips">
						{#each r.keywords as k, ki (ki)}
							<span class="chip">
								{#if advanced[ri]}
									<select bind:value={k.match} disabled={!editable} aria-label="match">
										<option value="contains">contains</option>
										<option value="pattern">Lua pattern</option>
										<option value="regex">regex</option>
									</select>
									<input bind:value={k.text} readonly={!editable} aria-label="keyword" />
								{:else}
									{#if k.match !== 'contains'}<span class="badge">{k.match}</span>{/if}
									<span class="mono">{k.text}</span>
								{/if}
								{#if editable}<button class="link" onclick={() => r.keywords.splice(ki, 1)} aria-label="remove keyword">×</button>{/if}
							</span>
						{:else}
							<span class="muted">none: answers anything</span>
						{/each}
						{#if editable}<input class="chip-input" placeholder="keyword, Enter" onkeydown={(e) => addKeyword(r, e)} aria-label="add keyword" />{/if}
					</span>
					<button class="link" onclick={() => (advanced[ri] = !advanced[ri])}>{advanced[ri] ? 'simple' : 'advanced'}</button>
				</div>
				<div class="row">
					<label><input type="checkbox" bind:checked={r.stop} disabled={!editable} /> stop after this rule fires</label>
					<input class="grow" placeholder="note" bind:value={r.note} readonly={!editable} maxlength="255" aria-label="note" />
					{#if editable}
						<button class="link" onclick={() => moveRule(doc!.say, ri, -1)} disabled={ri === 0}>up</button>
						<button class="link" onclick={() => moveRule(doc!.say, ri, 1)} disabled={ri === doc.say.length - 1}>down</button>
						<button class="link" onclick={() => doc!.say.splice(ri, 1)}>remove rule</button>
					{/if}
				</div>
				{#if node && node.from.length}
					<p class="muted">Linked from: {#each node.from as f, fi (f)}{fi ? ', ' : ''}<button class="link" onclick={() => gotoRule(f)}>rule {f + 1}</button>{/each}</p>
				{/if}
				<h3>Conditions (all must hold)</h3>
				<StepList steps={r.conditions} condition={true} {schema} readonly={!editable} max={16} onchange={(s) => (r.conditions = s)} />
				<h3>Actions</h3>
				<StepList steps={r.actions} condition={false} {schema} readonly={!editable} max={64} onchange={(s) => (r.actions = s)} />
				{#each ruleFindings('say', ri) as f, fi (fi)}<p class={f.error ? 'bad' : 'warn'}>{f.where}: {f.message}</p>{/each}
			</fieldset>
		{/each}
		{#if editable}<button onclick={() => doc!.say.push(newSayRule())} disabled={doc.say.length >= 256}>Add say rule</button>{/if}
	{:else if tab === 'trade'}
		<div class="row">
			<label>
				Items not used by a rule:
				<select bind:value={doc.return_items} disabled={!editable}>
					<option value="rule">left to the server's rule (Items:AlwaysReturnHandins)</option>
					<option value="always">always returned</option>
				</select>
			</label>
		</div>
		<p class="muted">A trade rule fires when the hand-in holds exactly its items and money (at most 4 items: the trade window's slots).</p>
		{#each doc.trade as r, ri (ri)}
			<fieldset class="panel rule">
				<legend>Trade rule {ri + 1}</legend>
				<h3>Hand-in</h3>
				{#each r.items as it, ii (ii)}
					<div class="row">
						<RefPicker value={it.item || undefined} ref="item" label="item" readonly={!editable} onchange={(v) => (it.item = v ?? 0)} />
						<label>count <input type="number" min="1" max="65535" value={String(it.count)} oninput={(e) => (it.count = Math.max(1, intOf((e.currentTarget as HTMLInputElement).value)))} readonly={!editable} /></label>
						{#if editable}<button class="link" onclick={() => r.items.splice(ii, 1)}>remove</button>{/if}
					</div>
				{/each}
				{#if editable}<button onclick={() => addItem(r)} disabled={r.items.length >= 4}>Add item</button>{/if}
				<div class="row money">
					{#each COINS as c (c)}
						<label>{c} <input type="number" min="0" value={String(r.money[c])} oninput={(e) => (r.money[c] = intOf((e.currentTarget as HTMLInputElement).value))} readonly={!editable} /></label>
					{/each}
				</div>
				<div class="row">
					<label>
						check conditions
						<select bind:value={r.conditions_when} disabled={!editable}>
							<option value="before">before the hand-in (items kept when false)</option>
							<option value="after">after the hand-in (items taken either way)</option>
						</select>
					</label>
					<label><input type="checkbox" bind:checked={r.stop} disabled={!editable} /> stop after this rule fires</label>
					<input class="grow" placeholder="note" bind:value={r.note} readonly={!editable} maxlength="255" aria-label="note" />
					{#if editable}
						<button class="link" onclick={() => moveRule(doc!.trade, ri, -1)} disabled={ri === 0}>up</button>
						<button class="link" onclick={() => moveRule(doc!.trade, ri, 1)} disabled={ri === doc.trade.length - 1}>down</button>
						<button class="link" onclick={() => doc!.trade.splice(ri, 1)}>remove rule</button>
					{/if}
				</div>
				<h3>Conditions</h3>
				<StepList steps={r.conditions} condition={true} {schema} readonly={!editable} max={16} onchange={(s) => (r.conditions = s)} />
				<h3>Rewards and actions</h3>
				<StepList steps={r.actions} condition={false} {schema} readonly={!editable} max={64} onchange={(s) => (r.actions = s)} />
				{#each ruleFindings('trade', ri) as f, fi (fi)}<p class={f.error ? 'bad' : 'warn'}>{f.where}: {f.message}</p>{/each}
				{#if !r.items.length && !r.money.platinum && !r.money.gold && !r.money.silver && !r.money.copper}
					<p class="bad">A trade rule with neither items nor money never fires.</p>
				{/if}
			</fieldset>
		{/each}
		{#if editable}<button onclick={() => doc!.trade.push(newTradeRule())} disabled={doc.trade.length >= 256}>Add trade rule</button>{/if}
	{:else if tab === 'quest'}
		<div class="fields panel">
			<label class="field"><span>Title</span><input bind:value={doc.title} maxlength="128" readonly={!editable} /></label>
			<label class="field"><span>Enabled</span><input type="checkbox" bind:checked={doc.enabled} disabled={!editable} /></label>
			<label class="field long"><span>Notes</span><textarea rows="4" bind:value={doc.notes} readonly={!editable}></textarea></label>
		</div>
	{:else if tab === 'graph'}
		<p class="muted">Which reply links to which say rule ([phrase] and {'{link:...}'} in replies; a click says the phrase).</p>
		<table>
			<thead><tr><th>Rule</th><th>Keywords</th><th>Its replies link to</th><th>Linked from</th></tr></thead>
			<tbody>
				{#each graph as n (n.rule)}
					<tr>
						<td><button class="link" onclick={() => gotoRule(n.rule)}>{n.rule + 1}</button>{#if n.greeting} <span class="badge">greeting</span>{/if}</td>
						<td class="mono">{n.label}</td>
						<td>
							{#each n.links as l, li (li)}
								<div>
									[{l.phrase}] →
									{#if l.targets.length}{#each l.targets as t, ti (t)}{ti ? ', ' : ''}<button class="link" onclick={() => gotoRule(t)}>rule {t + 1}</button>{/each}{:else}<span class="bad">nothing (a dead link)</span>{/if}
								</div>
							{/each}
						</td>
						<td>
							{#if n.from.length}{n.from.map((f) => f + 1).join(', ')}{:else if !n.greeting}<span class="warn">no link</span>{/if}
						</td>
					</tr>
				{:else}
					<tr><td colspan="4" class="muted">No say rules.</td></tr>
				{/each}
			</tbody>
		</table>
	{:else}
		<p class="muted">The quest's canonical JSON (what is saved, published and committed to git). Edits here replace the form when applied.</p>
		<textarea class="mono json" rows="24" bind:value={jsonText} readonly={!can('changes.edit') || deleted} aria-label="quest JSON"></textarea>
		<div class="row">
			{#if can('changes.edit') && !deleted}<button onclick={applyJson}>Apply JSON to the form</button>{/if}
			{#if jsonError}<span class="bad">{jsonError}</span>{/if}
		</div>
	{/if}

	<div class="panel">
		<h2>Check</h2>
		{#if findings.length}
			<ul>
				{#each findings as f, i (i)}<li class={f.error ? 'bad' : 'warn'}>{f.where}: {f.message}</li>{/each}
			</ul>
		{:else}
			<p class="ok">No problems found in the form.</p>
		{/if}
		{#if checkError}<p class="bad">Server check: {checkError}</p>{/if}
		{#if check && check.canonical === text}
			{#if check.errors.length || check.warnings.length}
				<ul data-testid="server-check">
					{#each check.errors as e, i (i)}<li class="bad">{e}</li>{/each}
					{#each check.warnings as w, i (i)}<li class="warn">{w}</li>{/each}
				</ul>
			{:else}
				<p class="ok" data-testid="server-check">Server check: compiles{check.references ? ', references found' : ''} ({check.compiled_bytes} bytes compiled).</p>
			{/if}
		{:else if check && check.canonical && check.canonical !== text}
			<p class="muted">Server check pending…</p>
		{/if}
	</div>

	<div class="panel">
		<h2>Lua</h2>
		{#if check?.scripts?.length}
			<p>
				Run by
				{#each check.scripts as p, i (p)}{i ? ', ' : ''}<a class="mono" href={href('/quests/edit', { path: p })}>{p}</a>{/each}
				(its other handlers and the hooks are Lua there).
			</p>
		{:else if check}
			<p class="warn">
				No script names this quest with <span class="mono">quest.data("{name}")</span>: it runs nowhere.
				{#if can('quests.edit')}<a href={href('/quests/edit', { path: defaultScriptPath(name), data: name })}>Make its script</a>
					(<span class="mono">{dataScript(name).split('\n')[1]}</span>, attached by its path).{/if}
			</p>
		{/if}
		{#if used.length}
			<p>
				Hooks the rules use:
				{#each used as h, i (h)}{i ? ', ' : ''}<span class="mono" class:bad={scriptHookNames !== null && !scriptHookNames.includes(h)}>{h}</span>{/each}
				{#if scriptHookNames === null && check?.scripts?.length}<span class="muted">(the script's hooks could not be read)</span>{/if}
			</p>
		{/if}
	</div>

	{#if job}
		<div class="panel">
			<h2>Test job #{job.id}: {job.p.state}</h2>
			<pre class="output" data-testid="job-output">{job.p.output}</pre>
			{#if job.p.error}
				<p class="bad">{job.p.error}</p>
			{:else if job.p.finished}
				{@const r = job.p.result as { passed?: boolean } | null}
				<p class={r?.passed ? 'ok' : 'bad'}>{r?.passed ? 'Passed' : 'Failed'}</p>
			{/if}
		</div>
	{/if}

	{#if history}
		<div class="panel">
			<h2>History of <span class="mono">{historyPath(name)}</span></h2>
			{#if !history.repository || history.reason}<p class="muted">{history.reason}</p>{/if}
			<table>
				<thead><tr><th>Commit</th><th>When</th><th>Author</th><th>Subject</th></tr></thead>
				<tbody>
					{#each history.items as h (h.sha)}
						<tr>
							<td class="mono"><button class="link" onclick={() => showVersion(h.sha)}>{h.sha.slice(0, 10)}</button></td>
							<td>{when(h.date)}</td>
							<td>{h.author}</td>
							<td>{h.subject} {#if h.changeset}<a href={'#/changesets/' + h.changeset}>#{h.changeset}</a>{/if}</td>
						</tr>
					{:else}
						<tr><td colspan="4" class="muted">No commits. (Published quest data reaches git with the next quests export.)</td></tr>
					{/each}
				</tbody>
			</table>
			<p class="muted">A published change set is undone with its Revert, on the change set page.</p>
		</div>
	{/if}

	{#if version}
		<div class="panel">
			<h2>Commit <span class="mono">{version.sha.slice(0, 10)}</span>: {version.subject}</h2>
			<table class="diff">
				<tbody>
					{#each version.diff.split('\n') as line, i (i)}<tr class={gitDiffKind(line)}><td class="mono">{line}</td></tr>{/each}
				</tbody>
			</table>
			<button onclick={() => (version = null)}>Close</button>
		</div>
	{/if}
{:else if !error}
	<p class="muted">Loading…</p>
{/if}

<p><a href="#/questdata">All quest data</a> · <button class="link" onclick={() => go('/changesets')}>Change sets</button></p>
