<script lang="ts">
	import { onDestroy, onMount } from 'svelte';
	import { parseHash, replace } from '../lib/router';
	import { eventFilter, eventHandler, exampleTerm, globalScope, questMatches, questPage, type QuestEntry } from '../lib/questApi';
	import LocalQuestExamples from './LocalQuestExamples.svelte';
	import QuestRepository from './QuestRepository.svelte';
	import QuestExamples from './QuestExamples.svelte';

	import { parseQuestSource, readQuestSource } from '../lib/questSource';

	let { entries: bundled }: { entries: readonly QuestEntry[] } = $props();
	let localEntries = $state.raw<readonly QuestEntry[] | undefined>();
	const entries = $derived(localEntries ?? bundled);
	let sourceName = $state('');
	let fileError = $state(false);
	let fileTicket = 0;

	onDestroy(() => { fileTicket++; });

	function applySource(next: readonly QuestEntry[] | undefined, name: string) {
		localEntries = next;
		sourceName = name;
		fileError = false;
		search = ''; kind = ''; scope = ''; entity = ''; callback = '';
		showPage(1);
	}

	async function loadSource(event: Event & { currentTarget: HTMLInputElement }) {
		const input = event.currentTarget;
		const file = input.files?.[0];
		input.value = '';
		if (!file) return;
		const ticket = ++fileTicket;
		fileError = false;
		let result: QuestEntry[];
		try {
			result = await readQuestSource(file);
		} catch {
			if (ticket === fileTicket) fileError = true;
			return;
		}
		// Outside the try, so a UI error is not reported as a file read error.
		if (ticket === fileTicket) applySource(result, file.name.replace(/[\p{Cc}\p{Cf}]/gu, ''));
	}

	function useBundled() {
		fileTicket++;
		applySource(undefined, '');
	}

	let search = $state('');
	let kind = $state('');
	let scope = $state('');
	let entity = $state('');
	let callback = $state('');
	let requested = $state(1);
	let selected = $state.raw<QuestEntry | undefined>();
	let panel = $state<HTMLElement>();
	let notice = $state('');
	let copyVersion = 0;
	const scopes = $derived([...new Set(entries.map(entry => entry.scope || globalScope))].sort((a, b) => a.localeCompare(b)));
	const entities = $derived([...new Set(entries.flatMap(entry => entry.events?.map(row => row.entity) ?? []))].sort());
	const callbacks = $derived(entries.filter(row => row.kind === 'event').map(row => row.name).sort());
	const matches = $derived(questMatches(entries, search, kind, scope, entity, callback));
	const page = $derived(questPage(matches, requested));

	function restore() {
		const route = parseHash(location.hash);
		if (route.name !== 'quest-api') return;
		const query = route.query;
		search = query.q?.slice(0, 150) ?? '';
		({ entity, callback } = eventFilter(query, entities, callbacks));
		const group = query.scope || query.type || query.constant;
		scope = scopes.includes(group) ? group : '';
		kind = entity || callback ? 'event' : query.constant ? 'constant'
			: entries.some(row => row.kind === query.kind) ? query.kind : '';
		requested = /^\d{1,6}$/.test(query.page) ? Number(query.page) : 1;
		selected = page.rows.find(row => row.signature === query.h);
		notice = '';
		copyVersion++;
	}
	onMount(() => {
		restore();
		window.addEventListener('hashchange', restore);
		return () => window.removeEventListener('hashchange', restore);
	});

	function showPage(number: number, detail?: QuestEntry) {
		requested = number;
		selected = detail;
		notice = '';
		copyVersion++;
		replace('/quest-api', { q: search, kind, scope, entity, event: callback,
			page: page.current > 1 ? page.current : undefined, h: detail?.signature });
	}

	function filterEvents() {
		if (entity || callback) {
			kind = 'event';
			scope = '';
		}
		showPage(1);
	}

	async function copy(text: string, label: string, code: HTMLElement) {
		const version = ++copyVersion;
		notice = '';
		try {
			await navigator.clipboard.writeText(text);
			if (version === copyVersion) notice = 'Copied ' + label + '.';
		} catch {
			if (version !== copyVersion) return;
			window.getSelection()?.selectAllChildren(code);
			notice = 'Clipboard unavailable. Copy the selected text with Ctrl+C or ⌘C.';
		}
	}

	import { loadScripts, type LocalScript } from '../lib/localExamples';

	let localScripts = $state.raw<LocalScript[] | undefined>();
	let luaStatus = $state('');
	let luaController: AbortController | undefined;

	function luaCancel(): void {
		luaController?.abort();
		luaController = undefined;
	}

	async function luaSelect(luaEvent: Event & { currentTarget: HTMLInputElement }): Promise<void> {
		const luaInput = luaEvent.currentTarget;
		const luaSelected = Array.from(luaInput.files ?? []);
		luaInput.value = '';
		if (luaSelected.length === 0) return;

		luaCancel();
		const luaFiles = luaSelected.filter((luaFile) => luaFile.name.toLowerCase().endsWith('.lua'));
		if (luaFiles.length === 0) {
			luaStatus = 'No .lua files were selected. The previous source is unchanged.';
			return;
		}
		const luaRequest = new AbortController();
		luaController = luaRequest;
		luaStatus = 'Loading local scripts…';

		try {
			const luaLoaded = await loadScripts(luaFiles, luaRequest.signal);
			if (luaRequest.signal.aborted) return;
			localScripts = luaLoaded;
			luaStatus = '';
		} catch {
			if (luaRequest.signal.aborted) return;
			luaStatus = 'Could not load the selection. The previous source is unchanged.';
		}
	}

	function luaUsePublished(): void {
		luaCancel();
		localScripts = undefined;
		luaStatus = '';
	}

	onDestroy(luaCancel);


	function beginDefinitions(): (items: unknown[], label: string) => Promise<boolean> {
		const ticket = ++fileTicket;
		return async (items: unknown[], label: string): Promise<boolean> => {
			if (ticket !== fileTicket) return false;
			const parsed = parseQuestSource(JSON.stringify(items));
			if (ticket !== fileTicket) return false;
			applySource(parsed, label);
			return true;
		};
	}

	function beginExamples(): (items: unknown[], label: string) => Promise<boolean> {
		luaCancel();
		const controller = new AbortController();
		luaController = controller;
		const signal = controller.signal;

		return async (items: unknown[], label: string): Promise<boolean> => {
			if (signal.aborted) return false;
			const files = items.map((item) => {
				if (
					typeof item !== 'object' || item === null ||
					!('path' in item) || typeof item.path !== 'string' ||
					!('body' in item) || typeof item.body !== 'string'
				) throw new Error('Invalid script row');
				return new File([item.body], item.path);
			});
			try {
				const scripts = await loadScripts(files, signal);
				if (signal.aborted) return false;
				localScripts = scripts;
				luaStatus = label;
				return true;
			} catch (error: unknown) {
				if (signal.aborted) return false;
				throw error;
			}
		};
	}
