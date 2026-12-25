<script lang="ts">
	import { onDestroy, tick } from 'svelte';
	import { bytes, when } from '../lib/format';
	import { fileTypes, selectedLogs } from '../lib/logSelection';
	import {
		logInventory, searchLogs, tailLog, filterLog, logExcerpt,
		type LocalLog, type LogCursor, type LogHit
	} from '../lib/localLogs';

	type Picker = { showOpenFilePicker?: (options: { multiple: false }) => Promise<FileSystemFileHandle[]> };
	const picker = window as Window & Picker;
	const limits = 'Choose up to 64 files totaling at most 128 MiB. Supported names include .log, .log.N and .log.YYYYMMDD-HHMMSS (UTC).';
	let logs = $state.raw<LocalLog[]>([]);
	let type = $state('');
	let name = $state('');
	let query = $state('');
	let search = $state.raw<{ hits: LogHit[]; truncated: boolean }>();
	let inventoryError = $state('');
	let searchError = $state('');
	let searching = $state(false);
	let scan: AbortController | undefined;
	const visible = $derived(selectedLogs(logs, type, name));

	let handle = $state.raw<FileSystemFileHandle>();
	let cursor = $state.raw<LogCursor>();
	let title = $state('');
	let filter = $state('');
	let issue = $state('');
	let rotated = $state(false);
	let paused = $state(false);
	let reading = $state(false);
	let choosing = $state(false);
	let timer: ReturnType<typeof setTimeout> | undefined;
	let read: AbortController | undefined;
	let version = 0;
	let copyVersion = 0;
	let copyNote = $state('');
	let fallback = $state('');
	let manual = $state<HTMLTextAreaElement>();
	let viewer = $state<HTMLDivElement>();
	const invalidFilter = $derived(filter.length > 128 || /\p{Cc}/u.test(filter));
	const invalidQuery = $derived(query.length > 128 || /\p{Cc}/u.test(query));
	const lines = $derived(cursor && !invalidFilter ? filterLog(cursor, filter) : []);

	function invalidate() {
		scan?.abort();
		search = undefined;
		searching = false;
		searchError = '';
	}

	function forgetCopy() {
		copyVersion++;
		copyNote = fallback = '';
	}

	function stop() {
		clearTimeout(timer);
		read?.abort();
		reading = false;
	}

	function close() {
		version++;
		stop();
		forgetCopy();
		choosing = paused = rotated = false;
		handle = cursor = undefined;
		title = issue = filter = '';
	}

	function clear() {
		close();
		invalidate();
		logs = [];
		type = name = query = inventoryError = '';
	}
	onDestroy(clear);

	function select(input: HTMLInputElement) {
		const files = input.files;
		if (!files?.length) return;
		clear();
		try {
			if (files.length > 64) throw new Error();
			logs = logInventory(Array.from(files));
		} catch {
			inventoryError = limits;
		} finally {
			input.value = '';
		}
	}

	async function find() {
		invalidate();
		if (!visible.length || !query.trim() || invalidQuery) return;
		const task = scan = new AbortController();
		searching = true;
		try {
			const result = await searchLogs(visible, query, task.signal);
			if (!task.signal.aborted) search = result;
		} catch {
			if (!task.signal.aborted) searchError = 'Cannot search the selected files. Select fresh local text logs.';
		} finally {
			if (!task.signal.aborted) searching = false;
		}
	}

	async function load(file?: File) {
		stop();
		const task = read = new AbortController();
		reading = true;
		issue = '';
		try {
			const fresh = file ?? await handle!.getFile();
			if (task.signal.aborted) return;
			if (!file) title = logInventory([fresh])[0].name;
			const next = await tailLog(fresh, cursor, task.signal);
			if (task.signal.aborted) return;
			const atEnd = !cursor || !viewer || viewer.scrollTop + viewer.clientHeight >= viewer.scrollHeight - 24;
			rotated ||= next.reset;
			cursor = next;
			await tick();
			if (!task.signal.aborted && viewer && atEnd) viewer.scrollTop = viewer.scrollHeight;
		} catch {
			if (task.signal.aborted) return;
			stop();
			paused = !!handle;
			cursor = undefined;
			forgetCopy();
			issue = 'Cannot read this log. Select the file again and check its size, line count and read permission.';
		} finally {
			if (!task.signal.aborted) {
				reading = false;
				if (handle && !paused) timer = setTimeout(() => void load(), 2000);
			}
		}
	}

	function view(log: LocalLog) {
		close();
		title = log.name;
		void load(log.file);
	}

	async function follow() {
		if (!picker.showOpenFilePicker) return;
		const current = version;
		choosing = true;
		try {
			const [next] = await picker.showOpenFilePicker({ multiple: false });
			if (version !== current || !next) return;
			close();
			handle = next;
			void load();
		} catch (error) {
			if (version === current && !(error instanceof DOMException && error.name === 'AbortError'))
				issue = 'The browser could not open this log for reading.';
		} finally {
			if (version === current) choosing = false;
		}
	}

	function togglePause() {
		paused = !paused;
		if (paused) stop();
		else void load();
	}

	async function copy() {
		if (!lines.length || !confirm('Copy this excerpt to your clipboard? Review for private text before sharing.')) return;
		forgetCopy();
		const current = copyVersion;
		const text = logExcerpt(lines);
		try {
			await navigator.clipboard.writeText(text);
			if (current === copyVersion) copyNote = 'Excerpt copied.';
		} catch {
			if (current !== copyVersion) return;
			fallback = text;
			await tick();
			if (current === copyVersion) manual?.select();
		}
	}
