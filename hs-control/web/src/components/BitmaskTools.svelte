<script lang="ts">
	import { applyPreset, calculators, hexMask, parseMask, rainOfFearClients, setBits, toggleMask } from '../lib/bitmasks';

	let values = $state(calculators.map(() => '0'));
	let linkSlots = $state(true);

	function change(index: number, bits: number, checked: boolean) {
		const mask = parseMask(values[index]);
		const linked = calculators[index].linked;
		const target = linkSlots ? toggleMask(bits, linked) : bits;
		if (mask !== null) values[index] = String(setBits(mask, target, checked));
	}
</script>

<h2>Bitmask calculators</h2>
<p>Enter an unsigned decimal value or choose flags. The number beside each flag is its mask. Presets replace all known flags and keep unlisted bits.</p>
<div class="row">
	{#each calculators as calc, i}
		<button onclick={() => document.getElementById('mask-' + i)?.focus()}>{calc.name}</button>
	{/each}
</div>
{#each calculators as calc, i (calc.name)}
	{@const mask = parseMask(values[i])}
	{@const unknown = mask === null ? 0 : setBits(mask, calc.known, false)}
	<section class="panel" aria-label={calc.name}>
		<h3><label for={'mask-' + i}>{calc.name}</label></h3>
		<div class="row">
			<input id={'mask-' + i} inputmode="numeric" size="12" bind:value={values[i]} aria-invalid={mask === null} />
			{#if mask !== null}<code>{hexMask(mask)}</code>{/if}
			<button disabled={mask === null} onclick={() => change(i, calc.known, true)}>Select all known</button>
			<button disabled={mask === null} onclick={() => change(i, calc.known, false)}>Clear known</button>
			{#if calc.preset}
				{@const preset = calc.preset}
				<button disabled={mask === null} onclick={() => { if (mask !== null) values[i] = String(applyPreset(mask, calc.known, preset.mask)); }}>{preset.label}</button>
			{/if}
		</div>
		{#if mask === null}
			<p class="error" role="alert">Enter a whole number from 0 to 4294967295 using decimal digits only.</p>
		{:else if unknown}
			<p class="notice">Unlisted bits {unknown} ({hexMask(unknown)}) will be preserved. Enter 0 to clear every bit.</p>
		{/if}
		<p class="muted">{calc.hint}</p>
		{#if calc.linked.length}
			<label><input type="checkbox" bind:checked={linkSlots} /> Link ear, wrist and finger pairs</label>
		{:else if calc.name === 'Client version bitmask'}
			{@const clients = (mask ?? 0) & rainOfFearClients}
			<label>
				<input type="checkbox" disabled={mask === null} checked={clients === rainOfFearClients}
					indeterminate={clients !== 0 && clients !== rainOfFearClients}
					onchange={e => change(i, rainOfFearClients, e.currentTarget.checked)} />
				Rain of Fear (RoF and RoF2)
			</label>
		{/if}
		<div class="bits">
			{#each calc.bits as bit (bit.value)}
				<label>
					<input type="checkbox" aria-label={bit.label} disabled={mask === null}
						checked={mask !== null && (mask & bit.value) !== 0}
						onchange={(event) => change(i, bit.value, event.currentTarget.checked)} />
					{bit.label}
					<code class="muted">{bit.value}</code>
				</label>
			{/each}
		</div>
	</section>
{/each}

<style>
	.bits {
		display: grid;
		grid-template-columns: repeat(auto-fit, minmax(min(100%, 18rem), 1fr));
		gap: .25rem 1.25rem;
	}
	.bits label {
		display: flex;
		align-items: center;
		gap: .5rem;
		padding-block: .3rem;
		cursor: pointer;
	}
	.bits code { margin-left: auto; }
	section { margin-top: 1rem; }
	h3 { margin-top: 0; }
	input { scroll-margin-block: 10rem; }
</style>
