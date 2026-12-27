<script lang="ts">
import { api } from '../lib/state.svelte';
import { errorText } from '../lib/format';

let {
  kind,
  label,
  onPick,
  disabled
}: {
  kind: 'owner' | 'spell';
  label: string;
  onPick: (row: Record<string, string>) => void;
  disabled: boolean;
} = $props();

const uid = $props.id();

let query = $state('');
let rows = $state<Record<string, string>[]>([]);
let loading = $state(false);
let error = $state('');
let hasSearched = $state(false);
let requestSeq = 0;

// Invalidates any pending request and clears its output.
function reset() {
  requestSeq++;
  rows = [];
  loading = false;
  error = '';
  hasSearched = false;
}

// Cleanup runs when kind or disabled changes, and on unmount.
$effect(() => {
  void kind;
  void disabled;
  return reset;
});

async function doSearch() {
  const trimmed = query.trim();
  if (!trimmed || disabled) return;

  reset();
  const seq = requestSeq;
  loading = true;

  try {
    const res = await api.call<{ rows: Record<string, string>[] }>(
      'GET mercenary-reference',
      { query: { kind, q: trimmed } }
    );
    if (seq !== requestSeq) return;
    rows = res.rows;
    hasSearched = true;
  } catch (e: unknown) {
    if (seq !== requestSeq) return;
    error = errorText(e);
  } finally {
    if (seq === requestSeq) loading = false;
  }
}

function handleKeydown(e: KeyboardEvent) {
  if (e.key === 'Enter') {
    e.preventDefault();
    doSearch();
  }
}

function select(row: Record<string, string>) {
  if (disabled) return;
  reset();
  query = '';
  onPick(row);
}
</script>

<div class="merc-ref">
  <label class="merc-ref__label" for="{uid}-search">{label}</label>
  <input
    id="{uid}-search"
    type="text"
    bind:value={query}
    oninput={reset}
    onkeydown={handleKeydown}
    {disabled}
    placeholder="Type to search…"
  />
  <button type="button" onclick={doSearch} {disabled}>
    {kind === 'owner' ? 'Search owners' : 'Search spells'}
  </button>

  {#if loading}
    <p class="merc-ref__status" role="status">Loading…</p>
  {:else if error}
    <p class="merc-ref__error" role="alert">{error}</p>
  {:else if hasSearched && rows.length === 0}
    <p class="merc-ref__status" role="status">No results found.</p>
  {/if}

  {#if rows.length > 0}
    {#if rows.length === 20}
      <p class="merc-ref__note">Showing top 20 results.</p>
    {/if}
    <ul class="merc-ref__list">
      {#each rows as row (row.id)}
        <li>
          <button type="button" onclick={() => select(row)} {disabled}>
            <span class="merc-ref__name">{row.name} #{row.id}</span>
            <span class="merc-ref__meta">
              {#if kind === 'owner'}
                Level {row.level} · class {row.class} · race {row.race} · gender {row.gender} · {row.merc_count} mercenaries
              {:else}
                Icon {row.icon} · formula {row.duration_formula} · base duration {row.duration} · effect {row.good_effect} · resist {row.resist_type} · target {row.target_type}
              {/if}
            </span>
          </button>
        </li>
      {/each}
    </ul>
  {/if}
</div>

<style>
.merc-ref {
  display: flex;
  flex-direction: column;
  gap: 0.5rem;
}

.merc-ref__label {
  font-weight: 600;
}

.merc-ref__status,
.merc-ref__note {
  margin: 0;
  font-size: 0.875rem;
  color: var(--muted);
}

.merc-ref__error {
  margin: 0;
  font-size: 0.875rem;
  color: var(--bad);
}

.merc-ref__list {
  list-style: none;
  margin: 0;
  padding: 0;
  display: flex;
  flex-direction: column;
  gap: 2px;
}

.merc-ref__list button {
  width: 100%;
  text-align: left;
  padding: 0.4rem 0.6rem;
  background: none;
  border: 1px solid var(--line);
  border-radius: 4px;
  cursor: pointer;
  display: flex;
  flex-direction: column;
  gap: 0.15rem;
}

.merc-ref__list button:hover:enabled {
  background: var(--hover);
}

.merc-ref__list button:disabled {
  cursor: default;
  opacity: 0.6;
}

.merc-ref__name {
  font-weight: 500;
}

.merc-ref__meta {
  font-size: 0.8rem;
  opacity: 0.85;
}
</style>