</script>

<svelte:window onkeydown={e => { if (selected && e.key === 'Escape') showPage(page.current); }} />

<section aria-label="Lua API browser">
	<div class="panel">
		<div>
			<QuestRepository kind="definitions" begin={beginDefinitions} />
			<label for="quest-source-file">Load local quest definitions (JSON)</label>
			<input
				id="quest-source-file"
				type="file"
				accept=".json,application/json"
				aria-describedby="quest-source-help"
				onchange={loadSource}
			/>
			<p id="quest-source-help">
				Load trusted files only, 4 MiB maximum. Select the example source separately.
			</p>
			<p role="status">Source: {sourceName || 'Bundled definitions'}</p>
			{#if fileError}
				<p role="alert">Could not load that file. The previous source is still in use.</p>
			{/if}
			<button type="button" onclick={useBundled}>Use bundled definitions</button>
		</div>
		<section aria-label="Quest script source">
			<p>
				Local scripts are read-only and are not uploaded. Select up to 2 MiB per file,
				64 MiB total, 20,000 files. In published mode, your search term is sent to
				the server when you search.
			</p>

			<QuestRepository kind="examples" begin={beginExamples} />
			<label for="local-lua-files">Lua script files</label>
			<input id="local-lua-files" type="file" multiple accept=".lua" onchange={luaSelect} />

			<label for="local-lua-directory">Lua script folder</label>
			<input id="local-lua-directory" type="file" webkitdirectory onchange={luaSelect} />

			<p>
				{#if localScripts === undefined}
					Source: published quests.
				{:else}
					Source: local. Lua files: {localScripts.length}.
				{/if}
			</p>
			<p role="status">{luaStatus}</p>

			<button type="button" onclick={luaUsePublished}>Use published quests</button>
		</section>
		<div class="row">
			<label>API search
				<input type="search" value={search} maxlength="150" placeholder="Name, type or event field"
					oninput={e => { search = e.currentTarget.value; showPage(1); }} />
			</label>
			<label>API kind
				<select value={kind} onchange={e => { kind = e.currentTarget.value; if (kind !== 'event') callback = entity = ''; showPage(1); }}>
					<option value="">All kinds</option>
					<option value="method">Method</option>
					<option value="function">Function</option>
					<option value="event">Event</option>
					<option value="constant">Constant</option>
					<option value="property">Property</option>
					<option value="rule">Rule</option>
				</select>
			</label>
			<label>API scope
				<select value={scope} onchange={e => { scope = e.currentTarget.value; showPage(1); }}>
					<option value="">All scopes</option>
					{#each scopes as name}
						<option value={name}>{name === globalScope ? 'Global' : name}</option>
					{/each}
				</select>
			</label>
			<label>Event entity
				<select value={entity} onchange={e => { entity = e.currentTarget.value; filterEvents(); }}>
					<option value="">All entities</option>
					{#each entities as name}<option>{name}</option>{/each}
				</select>
			</label>
			<label>Event callback
				<select value={callback} onchange={e => { callback = e.currentTarget.value; filterEvents(); }}>
					<option value="">All callbacks</option>
					{#each callbacks as name}<option>{name}</option>{/each}
				</select>
			</label>
			<button onclick={() => { search = kind = scope = entity = callback = ''; showPage(1); }}>Reset filters</button>
		</div>
		<div class="row">
			<span class="grow">{matches.length} of {entries.length} entries</span>
			<button disabled={page.current === 1} onclick={() => showPage(page.current - 1)}>Previous</button>
			Page {page.current} of {page.total}
			<button disabled={page.current === page.total} onclick={() => showPage(page.current + 1)}>Next</button>
		</div>
	</div>
	{#if selected}
		{#key selected}
			<section class="panel" aria-label="Lua entry" bind:this={panel}>
				<div class="row">
					<h2 class="grow">{selected.name}</h2>
					<button onclick={() => showPage(page.current)}>Close entry</button>
				</div>
				<code>{selected.signature}</code>
				{#if selected.returnType}<p>Returns · {selected.returnType}</p>{/if}
				{#if selected.kind === 'event'}
					<h3>Event handlers</h3>
					{#each selected.events?.filter(row => !entity || row.entity === entity) ?? [] as info}
						{@const handler = eventHandler(selected.name, info)}
						<section aria-label={info.entity + ' handler'}>
							<h4>{info.entity} · {info.event}</h4>
							{#if info.event === 'EVENT_TRADE' && info.entity === 'NPC'}
								<p>Check the four hand-in slots first. Fields item5 through item8 can repeat those items.</p>
							{:else if info.event === 'EVENT_TRADE' && info.entity === 'Bot'}
								<p>A cursor trade supplies only item1. A trade window can supply up to eight items.</p>
							{/if}
							<pre>{handler}</pre>
							<button onclick={e => copy(handler, info.entity + ' handler', e.currentTarget.previousElementSibling as HTMLElement)}>Copy handler</button>
						</section>
					{:else}
						<p>No exported field list available for this callback.</p>
					{/each}
				{/if}
				{#if localScripts}
					{#key localScripts}
						<LocalQuestExamples scripts={localScripts} term={exampleTerm(selected)} />
					{/key}
				{:else}
					<QuestExamples term={exampleTerm(selected)} />
				{/if}
			</section>
		{/key}
	{/if}
	<div class="results">
		<table>
			<thead><tr><th>Kind</th><th>Scope</th><th>Name</th><th>Lua signature</th><th>Returns</th><th>Action</th></tr></thead>
			<tbody>
				{#each page.rows as entry}
					<tr class:chosen={entry === selected}>
						<td>{entry.kind}</td>
						<td>{entry.scope || 'Global'}</td>
						<td class="mono">{entry.name}</td>
						<td><code>{entry.signature}</code></td>
						<td>{entry.returnType || '—'}</td>
						<td>
							<button onclick={(e) => copy(entry.signature, 'the signature for ' + entry.name, e.currentTarget.closest('tr')!.querySelector('code')!)}>Copy signature</button>
							<button aria-pressed={entry === selected} onclick={() => {
								showPage(page.current, entry);
								requestAnimationFrame(() => panel?.scrollIntoView({ block: 'nearest' }));
							}}>Inspect entry</button>
						</td>
					</tr>
				{:else}
					<tr><td colspan="6">No matching API entries. Try changing the search or filters.</td></tr>
				{/each}
			</tbody>
		</table>
	</div>
	{#if notice}<p class="notice" role="status">{notice}</p>{/if}
</section>

<style>
	.results { overflow-x: auto; }
	code, pre { white-space: pre-wrap; overflow-wrap: anywhere; }
	td.mono { overflow-wrap: anywhere; }
	td button { white-space: nowrap; }
	.chosen { outline: 2px solid var(--accent); outline-offset: -2px; }
	.notice { position: sticky; bottom: .5rem; }
</style>
