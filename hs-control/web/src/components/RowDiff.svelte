<script lang="ts">
	// One change set row's diff (slice M8): a column table, long text as a line diff (rowdiff.ts).
	import { rowDiff } from '../lib/rowdiff';
	import type { ColumnDesc, RowValues } from '../lib/api-types';

	let {
		op,
		before,
		after,
		columns = undefined,
		all = false,
	}: {
		op: 'insert' | 'update' | 'delete';
		before: RowValues | null;
		after: RowValues | null;
		columns?: ColumnDesc[];
		all?: boolean;
	} = $props();

	const cells = $derived(rowDiff(op, before, after, { all, columns }));
</script>

<table class="rowdiff" data-testid="row-diff">
	<thead><tr><th>Column</th><th>Before</th><th>After</th></tr></thead>
	<tbody>
		{#each cells as c (c.column)}
			<tr class:same={!c.changed}>
				<td class="mono">{c.column}</td>
				{#if c.lines}
					<td colspan="2">
						<table class="diff">
							<tbody>
								{#each c.lines.filter((l) => l.kind !== 'same') as l, i (i)}
									<tr class={l.kind}><td class="num">{l.a ?? ''}</td><td class="num">{l.b ?? ''}</td><td>{l.kind === 'add' ? '+' : '-'} {l.text}</td></tr>
								{/each}
							</tbody>
						</table>
					</td>
				{:else}
					<td class="mono" class:del={c.changed && op !== 'insert'}>{op === 'insert' ? '' : (c.before ?? 'NULL')}</td>
					<td class="mono" class:add={c.changed && op !== 'delete'}>{op === 'delete' ? '' : (c.after ?? 'NULL')}</td>
				{/if}
			</tr>
		{:else}
			<tr><td colspan="3" class="muted">no changed columns</td></tr>
		{/each}
	</tbody>
</table>
