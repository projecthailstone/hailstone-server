<script lang="ts">
	import type { RowValues } from '../lib/api-types';
	import { usedSpellSlots } from '../lib/layouts/spellSlots';

	let { row }: { row: RowValues } = $props();
	const slots = $derived(usedSpellSlots(row));
</script>

<section class="panel" aria-label="Effect slots">
	<h2>Effect slots</h2>
	{#if slots.length}
		<table>
			<thead>
				<tr>
					<th>Slot</th>
					<th>Effect</th>
					<th>Base</th>
					<th>Limit</th>
					<th>Max</th>
					<th>Formula</th>
				</tr>
			</thead>
			<tbody>
				{#each slots as s (s.slot)}
					<tr>
						<td class="mono">{s.slot}</td>
						<td>{s.effectName} <span class="muted">({s.effectId})</span></td>
						<td class="mono">{s.base || '—'}</td>
						<td class="mono">{s.limit || '—'}</td>
						<td class="mono">{s.max || '—'}</td>
						<td class="mono">{s.formula || '—'}</td>
					</tr>
				{/each}
			</tbody>
		</table>
	{:else}
		<p class="muted">No active effect slots.</p>
	{/if}
</section>
