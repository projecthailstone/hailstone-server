<script lang="ts">
	import ReleaseNotes from '../components/ReleaseNotes.svelte';
	import { onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import type { SourceBranchRequest, SourceBranchResult, SourceBuildRequest, SourceBuildStarted } from '../lib/api-types';
	import { errorText } from '../lib/format';
	import { actions, latest, ready, type Action, type Run, type Preview, type Releases, type SourceStatus, type SourceBranches } from '../lib/deploy';

	let releases = $state<Releases>({current:null, releases:[]});
	let source = $state<SourceStatus>({configured:false,available:false,detached:false,dirty:false,branch:'',sha:''});
	let sourceBranches = $state<SourceBranches>({configured:false,available:false,detached:false,dirty:false,busy:false,branch:'',branches:[]});
	let selectedSourceBranch = $state('');
	let from = $state('');
	let to = $state('');
	let zones = $state(false);
	let preview = $state<Preview | null>(null);
	let run = $state<Run | null>(null);
	let problem = $state('');
	let sourceProblem = $state('');
	let sourceBranchProblem = $state('');
	let sourceBranchChanging = $state(false);
	let sourceBuildProblem = $state('');
	let sourceBuildStarting = $state(false);
	let sourceBuildJobs = $state(2);
	let sourceBuildClean = $state(false);
	let sourceBuildJobId = $state<number | null>(null);
	let sourceBuildJob = $state<{
		id: number; state: string; finished: boolean; output: string; truncated: boolean;
		result: { sha?: string; awaiting_signing?: boolean; cancelled?: boolean; error?: string } | null;
	} | null>(null);
	let busy = $state(false);
	let loading = false;
	let generation = 0;
	let sourceBuildGeneration = 0;
	const sourceBuildActive = $derived(sourceBuildJob !== null && !sourceBuildJob.finished);
	const sourceBuildJobsValid = $derived(Number.isInteger(sourceBuildJobs) && sourceBuildJobs >= 1 && sourceBuildJobs <= 64);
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
			await refreshSource();
			from = releases.current ?? '';
			to = '';
			preview = null;
		} catch (e) { problem = errorText(e); }
	}

	async function refreshSource() {
		try {
			source = await api.call<SourceStatus>('GET source/status');
			sourceProblem = '';
		} catch (e) {
			sourceProblem = errorText(e);
		}
		try {
			sourceBranches = await api.call<SourceBranches>('GET source/branches');
			selectedSourceBranch = sourceBranches.branch;
			sourceBranchProblem = '';
		} catch (e) {
			sourceBranchProblem = errorText(e);
		}
	}

	async function selectSourceBranch() {
		if (sourceBranchChanging || sourceBranches.busy || sourceBuildStarting || sourceBuildActive ||
			!can('deploy.run') || !source.available || source.dirty || !selectedSourceBranch ||
			selectedSourceBranch === source.branch) return;
		if (!confirm(`Switch the clean source checkout to ${selectedSourceBranch}? HS Control will not fetch, reset, or remove local work.`)) return;
		sourceBranchChanging = true;
		sourceBranchProblem = '';
		try {
			const body: SourceBranchRequest = { branch: selectedSourceBranch };
			await api.call<SourceBranchResult>('POST source/branch', { body });
			await refreshSource();
		} catch (e) {
			await refreshSource();
			sourceBranchProblem = errorText(e);
		}
		finally { sourceBranchChanging = false; }
	}

	onMount(() => {
		if (!can('deploy.read')) return;
		void inventory();
		void refresh();
		const timer = setInterval(refresh, 3000);
		return () => { clearInterval(timer); sourceBuildGeneration++; };
	});

	async function pollSourceBuild(id: number) {
		const seq = ++sourceBuildGeneration;
		while (seq === sourceBuildGeneration) {
			try {
				const job = await api.call<NonNullable<typeof sourceBuildJob>>('GET jobs/{id}', {params:{id}});
				if (seq !== sourceBuildGeneration) return;
				sourceBuildJob = job;
				if (job.finished) return;
			} catch (e) {
				if (seq === sourceBuildGeneration) sourceBuildProblem = errorText(e);
				return;
			}
			await new Promise(resolve => setTimeout(resolve, 1000));
		}
	}

	async function startSourceBuild() {
		if (sourceBuildStarting || sourceBuildActive || sourceBranchChanging || sourceBranches.busy ||
			!can('deploy.run') || !source.available || source.dirty || !source.sha || !sourceBuildJobsValid) return;
		sourceBuildStarting = true;
		sourceBuildProblem = '';
		sourceBuildJob = null;
		try {
			const body: SourceBuildRequest = { sha: source.sha, jobs: sourceBuildJobs, clean: sourceBuildClean };
			const started = await api.call<SourceBuildStarted>('POST source/build', { body });
			sourceBuildJobId = started.job;
			await pollSourceBuild(started.job);
		} catch (e) { sourceBuildProblem = errorText(e); }
		finally { sourceBuildStarting = false; }
	}

	async function cancelSourceBuild() {
		if (!sourceBuildJobId || !sourceBuildActive || !can('deploy.run')) return;
		sourceBuildProblem = '';
		try {
			await api.call('POST jobs/{id}/cancel', {params:{id:sourceBuildJobId}});
			await pollSourceBuild(sourceBuildJobId);
		} catch (e) { sourceBuildProblem = errorText(e); }
	}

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
	<ReleaseNotes inventory={releases} />
	{#if problem}<p class="error" role="alert">{problem}</p>{/if}
	<section class="panel" aria-labelledby="source-status-title">
		<h2 id="source-status-title">Source build checkout</h2>
		{#if sourceProblem}
			<p class="error" role="alert">{sourceProblem}</p>
		{:else if !source.configured}
			<p>No source checkout is configured. Set <code>control.source_dir</code> to enable read-only source status.</p>
		{:else if !source.available}
			<p>The configured checkout is unavailable or has no commit.</p>
		{:else}
			<p>{source.detached ? 'Detached HEAD' : `Branch ${source.branch}`} · {source.sha.slice(0,12)} · {source.dirty ? 'Working tree has changes' : 'Working tree clean'}</p>
			<button disabled={sourceBranchChanging} onclick={refreshSource}>Refresh source status</button>
			{#if can('deploy.run') && sourceBranches.available && sourceBranches.branches.length}
				<div class="row">
					<label>Local branch
						<select bind:value={selectedSourceBranch} disabled={sourceBranchChanging || sourceBranches.busy || source.dirty || sourceBuildActive}>
							{#each sourceBranches.branches as branch (branch)}<option value={branch}>{branch}</option>{/each}
						</select>
					</label>
					<button disabled={sourceBranchChanging || sourceBranches.busy || sourceBuildStarting || sourceBuildActive || source.dirty || !selectedSourceBranch || selectedSourceBranch === source.branch} onclick={selectSourceBranch}>
						{sourceBranchChanging ? 'Switching…' : 'Select local branch'}
					</button>
				</div>
			{/if}
			{#if sourceBranchProblem}<p class="error" role="alert">{sourceBranchProblem}</p>{/if}
			{#if can('deploy.run')}
				<div class="row">
					<label>Parallel jobs
						<input type="number" min="1" max="64" step="1" bind:value={sourceBuildJobs} disabled={sourceBuildStarting || sourceBuildActive} />
					</label>
					<label><input type="checkbox" bind:checked={sourceBuildClean} disabled={sourceBuildStarting || sourceBuildActive} /> Clean build cache</label>
				</div>
				<p>Clean rebuilds without reusing the compiler or vcpkg cache; it never deletes an existing release.</p>
				<button disabled={sourceBuildStarting || sourceBuildActive || sourceBranchChanging || sourceBranches.busy || source.dirty || !source.sha || !sourceBuildJobsValid} onclick={startSourceBuild}>
					{sourceBuildStarting ? 'Starting build…' : 'Build current HEAD'}
				</button>
			{:else}
				<p>Building source requires deploy.run.</p>
			{/if}
		{/if}
		{#if sourceBuildProblem}<p class="error" role="alert">{sourceBuildProblem}</p>{/if}
		{#if sourceBuildJob}
			<div aria-live="polite">
				<h3>Source build #{sourceBuildJob.id} · {sourceBuildJob.state}</h3>
				{#if sourceBuildJob.result?.awaiting_signing}
					<p>Unsigned release build completed for {sourceBuildJob.result.sha}. It requires operator signing before deployment.</p>
				{:else if sourceBuildJob.result?.cancelled}
					<p>Build cancelled. Any partial build files remain for operator review.</p>
				{:else if sourceBuildJob.result?.error}
					<p>{sourceBuildJob.result.error}</p>
				{/if}
				{#if sourceBuildActive && can('deploy.run')}
					<button onclick={cancelSourceBuild}>Cancel source build</button>
				{/if}
				{#if sourceBuildJob.output}<pre>{sourceBuildJob.output}</pre>{/if}
				{#if sourceBuildJob.truncated}<p>Build output was truncated.</p>{/if}
			</div>
		{/if}
	</section>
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
	input[type='number'] { max-width: 6rem; }
	pre { overflow:auto; max-height:26rem; }
	.mono { overflow-wrap:anywhere; }
</style>
