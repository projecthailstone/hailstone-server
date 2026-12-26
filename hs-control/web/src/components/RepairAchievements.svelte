<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { validReason } from '../lib/definitions';
	import type {
		RepairAchievementCompletedRow,
		RepairAchievementGrantAnswer,
		RepairAchievementGrantRequest,
		RepairAchievementQueuedRow,
		RepairAchievementRewardAnswer,
		RepairAchievementRewardRow,
		RepairAchievementSelectionAnswer,
		RepairAchievementSelectionRow,
		RepairAchievementsList,
	} from '../lib/api-types';

	const UINT32_MAX = 4294967295;

	let { character }: { character: number } = $props();
	const manage = $derived(can('players.manage'));

	let rewards = $state<RepairAchievementRewardRow[]>([]);
	let selections = $state<RepairAchievementSelectionRow[]>([]);
	let queued = $state<RepairAchievementQueuedRow[]>([]);
	let completed = $state<RepairAchievementCompletedRow[]>([]);

	// Grant credit form.
	let grantAchievementId = $state('');
	let grantComponentType = $state('');
	let grantComponentId = $state('');
	let grantAmount = $state('');
	let grantReason = $state('');

	// Shared reason for reward settlement and selection reopen buttons.
	let settleReason = $state('');

	let loading = $state(false);
	let busy = $state(false);
	let message = $state('');
	let error = $state('');
	let loadSeq = 0;

	const disabled = $derived(busy || loading);
	const validChar = $derived(Number.isInteger(character) && character >= 1);

	function parseUint(raw: string, min: number, max: number): number | null {
		const trimmed = raw.trim();
		if (!/^\d+$/.test(trimmed)) return null;
		const n = Number(trimmed);
		if (!Number.isSafeInteger(n) || n < min || n > max) return null;
		return n;
	}

	const anyComponentField = $derived(
		grantComponentType.trim() !== '' || grantComponentId.trim() !== '' || grantAmount.trim() !== '',
	);
	const grantAchievementNum = $derived(parseUint(grantAchievementId, 1, UINT32_MAX));
	const grantComponentTypeNum = $derived(parseUint(grantComponentType, 0, 2));
	const grantComponentIdNum = $derived(parseUint(grantComponentId, 0, UINT32_MAX));
	const grantAmountNum = $derived(parseUint(grantAmount, 1, UINT32_MAX));

	const grantReady = $derived(
		manage &&
		validChar &&
		validReason(grantReason) &&
		grantAchievementNum !== null &&
		(!anyComponentField ||
			(grantComponentTypeNum !== null && grantComponentIdNum !== null && grantAmountNum !== null)),
	);
	const settleReady = $derived(manage && validChar && validReason(settleReason));

	function rewardStatusLabel(status: number): string {
		if (status === 0) return 'Unconfirmed';
		if (status === 1) return 'Delivered';
		if (status === 2) return 'Retry at login';
		return `Status ${status}`;
	}

	function selectionStatusLabel(status: number): string {
		if (status === 0) return 'Pending';
		if (status === 1) return 'Delivered';
		if (status === 2) return 'Retry at login';
		if (status === 3) return 'Ambiguous';
		return `Status ${status}`;
	}

	function queuedStatusLabel(status: number): string {
		if (status === 0) return 'Pending';
		if (status === 1) return 'Blocked';
		if (status === 2) return 'Processing';
		return `Status ${status}`;
	}

	function operationLabel(op: number): string {
		if (op === 0) return 'Advance';
		if (op === 1) return 'Complete';
		return `Op ${op}`;
	}

	function componentTypeLabel(type: number): string {
		if (type === 0) return 'Completion';
		if (type === 1) return 'Required';
		if (type === 2) return 'Optional';
		return `Type ${type}`;
	}

	function formatTime(unix: number): string {
		if (!Number.isFinite(unix) || unix <= 0) return '—';
		return new Date(unix * 1000).toISOString().replace('T', ' ').replace('.000Z', ' UTC');
	}

	async function load(id: number, preserveMessage = false) {
		if (!Number.isInteger(id) || id < 1) return;
		const seq = ++loadSeq;
		loading = true;
		error = '';
		if (!preserveMessage) message = '';
		try {
			const res = await api.call<RepairAchievementsList>('GET repair/achievements', {
				query: { character: id },
			});
			if (seq !== loadSeq) return;
			rewards = res.rewards;
			selections = res.selections;
			queued = res.queued;
			completed = res.completed;
		} catch (e) {
			if (seq !== loadSeq) return;
			error = errorText(e);
		} finally {
			if (seq === loadSeq) loading = false;
		}
	}

	$effect(() => {
		const id = character;
		rewards = [];
		selections = [];
		queued = [];
		completed = [];
		grantAchievementId = '';
		grantComponentType = '';
		grantComponentId = '';
		grantAmount = '';
		grantReason = '';
		settleReason = '';
		message = '';
		error = '';
		if (Number.isInteger(id) && id >= 1) void load(id);
	});

	async function grantCredit() {
		if (!grantReady || disabled || grantAchievementNum === null) return;
		const desc = anyComponentField
			? `advance achievement #${grantAchievementNum} (component ${grantComponentTypeNum}/${grantComponentIdNum} by ${grantAmountNum})`
			: `complete achievement #${grantAchievementNum}`;
		if (!confirm(`Queue credit to ${desc} for offline character #${character}?`)) return;
		busy = true;
		error = message = '';
		try {
			const body: RepairAchievementGrantRequest = {
				character,
				achievement_id: grantAchievementNum,
				reason: grantReason.trim(),
			};
			if (anyComponentField && grantComponentTypeNum !== null && grantComponentIdNum !== null && grantAmountNum !== null) {
				body.component_type = grantComponentTypeNum;
				body.component_id = grantComponentIdNum;
				body.amount = grantAmountNum;
			}
			const answer = await api.call<RepairAchievementGrantAnswer>('POST repair/achievements/grant', { body });
			message = answer.message;
			grantAchievementId = '';
			grantComponentType = '';
			grantComponentId = '';
			grantAmount = '';
			grantReason = '';
		} catch (e) {
			error = errorText(e);
			return;
		} finally {
			busy = false;
		}
		await load(character, true);
	}

	async function settleReward(row: RepairAchievementRewardRow, outcome: 'resend' | 'delivered') {
		if (!settleReady || disabled) return;
		const prompt =
			outcome === 'resend'
				? `Release reward #${row.reward_id} for achievement #${row.achievement_id} on offline character #${character} so the game tries again at next login? Sending again can pay the player twice if the first delivery did arrive.`
				: `Mark reward #${row.reward_id} for achievement #${row.achievement_id} on offline character #${character} as delivered without sending it again?`;
		if (!confirm(prompt)) return;
		busy = true;
		error = message = '';
		try {
			const answer = await api.call<RepairAchievementRewardAnswer>('POST repair/achievements/reward', {
				body: {
					character,
					achievement_id: row.achievement_id,
					reward_id: row.reward_id,
					outcome,
					reason: settleReason.trim(),
				},
			});
			message = answer.message;
			settleReason = '';
		} catch (e) {
			error = errorText(e);
			return;
		} finally {
			busy = false;
		}
		await load(character, true);
	}

	async function reopenSelection(row: RepairAchievementSelectionRow) {
		if (!settleReady || disabled) return;
		if (
			!confirm(
				`Reopen reward selection #${row.reward_set_id} for achievement #${row.achievement_id} on offline character #${character} so the game retries it at next login?`,
			)
		) {
			return;
		}
		busy = true;
		error = message = '';
		try {
			const answer = await api.call<RepairAchievementSelectionAnswer>('POST repair/achievements/selection', {
				body: {
					character,
					achievement_id: row.achievement_id,
					reward_set_id: row.reward_set_id,
					reason: settleReason.trim(),
				},
			});
			message = answer.message;
			settleReason = '';
		} catch (e) {
			error = errorText(e);
			return;
		} finally {
			busy = false;
		}
		await load(character, true);
	}