</script>

<h1>Local logs</h1>
<p>Open authorized logs on this device. Files and searches stay in this tab. Clear session removes the view and stops reading. It leaves files on disk untouched.</p>
<p class="warn">Some sensitive lines are masked. Private text may remain. Review excerpts before sharing.</p>
<section class="panel" aria-label="Log selection">
	<p>{limits} Each file can have up to 1,000,000 lines. A new selection replaces the session.</p>
	<div class="row">
		<label>Log files <input type="file" multiple onchange={e => select(e.currentTarget)} /></label>
		{#if picker.showOpenFilePicker}
			<button onclick={follow} disabled={choosing}>Follow local log</button>
		{/if}
		<button onclick={clear}>Clear session</button>
	</div>
	{#if picker.showOpenFilePicker}
		<p class="muted">Follow reads one local file every two seconds. If rotation moves the file to another name, select the active file again.</p>
	{:else}
		<p class="muted">This browser cannot follow a local log here. Select files again to refresh the snapshots.</p>
	{/if}
	{#if inventoryError}<p role="alert" class="error">{inventoryError}</p>{/if}
</section>
{#if logs.length}
	<section class="panel" aria-label="Log inventory">
		<div class="row">
			<label>File type <select bind:value={type} onchange={invalidate}>
				<option value="">All ({logs.length})</option>
				{#each fileTypes as [key,label]}
					<option value={key}>{label} ({selectedLogs(logs,key,'').length})</option>
				{/each}
			</select></label>
			<label>File name <input type="search" bind:value={name} oninput={invalidate} autocomplete="off" spellcheck="false" /></label>
			<button onclick={() => { invalidate(); type = name = query = ''; }}>Reset filters</button>
		</div>
		<form class="row" onsubmit={e => { e.preventDefault(); void find(); }}>
			<label>Search log text <input type="search" bind:value={query} oninput={invalidate} autocomplete="off" spellcheck="false" maxlength="128" /></label>
			<button disabled={searching || invalidQuery || !query.trim() || !visible.length}>Search files</button>
			{#if searching}<button type="button" onclick={invalidate}>Cancel search</button>{/if}
		</form>
		{#if invalidQuery}<p class="error">Use up to 128 plain characters without control codes.</p>{/if}
		<p>Search scans {visible.length} matching snapshots, ignoring case.</p>
		<div class="scroll">
			<table aria-label="Selected files">
				<thead><tr><th>File</th><th>Last modified</th><th>Size</th><th>Snapshot</th></tr></thead>
				<tbody>
					{#each visible as log (log.id)}
						<tr><td>{log.name}</td><td>{when(log.modified / 1000)}</td><td>{bytes(log.size)}</td>
							<td><button aria-label={'View ' + log.name} onclick={() => view(log)}>View</button></td></tr>
					{:else}<tr><td colspan="4">No matching files.</td></tr>{/each}
				</tbody>
			</table>
		</div>
		{#if searchError}<p role="alert" class="error">{searchError}</p>{/if}
	</section>
{/if}
{#if search}
	<section class="panel" aria-label="Log matches">
		<h2>Search results</h2>
		<p>{search.hits.length} matching lines</p>
		{#if search.truncated}<p class="warn">Partial results. Search shows up to 100 matches per file and 500 total. Oversized lines may be omitted.</p>{/if}
		<div class="scroll">
			<table aria-label="Search results">
				<thead><tr><th>File</th><th>Line</th><th>Text</th></tr></thead>
				<tbody>
					{#each search.hits as hit}
						<tr><td>{hit.name}</td><td>{hit.line}</td><td><code>{hit.text}</code></td></tr>
					{:else}<tr><td colspan="3">No matches.</td></tr>{/each}
				</tbody>
			</table>
		</div>
	</section>
{/if}
{#if title || handle || issue}
	<section class="panel" aria-label="Log viewer">
		<h2>{title || 'Local log'}</h2>
		<div class="row">
			<label>Filter lines <input type="search" bind:value={filter} oninput={forgetCopy} maxlength="128" autocomplete="off" spellcheck="false" /></label>
			{#if handle}
				<button onclick={togglePause}>{paused ? 'Resume' : 'Pause'}</button>
				<span>{paused ? 'Paused' : 'Following'}</span>
			{/if}
			<button onclick={copy} disabled={!lines.length}>Copy excerpt</button>
			<button onclick={close}>Close log</button>
		</div>
		{#if invalidFilter}<p class="error">Use up to 128 plain characters without control codes.</p>{/if}
		{#if issue}<p role="alert" class="error">{issue}</p>{/if}
		{#if reading && !cursor}<p role="status">Reading log…</p>{/if}
		{#if rotated}<p class="warn">Log replaced or truncated. Line numbering restarted.</p>{/if}
		{#if copyNote}<p role="status">{copyNote}</p>{/if}
		{#if fallback}
			<p>Clipboard unavailable. Copy the selected excerpt with Ctrl+C or ⌘C.</p>
			<textarea bind:this={manual} aria-label="Manual excerpt" value={fallback} readonly spellcheck="false"></textarea>
		{/if}
		{#if cursor}
			<p>{lines.length} lines shown from the latest 1,000. Copy includes up to 64 KiB of filtered lines, starting at the top.</p>
			{#if cursor.truncated}<p class="warn">Excerpt truncated. Earlier or oversized lines may be missing.</p>{/if}
			<div class="scroll" bind:this={viewer}>
				<table aria-label="Log lines">
					<thead><tr><th>Line</th><th>Text</th></tr></thead>
					<tbody>
						{#each lines as line (line.line)}
							<tr><td>{line.line}</td><td><code>{line.text}</code></td></tr>
						{:else}<tr><td colspan="2">No matching lines.</td></tr>{/each}
					</tbody>
				</table>
			</div>
		{/if}
	</section>
{/if}

<style>
	.scroll { overflow: auto; max-height: 50vh; }
	code { white-space: pre-wrap; overflow-wrap: anywhere; }
	td { overflow-wrap: anywhere; vertical-align: top; }
	textarea { width: 100%; }
</style>
