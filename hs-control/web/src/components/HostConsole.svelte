<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import type { ClusterHost, LogCategory } from '../lib/api-types';
	import { errorText } from '../lib/format';
	import { levels } from '../lib/logSettings';

	let { host, disabled }: { host: ClusterHost; disabled: boolean } = $props();
	let categories = $state.raw<LogCategory[]>([]);
	let category = $state('');
	let level = $state('');
	let pending = $state(false);
	let notice = $state('');
	let problem = $state('');
	const selected = $derived(categories.find(c => c.log_category_id === category));
	const zones = $derived(host.zones.map(z => (z.zone || '#' + z.zone_id) + ' @' + z.instance_id).join(', '));
	const manage = $derived(can('logs.read') && can('cluster.manage') && host.connected);

	async function load() {
		if (!manage || pending || categories.length) return;
		pending = true;
		problem = '';
		try {
			const data = await api.call<{ rows: LogCategory[] }>('GET log-settings');
			categories = data.rows;
		} catch (e) {
			problem = errorText(e);
		} finally {
			pending = false;
		}
	}

	async function apply() {
		if (!manage || pending || disabled || !selected || !Object.hasOwn(levels, level)) return;
		const change = selected.log_category_description + ' → ' + levels[level];
		if (!confirm('Change console output for all zones on host ' + host.host + '?\n' + change +
			'\nCurrently hosted zones: ' + (zones || 'none'))) return;
		pending = true;
		problem = notice = '';
		try {
			await api.call('POST hosts/{name}/log_level', {
				params: { name: host.host }, body: { category, level: Number(level) }
			});
			notice = 'Host accepted ' + change + '.';
			level = '';
		} catch (e) {
			problem = errorText(e);
		} finally {
			pending = false;
		}
	}
</script>

{#if manage}
	<details ontoggle={e => { if (e.currentTarget.open) void load(); }}>
		<summary>Temporary console level</summary>
		<p>Applies to every zone in this host process, including new zones. A log settings reload or restart can replace it.</p>
		<p>Current zones · {zones || 'None'}</p>
		<form class="row" onsubmit={e => { e.preventDefault(); void apply(); }}>
			<label>Console category
				<select disabled={pending || !categories.length} bind:value={category}>
					<option value="">Select a category</option>
					{#each categories as c}
						<option value={c.log_category_id}>{c.log_category_description} (#{c.log_category_id})</option>
					{/each}
				</select>
			</label>
			<label>Temporary level
				<select disabled={pending} bind:value={level}>
					<option value="">Select a level</option>
					{#each Object.entries(levels) as [id, label]}<option value={id}>{label}</option>{/each}
				</select>
			</label>
			<button disabled={disabled || pending || !selected || !level}>Apply to host</button>
		</form>
		{#if problem}
			<p class="error" role="alert">{problem}</p>
			{#if !categories.length}<button disabled={pending} onclick={load}>Retry categories</button>{/if}
		{/if}
		{#if notice}<p role="status">{notice}</p>{/if}
	</details>
{/if}