</script>

{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p role="status">{message}</p>{/if}
<section class="panel">
	<div class="row">
		<h3>Achievement support for character #{character}</h3>
		<button type="button" disabled={disabled || !validChar} onclick={() => void load(character)}>
			Refresh achievements
		</button>
	</div>
	<p>The character must be offline for all changes. Queued credit and released rewards apply when the character next
		logs in.</p>

	{#if !manage}
		<p>Player management permission is required to grant achievement credit or settle rewards.</p>
	{:else}
		<form class="panel" onsubmit={(e) => { e.preventDefault(); void grantCredit(); }}>
			<h4>Grant achievement credit</h4>
			<p class="muted">Leave all three component fields empty to complete the achievement, or fill all three to
				advance a single component.</p>
			<div class="row">
				<label>Achievement ID <input type="text" inputmode="numeric" bind:value={grantAchievementId} disabled={disabled} /></label>
				<label>Component type
					<select bind:value={grantComponentType} disabled={disabled}>
						<option value="">(complete achievement)</option>
						<option value="0">0 — Completion</option>
						<option value="1">1 — Required</option>
						<option value="2">2 — Optional</option>
					</select>
				</label>
				<label>Component ID <input type="text" inputmode="numeric" bind:value={grantComponentId} disabled={disabled} /></label>
				<label>Amount <input type="text" inputmode="numeric" bind:value={grantAmount} disabled={disabled} /></label>
				<label>Reason <input bind:value={grantReason} disabled={disabled} /></label>
				<button disabled={disabled || !grantReady}>Queue credit</button>
			</div>
		</form>

		<div class="row">
			<label>Reason for reward / selection actions <input bind:value={settleReason} disabled={disabled} /></label>
		</div>
	{/if}

	<h4>Unconfirmed and failed rewards ({rewards.length})</h4>
	<div class="results">
		<table>
			<thead>
				<tr>
					<th>Achievement</th>
					<th>Reward ID</th>
					<th>Status</th>
					<th>Attempts</th>
					<th>Last attempt</th>
					<th>Last error</th>
					<th>Actions</th>
				</tr>
			</thead>
			<tbody>
				{#each rewards as row (`${row.achievement_id}:${row.reward_id}`)}
					<tr>
						<td>#{row.achievement_id}{row.name ? ` ${row.name}` : ''}</td>
						<td>{row.reward_id}</td>
						<td>{rewardStatusLabel(row.status)}</td>
						<td>{row.attempt_count}</td>
						<td>{formatTime(row.last_attempt_at)}</td>
						<td>{row.last_error || '—'}</td>
						<td>
							{#if manage && row.status === 0}
								<button type="button" disabled={disabled || !settleReady} onclick={() => void settleReward(row, 'resend')}>
									Send again
								</button>
								<button type="button" disabled={disabled || !settleReady} onclick={() => void settleReward(row, 'delivered')}>
									Mark delivered
								</button>
							{:else}
								—
							{/if}
						</td>
					</tr>
				{:else}
					<tr><td colspan="7">{loading ? 'Loading…' : 'No unconfirmed or failed rewards.'}</td></tr>
				{/each}
			</tbody>
		</table>
	</div>

	<h4>Pending and ambiguous reward selections ({selections.length})</h4>
	<div class="results">
		<table>
			<thead>
				<tr>
					<th>Achievement</th>
					<th>Reward set</th>
					<th>Selected option</th>
					<th>Status</th>
					<th>Attempts</th>
					<th>Last error</th>
					<th>Actions</th>
				</tr>
			</thead>
			<tbody>
				{#each selections as row (`${row.achievement_id}:${row.reward_set_id}`)}
					<tr>
						<td>#{row.achievement_id}{row.name ? ` ${row.name}` : ''}</td>
						<td>{row.reward_set_id}</td>
						<td>{row.selected_option_id}</td>
						<td>{selectionStatusLabel(row.status)}</td>
						<td>{row.attempt_count}</td>
						<td>{row.last_error || '—'}</td>
						<td>
							{#if manage && row.status === 3}
								<button type="button" disabled={disabled || !settleReady} onclick={() => void reopenSelection(row)}>
									Reopen
								</button>
							{:else}
								—
							{/if}
						</td>
					</tr>
				{:else}
					<tr><td colspan="7">{loading ? 'Loading…' : 'No pending or ambiguous reward selections.'}</td></tr>
				{/each}
			</tbody>
		</table>
	</div>

	<h4>Queued updates ({queued.length})</h4>
	<div class="results">
		<table>
			<thead>
				<tr>
					<th>Update ID</th>
					<th>Achievement</th>
					<th>Operation</th>
					<th>Component</th>
					<th>Amount</th>
					<th>Status</th>
					<th>Attempts</th>
					<th>Last error</th>
				</tr>
			</thead>
			<tbody>
				{#each queued as row (row.update_id)}
					<tr>
						<td>{row.update_id}</td>
						<td>#{row.achievement_id}{row.name ? ` ${row.name}` : ''}</td>
						<td>{operationLabel(row.operation)}</td>
						<td>{row.operation === 0 ? `${componentTypeLabel(row.component_type)} #${row.component_id}` : '—'}</td>
						<td>{row.operation === 0 ? row.requested_value : '—'}</td>
						<td>{queuedStatusLabel(row.status)}</td>
						<td>{row.attempt_count}</td>
						<td>{row.last_error || '—'}</td>
					</tr>
				{:else}
					<tr><td colspan="8">{loading ? 'Loading…' : 'No queued achievement updates.'}</td></tr>
				{/each}
			</tbody>
		</table>
	</div>

	<h4>Completed achievements ({completed.length})</h4>
	<div class="results">
		<table>
			<thead>
				<tr>
					<th>Achievement</th>
					<th>Completed at</th>
				</tr>
			</thead>
			<tbody>
				{#each completed as row (row.achievement_id)}
					<tr>
						<td>#{row.achievement_id}{row.name ? ` ${row.name}` : ''}</td>
						<td>{formatTime(row.completed_at)}</td>
					</tr>
				{:else}
					<tr><td colspan="2">{loading ? 'Loading…' : 'No completed achievements.'}</td></tr>
				{/each}
			</tbody>
		</table>
	</div>
</section>

<style>
	.results { overflow-x: auto; }
</style>
