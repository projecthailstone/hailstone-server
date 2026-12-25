<script lang="ts">
	import { onDestroy } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { clientFiles, downloadFile, exportError, type ClientFile } from '../lib/clientFiles';

	const allowed = $derived(can('content.read') && can('changes.publish'));
	let active = $state('');
	let error = $state('');
	let message = $state('');
	let disposed = false;
	onDestroy(() => { disposed = true; });

	async function download(file: ClientFile) {
		if (active || !allowed || disposed) return;
		active = file.name;
		message = error = '';
		try {
			const blob = await api.call<Blob>('GET client-files', { query: { type: file.type } });
			if (disposed || !allowed) return;
			downloadFile(file, blob);
			message = 'Download requested for ' + file.name + '.';
		} catch (e) {
			error = exportError(e);
		} finally {
			active = '';
		}
	}
</script>

<h1>Client files</h1>
{#if allowed}
	<p>Each download reads a snapshot of the published content database. Draft changes are excluded.
		Downloading does not install files or change the game client.</p>
	<p class="muted">Legacy text exports are limited to 64 MiB per file. Embedded delimiters or line breaks can prevent export.</p>
	{#if can('changes.edit')}
		<p>To import a single record, open its existing
			<a href="#/content/spells_new">spell</a> or <a href="#/content/db_str">database string</a>
			and select a local file to review the differences before saving a draft.</p>
	{/if}
	{#if error}<p class="error" role="alert">{error}</p>{/if}
	{#if active}<p role="status">Preparing {active}…</p>
	{:else if message}<p class="notice" role="status">{message}</p>{/if}
	<div class="panel">
		{#each clientFiles as file}
			<div class="row">
				<strong class="grow">{file.label}</strong>
				<button disabled={!!active} onclick={() => download(file)}>Download {file.name}</button>
			</div>
		{/each}
	</div>
{:else}
	<p>Content read and publish permissions are required.</p>
{/if}
