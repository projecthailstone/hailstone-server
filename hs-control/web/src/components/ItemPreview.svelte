<script lang="ts">
	import type { RowValues } from '../lib/api-types';
	import { summarizeItem } from '../lib/layouts/itemPreview';
	import { href } from '../lib/router';
	import { keyParam } from '../lib/rowform';

	let { row }: { row: RowValues } = $props();
	const item = $derived(summarizeItem(row));
</script>

<section class="panel item-card" aria-label="Item preview">
	<div class="head">
		<h2>{item.name}{#if item.id} <span class="mono muted">#{item.id}</span>{/if}</h2>
		{#if item.itemClass || item.itemType}
			<span class="muted">{[item.itemClass, item.itemType].filter(Boolean).join(' · ')}</span>
		{/if}
	</div>

	{#if item.flags.length}
		<p class="flags-line">{item.flags.join(' · ')}</p>
	{/if}

	{#if item.slots || item.classes || item.races || item.deities || item.levels.length}
		<dl class="meta">
			{#if item.slots}<dt>Slot</dt><dd>{item.slots}</dd>{/if}
			{#if item.classes}<dt>Class</dt><dd>{item.classes}</dd>{/if}
			{#if item.races}<dt>Race</dt><dd>{item.races}</dd>{/if}
			{#if item.deities}<dt>Deity</dt><dd>{item.deities}</dd>{/if}
			{#if item.levels.length}<dt>Level</dt><dd>{item.levels.join(' · ')}</dd>{/if}
		</dl>
	{/if}

	{#if item.combat}
		<p class="line">
			{#if item.combat.damage > 0}<strong>DMG</strong> {item.combat.damage}{/if}
			{#if item.combat.delay > 0}<strong>DLY</strong> {item.combat.delay}{#if item.combat.ratio} <span class="muted">({item.combat.ratio})</span>{/if}{/if}
			{#if item.combat.range > 0}<strong>Range</strong> {item.combat.range}{/if}
			{#if item.combat.backstab > 0}<strong>Backstab</strong> {item.combat.backstab}{/if}
			{#if item.combat.elem}<span>{item.combat.elem}</span>{/if}
			{#each item.combat.bane as b (b)}<span>Bane {b}</span>{/each}
		</p>
	{/if}

	{#if item.container}
		<p class="line">
			<strong>{item.container.bagType}</strong>
			<span>{item.container.slots} slots</span>
			<span>Capacity {item.container.size}</span>
			{#if item.container.wr > 0}<span>WR {item.container.wr}%</span>{/if}
		</p>
	{/if}

	{#if item.vitals.length}
		<p class="line">
			{#each item.vitals as v (v.label)}
				<span><strong>{v.label}</strong> {v.value}</span>
			{/each}
		</p>
	{/if}

	{#if item.stats.length}
		<p class="line">
			{#each item.stats as s (s.label)}
				<span><strong>{s.label}</strong> {s.value}{#if s.heroic} <span class="heroic">({s.heroic})</span>{/if}</span>
			{/each}
		</p>
	{/if}

	{#if item.resists.length}
		<p class="line">
			{#each item.resists as r (r.label)}
				<span><strong>{r.label}</strong> {r.value}{#if r.heroic} <span class="heroic">({r.heroic})</span>{/if}</span>
			{/each}
		</p>
	{/if}

	{#if item.mods.length}
		<p class="line">
			{#each item.mods as m (m.label)}
				<span><strong>{m.label}</strong> {m.value}</span>
			{/each}
		</p>
	{/if}

	{#if item.effects.length}
		<ul class="effects">
			{#each item.effects as e (e.kind + ':' + e.spellId)}
				<li>
					<strong>{e.kind}:</strong>
					<a href={href('/content/spells_new/row', { key: keyParam({ id: e.spellId }) })}>Spell #{e.spellId}</a>
					{#if e.name} ({e.name}){/if}
					{#if e.type} <span class="muted">· {e.type}</span>{/if}
					{#if e.detail} <span class="muted">· {e.detail}</span>{/if}
				</li>
			{/each}
		</ul>
	{/if}

	{#if item.lore}
		<p class="muted lore">{item.lore}</p>
	{/if}

	<p class="foot muted">
		{#if item.weight !== null}<span>WT {item.weight}</span>{/if}
		{#if item.size}<span>Size {item.size}</span>{/if}
		{#if item.value}<span>Value {item.value}</span>{/if}
		{#if item.stack}<span>{item.stack}</span>{/if}
	</p>
</section>

<style>
	.item-card {
		display: flex;
		flex-direction: column;
		gap: 0.35rem;
		margin-bottom: 0.9rem;
	}
	.head {
		display: flex;
		flex-wrap: wrap;
		align-items: baseline;
		justify-content: space-between;
		gap: 0.5rem;
	}
	.head h2 {
		margin: 0;
		font-size: 1.05rem;
	}
	.flags-line {
		margin: 0;
		font-size: 0.85rem;
		font-weight: 600;
		letter-spacing: 0.02em;
	}
	.meta {
		display: grid;
		grid-template-columns: auto 1fr;
		gap: 0.15rem 0.6rem;
		margin: 0;
		font-size: 0.9rem;
	}
	.meta dt {
		color: var(--muted);
		font-weight: 600;
	}
	.meta dd {
		margin: 0;
	}
	.line,
	.foot {
		display: flex;
		flex-wrap: wrap;
		gap: 0.25rem 0.85rem;
		margin: 0;
		font-size: 0.9rem;
	}
	.heroic {
		color: var(--accent);
	}
	.effects {
		margin: 0;
		padding-left: 1.1rem;
		font-size: 0.9rem;
	}
	.lore {
		margin: 0;
		font-style: italic;
		font-size: 0.9rem;
	}
</style>
