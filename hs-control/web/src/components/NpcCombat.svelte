<script lang="ts">
	import AbilityTools from './AbilityTools.svelte';
	import type { ColumnDesc, RowValues, TableDesc } from '../lib/api-types';
	import { checkValue } from '../lib/columns';
	import { combatEstimate, npcRanges, npcSuggestions } from '../lib/npcCombat';

	let { values, t, editable, inputDisabled, setValue }: {
		values: RowValues;
		t: TableDesc;
		editable: boolean;
		inputDisabled: (column: ColumnDesc) => boolean;
		setValue: (column: ColumnDesc, value: string | null) => void;
	} = $props();

	const columns = $derived(new Map(t.columns.map(c => [c.name, c])));
	const abilities = $derived(columns.get('special_abilities'));
	const ranges = $derived(npcRanges(values));
	const estimate = $derived(combatEstimate(values));
	const suggestions = $derived(npcSuggestions(values.level));
	const combat = $derived(plan(suggestions?.combat));
	const all = $derived(plan(suggestions?.all));

	function plan(fields?: Record<string, number>) {
		if (!editable || !fields) return null;
		const edits: { column: ColumnDesc; value: string }[] = [];
		for (const [name, n] of Object.entries(fields)) {
			const column = columns.get(name) ?? (name === 'AC' ? columns.get('ac') : undefined);
			const value = String(n);
			if (!column || inputDisabled(column) || checkValue(column, value)) return null;
			edits.push({ column, value });
		}
		return edits;
	}

	function apply(edits: ReturnType<typeof plan>) {
		for (const { column, value } of edits ?? []) setValue(column, value);
	}
</script>

{#if columns.has('level') && columns.has('mindmg') && columns.has('maxdmg')}
	<section class="panel" aria-label="NPC combat">
		<h2>Combat estimates</h2>
		<p>Average hit {estimate.average} · Delay {estimate.delay} · {estimate.hits} hits/s · {estimate.dps} DPS</p>
		<p class="muted">These estimates use the form values before mitigation, haste or zone scaling.</p>
		{#if suggestions}
			{@const s = suggestions.all}
			<h3>Level {suggestions.level} suggestions</h3>
			<p>Damage {s.mindmg}–{s.maxdmg} · Delay {s.attack_delay} tenths of a second · Speed {s.attack_speed}% · Attack count {s.attack_count}</p>
			<p>Auto-fill also sets HP to {s.hp} and AC to {s.AC}.</p>
			{#if editable}
				<div class="row">
					<button type="button" disabled={!combat} onclick={() => apply(combat)}>Apply suggested combat</button>
					<button type="button" disabled={!all} onclick={() => apply(all)}>Auto-fill level stats</button>
					<span class="muted">Review the form before saving to a draft.</span>
				</div>
			{/if}
		{:else}
			<p>Enter a valid level to see suggestions.</p>
		{/if}
	</section>
{/if}

{#if columns.has('aggroradius') && columns.has('assistradius')}
	<section class="panel row" aria-label="NPC detection ranges">
		<svg role="img" aria-label="NPC ranges" viewBox="-100 -100 200 200" width="200" height="200">
			<circle r={ranges.aggro * ranges.scale} fill="none" stroke="#eb8150" stroke-width="4" />
			<circle r={ranges.assist * ranges.scale} fill="none" stroke="#50acd8" stroke-width="3" stroke-dasharray="5 4" />
			<circle r="4" fill="currentColor" />
		</svg>
		<div class="grow">
			<h2>Detection ranges</h2>
			{#each ['aggroradius', 'assistradius'] as name}
				{@const column = columns.get(name)}
				{@const aggro = name === 'aggroradius'}
				{@const label = aggro ? 'Aggro radius' : 'Assist radius'}
				<div class="row">
					<strong>{label}</strong>
					{#if column && !inputDisabled(column)}
						<input type="range" min="0" max="1000" step="5" aria-label={label}
							value={Number(values[name]) || 0} oninput={e => setValue(column, e.currentTarget.value)} />
					{/if}
					<span>{aggro ? ranges.aggro : ranges.assist} units · {aggro ? 'solid' : 'dashed'}</span>
				</div>
			{/each}
			<p class="muted">Zero uses 70 for aggro and the effective aggro radius for assist. Use the form for exact values or radii over 1,000.</p>
		</div>
	</section>
{/if}

{#if abilities && !inputDisabled(abilities)}
	<details class="panel">
		<summary>Edit special abilities</summary>
		{#key values.special_abilities}
			<AbilityTools initial={values.special_abilities ?? ''} apply={code => setValue(abilities, code)} />
		{/key}
	</details>
{/if}
