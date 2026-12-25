<script lang="ts">
	import { onMount } from 'svelte';
	import { api } from '../lib/state.svelte';
	import { errorText } from '../lib/format';

	type Option = { id: string; name: string };
	let { kind, value, disabled, change }: {
		kind: 'race' | 'zone';
		value: string;
		disabled: boolean;
		change: (next: string) => void;
	} = $props();

	let options = $state<Option[]>([]);
	let loading = $state(true);
	let error = $state('');
	let query = $state('');
	const names = $derived(new Map(options.map(({ id, name }) => [id, name])));
	const search = $derived(query.trim().toLowerCase());
	const matches = $derived(options.filter(({ id, name }) =>
		id.includes(search) || name.toLowerCase().includes(search)));

	// The typed value is authoritative. A catalog can be unavailable or incomplete.
	// Only a lone 0 (default from the experience type) means no selection.
	const selected = $derived(value && value !== '0' ? value.split('.').filter(Boolean) : []);
	function withId(id: string) {
		if (!value || value === '0') return id;
		return value + (value.endsWith('.') ? '' : '.') + id;
	}
	function remove(id: string) {
		change(value.split('.').filter(part => part !== id).join('.'));
	}

	async function load() {
		loading = true;
		error = '';
		try {
			const page = await api.call<{ options: Option[] }>('GET evolution-options', { query: { kind } });
			options = page.options;
		} catch (e) {
			error = errorText(e);
		} finally {
			loading = false;
		}
	}

	onMount(() => { void load(); });
</script>

<div class="picker">
	<div class="row" data-testid="evolution-selection">
		{#each selected as id}
			<span class="choice">
				{names.get(id) ?? (loading || error ? 'ID' : 'Unlisted')} (#{id})
				{#if !disabled}
					<button type="button" class="link" aria-label={'Remove ' + kind + ' ' + id} onclick={() => remove(id)}>×</button>
				{/if}
			</span>
		{:else}
			<span class="muted">No {kind}s selected.</span>
		{/each}
	</div>
	{#if loading}
		<span class="muted">Loading {kind}s…</span>
	{:else if error}
		<div class="row">
			<span role="alert" class="error">{error} The IDs above are unchanged.</span>
			<button type="button" onclick={load}>Retry</button>
		</div>
	{:else if !disabled}
		<div class="row">
			<input type="search" aria-label={'Search ' + kind + 's'} placeholder={'Search ' + kind + 's by name or ID'}
				bind:value={query} onkeydown={(event) => { if (event.key === 'Enter') event.preventDefault(); }} />
			<span class="muted">{matches.length} results · {value.length}/200 characters</span>
		</div>
		<div class="options">
			{#each matches as option (option.id)}
				{@const checked = selected.includes(option.id)}
				<label>
					<input type="checkbox" data-testid={kind + '-' + option.id} {checked}
						disabled={!checked && withId(option.id).length > 200}
						onchange={(event) => event.currentTarget.checked ? change(withId(option.id)) : remove(option.id)} />
					{option.name} (#{option.id})
				</label>
			{:else}
				<span class="muted">No matching {kind}s. You can still enter IDs above.</span>
			{/each}
		</div>
	{/if}
</div>

<style>
	.picker { display: grid; gap: .5rem; margin-top: .4rem; }
	.choice { border: 1px solid var(--line); border-radius: .3rem; padding: .15rem .4rem; overflow-wrap: anywhere; }
	.options { max-height: 13rem; overflow: auto; display: grid; grid-template-columns: repeat(auto-fill, minmax(min(100%, 16rem), 1fr)); gap: .35rem; }
	.options label { display: flex; align-items: center; gap: .4rem; cursor: pointer; margin-bottom: 0; }
	.options input[type="checkbox"] { width: auto; }
	.picker input[type="search"] { width: min(100%, 24rem); }
</style>
