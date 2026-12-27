<script lang="ts">
	import { tick } from 'svelte';
	import { searchNav, isTextEntryTarget, type NavEntry } from '../lib/navSearch';
	import { go } from '../lib/router';

	interface Props { items: NavEntry[] }
	let { items }: Props = $props();

	let open = $state(false);
	let query = $state('');
	let selected = $state(0);
	let triggerEl: HTMLButtonElement | undefined = $state();
	let inputEl: HTMLInputElement | undefined = $state();
	let listEl: HTMLElement | undefined = $state();
	const results = $derived(searchNav(items, query));

	$effect(() => {
		query;
		selected = 0;
	});

	function scrollSelectedIntoView() {
		const el = listEl?.children[selected] as HTMLElement | undefined;
		el?.scrollIntoView({ block: 'nearest' });
	}

	async function openPalette() {
		open = true;
		query = '';
		selected = 0;
		await tick();
		inputEl?.focus();
	}

	function closePalette() {
		open = false;
		query = '';
		selected = 0;
		triggerEl?.focus();
	}

	function navigate(path: string) {
		closePalette();
		go(path);
	}

	function handlePaletteKeydown(e: KeyboardEvent) {
		if (e.key === 'Escape') {
			e.preventDefault();
			closePalette();
		} else if (e.key === 'ArrowDown' && results.length > 0) {
			e.preventDefault();
			selected = (selected + 1) % results.length;
			scrollSelectedIntoView();
		} else if (e.key === 'ArrowUp' && results.length > 0) {
			e.preventDefault();
			selected = (selected - 1 + results.length) % results.length;
			scrollSelectedIntoView();
		} else if (e.key === 'Enter' && results[selected]) {
			e.preventDefault();
			navigate(results[selected].path);
		}
	}

	function handleGlobalKeydown(e: KeyboardEvent) {
		if (!(e.ctrlKey || e.metaKey) || e.key.toLowerCase() !== 'k' || isTextEntryTarget(e.target)) return;
		e.preventDefault();
		if (open) closePalette();
		else void openPalette();
	}

	function handleBackdropClick(e: MouseEvent) {
		if (e.target === e.currentTarget) closePalette();
	}

	$effect(() => {
		window.addEventListener('keydown', handleGlobalKeydown);
		return () => window.removeEventListener('keydown', handleGlobalKeydown);
	});
</script>

<button
	bind:this={triggerEl}
	class="nav-search-trigger"
	type="button"
	aria-label="Navigation search (Ctrl+K or Command+K)"
	aria-keyshortcuts="Control+K Meta+K"
	onclick={() => void openPalette()}
>
	<svg width="16" height="16" viewBox="0 0 16 16" fill="none" aria-hidden="true">
		<path d="M11.5 7a4.5 4.5 0 1 1-9 0 4.5 4.5 0 0 1 9 0Zm-.75 5.31a5.5 5.5 0 1 1 1.06-1.06l2.72 2.72-1.06 1.06-2.72-2.72Z" fill="currentColor" />
	</svg>
	<span>Find a page</span>
	<kbd>Ctrl/⌘K</kbd>
</button>

{#if open}
	<div class="nav-search-backdrop" onclick={handleBackdropClick} role="presentation">
		<div class="nav-search-palette" role="dialog" aria-label="Navigation search" aria-modal="true" tabindex="-1" onkeydown={handlePaletteKeydown}>
			<input
				bind:this={inputEl}
				bind:value={query}
				type="text"
				class="nav-search-input"
				placeholder="Find a page…"
				aria-label="Search navigation"
				role="combobox"
				aria-expanded="true"
				aria-controls="nav-search-listbox"
				aria-activedescendant={results[selected] ? `nav-search-option-${selected}` : undefined}
			/>
			<ul id="nav-search-listbox" bind:this={listEl} class="nav-search-results" role="listbox">
				{#if results.length === 0}
					<li class="nav-search-empty">No results found.</li>
				{:else}
					{#each results as item, i (item.path)}
						<li
							id={`nav-search-option-${i}`}
							role="option"
							aria-selected={i === selected}
							class="nav-search-item"
							class:active={i === selected}
							onclick={() => navigate(item.path)}
							onkeydown={(e) => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); navigate(item.path); } }}
							onmouseenter={() => (selected = i)}
						>
							<span class="nav-search-label">{item.label}</span>
							<span class="nav-search-path">{item.path}</span>
						</li>
					{/each}
				{/if}
			</ul>
		</div>
	</div>
{/if}

<style>
	.nav-search-trigger { display: inline-flex; align-items: center; gap: 0.35rem; padding: 0.5rem 0.7rem; border: 1px solid var(--line); border-radius: 5px; background: var(--inset); color: var(--muted); cursor: pointer; line-height: 1; white-space: nowrap; }
	.nav-search-trigger:focus-visible { outline: 2px solid currentColor; outline-offset: 2px; }
	.nav-search-trigger kbd { font-size: 0.7rem; padding: 0.1rem 0.3rem; border: 1px solid var(--line); border-radius: 3px; }
	.nav-search-backdrop { position: fixed; inset: 0; z-index: 9999; display: flex; justify-content: center; padding: 15vh 1rem 0; background: rgba(0, 0, 0, 0.4); }
	.nav-search-palette { width: min(480px, 90vw); max-height: 60vh; display: flex; flex-direction: column; border: 1px solid var(--line); border-radius: 8px; background: var(--panel); color: var(--text); box-shadow: 0 8px 30px rgba(0, 0, 0, 0.25); overflow: hidden; }
	.nav-search-input { width: 100%; padding: 0.75rem 1rem; border: none; border-bottom: 1px solid var(--line); border-radius: 0; font-size: 1rem; outline: none; background: transparent; color: inherit; }
	.nav-search-results { list-style: none; margin: 0; padding: 0.25rem 0; overflow-y: auto; flex: 1; }
	.nav-search-item { display: flex; justify-content: space-between; align-items: center; gap: 1rem; padding: 0.5rem 1rem; cursor: pointer; }
	.nav-search-item.active, .nav-search-item:hover { background: color-mix(in srgb, var(--accent) 14%, var(--panel)); }
	.nav-search-label { font-weight: 500; }
	.nav-search-path { color: var(--muted); font-size: 0.8rem; }
	.nav-search-empty { padding: 1rem; color: var(--muted); text-align: center; }
</style>
