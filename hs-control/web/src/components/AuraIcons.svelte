<script lang="ts">
	import { onDestroy } from 'svelte';
	import { spellIcons } from '../lib/auraDirectory';
	import { closeIcons, type IconMap } from '../lib/itemIcons';
	let { icon, pick }: { icon: string; pick: (id: string) => void } = $props();
	let icons = $state.raw<IconMap>(new Map());
	let error = $state('');
	let loading = $state(false);
	let filter = $state('');
	let start = $state(0);
	let disposed = false;
	const size = 48;
	const matches = $derived([...icons.keys()].filter(id => id.includes(filter.trim())));
	onDestroy(() => { disposed = true; closeIcons(icons); });

	async function load(input: HTMLInputElement) {
		const files = Array.from(input.files ?? []);
		input.value = '';
		if (!files.length || loading) return;
		loading = true;
		error = '';
		try {
			const loaded = await spellIcons(files, () => disposed);
			if (disposed) { closeIcons(loaded); return; }
			closeIcons(icons);
			icons = loaded;
			filter = '';
			start = 0;
		} catch (cause) {
			error = cause instanceof Error ? cause.message : 'Could not read spell icons.';
		} finally {
			loading = false;
		}
	}

	function draw(canvas: HTMLCanvasElement, first: ImageBitmap) {
		function update(image: ImageBitmap) {
			const ctx = canvas.getContext('2d');
			ctx?.clearRect(0, 0, 48, 48);
			ctx?.drawImage(image, 0, 0, 48, 48);
		}
		update(first);
		return { update };
	}
</script>

<div class="row">
	{#if icons.has(icon)}<canvas width="48" height="48" aria-label={'Selected icon ' + icon} use:draw={icons.get(icon)!}></canvas>{/if}
	<button type="button" onclick={() => pick('-1')}>Use effect spell icon</button>
</div>
<details>
	<summary>Choose spell icon</summary>
	<p>Choose numbered PNGs from your local spell_icons directory. Files stay in this browser until you leave this row.</p>
	<input type="file" multiple accept=".png" aria-label="Spell icon files" disabled={loading} onchange={e => load(e.currentTarget)} />
	{#if error}<p class="error" role="alert">{error}</p>{/if}
	{#if loading}<p role="status">Reading spell icons…</p>{/if}
	{#if icons.size}
		<div class="row">
			<input aria-label="Filter spell icon IDs" inputmode="numeric" bind:value={filter} oninput={() => start = 0} />
			<button type="button" disabled={!start} onclick={() => start -= size}>Previous icons</button>
			<span>{matches.length ? start + 1 : 0}–{Math.min(start + size, matches.length)} of {matches.length}</span>
			<button type="button" disabled={start + size >= matches.length} onclick={() => start += size}>Next icons</button>
		</div>
		<div class="grid-icons">
			{#each matches.slice(start, start + size) as id (id)}
				<button type="button" aria-pressed={icon === id} aria-label={'Use spell icon ' + id} onclick={() => pick(id)}>
					<canvas aria-hidden="true" width="48" height="48" use:draw={icons.get(id)!}></canvas>#{id}
				</button>
			{/each}
		</div>
	{/if}
</details>

<style>
	.grid-icons { display: grid; grid-template-columns: repeat(auto-fill, minmax(5rem, 1fr)); gap: .35rem; }
	.grid-icons button { display: grid; justify-items: center; overflow-wrap: anywhere; }
	.grid-icons button[aria-pressed=true] { outline: 2px solid currentColor; }
</style>
