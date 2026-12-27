<script lang="ts">
	import type { RowValues } from '../lib/api-types';
	import { usedSpellSlots } from '../lib/layouts/spellSlots';
	import {
		DEFAULT_PREVIEW_LEVEL,
		MAX_PREVIEW_LEVEL,
		MIN_PREVIEW_LEVEL,
		describeSpell,
	} from '../lib/spellWords';

	let { row }: { row: RowValues } = $props();
	let previewLevel = $state(DEFAULT_PREVIEW_LEVEL);

	const slots = $derived(usedSpellSlots(row));
	const summary = $derived(describeSpell(row, previewLevel));
</script>

<section class="panel" aria-label="Effect slots">
	<h2>Effect slots</h2>
	<div class="row">
		<span class="badge">{summary.polarity}</span>
		<span>{summary.duration}</span>
		{#if summary.minLevel !== null}
			<span class="muted">Min class level: {summary.minLevel}</span>
		{/if}
		<label class="level" for="spell-preview-level">
			Caster level
			<input
				id="spell-preview-level"
				type="number"
				min={MIN_PREVIEW_LEVEL}
				max={MAX_PREVIEW_LEVEL}
				bind:value={previewLevel}
				aria-label="Caster level for spell effect preview"
			/>
		</label>
	</div>
	{#if summary.slots.length}
		<ul>
			{#each summary.slots as item (item.slot)}
				<li>
					<span class="muted">Slot {item.slot}:</span>
					{item.text}
					{#if item.minLevelText && summary.minLevel !== null}
						<span class="muted">(At level {summary.minLevel}: {item.minLevelText})</span>
					{/if}
				</li>
			{/each}
		</ul>
	{/if}
	<p class="muted">
		Summary only: server scripts, rules, focuses and resists can change actual results.
	</p>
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

<style>
	.level { margin-left: auto; }
	.level input { width: 5rem; }
</style>
