<script lang="ts">
	import { activityLabel, journalState, taskTypes, timerHint, validateSequence, type TaskModel } from '../lib/tasks';
	import { coins } from '../lib/merchants';
	let { model }: { model: TaskModel } = $props();
	const row = $derived(model.row);
	let completed = $state<string[]>([]);
	const progress = $derived(journalState(model.activities, completed));
	const valid = $derived.by(() => {
		try { validateSequence(model); return true; }
		catch { return false; }
	});
</script>

<section class="panel" aria-label="Quest journal preview">
	<h3>{taskTypes[row.type ?? ''] ?? 'Task'} · {row.title || 'Untitled'}</h3>
	<p>{timerHint(row.duration) || 'No time limit'} · Request {timerHint(row.request_timer_seconds) || 'none'} · Replay {timerHint(row.replay_timer_seconds) || 'none'}</p>
	<p class="description">{row.description}</p>
	{#if valid}
		<table>
			<thead><tr><th>Step</th><th>Objective</th><th>Zones</th><th>Preview state</th></tr></thead>
			<tbody>
				{#each model.activities as a}
					<tr>
						<td>{a.step}</td>
						<td>{activityLabel(a)}</td>
						<td>{a.zones || 'Any'}</td>
						<td>
							{#if completed.includes(a.activityid!)}Done
							{:else if progress.active.includes(a.activityid!) && !progress.complete}
								<button onclick={() => completed = [...completed, a.activityid!]}>Complete #{a.activityid} locally</button>
							{:else}Hidden{/if}
						</td>
					</tr>
				{/each}
			</tbody>
		</table>
		<p>
			{#if progress.complete}All required objectives complete.
			{:else if !progress.active.length}No active objectives. Check step order and prerequisites.{/if}
			<button onclick={() => completed = []} disabled={!completed.length}>Reset progression</button>
		</p>
	{:else}
		<p>Check activity IDs, prerequisites and locks before simulating progression.</p>
	{/if}
	<p class="description">{row.reward_text}</p>
	{#if Number(row.cash_reward)}<p>{coins(row.cash_reward)}</p>{/if}
	{#if row.reward_id_list && row.reward_method === '0'}<p>Reward items · {row.reward_id_list}</p>{/if}
	<p class="muted">Local simulation of steps and dependencies only. Editing the form resets this preview.</p>
</section>

<style>
	.description { white-space: pre-wrap; overflow-wrap: anywhere; }
</style>
