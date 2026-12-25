<script lang="ts">
	import { stringTypes } from '../lib/dbStrings';

	let { value, change, filter = false, disabled = false }: {
		value: string; change: (value: string) => void; filter?: boolean; disabled?: boolean;
	} = $props();
	let custom = $state(false);
	const other = $derived(custom || (!!value && !Object.hasOwn(stringTypes, value)));

	function choose(next: string) {
		custom = next === 'other';
		change(custom ? '' : next);
	}
</script>

<select id={filter ? 'filter-type' : 'f-type'} aria-label="String type" value={other ? 'other' : value} {disabled} onchange={(e) => choose(e.currentTarget.value)}>
	<option value="">{filter ? 'All string types' : 'Choose a string type'}</option>
	{#each Object.entries(stringTypes) as [id, label]}
		<option value={id}>{label} ({id})</option>
	{/each}
	<option value="other">Other type</option>
</select>
{#if other}
	<input aria-label="Custom string type" placeholder="Type number" inputmode="numeric" required {value} {disabled} oninput={(e) => change(e.currentTarget.value)} />
{/if}
