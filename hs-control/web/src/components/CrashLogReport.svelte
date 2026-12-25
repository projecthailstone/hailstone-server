<script lang="ts">
	import { onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';

	let { id }: { id: string } = $props();
	let loading = $state(true);
	let available = $state(false);
	let text = $state('');
	let truncated = $state(false);
	let node = $state('');
	let error = $state('');
	let disposed = false;

	onMount(() => {
		void load();
		return () => { disposed = true; };
	});

	async function load() {
		if (!can('logs.read') || !can('cluster.read')) {
			loading = false;
			error = 'Requires logs.read and cluster.read.';
			return;
		}
		loading = true;
		error = '';
		try {
			const result = await api.call<{ available: boolean; text?: string; truncated?: boolean; node?: string }>('GET crashes', {
				query: { report: id },
			});
			if (disposed) return;
			available = result.available;
			text = result.text ?? '';
			truncated = result.truncated ?? false;
			node = result.node ?? '';
		} catch (e) {
			if (!disposed) error = errorText(e);
		} finally {
			if (!disposed) loading = false;
		}
	}
</script>

<section class="panel" aria-label="Local crash report">
	<h3>Local crash report</h3>
	<p>Reports can contain private server paths. This view is limited to 1 MiB and is available only to operators with log and cluster read access.</p>
	{#if loading}<p role="status">Loading local report…</p>
	{:else if error}<p class="error" role="alert">{error}</p>
	{:else if available}
		{#if truncated}<p class="notice">Report truncated at 1 MiB.</p>{/if}
		{#if text.length}<pre>{text}</pre>{:else}<p>Report file is empty.</p>{/if}
	{:else}<p>No retained local crash report is available for this event.{#if node} It was recorded by node {node}; a report kept on another machine cannot be read from here.{/if}</p>{/if}
</section>

<style>
	pre { max-height: 50vh; overflow: auto; overflow-wrap: anywhere; white-space: pre-wrap; }
</style>
