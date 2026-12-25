<script lang="ts">
	// The client policy (management.md "Client policy", slice M8 over M6b): sections and keys with their check kind,
	// values now and with the current draft, edits as hs_client_policy change set rows, and the rendered client text
	// before and after with the validator's result.
	import { untrack } from 'svelte';
	import { api, app, can, setDraft } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { diffLines } from '../lib/diff';
	import { putIntoDraft } from '../lib/drafts';
	import { nameProblem, policyDelete, policyModel, policyPut, valueProblem, POLICY_TABLE, type PolicyLine } from '../lib/policy';
	import type { PolicyAnswer, Problem } from '../lib/api-types';

	let { query }: { query: Record<string, string> } = $props();

	let p = $state<PolicyAnswer | null>(null);
	let error = $state('');
	let message = $state('');
	let warnings = $state<Problem[]>([]);
	let busy = $state(false);
	let edits = $state<Record<string, string>>({});
	let newSection = $state('');
	let newName = $state('');
	let newValue = $state('');
	// the change set shown: the address's, else the current draft
	const shown = $derived(query.changeset ? Number(query.changeset) : app.draft);

	let request = 0;
	async function load() {
		const current = ++request;
		const target = shown;
		try {
			const result = await api.policy(target ?? undefined);
			if (request !== current || target !== shown) return;
			p = result;
			error = '';
		} catch (e) {
			if (request === current && target === shown) error = errorText(e);
		}
	}

	$effect(() => {
		void shown;
		untrack(() => void load());
	});

	const model = $derived(p ? policyModel(p) : []);
	const maxValue = $derived(p?.schema.max_value_bytes ?? 8192);
	const editable = $derived(can('changes.edit') && !!p && (!p.changeset || ['draft', 'rejected', 'failed'].includes(p.changeset.state)));
	const after = $derived(p?.after ?? p?.current ?? null);
	const clientDiff = $derived(p?.after ? diffLines(p.current.client, p.after.client) : []);
	const id = (l: Pick<PolicyLine, 'section' | 'name'>) => `${l.section}.${l.name}`;

	async function put(row: Parameters<typeof putIntoDraft>[2], done: string) {
		busy = true;
		error = '';
		message = '';
		warnings = [];
		try {
			const r = await putIntoDraft(api, query.changeset ? Number(query.changeset) : app.draft, row, 'client policy', (n) => {
				if (!query.changeset) setDraft(n);
			});
			warnings = r.answer.warnings ?? [];
			await load();
			message = `${done} change set #${r.id}${r.created ? ' (a new draft)' : ''}.`;
			return true;
		} catch (e) {
			error = errorText(e);
			return false;
		} finally {
			busy = false;
		}
	}

	async function save(l: PolicyLine) {
		const v = edits[id(l)] ?? '';
		const why = valueProblem(v, maxValue);
		if (why) {
			error = `${id(l)}: ${why}`;
			return;
		}
		if (await put(policyPut(l, v), `${id(l)} saved to`)) {
			const { [id(l)]: _, ...rest } = edits;
			edits = rest;
		}
	}

	async function removeKey(l: PolicyLine) {
		if (!confirm(`Remove ${id(l)} from the policy in the draft?`)) return;
		await put(policyDelete(l), `${id(l)} removal added to`);
	}

	async function unset(l: PolicyLine) {
		if (!p?.changeset || !l.drafted) return;
		busy = true;
		try {
			await api.deleteRow(p.changeset.id, POLICY_TABLE, l.drafted.key);
			message = `${id(l)} taken out of change set #${p.changeset.id}.`;
			await load();
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
		}
	}

	async function addKey(e: Event) {
		e.preventDefault();
		const why = nameProblem(newSection) || nameProblem(newName) || valueProblem(newValue, maxValue);
		if (why) {
			error = why;
			return;
		}
		const exists = model.some((s) => s.lines.some((l) => l.section === newSection && l.name === newName && l.now !== null));
		if (await put(policyPut({ section: newSection, name: newName, now: exists ? '' : null }, newValue), `${newSection}.${newName} saved to`)) {
			newName = '';
			newValue = '';
		}
	}
</script>

<h1>Client policy</h1>
<p class="muted">
	What Hailstone clients may do on this server (hailstone-native.md section 1). A change is a change set row of
	<span class="mono">hs_client_policy</span>: validated as a whole, published as a content version and fed live to
	Hailstone clients (domain 6; server keys to world and zones, domain 24). Stock clients are not affected.
