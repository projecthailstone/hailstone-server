<script lang="ts">
import { untrack } from "svelte";

type EventRow = { id: string; at: string; actor: string; action: string; result: string; reason: string; target: string; before: string; after: string };
type Page = { rows: EventRow[]; total: string; next: string };

import { api } from '../lib/state.svelte';
import { errorText } from '../lib/format';

let { initial }: { initial: string } = $props();

let inputId = $state(untrack(() => initial));
let busy = $state(false);
let err = $state('');
let total = $state('');
let rows = $state.raw<EventRow[]>([]);
let nextCursor = $state('');
let expanded = $state<Set<string>>(new Set());

const RE = /^[1-9]\d{0,9}$/;
let reqId = 0;
let currentInput = '';
let destroyed = false;

$effect(() => {
  return () => { destroyed = true; };
});

function valid(): string | null {
  const v = inputId;
  if (!RE.test(v) || Number(v) > 4294967295) return 'Enter a positive integer between 1 and 4294967295.';
  return null;
}

async function load(before?: string) {
  const v = valid();
  if (v) { err = v; return; }
  const id = inputId;
  const myReq = ++reqId;
  currentInput = id;
  busy = true;
  err = '';
  try {
    const params: Record<string, string> = { id };
    if (before) params.before = before;
    const page = await api.call<Page>('GET mercenary-history', { query: params });
    if (destroyed || myReq !== reqId || currentInput !== inputId) return;
    if (!before) {
      rows = page.rows;
      nextCursor = page.next;
    } else {
      rows = [...rows, ...page.rows];
      nextCursor = page.next;
    }
    total = page.total;
  } catch (e) {
    if (!destroyed && myReq === reqId) err = errorText(e);
  } finally {
    if (!destroyed && myReq === reqId) busy = false;
  }
}

function toggle(id: string) {
  const s = new Set(expanded);
  s.has(id) ? s.delete(id) : s.add(id);
  expanded = s;
}


function onInput() {
  reqId++;
  busy = false;
  err = '';
  rows = [];
  total = '';
  nextCursor = '';
  expanded = new Set();
}
</script>

<details>
  <summary>Mercenary history</summary>

  <label>
    Mercenary history ID
    <input bind:value={inputId} oninput={onInput} inputmode="numeric" maxlength="10" />
  </label>

  <button onclick={() => load()} disabled={busy || !!valid()}>Load history</button>

  {#if err}<p class="error">{err}</p>{/if}

  {#if total}
    <p>{total} events</p>
  {/if}

  {#if rows.length === 0 && total !== ''}
    <p>No mercenary changes recorded.</p>
  {/if}

  {#each rows as row (row.id)}
    <article>
      <dl>
        <dt>ID</dt><dd>{row.id}</dd>
        <dt>Time</dt><dd>{row.at}</dd>
        <dt>Actor</dt><dd>{row.actor}</dd>
        <dt>Action</dt><dd>{row.action}</dd>
        <dt>Result</dt><dd>{row.result}</dd>
        {#if row.target}<dt>Target</dt><dd>{row.target}</dd>{/if}
        {#if row.reason}<dt>Reason</dt><dd>{row.reason}</dd>{/if}
      </dl>
      <button onclick={() => toggle(row.id)}>
        {expanded.has(row.id) ? 'Hide' : 'Show'} payload
      </button>
      {#if expanded.has(row.id)}
        <h4>Before</h4><pre>{row.before ?? ''}</pre>
        <h4>After</h4><pre>{row.after ?? ''}</pre>
      {/if}
    </article>
  {/each}

  {#if nextCursor}
    <button onclick={() => load(nextCursor)} disabled={busy}>Older events</button>
  {/if}

  <p class="note">
    History includes deleted and reused IDs. Source copies and activation switches are recorded.
  </p>
</details>

<style>
  .error { color: var(--bad); }
  pre { white-space: pre-wrap; word-break: break-all;  padding: 0.5em; overflow-x: auto; }
  article { border-bottom: 1px solid var(--line); margin-bottom: 0.5em; padding-bottom: 0.5em; }
  dl { display: grid; grid-template-columns: max-content 1fr; gap: 0 0.5em; }
  dt { font-weight: bold; }
  .note { font-size: 0.85em; opacity: 0.85; }
</style>
