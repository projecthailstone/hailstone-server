<script lang="ts">
	import type { RuleFilters } from '../lib/runtimeRules';
	import { replace } from '../lib/router';

	let { filters, disabled, apply }: {
		filters: RuleFilters;
		disabled: boolean;
		apply: (next: RuleFilters) => void;
	} = $props();

	function change(search: string, different: boolean) {
		apply({ search, different });
		replace('/rules', { search, different: different ? 1 : undefined });
	}
</script>

<label>Rule name or description
	<input type="search" maxlength="200" value={filters.search} {disabled}
		oninput={e => change(e.currentTarget.value, filters.different)} />
</label>
<label>
	<input type="checkbox" checked={filters.different} {disabled}
		onchange={e => change(filters.search, e.currentTarget.checked)} /> Only stored values with different text
</label>
<button type="button" {disabled} onclick={() => change('', false)}>Reset filters</button>
