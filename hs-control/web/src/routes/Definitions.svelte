<script lang="ts">
	import { onMount } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import { utf8Bytes } from '../lib/columns';
	import { classes, copyFlag, lastOffset, definitionProblem, genders, newDefinition, titleFields, titlePreview, validReason } from '../lib/definitions';
	import type { Definition, DefinitionKind } from '../lib/api-types';
	import { copyTitle, requirements, setSize, skills, statuses, type TitlePage } from '../lib/titles';
	import type { Usage } from '../lib/flagUsage';
	import FlagReferences from '../components/FlagReferences.svelte';
	import ContentPicker from '../components/ContentPicker.svelte';
	import TitleGrants from '../components/TitleGrants.svelte';

	let { kind }: { kind: DefinitionKind } = $props();
	const titles = $derived(kind === 'titles');
	const label = $derived(titles ? 'title' : 'flag');
	const name = $derived(titles ? 'Titles' : 'Content flags');
	const publish = $derived(can('changes.publish'));
	type Directory = TitlePage & { enabledCount?: number; disabledCount?: number };
	const blank = { enabled: '', category: '', class: '', skill_id: '' };
	let filters = $state({ ...blank });
	let applied = $state({ ...blank });
	let copied = $state<Definition | null>(null);
	let page = $state<Directory>({ rows: [], more: false });
	let search = $state('');
	let query = $state('');
	let offset = $state(0);
	let busy = $state(false);
	let granting = $state(false);
	let message = $state('');
	let error = $state('');
	let reason = $state('');
	let reloadReason = $state('');
	let before = $state<Definition | null>(null);
	let row = $state<Definition | null>(null);
	let usage = $state<Usage | null>(null);
	const referenced = $derived(!titles && before !== null && (!usage || usage.writable === false || usage.rows.some((u) => u.count > 0)));
	const problem = $derived(row ? definitionProblem(kind, row) : '');
	const dirty = $derived(row && (!before || Object.keys(row).some((k) => row?.[k] !== before?.[k])));

	const pending = $derived(search !== query || filters.enabled !== applied.enabled || filters.category !== applied.category ||
		filters.class !== applied.class || filters.skill_id !== applied.skill_id);
	const siblings = $derived(row ? setSize(page.sets, row.title_set, before) : null);

	const copyDefinition = $derived(titles ? copyTitle : copyFlag);
	const last = $derived(lastOffset(page.total ?? 0));
	let tokenStatus = $state('');

	function duplicate() {
		if (!before || dirty) return;
		if (titles && !confirm('Copy title #' + before.id + ' with its eligibility requirements? Its title set will still be shared.')) return;
		copied = before;
		before = null;
		usage = null;
		resetDefinition();
	}

	function resetDefinition() {
		row = before ? { ...before } : copied ? copyDefinition(copied) : newDefinition(kind);
		error = message = reason = tokenStatus = '';
	}

	async function copyToken() {
		const source = row;
		const token = source?.flag_name;
		if (!token || !/^[A-Za-z0-9_-]{1,64}$/.test(token)) return;
		let status = 'Token copied.';
		try {
			await navigator.clipboard.writeText(token);
		} catch {
			status = 'Clipboard unavailable. Copy this token manually: ' + token;
		}
		if (row === source && row?.flag_name === token) tokenStatus = status;
	}

	async function load(q: string, start: number, selection = applied) {
		if (busy) return;
		busy = true;
		error = '';
		try {
			const selected = { ...selection };
			const { enabled, ...titleFilters } = selected;
			page = await api.call<Directory>(titles ? 'GET titles' : 'GET flags',
				{ query: { q, offset: start, ...(titles ? titleFilters : { enabled }) } });
			applied = selected;
			query = q;
			offset = start;
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
		}
	}
	onMount(() => { void load('', 0); });

	async function open(selected: Definition | null) {
		if (busy) return;
		before = selected;
		copied = null;
		tokenStatus = '';
		row = selected ? { ...selected } : newDefinition(kind);
		error = message = reason = '';
		usage = null;
		if (selected && !titles) {
			busy = true;
			try {
				usage = await api.flagUsage(selected.id);
			} catch (e) {
				error = errorText(e);
			} finally {
				busy = false;
			}
		}
	}

	async function write(action: 'save' | 'delete' | 'reload') {
		const why = (action === 'reload' ? reloadReason : reason).trim();
		if (!publish || busy || granting || !validReason(why)) return;
		if (action === 'reload') {
			if (!confirm('Request a reload of ' + name.toLowerCase() + ' across the cluster? Zones do not acknowledge completion.')) return;
		} else {
			if (!row || (action === 'delete' && (!before || referenced || dirty)) || (action === 'save' && problem)) return;
			if (!confirm((action === 'delete' ? 'Delete ' : 'Save ') + label + (before ? ' #' + before.id : '') + ' directly in the database?')) return;
		}
		busy = true;
		error = message = '';
		try {
			if (action === 'reload') {
				message = (await api.changeDefinition(kind, { action, reason: why })).message;
				reloadReason = '';
				return;
			}
			message = (await api.changeDefinition(kind, { action, before, row: action === 'delete' ? before! : row!, reason: why })).message;
			row = before = null;
			reason = '';
		} catch (e) {
			error = errorText(e);
			return;
		} finally {
			busy = false;
		}
		await load(query, action === 'delete' && page.rows.length === 1 ? Math.max(0, offset - 50) : offset);
	}
