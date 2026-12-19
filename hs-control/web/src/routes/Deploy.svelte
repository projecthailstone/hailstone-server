<script lang="ts">
	import { onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { actions, latest, ready, type Action, type Run, type Preview, type Releases } from '../lib/deploy';

	let releases = $state<Releases>({current:null, releases:[]});
	let from = $state('');
	let to = $state('');
	let zones = $state(false);
	let preview = $state<Preview | null>(null);
	let run = $state<Run | null>(null);
	let problem = $state('');
	let busy = $state(false);
	let loading = false;
	let generation = 0;
	const active = $derived(run?.live?.active ?? run?.active ?? false);

	async function refresh() {
		if (loading || busy || !can('deploy.read')) return;
		loading = true;
		const seq = generation;
		try {
			const row = latest((await api.call<{deploys: Run[]}>('GET deploys')).deploys);
			const detail = row ? await api.call<Run>('GET deploys/{id}', {params:{id:row.id}}) : null;
			if (seq === generation) run = detail;
		} catch (e) { problem = errorText(e); }
		finally { loading = false; }
	}

	async function inventory() {
		try {
			releases = await api.call<Releases>('GET releases');
			from = releases.current ?? '';
			to = '';
			preview = null;
		} catch (e) { problem = errorText(e); }
	}

	onMount(() => {
		if (!can('deploy.read')) return;
		void inventory();
		void refresh();
		const timer = setInterval(refresh, 3000);
		return () => clearInterval(timer);
	});

	async function submit(op: 'plan' | 'start' | Action) {
		if (busy || !can('deploy.run')) return;
		if (op === 'start' && (!ready(preview,from,to) || active)) return;
		if (op !== 'plan' && !confirm(op === 'start' ? 'Deploy ' + to + ' from ' + from + '?' : op + ' deployment #' + run?.id + '?')) return;
		busy = true;
		generation++;
		problem = '';
		preview = null;
		try {
			if (op === 'plan' || op === 'start') {
				const result = await api.call<Preview>('POST deploys', {body:{from, sha:to, zones_only:zones, dry_run:op==='plan'}});
				if (op === 'plan') preview = result;
			} else if (run && actions(run,can('deploy.rollback')).includes(op)) {
				await api.call(`POST deploys/{id}/${op}`, {params:{id:run.id}, body:{}});
			}
		} catch (e) { problem = errorText(e); }
		finally { busy = false; void refresh(); }
	}
</script>

<h1>Deploy</h1>
{#if !can('deploy.read')}
	<p>Viewing releases requires deploy.read.</p>
{:else}
	{#if problem}<p class="error" role="alert">{problem}</p>{/if}
	<div class="panel">
		<h2>Release plan</h2>
		<button disabled={busy} onclick={inventory}>Refresh releases</button>
		<fieldset disabled={busy || active || !can('deploy.run')} onchange={() => preview = null}>
			<label>From <select bind:value={from}><option value="">Select running release</option>
				{#each releases.releases.filter(r => r.local && !r.error) as r}<option value={r.release}>{r.release}</option>{/each}
			</select></label>
			<label>To <select bind:value={to}><option value="">Select target release</option>
				{#each releases.releases.filter(r => r.local && !r.error) as r}<option value={r.release}>{r.release}</option>{/each}
			</select></label>
			<label><input type="checkbox" bind:checked={zones} /> Zones only</label>
			<button disabled={!from || !to || from===to} onclick={() => submit('plan')}>Plan and verify</button>
			<button disabled={!ready(preview,from,to)} onclick={() => submit('start')}>Start deployment</button>
		</fieldset>
		{#if preview}
			<p>Plan {preview.plan.verdict} · Staging {preview.stage.ok ? 'passed' : 'failed'}</p>
			<table><thead><tr><th>Check</th><th>Result</th><th>Detail</th></tr></thead><tbody>
			{#each preview.plan.rows as r}<tr><td>{r.check}</td><td>{r.result}</td><td>{r.detail}</td></tr>{/each}
			</tbody></table>
			<details><summary>Full plan and staging results</summary><pre>{JSON.stringify(preview,null,2)}</pre></details>
		{/if}
	</div>
	{#if run}
		<div class="panel">
			<h2>Deployment #{run.id} · {run.live?.state ?? run.state}</h2>
			<p class="mono">{run.from} → {run.to}</p>
			{#if run.live?.message}<p>{run.live.message}</p>{/if}
			{#if can('deploy.run')}
				{#each actions(run,can('deploy.rollback')) as op}
					<button disabled={busy} onclick={() => submit(op)}>{op}</button>
				{/each}
			{/if}
			<table><thead><tr><th>Phase</th><th>Target</th><th>State</th></tr></thead><tbody>
				{#each run.live?.steps ?? run.steps ?? [] as step}
					<tr><td>{step.phase}</td><td>{step.target}</td><td>{step.state}</td></tr>
				{/each}
			</tbody></table>
		</div>
	{:else}<p>No deployments recorded.</p>{/if}
{/if}
<style>
	fieldset { display:flex; flex-wrap:wrap; gap: .75rem; align-items:center; border:0; padding:1rem 0; }
	select { max-width: 100%; }
	pre { overflow:auto; max-height:26rem; }
	.mono { overflow-wrap:anywhere; }
</style>
