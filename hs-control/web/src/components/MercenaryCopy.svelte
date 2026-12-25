<script lang="ts">
import { onDestroy } from 'svelte';
import { api } from '../lib/state.svelte';
import { errorText } from '../lib/format';

let { owner, id, onCopied }: { owner: string; id: string; onCopied: () => void } = $props();

type Preview = {
  slot: number;
  name: string;
  ownerName: string;
  sourceName: string;
  buffs: number;
  snapshot: unknown;
};

let preview = $state<Preview | null>(null);
let reason = $state('');
let confirmed = $state(false);
let loading = $state(false);
let submitting = $state(false);
let error = $state('');
let destroyed = false;

function validateReason(): string {
  const trimmed = reason.trim();
  const n = new TextEncoder().encode(trimmed).length;
  if (n < 8 || n > 200) return 'Reason must be 8–200 bytes';
  if (/\p{Cc}/u.test(trimmed)) return 'Reason contains control characters';
  return '';
}

async function fetchPreview() {
  if (loading || submitting) return;
  loading = true;
  error = '';
  preview = null;
  reason = '';
  confirmed = false;
  try {
    const result = await api.call<Preview>('POST mercenary-copy', { body: { owner, id, action: 'preview' } });
    if (destroyed) return;
    preview = result;
  } catch (e) {
    if (!destroyed) error = errorText(e);
  } finally {
    if (!destroyed) loading = false;
  }
}

async function submit() {
  if (submitting || !preview) return;
  const reasonError = validateReason();
  if (reasonError) { error = reasonError; return; }
  if (!confirmed) { error = 'You must confirm the action'; return; }
  submitting = true;
  error = '';
  try {
    await api.call<{ id: string; slot: number; name: string }>('POST mercenary-copy', {
      body: { owner, id, action: 'copy', reason: reason.trim(), before: preview }
    });
  } catch (e) {
    if (!destroyed) { cancel(); error = errorText(e); submitting = false; }
    return;
  }
  if (destroyed) return;
  cancel();
  submitting = false;
  onCopied();
}

function cancel() {
  preview = null;
  reason = '';
  confirmed = false;
  error = '';
}

onDestroy(() => { destroyed = true; });
</script>

<p>Copying requires standalone HS Control in offline maintenance mode.</p>
{#if error}
  <p role="alert">{error}</p>
{/if}

{#if !preview && !loading}
  <button onclick={fetchPreview}>Preview Copy</button>
{:else if loading}
  <p>Loading preview…</p>
{:else if preview}
  <dl>
    <dt>Source</dt>
    <dd>{preview.sourceName}</dd>
    <dt>Owner</dt>
    <dd>{preview.ownerName}</dd>
    <dt>Slot</dt>
    <dd>{preview.slot}</dd>
    <dt>New Name</dt>
    <dd>{preview.name}</dd>
    <dt>Saved Buffs</dt>
    <dd>{preview.buffs}</dd>
    <dt>Status</dt>
    <dd>Suspended</dd>
  </dl>

  <label>
    Reason (8–200 bytes)
    <textarea bind:value={reason} rows="4"></textarea>
  </label>

  <label>
    <input type="checkbox" bind:checked={confirmed} />
    Create this suspended copy with the saved buffs.
  </label>

  <button onclick={submit} disabled={submitting || !confirmed || !!validateReason()}>Confirm Copy</button>
  <button onclick={cancel} disabled={submitting}>Cancel</button>
{/if}