</script>

<a href="#/content">Content</a>
<h1>{name}</h1>
<p class="notice">Definition changes write directly to the database and are audited. Reload separately to update running zones.</p>
{#if !publish}<p>Read-only. Writing requires changes.publish.</p>{/if}
{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p role="status">{message}</p>{/if}

{#if row}
	<div class="row">
		<h2>{before ? name + ' #' + before.id : 'New ' + label}</h2>
		{#if publish}
			{#if before}<button disabled={busy || granting || !!dirty} onclick={duplicate}>Copy {label}</button>{/if}
			<button disabled={busy || granting} onclick={resetDefinition}>Reset {label}</button>
		{/if}
		{#if !titles}
			<button disabled={busy || !/^[A-Za-z0-9_-]{1,64}$/.test(row.flag_name)} onclick={copyToken}>Copy token</button>
			{#if tokenStatus}<span role="status">{tokenStatus}</span>{/if}
		{/if}
		<button disabled={busy || granting} onclick={() => { if (!dirty || confirm('Discard unsaved edits?')) { row = null; error = ''; } }}>Close editor</button>
	</div>
	<fieldset class="panel" disabled={!publish || busy || granting}>
		<legend>Definition</legend>
		{#if titles}
			{#if copied}<p>Copy of title #{copied.id}. Saving creates a separate definition.</p>{/if}
			<h3>{titlePreview(row)}</h3>
			<p>{requirements(row)}</p>
			<div class="row">
				<label>Prefix <input id="f-prefix" bind:value={row.prefix} /></label>
				<label>Suffix <input id="f-suffix" bind:value={row.suffix} /></label>
			</div>
			<p>Use −1 for unrestricted requirements and 0 for no title set. Skill bounds apply only when a skill is selected.</p>
			<div class="fields">
				{#each Object.entries(titleFields) as [key, title]}
					<div class="field">
						<label for={'f-' + key}>{title}</label>
						{#if key === 'class' || key === 'gender'}
							<select id={'f-' + key} bind:value={row[key]}>
								<option value="-1">Any</option>
								{#each key === 'class' ? classes : genders as choice, i}
									<option value={String(i + (key === 'class' ? 1 : 0))}>{choice}</option>
								{/each}
							</select>
						{:else if key === 'skill_id'}
							<select id="f-skill_id" bind:value={row.skill_id}>
								<option value="-1">None</option>
								{#each skills as skill, i}<option value={String(i)}>{skill} ({i})</option>{/each}
								{#if Number(row.skill_id) > 77}<option value={row.skill_id}>Unknown ({row.skill_id})</option>{/if}
							</select>
						{:else if key === 'status'}
							<input id="f-status" inputmode="numeric" list="title-ranks" bind:value={row.status} />
							<datalist id="title-ranks">
								{#each Object.entries(statuses) as [id, rank]}<option value={id}>{rank}</option>{/each}
							</datalist>
						{:else}
							<input id={'f-' + key} inputmode="numeric" bind:value={row[key]} />
						{/if}
					</div>
				{/each}
			</div>
			{#if publish}
				<div class="row">
					<button onclick={() => { if (row) row.skill_id = row.min_skill_value = row.max_skill_value = '-1'; }}>Clear skill</button>
					<button onclick={() => { if (row) row.min_aa_points = row.max_aa_points = '-1'; }}>Clear AA</button>
					<button onclick={() => { if (row) row.item_id = '-1'; }}>Clear item</button>
					<button onclick={() => { if (row) row.char_id = '-1'; }}>Clear character</button>
					<button onclick={() => { if (row) row.title_set = '0'; }}>Clear set</button>
				</div>
			{/if}
			{#if Number(row.item_id) > 0 && page.items?.[row.item_id]}<p>Required item · {page.items[row.item_id]} (#{row.item_id})</p>{/if}
			{#if can('players.read') && Number(row.char_id) > 0 && page.characters?.[row.char_id]}<p>Character · {page.characters[row.char_id]} (#{row.char_id})</p>{/if}
			{#if page.sets?.length}
				<label for="f-existing-set">Existing title set</label>
				<select id="f-existing-set" value={page.sets.some(s => s.id === row?.title_set) ? row.title_set : ''}
					onchange={e => { if (row && e.currentTarget.value) row.title_set = e.currentTarget.value; }}>
					<option value="">Choose a set</option>
					{#each page.sets as set}
						<option value={set.id}>Set #{set.id} · {set.sample} · {set.count} {set.count === '1' ? 'title' : 'titles'}</option>
					{/each}
				</select>
			{/if}
			{#if siblings !== null}
				<p>{siblings} {siblings === 1 ? 'title' : 'titles'} in this set after saving.</p>
				{#if !before || before.title_set !== row.title_set}<p>Save this title before managing its set grants.</p>{/if}
			{/if}
			{#if before && page.sets?.some(s => s.id === before?.title_set && s.count === '1')}
				<p class="notice">This is the last title in set #{before.title_set}. Remove any grants before moving or deleting it.</p>
			{/if}
		{:else}
			<div class="row">
				<label>Flag name <input id="f-flag_name" oninput={() => tokenStatus = ''} disabled={referenced} maxlength="64" bind:value={row.flag_name} /></label>
				<label><input id="f-enabled" type="checkbox" checked={row.enabled === '1'} onchange={(e) => { if (row) row.enabled = e.currentTarget.checked ? '1' : '0'; }} /> Enabled</label>
			</div>
			{#if copied}<p>Copy of flag #{copied.id}. Choose a new token. Existing references stay with the original.</p>{/if}
			<p>{row.enabled === '1'
				? 'Enabled. Rows requiring this flag may activate. Rows requiring it disabled stay blocked.'
				: 'Disabled. Rows requiring this flag stay blocked. Rows requiring it disabled may activate.'}</p>
			{#if before && before.flag_name !== row.flag_name}
				<p class="notice">Check scripts and external references before renaming this flag.</p>
			{/if}
			<label>Notes <textarea id="f-notes" bind:value={row.notes}></textarea></label>
			{#if referenced}
				<p class="notice">Direct rename or deletion requires a writable flag with no references.</p>
			{/if}
		{/if}
		{#if problem}<p class="error">{problem}</p>{/if}
		{#if publish}
			<div class="row">
				<label>Reason (1–200 bytes) <input id="definition-reason" bind:value={reason} /></label>
				<button class="primary" disabled={!!problem || !dirty || !validReason(reason)} onclick={() => write('save')}>Save {label}</button>
				{#if before}
					<button class="danger" disabled={referenced || !!dirty || !validReason(reason)} onclick={() => write('delete')}>Delete {label}</button>
				{/if}
			</div>
		{/if}
	</fieldset>
	{#if !titles && before && usage}
		<FlagReferences {before} {usage} dirty={!!dirty} bind:busy done={result => {
			message = result;
			row = before = null;
			reason = '';
			void load(query, offset);
		}} />
	{/if}
	{#if titles}
		{#if publish && !busy && !granting}<ContentPicker table="items" pick={(id) => { if (row) row.item_id = id; }} />{/if}
		{#if can('players.read')}
			{@const set = before && row.title_set === before.title_set ? Number(before.title_set) : 0}
			{#key set}
				<TitleGrants {set} bind:granting locked={busy} select={(id) => { if (row) row.char_id = id; }} />
			{/key}
		{/if}
	{/if}
{:else}
	<form class="row panel" onsubmit={(e) => { e.preventDefault(); void load(search, 0, filters); }}>
		{#if titles}
			<label>Title category
				<select bind:value={filters.category}>
					<option value="">All</option><option value="linked">Linked</option>
					<option value="progression">Progression</option><option value="special">Special</option>
				</select>
			</label>
			<label>Filter by class
				<select bind:value={filters.class}>
					<option value="">All classes</option>
					{#each classes as name, i}<option value={String(i + 1)}>{name}</option>{/each}
				</select>
			</label>
			<label>Filter by skill
				<select bind:value={filters.skill_id}>
					<option value="">All skills</option>
					{#each skills as name, i}<option value={String(i)}>{name} ({i})</option>{/each}
				</select>
			</label>
		{:else}
			<label>Flag status
				<select bind:value={filters.enabled}>
					<option value="">All</option><option value="1">Enabled</option><option value="0">Disabled</option>
				</select>
			</label>
		{/if}
		<button type="button" disabled={busy} onclick={() => { filters = { ...blank }; search = ''; void load('', 0, blank); }}>Reset filters</button>
		<input aria-label="Search definitions" placeholder={titles ? 'Title or ID' : 'Name, notes or ID'} bind:value={search} />
		<button disabled={busy || utf8Bytes(search) > 100}>Search</button>
		{#if publish}<button type="button" disabled={busy} onclick={() => open(null)}>New {label}</button>{/if}
	</form>
	{#if titles}
		<p>Linked titles take precedence over progression, then special. Use All to include general titles.</p>
	{:else if page.enabledCount !== undefined && page.disabledCount !== undefined}
		<p>All flags · {page.enabledCount} enabled · {page.disabledCount} disabled</p>
	{/if}
	{#if pending}<p class="notice">Search to apply the changed filters. Results below use the previous search.</p>{/if}
	{#if page.total !== undefined}<p>{page.total} matching {label}{page.total === 1 ? '' : 's'} · Page {1 + offset / 50}</p>{/if}
	<table>
		<thead><tr><th>ID</th>{#if titles}<th>Preview</th><th>Title set</th><th>Requirements</th>{:else}<th>Flag</th><th>Status</th><th>Notes</th>{/if}</tr></thead>
		<tbody>
			{#each page.rows as item (item.id)}
				<tr>
					<td><button class="link" disabled={busy} onclick={() => open(item)}>Open #{item.id}</button></td>
					{#if titles}
						<td>{titlePreview(item)}</td><td>{item.title_set}</td>
						<td>{requirements(item)}
							{#if page.items?.[item.item_id]} · {page.items[item.item_id]}{/if}
							{#if can('players.read') && page.characters?.[item.char_id]} · {page.characters[item.char_id]}{/if}
						</td>
					{:else}
						<td>{item.flag_name}</td><td>{item.enabled === '1' ? 'Enabled' : 'Disabled'}</td><td>{item.notes}</td>
					{/if}
				</tr>
			{:else}
				<tr><td colspan="4">{busy ? 'Loading…' : 'No results.'}</td></tr>
			{/each}
		</tbody>
	</table>
	<div class="row">
		{#if !titles && offset}<button disabled={busy || pending} onclick={() => load(query, 0)}>First</button>{/if}
		{#if offset}<button disabled={busy || pending} onclick={() => load(query, offset - 50)}>Previous</button>{/if}
		{#if page.more}<button disabled={busy || pending} onclick={() => load(query, offset + 50)}>Next</button>{/if}
		{#if !titles && last > offset}<button disabled={busy || pending} onclick={() => load(query, last)}>Last</button>{/if}
	</div>
	{#if publish}
		<div class="panel">
			<p>Reload requests are dispatched without zone acknowledgement.</p>
			<div class="row">
				<label>Reload reason <input id="reload-reason" bind:value={reloadReason} /></label>
				<button disabled={busy || !validReason(reloadReason)} onclick={() => write('reload')}>Reload {name.toLowerCase()}</button>
			</div>
		</div>
	{/if}
{/if}