</p>
{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p class="notice">{message}</p>{/if}
{#each warnings as w, i (i)}<p class="warn">{w.message}</p>{/each}

{#if p}
	<div class="panel">
		{#if p.changeset}
			<p>
				Showing change set <a href={'#/changesets/' + p.changeset.id}>#{p.changeset.id}</a> ({p.changeset.state}):
				{p.changeset.rows.length} policy row(s).
				{#if !editable}<span class="muted">It is not a draft you can change.</span>{/if}
			</p>
		{:else}
			<p class="muted">No draft chosen: the first edit makes one (the selector at the top).</p>
		{/if}
		<p>
			Now: {#if p.current.ok}<span class="ok">valid</span>{:else}<span class="bad">invalid</span>{/if},
			client form {p.current.client_bytes} of {p.schema.max_client_bytes} bytes.
			{#if p.after}
				With the draft: {#if p.after.ok}<span class="ok">valid</span>{:else}<span class="bad">invalid</span>{/if},
				{p.after.client_bytes} bytes.
			{/if}
		</p>
		{#each after?.errors ?? [] as m, i (i)}<p class="bad">{m}</p>{/each}
		{#each after?.warnings ?? [] as m, i (i)}<p class="warn">{m}</p>{/each}
	</div>

	{#each model as s (s.name)}
		<div class="panel">
			<h2 class="mono">[{s.name}] {#if !s.known}<span class="badge">not known to Hailstone</span>{/if}</h2>
			<table>
				<thead><tr><th>Key</th><th>Kind</th><th>Now</th><th>With the draft</th>{#if editable}<th>Edit</th>{/if}</tr></thead>
				<tbody>
					{#each s.lines as l (id(l))}
						<tr class:drafted={!!l.drafted}>
							<td class="mono">{l.name}{#if l.server} <span class="badge" title="enforced by world and the zones">server</span>{/if}</td>
							<td class="muted">{l.kind || 'unknown'}</td>
							<td class="mono">{l.now ?? ''}{#if l.now === null}<span class="muted">not set</span>{/if}</td>
							<td class="mono" class:add={l.after !== l.now}>
								{#if l.after !== l.now}{l.after ?? '(removed)'}{/if}
							</td>
							{#if editable}
								<td>
									<div class="row">
										<input class="grow mono" aria-label={'value of ' + id(l)} placeholder={l.after ?? ''}
											value={edits[id(l)] ?? ''} oninput={(e) => (edits = { ...edits, [id(l)]: e.currentTarget.value })} />
										<button onclick={() => save(l)} disabled={busy || !(id(l) in edits)}>Save</button>
										{#if l.now !== null && !(l.drafted?.op === 'delete')}<button class="link" onclick={() => removeKey(l)} disabled={busy}>remove</button>{/if}
										{#if l.drafted}<button class="link" onclick={() => unset(l)} disabled={busy}>undo in draft</button>{/if}
									</div>
									{#if edits[id(l)] !== undefined && valueProblem(edits[id(l)], maxValue)}
										<span class="bad">{valueProblem(edits[id(l)], maxValue)}</span>
									{/if}
								</td>
							{/if}
						</tr>
					{/each}
				</tbody>
			</table>
		</div>
	{/each}

	{#if editable}
		<form class="row panel" onsubmit={addKey}>
			<strong>Add a key</strong>
			<input placeholder="section" bind:value={newSection} aria-label="new key section" list="policy-sections" size="12" />
			<datalist id="policy-sections">{#each model as s (s.name)}<option value={s.name}></option>{/each}</datalist>
			<input placeholder="name" bind:value={newName} aria-label="new key name" size="16" />
			<input class="grow" placeholder="value" bind:value={newValue} aria-label="new key value" />
			<button type="submit" disabled={busy}>Add to the draft</button>
		</form>
	{/if}

	<h2>Client form</h2>
	{#if p.after}
		<table class="diff">
			<tbody>
				{#each clientDiff as l, i (i)}
					<tr class={l.kind}><td class="num">{l.a ?? ''}</td><td class="num">{l.b ?? ''}</td><td>{l.kind === 'add' ? '+' : l.kind === 'del' ? '-' : ' '} {l.text}</td></tr>
				{/each}
			</tbody>
		</table>
	{:else}
		<pre class="panel">{p.current.client}</pre>
	{/if}
	<h2>Server keys</h2>
	<pre class="panel">{(p.after ?? p.current).server || '(none)'}</pre>
{/if}
