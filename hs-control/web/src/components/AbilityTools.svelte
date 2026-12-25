<script lang="ts">
	import { untrack } from 'svelte';
	import {
		abilityGroups, abilityNames, effectiveActiveAbilityIds, encodeAbilities, isAbilityActive, maxCodeLength, maxParameters, parameterNames,
		parseAbilities, setParameter, type Ability,
	} from '../lib/abilityTools';

	let { initial = '', apply }: { initial?: string; apply?: (code: string) => void } = $props();
	const ids = Object.keys(abilityNames).map(Number);
	let source = $state(untrack(() => initial));
	let sync = $state(false);
	let pending = $state(false);
	let search = $state('');
	let matches = $derived(ids.filter(id =>
		(id + ' ' + abilityNames[id]).toLowerCase().includes(search.trim().toLowerCase())
	));
	let rows = $state<Ability[]>([]);
	let activeIds = $derived(effectiveActiveAbilityIds(rows));
	let error = $state('');
	let copied = $state('');
	let output = $derived.by(() => {
		try {
			return { code: encodeAbilities(rows), error: '' };
		} catch (e) {
			return { code: '', error: (e as Error).message };
		}
	});

	$effect(() => {
		if (sync && !error && !output.error && output.code !== source) source = output.code;
	});

	function load() {
		try {
			rows = parseAbilities(source.trim());
			pending = false;
			error = '';
			copied = '';
		} catch (e) {
			error = (e as Error).message;
		}
	}

	untrack(() => { if (source) load(); });

	function setSync(enabled: boolean) {
		if (enabled && pending) load();
		sync = enabled;
		if (!enabled && !error && !output.error) source = output.code;
	}

	function toggle(id: number) {
		if (rows.some(row => row.id === id)) rows = rows.filter(row => row.id !== id);
		else rows.push({ id, level: '1', params: [] });
	}

	async function copy(code: string) {
		try {
			await navigator.clipboard.writeText(code);
			copied = code;
		} catch {
			copied = 'failed';
		}
	}
</script>

<section class="panel">
	<h2>NPC special abilities</h2>
	<p class="muted">Build a code for npc_types.special_abilities. Loading replaces your selection. Changes stay in this browser.</p>
	<textarea class="mono" aria-label="Ability code" placeholder="1,1,6000,97^6,1" rows="2"
		value={sync && !error && !output.error ? output.code : source}
		oninput={e => { source = e.currentTarget.value; pending = true; if (sync) load(); }}></textarea>
	<div class="row">
		<button type="button" onclick={load} disabled={sync || !source.trim()}>Load abilities</button>
		<button type="button" onclick={() => { source = ''; load(); }}>Clear all</button>
		<label><input type="checkbox" checked={sync} disabled={!!output.error && !sync}
			onchange={e => setSync(e.currentTarget.checked)} /> Sync ability code while typing</label>
	</div>
	{#if error}<p class="error" role="alert">{error}</p>{/if}

	<h3>Generated ability code</h3>
	<textarea class="mono" aria-label="Generated ability code" rows="2" readonly value={output.code}></textarea>
	{#if output.error}<p class="error" role="alert">{output.error}</p>{/if}
	<div class="row">
		<button type="button" class="primary" disabled={!output.code} onclick={() => copy(output.code)}>Copy code</button>
		{#if apply}
			<button type="button" disabled={pending || !!error || !!output.error || output.code === initial}
				onclick={() => apply?.(output.code)}>Apply abilities to form</button>
			{#if pending && !error}<span>Load the edited code before applying.</span>{/if}
		{/if}
		<span class="muted">{rows.length} selected · {output.code.length}/{maxCodeLength} characters</span>
		{#if copied === 'failed'}<span role="status">Select the generated code and copy it manually.</span>
		{:else if copied && copied === output.code}<span role="status">Copied</span>{/if}
	</div>

	{#if rows.length}
		<p class="muted">Boolean abilities are on at any nonzero level. Summon is on only at level 1 or 2; Flee HP threshold uses a positive level as the threshold. Leave trailing parameters blank to omit them. Gaps before a value become zero.</p>
	{/if}
	{#each rows as row (row.id)}
		{@const name = abilityNames[row.id]}
		{@const labels = parameterNames[row.id] ?? []}
		{@const count = Math.max(labels.length, row.params.length)}
		<div class="ability">
			<div class="row">
				<strong class="grow">{row.id} · {name}</strong>
				{#if count < maxParameters}
					<button type="button" onclick={() => setParameter(row, count, '0')}>Add parameter</button>
				{/if}
				<button type="button" aria-label={'Remove ' + name} onclick={() => toggle(row.id)}>Remove</button>
			</div>
			{#if row.id === 7 && isAbilityActive(row) && Number(row.level) > 0}
				<p class="muted">Positive Quadruple Attack sets the Triple Attack flag. A later entry can clear that flag; NPC melee can still triple attack while Quadruple Attack is nonzero.</p>
			{/if}
			<div class="fields">
				{#if row.id === 1}
					<label>Summon level
						<select aria-label="Summon level" value={String(Number(row.level))} onchange={e => row.level = e.currentTarget.value}>
							<option value="0">Off</option>
							<option value="1">Target to NPC</option>
							<option value="2">NPC to target</option>
						</select>
					</label>
				{:else}
					<label>{row.id === 37 ? 'Flee HP threshold (%)' : row.id === 41 ? 'Allow tank (nonzero level)' : 'Level'}
						<input aria-label={name + ' level'} bind:value={row.level} />
					</label>
				{/if}
				{#each Array(count) as _, index}
					{@const label = labels[index] ?? 'parameter ' + (index + 1)}
					<label>{label}
						<input aria-label={name + ' ' + label} value={row.params[index] ?? ''}
							oninput={e => setParameter(row, index, e.currentTarget.value)} />
					</label>
				{/each}
			</div>
			{#if row.id === 37}
				<p class="muted">Hailstone uses the level value as the flee HP threshold. The two stored parameters are shown for code compatibility; this server's flee check does not read them.</p>
			{/if}
			{#if row.id === 41}
				<p class="muted">Hailstone treats any nonzero level as the allow-tank flag. The stored parameter is shown for code compatibility; this server's hate-list check does not read it.</p>
			{/if}
		</div>
	{/each}

	<h3>Choose abilities</h3>
	<input type="search" aria-label="Search abilities" placeholder="Search by name or ID" bind:value={search} />
	{#if !matches.length}<p class="muted">No matching abilities.</p>{/if}
	{#each abilityGroups as group}
		{@const visible = group.ids.filter(id => matches.includes(id))}
		{@const active = group.ids.filter(id => activeIds.has(id)).length}
		{#if visible.length}
			<details open>
			<summary>{group.name} · {active} active</summary>
			<div class="choices">
				{#each visible as id}
					<label><input type="checkbox" checked={rows.some(row => row.id === id)} onchange={() => toggle(id)} />
						{id} · {abilityNames[id]}</label>
				{/each}
			</div>
			</details>
		{/if}
	{/each}
</section>

<style>
	textarea, input[type="search"] { width: 100%; }
	.ability { border-top: 1px solid var(--line); padding: .8rem 0; }
	.fields, .choices { display: grid; gap: .6rem; grid-template-columns: repeat(auto-fit, minmax(min(100%, 14rem), 1fr)); }
	.fields { margin-top: .5rem; align-items: end; }
	.fields label { display: grid; gap: .25rem; }
	.fields input, .fields select { min-width: 0; }
	.choices label { display: flex; gap: .4rem; align-items: center; cursor: pointer; }
	summary { cursor: pointer; font-weight: bold; padding-block: .65rem; }
</style>
