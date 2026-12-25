<script lang="ts">
	import type { RowValues } from '../lib/api-types';
	import { api } from '../lib/state.svelte';
	import { auraChoices, auraTypes, auraReferences } from '../lib/auras';
	import { effectiveIcon, persistent } from '../lib/auraDirectory';
	import { href } from '../lib/router';
	import { keyParam } from '../lib/rowform';
	import AuraIcons from './AuraIcons.svelte';

	let { row, pick }: { row: RowValues; pick?: (icon: string) => void } = $props();
	type Linked = Record<string, RowValues | null>;
	let linked = $state.raw<Linked>({});
	$effect(() => {
		const refs = auraReferences.map(ref => ({...ref, id: row[ref.field]}));
		linked = {};
		let disposed = false;
		const timer = setTimeout(async () => {
			const results = await Promise.all(refs.map(async ({ table, field, id }) => {
				if (!id || !/^[1-9]\d{0,9}$/.test(id)) return [field, null] as const;
				try {
					return [field, (await api.contentRow(table, { id })).row] as const;
				} catch {
					return [field, null] as const;
				}
			}));
			if (!disposed) linked = Object.fromEntries(results);
		}, 180);
		return () => { disposed = true; clearTimeout(timer); };
	});
	const icon = $derived(effectiveIcon(row, linked.spell_id?.new_icon));
	const radius = $derived(Math.max(0, Math.min(46340, Number(row.distance) || 0)));
	const scale = $derived(Math.max(100, Math.ceil(radius / 50) * 50));
	const pulse = $derived(Number(row.cast_time) > 0 && Number(row.cast_time) <= 2147483 && Number(row.aura_type) <= 3);
</script>

<section class="panel" aria-label="Aura preview">
	<h2>{row.name || 'New aura'} · {auraTypes[Number(row.aura_type)] ?? 'Unknown behavior'}</h2>
	<div class="row">
		<svg viewBox="0 0 150 142" width="150" height="142" role="img" aria-label={'Aura radius ' + radius + ' units'}>
			<circle cx="75" cy="64" r="60" fill="none" stroke="currentColor" stroke-dasharray="3 4" />
			<circle cx="75" cy="64" r={60 * radius / scale} fill="currentColor" fill-opacity=".15" stroke="currentColor" />
			<circle cx="75" cy="64" r="2" fill="currentColor" />
			<path d="M75 64 H135" stroke="currentColor" />
			<text x="75" y="139" font-size="11" text-anchor="middle" fill="currentColor">Outer ring · {scale} units</text>
		</svg>
		<div class="grow">
			{#each auraReferences as ref}
				{@const data = linked[ref.field]}
				<div>{ref.label}
					{#if data}
						<a href={href('/content/' + ref.table + '/row', { key: keyParam({ id: row[ref.field] }) })}>{data.name} (#{row[ref.field]})</a>
						{#if ref.field === 'npc_type'}· Level {data.level} · Race {data.race} · Class {data.class}
						{:else if data.mana != null}· Mana {data.mana} · Cast {data.cast_time} ms{/if}
					{:else}#{row[ref.field] || '—'}{data === null && row[ref.field] ? ' · Unavailable' : ''}{/if}
				</div>
			{/each}
			<p>Radius {row.distance || '—'} units · {row.duration === '0' ? 'No timed expiry' : 'Lifetime ' + (row.duration || '—') + ' s'}
				· {row.cast_time === '0' ? 'No timed repeats' : 'Cast interval ' + (row.cast_time || '—') + ' s'}
				· {row.icon === '-1' ? 'Effect spell icon' + (icon ? ' #' + icon : '') : 'Icon #' + (row.icon || '—')}</p>
			{#if pulse}
				<svg width="240" height="8" role="img" aria-label={'Cast interval ' + row.cast_time + ' s'}>
					<rect width="240" height="8" fill="currentColor" opacity=".15" />
					<rect width="240" height="8" fill="currentColor" class="pulse" style:animation-duration={Number(row.cast_time) + 's'} />
				</svg>
			{/if}
			<p>Visibility · {auraChoices.spawn_type[Number(row.spawn_type)] ?? 'Unknown'} · {auraChoices.movement[Number(row.movement)] ?? 'Unknown movement'}</p>
		</div>
	</div>
	{#if linked.type && persistent(linked.type) === '0'}<p class="notice">Casting spell lacks Persistent Effect (351).</p>{/if}
	{#if linked.spell_id && persistent(linked.spell_id) === '1'}<p class="notice">Effect spell also triggers an aura (351).</p>{/if}
	{#if row.movement === '2'}<p class="notice">Pathing is reserved. The server does not move auras along a path.</p>{/if}
	{#if row.aura_type === '6'}<p class="notice">Fully scripted auras have no built-in effect handler.</p>{/if}
	{#if row.cast_time === '-1'}<p class="notice">−1 is a legacy cast interval. Use 0 to disable timed repeats.</p>{/if}
	{#if ['4', '5'].includes(row.aura_type ?? '')}<p class="notice">Traps trigger on entry or exit and ignore the cast interval.</p>{/if}
	{#if pick}<AuraIcons {icon} {pick} />{/if}
</section>

<style>
	@media (prefers-reduced-motion: no-preference) {
		.pulse { animation: fill linear infinite; }
		@keyframes fill { from { transform: scaleX(0); } to { transform: scaleX(1); } }
	}
</style>
