<script lang="ts">
	import CurrencyHolders from '../components/CurrencyHolders.svelte';
	import AaRankChain from '../components/AaRankChain.svelte';
	import CurrencyReplacement from '../components/CurrencyReplacement.svelte';
	import ClientImport from '../components/ClientImport.svelte';
	import StringType from '../components/StringType.svelte';
	import { stringTypes, stringKeyValid, stringPreview, inspectStringKey } from '../lib/dbStrings';
	import EvolutionBrowser from '../components/EvolutionBrowser.svelte';
	import EvolutionChain from '../components/EvolutionChain.svelte';
	import EvolutionOptions from '../components/EvolutionOptions.svelte';
	import { evolutionTable, evolutionTypes, experienceTypes, evolutionHint, stageGoal } from '../lib/evolving';
	import AuraPreview from '../components/AuraPreview.svelte';
	import { auraChoices, auraHints, auraReferences } from '../lib/auras';
	import BotSpellPreview from '../components/BotSpellPreview.svelte';
	import RecipeEntries from '../components/RecipeEntries.svelte';
	import ContentPicker from '../components/ContentPicker.svelte';
	import SpawnZonePicker from '../components/SpawnZonePicker.svelte';
	import { botLists, botTypes, comparisons, suggestBotSpellType } from '../lib/botSpells';
	import { entryDefaults, skills } from '../lib/recipes';
	import EmoteGroups from '../components/EmoteGroups.svelte';
	import NpcCombat from '../components/NpcCombat.svelte';
	import NpcAssignments from '../components/NpcAssignments.svelte';
	import NpcAppearance from '../components/NpcAppearance.svelte';
	import NpcLoot from '../components/NpcLoot.svelte';
	import { classBits, merchantDefaults, merchantProblems, restrictions } from '../lib/merchants';
	import { invalidLootRow, lootDefaults, lootTables } from '../lib/loot';
	import { taskTables } from '../lib/tasks';
	import { playerTables, templateTables } from '../lib/factions';
	import { choices, suggestedEmoteIds, type EmoteIds } from '../lib/emotes';
	import { npcSpellTypes, suggestNpcSpellType } from '../lib/npcSpells';
	// One content row (slice M8): the row form grouped by the descriptor, checked as you type, saved into the current
	// draft as one change set row; references as links, and the rows that refer to this one.
	import { onDestroy, onMount } from 'svelte';
	import { api, app, can, contentTables, setDraft } from '../lib/state.svelte';
	import { ApiError, ConflictError } from '../lib/api';
	import { go, href } from '../lib/router';
	import { errorText, keyText } from '../lib/format';
	import { describe, isLongText, utf8Bytes } from '../lib/columns';
	import { putIntoDraft } from '../lib/drafts';
	import { rebaseRow } from '../lib/rowdiff';
	import {
		buffNote,
		buildPut,
		changedColumns,
		copyAsNew,
		defaultsOf,
		deletePut,
		fieldProblems,
		groupColumns,
		keyOf,
		keyParam,
		liveText,
		parseKeyParam,
		refLink,
		refOf,
		staleBase,
		valuesOf,
		type Mode,
	} from '../lib/rowform';
	import { layouts } from '../lib/layouts';
	import { hasFlag, toggleFlag } from '../lib/layouts/widgets';
	import SpellSlots from '../components/SpellSlots.svelte';
	import ItemPreview from '../components/ItemPreview.svelte';
	import type { ChangeSet, ChangeSetRow, ColumnDesc, ContentRow, Problem, RowRefs, RowValues, TableDesc } from '../lib/api-types';

	let { table, query }: { table: string; query: Record<string, string> } = $props();

	let tables = $state<TableDesc[]>([]);
	let t = $state<TableDesc | null>(null);
	let mode = $state<Mode>('update');
	let stored = $state<ContentRow | null>(null);
	let refs = $state<RowRefs | null>(null);
	let draftSet = $state<ChangeSet | null>(null);
	let draftRow = $state<ChangeSetRow | null>(null);
	let values = $state<RowValues>({});
	let original = $state<RowValues | null>(null);
	let baseHash = $state<string | null>(null);
	let error = $state('');
	let message = $state('');
	let warnings = $state<Problem[]>([]);
	let serverProblems = $state<Record<string, string>>({});
	let clashes = $state<string[]>([]);
	let busy = $state(false);
	let conflict = $state(false);

	const legacySlot = $derived(table === 'merchantlist' && stored && (!stored.editable || Object.keys(merchantProblems(stored.row)).length > 0));
	const legacyLoot = $derived(lootTables.includes(table) && stored && (!stored.editable || invalidLootRow(table, stored.row)));
	const editable = $derived(!!t && t.editable && can('changes.edit') && !legacySlot && !legacyLoot);
	const deleted = $derived(draftRow?.op === 'delete');
	const problems = $derived(t ? { ...fieldProblems(t, values, mode), ...serverProblems } : {});
	const changed = $derived(t ? changedColumns(t, original, values) : []);
	const groups = $derived(t ? groupColumns(t) : []);
	const rowKey = $derived(t ? (mode === 'insert' ? keyOf(t, values) : original ? keyOf(t, original) : null) : null);

	function sameKey(a: RowValues, b: RowValues) {
		const ka = Object.keys(a);
		return ka.length === Object.keys(b).length && ka.every((k) => (a[k] ?? null) === (b[k] ?? null));
	}

	let loading = $state(true);
	let loadedFor: number | null = null; // the draft the page was read with

	async function load() {
		if (table === 'npc_spells_entries' || table === 'bot_spells_entries') {
			suggestionRequest++;
			suggesting = false;
			suggestionNotice = '';
		}
		loading = true;
		loadedFor = app.draft;
		error = '';
		conflict = false;
		serverProblems = {};
		try {
			tables = await contentTables();
			t = tables.find((x) => x.name === table) ?? null;
			if (!t) throw new Error(`${table} is not a content table`);
			stored = null;
			refs = null;
			draftRow = null;
			draftSet = null;
			if (query.new) {
				mode = 'insert';
				const like = parseKeyParam(t, query.like);
				values = like ? copyAsNew(t, (await api.contentRow(t.name, like)).row) : defaultsOf(t);
				if (table === 'db_str') {
					values.type = like?.type ?? query.type ?? '';
					values.value ??= '';
				}
				if (!like && table === evolutionTable) {
					values = { ...values, item_evo_id: query.item_evo_id ?? '', item_evolve_level: query.item_evolve_level || '1',
						type: query.type || '1', sub_type: query.sub_type ?? '0', item_id: '', required_amount: query.required_amount ?? '0' };
					if (query.stage && /^[1-9]\d*$/.test(query.stage) && Number(query.stage) <= 4294967295) values.id = query.stage;
				}
				if (!like && table === 'auras') {
					values = { ...values, distance: '60', duration: '5400', cast_time: '0', icon: '-1', spell_id: '', npc_type: '',
						aura_type: query.aura_type || '1', spawn_type: '0', movement: '0' };
				}
				if (!like && table === 'bot_spells_entries') {
					values = { ...values, npc_spells_id: query.npc_spells_id ?? '', type: query.type ?? '0', minlevel: '1', maxlevel: '255',
						manacost:'-1', recast_delay:'-1', priority:'1', min_hp:'0', max_hp:'0', resist_adjust:'0', bucket_comparison:'0' };
					if (query.entry && /^[1-9]\d*$/.test(query.entry) && Number(query.entry) <= 4294967295) values.id = query.entry;
				}
				if (!like && table === 'npc_spells_entries') {
					values = { ...values, npc_spells_id: query.npc_spells_id ?? '', spellid: '', type: '1', minlevel: '0',
						maxlevel: '255', manacost: '-1', recast_delay: '-1', priority: '1', min_hp: '0', max_hp: '0' };
				}
				if (!like && table === 'npc_spells') values.parent_list = '0';
				if (!like && table === 'merchantlist') values = merchantDefaults(values, query);
				if (!like && lootTables.includes(table)) values = lootDefaults(table, values, query);
				if (!like && table === 'spawnentry') {
					values = { ...values, spawngroupID: query.spawngroupID ?? '', npcID: query.npcID ?? '', chance: '100' };
				}
				if (!like && table === 'spawn2') {
					values = { ...values, spawngroupID: query.spawngroupID ?? '', zone: query.zone ?? '', respawntime: '1200' };
				}
				if (!like && table === 'npc_emotes') {
					values = { ...values, event_: '1', type: '0', emoteid: query.emoteid ?? '' };
				}
				if (!like && table === 'tradeskill_recipe_entries' && query.recipe_id) {
					values = { ...values, ...entryDefaults(query.recipe_id, query.role) };
				}
				if (!like && table === 'tradeskill_recipe' && query.tradeskill) values.tradeskill = query.tradeskill;
				original = null;
				baseHash = null;
				return;
			}
			const key = parseKeyParam(t, query.key);
			if (!key) throw new Error(`the address names no ${t.name} key (${t.key.join(', ')})`);
			try {
				stored = await api.contentRow(t.name, key);
			} catch (e) {
				if (!(e instanceof ApiError && e.status === 404)) throw e;
			}
			if (stored && !t.document) refs = await api.contentRefs(t.name, stored.key).catch(() => null);
			if (loadedFor) {
				draftSet = await api.changeset(loadedFor);
				draftRow = draftSet.rows?.find((r) => r.table === t!.name && sameKey(r.key, stored?.key ?? key)) ?? null;
			}
			mode = 'update';
			if (draftRow && draftRow.op !== 'delete' && draftRow.after) {
				values = valuesOf(t, draftRow.after);
				baseHash = draftRow.base_hash;
			} else if (stored) {
				values = valuesOf(t, stored.row);
				baseHash = draftRow ? draftRow.base_hash : stored.base_hash;
			} else {
				throw new Error(`no ${t.name} ${keyText(key)}`);
			}
			original = { ...values };
		} catch (e) {
			t = null;
			error = errorText(e);
		} finally {
			loading = false;
		}
	}

	onMount(load);

	// another draft chosen in the header: read the row again against it (a put of this page reloads by itself)
	$effect(() => {
		if (!loading && app.draft !== loadedFor && !busy && mode === 'update') void load();
	});

	let choosingChain = $state(false);
	let suggesting = $state(false);
	let suggestionNotice = $state('');
	let suggestionRequest = 0;
	onDestroy(() => { suggestionRequest++; });

	async function suggestType() {
		const column = t?.columns.find(c => c.name === 'type' && c.writable && c.hashed);
		const bot = table === 'bot_spells_entries';
		const field = bot ? 'spell_id' : 'spellid';
		const id = values[field];
		const draft = app.draft;
		if (!column || inputDisabled(column) || busy || suggesting || !id || problems[field]) return;
		const ticket = ++suggestionRequest;
		suggesting = true;
		suggestionNotice = '';
		try {
			const spell = await api.contentRow('spells_new', { id });
			if (ticket !== suggestionRequest || busy || draft !== app.draft || values[field] !== id || inputDisabled(column)) return;
			if (Number(spell.key.id) !== Number(id)) throw new Error('Spell selection changed. Try again.');
			const type = bot ? suggestBotSpellType(spell.row) : suggestNpcSpellType(spell.row);
			if (type) setValue(column, type, true);
			suggestionNotice = type ? 'Suggested ' + (bot ? botTypes[type] : npcSpellTypes[type]) + '. Review before saving.' : 'No clear match. Choose the type manually.';
		} catch (e) {
			if (ticket === suggestionRequest) suggestionNotice = errorText(e);
		} finally {
			if (ticket === suggestionRequest) suggesting = false;
		}
	}

	async function suggestEmoteIds() {
		if (suggesting || busy || !editable || !t || mode !== 'insert' || table !== 'npc_emotes' || (values.id && values.emoteid)) return;
		const ticket = ++suggestionRequest;
		const draft = app.draft;
		suggesting = true;
		suggestionNotice = '';
		try {
			const result = await api.call<EmoteIds>('GET emote-ids');
			if (ticket !== suggestionRequest || busy || !editable || draft !== app.draft) return;
			const { fill, notice } = suggestedEmoteIds(values, result);
			for (const [key, value] of Object.entries(fill)) {
				const column = t.columns.find(c => c.name === key && c.writable && c.hashed);
				if (column) setValue(column, value, true);
			}
			suggestionNotice = notice;
		} catch (e) {
			if (ticket === suggestionRequest && draft === app.draft) suggestionNotice = errorText(e);
		} finally {
			if (ticket === suggestionRequest) suggesting = false;
		}
	}

	const stringContext = $derived(table === 'db_str' ? { q:query.q, type:query.type, page:query.page } : {});
	const back = $derived(href('/content/' + table,stringContext));
	function leaveString(event:MouseEvent) {
		if (table !== 'db_str' || event.ctrlKey || event.metaKey || event.shiftKey || event.altKey) return;
		const dirty = mode === 'insert' ? !!values.value : changed.length > 0;
		if (busy || (dirty && !confirm('Discard unsaved string changes?'))) event.preventDefault();
	}
	let stringTaken = $state(false);
	const stringBlocked = $derived(table === 'db_str' && mode === 'insert' && (suggesting || stringTaken));

	async function stringId(suggest:boolean) {
		const type = values.type;
		const id = values.id;
		const column = t?.columns.find(c => c.name === 'id');
		if (suggesting || busy || !editable || !column || !type || !stringKeyValid(type) || mode !== 'insert') return;
		if (!suggest && (!id || !stringKeyValid(id))) return;
		const ticket = ++suggestionRequest;
		const draft = app.draft;
		const current = () => ticket === suggestionRequest && app.draft === draft && type === values.type && id === values.id && !busy && mode === 'insert';
		suggesting = true;
		suggestionNotice = '';
		try {
			if (suggest) {
				const result = await api.call<{type:string;id:string}>('GET next-string-id',{ query:{type} });
				if (!current()) return;
				if (result.type !== type || !stringKeyValid(result.id)) throw new Error('No string ID suggestion available.');
				setValue(column,result.id);
			} else {
				const status = await inspectStringKey(api,type,id!,draft && can('changes.read') ? draft : null);
				if (!current()) return;
				stringTaken = status !== 'available';
				suggestionNotice = 'ID ' + id + (status === 'draft' ? ' is already in draft #' + draft + ' for this type.'
					: stringTaken ? ' already exists for this type.' : ' is available for this type.');
				return !stringTaken;
			}
		} catch (e) {
			if (current()) suggestionNotice = errorText(e);
		} finally {
			if (ticket === suggestionRequest) suggesting = false;
		}
	}

	function setValue(c: ColumnDesc, v: string | null, suggested = false) {
		if (table === 'db_str' && (c.name === 'type' || c.name === 'id')) {
			stringTaken = false;
			suggestionRequest++;
			suggesting = false;
			suggestionNotice = '';
		}
		if (!suggested && ((table === 'npc_emotes' && (c.name === 'id' || c.name === 'emoteid')) ||
			(table === 'bot_spells_entries' && (c.name === 'type' || c.name === 'spell_id')) ||
			(table === 'npc_spells_entries' && (c.name === 'type' || c.name === 'spellid')))) {
			suggestionRequest++;
			suggesting = false;
			suggestionNotice = '';
		}
		values = { ...values, [c.name]: v };
		if (serverProblems[c.name]) {
			const { [c.name]: _, ...rest } = serverProblems;
			serverProblems = rest;
		}
	}

	// The 422 answer's problems ("npc_types.hp: 'x' is not a whole number") by column.
	function byColumn(details: unknown): Record<string, string> {
		const out: Record<string, string> = {};
		if (!Array.isArray(details)) return out;
		for (const p of details as Problem[]) {
			const m = /^[A-Za-z0-9_]+\.([A-Za-z0-9_]+): (.*)$/.exec(p?.message ?? '');
			if (m) out[m[1]] = m[2];
		}
		return out;
	}

	async function put(build: () => ReturnType<typeof buildPut>, done: string) {
		if (!t) return;
		const b = build();
		if (!b.ok) {
			error = b.error;
			return;
		}
		busy = true;
		error = '';
		message = '';
		warnings = [];
		try {
			const r = await putIntoDraft(api, app.draft, b.put, `edit ${t.name} ${keyText(b.put.key)}`, setDraft);
			warnings = r.answer.warnings ?? [];
			message = `${done} change set #${r.id}${r.created ? ' (a new draft)' : ''}.`;
			if (mode === 'insert') {
				go(`/content/${t.name}/row`, { key: keyParam(r.answer.key ?? b.put.key), ...stringContext });
				return;
			}
			await load();
		} catch (e) {
			if (e instanceof ConflictError && !draftRow && staleBase(mode, e.code, e.message)) {
				conflict = true;
				error = `${e.message}. Someone published a newer version of this row after you opened it: "Rebase my edits" reads it and keeps the columns you changed.`;
			} else {
				error = errorText(e);
				if (e instanceof ApiError) serverProblems = byColumn(e.details);
			}
		} finally {
			busy = false;
		}
	}

	async function save() {
		if (busy || stringBlocked) return;
		if (table === 'db_str' && mode === 'insert') {
			const before = values;
			if (!await stringId(false) || values !== before) return;
		}
		await put(() => buildPut(t!, mode, values, { original, baseHash }), 'Saved to');
	}
	const remove = () => {
		if (!t || !original) return;
		const question = table === 'auras'
			? `Delete aura #${original.type} (${original.name}) in the draft? The linked spells and NPC template will remain.`
			: `Delete ${t.name} ${keyText(keyOf(t, original))} in the draft?`;
		if (!confirm(question)) return;
		void put(() => ({ ok: true, put: deletePut(t!, keyOf(t!, original!), baseHash) }), 'Deletion added to');
	};

	async function unset() {
		if (!draftSet || !draftRow) return;
		busy = true;
		try {
			await api.deleteRow(draftSet.id, draftRow.table, draftRow.key);
			message = `Taken out of change set #${draftSet.id}.`;
			await load();
		} catch (e) {
			error = errorText(e);
		} finally {
			busy = false;
		}
	}

	// take theirs, reapply mine: the row as it is now, with the columns this form changed
	async function rebase() {
		if (!t || !original) return;
		try {
			const theirs = await api.contentRow(t.name, keyOf(t, original));
			const merged = rebaseRow(original, values, valuesOf(t, theirs.row));
			values = merged.row;
			original = valuesOf(t, theirs.row);
			baseHash = theirs.base_hash;
			stored = theirs;
			clashes = merged.clashes.map((c) => c.column);
			conflict = false;
			error = '';
			message = merged.clashes.length
				? `Rebased: ${merged.clashes.length} column(s) were changed by both (kept yours, marked below). Save again.`
				: 'Rebased on the newer row: save again.';
		} catch (e) {
			error = errorText(e);
		}
	}

	function link(c: ColumnDesc): string {
		if (!t) return '';
		const r = refOf(t, c.name);
		const l = r ? refLink(r, values[c.name], tables) : null;
		if (!l) return '';
		return 'key' in l ? href(`/content/${l.table}/row`, { key: keyParam(l.key) }) : href(`/content/${l.table}`, l.filters);
	}

	function inputDisabled(c: ColumnDesc, readOnly?: boolean) {
		return !editable || !!readOnly || deleted || (mode === 'update' && !!t?.key.includes(c.name));
	}
</script>

<p>
	<a href="#/content">Content</a> / <a href={back} onclick={leaveString}>{table}</a> /
	{#if mode === 'insert'}new row{:else if rowKey}<span class="mono">{keyText(rowKey)}</span>{/if}
</p>
{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p class="notice">{message}</p>{/if}
{#each warnings as w, i (i)}<p class="warn">{w.message}</p>{/each}

{#if loading}
	<p role="status">Loading row…</p>
{:else if t}
	<h1>
		<span class="mono">{t.name}</span>
		{#if mode === 'insert'}: new row{:else if table !== 'npc_emotes' && table !== 'db_str' && t.label && values[t.label]}: {values[t.label]}{/if}
	</h1>
	<p class="muted">{liveText(t)}</p>
	{#if table === 'db_str'}
		{@const byteLimit = Math.min(60000, t.columns.find(c => c.name === 'value')?.octet_length || 60000)}
		<section class="panel" aria-label="String preview">
			<h2>{values.type ? stringTypes[values.type] ?? 'Custom type ' + values.type : 'String preview'} · #{values.id || '—'}</h2>
			{#if mode === 'insert' && editable}
				<button type="button" disabled={busy || suggesting || !stringKeyValid(values.type ?? '')}
					onclick={() => stringId(true)}>Suggest ID</button>
				<button type="button" disabled={busy || suggesting || !stringKeyValid(values.type ?? '') || !stringKeyValid(values.id ?? '')}
					onclick={() => stringId(false)}>Check ID</button>
				<a href={back} onclick={leaveString}>Cancel</a>
				{#if suggestionNotice}<p role="status" class:warn={stringTaken}>{suggestionNotice}</p>{/if}
				<span class="muted">First free positive ID for this published type. Drafts do not reserve IDs.</span>
			{/if}
			<pre class="preview db-text">{stringPreview(values.value)}</pre>
			{#if stringPreview(values.value) !== (values.value ?? '')}
				<p class="muted">The preview displays &lt;br&gt; tags as line breaks. The editor preserves the original text.</p>
			{/if}
			<p class="muted">{utf8Bytes(values.value ?? '')} of {byteLimit} UTF-8 bytes. An ID can be shared by different string types.</p>
			{#if values.value?.includes('\n')}
				<p class="notice">Line breaks are supported in the content feed. Legacy text export and import cannot preserve them reliably.</p>
			{/if}
		</section>
	{/if}
	{#if table === 'npc_emotes'}
		<p class="notice">Each line has a unique id. Every NPC sharing the emoteid uses this group.
			The game picks one line at random for each matching event. Check the group before moving or deleting a line.</p>
		<p>Use <code>$mname</code> for the NPC and <code>$name</code> for the target.
			Text uses {utf8Bytes(values.text ?? '')} of 514 bytes.</p>
		{#if mode === 'insert' && editable}
			<button type="button" disabled={busy || suggesting || !!(values.id && values.emoteid)} onclick={suggestEmoteIds}>Suggest IDs</button>
			<span class="muted">Optional. Fill blank IDs with one above each published maximum. Suggestions do not reserve IDs or include drafts.</span>
			{#if suggestionNotice}<p role="status" class="notice">{suggestionNotice}</p>{/if}
		{/if}
	{/if}
	{#if table === 'npc_emotes' || table === 'npc_types'}
		<EmoteGroups before={original} after={values} />
	{/if}
	{#if table === 'npc_types'}
		<div class="row">
			{#if values.id && mode === 'update'}
				<a href={href('/spawn-editor', { npc: values.id })}>Inspect spawn groups</a>
			{/if}
			{#if Number(values.emoteid) > 0}
				<a href={href('/content/npc_emotes', { emoteid: values.emoteid })}>Emote lines</a>
			{/if}
			{#if values.loottable_id && Number(values.loottable_id) > 0}
				<a href={href('/content/loottable/row', { key: keyParam({ id: values.loottable_id }) })}>Loot table</a>
				<a href={href('/content/loottable_entries', { loottable_id: values.loottable_id })}>Loot entries</a>
				<a href={href('/loot', { id: values.loottable_id })}>Loot editor</a>
			{/if}
			{#if Number(values.merchant_id) > 0}
				<a href={href('/content/merchantlist', { merchantid: values.merchant_id })}>Merchant inventory</a>
				<a href={href('/merchants', { id: values.merchant_id })}>Merchant lists</a>
			{/if}
			{#if Number(values.npc_faction_id) > 0}
				<a href={href('/content/npc_faction_entries', { npc_faction_id: values.npc_faction_id })}>Faction entries</a>
				<a href={href('/factions', { mode: 'npc', id: values.npc_faction_id })}>Faction editor</a>
			{/if}
			{#if values.alt_currency_id && Number(values.alt_currency_id) > 0}
				<a href={href('/content/alternate_currency/row', { key: keyParam({ id: values.alt_currency_id }) })}>Alternate currency</a>
			{/if}
		</div>
		<fieldset class="panel" disabled={busy}>
			<legend>NPC tools</legend>
			<NpcAssignments {values} {t} {inputDisabled} {setValue} />
			<NpcCombat {values} {t} {editable} {inputDisabled} {setValue} />
			<NpcAppearance {values} {t} {editable} {inputDisabled} {setValue} />
		</fieldset>
		{#if values.id && mode === 'update'}
			<NpcLoot id={values.id} />
		{/if}
	{:else if ['spawnentry', 'spawn2', 'spawngroup'].includes(table)}
		{@const groupId = table === 'spawngroup' ? values.id : values.spawngroupID}
		<div class="row">
			<a href={href('/spawn-editor', { group: groupId })}>Spawn editor</a>
			{#if table === 'spawngroup' && groupId && editable && mode === 'update' && !deleted && !changed.length}
				<a href={href('/content/spawnentry/row', { new: 1, spawngroupID: groupId })}>Add entry</a>
				<a href={href('/content/spawn2/row', { new: 1, spawngroupID: groupId })}>Add point</a>
			{/if}
		</div>
		{#if table === 'spawnentry'}
			<p>Chance is a relative weight among eligible entries. Times and conditions can change eligibility.</p>
			{@const npcColumn = t.columns.find(c => c.name === 'npcID')}
			{#if npcColumn && !inputDisabled(npcColumn)}
				<ContentPicker table="npc_types" pick={id => setValue(npcColumn, id)} />
			{/if}
		{:else if table === 'spawn2'}
			<p>Use the zone short name. Respawn time and variance are in seconds. Check version and coordinates before saving.</p>
			{@const zone = t.columns.find(c => c.name === 'zone' && c.writable && c.hashed)}
			{@const version = t.columns.find(c => c.name === 'version' && c.writable && c.hashed)}
			{#if zone && version && !inputDisabled(zone) && !inputDisabled(version) && !busy}
				{#key [values.zone, values.version].join('|')}
					<SpawnZonePicker scope="Point" pick={choice => {
						setValue(zone, choice.short.toLowerCase());
						setValue(version, choice.version);
					}} />
				{/key}
			{/if}
		{:else}
			<p>Save the group first. Add entries and spawn points to the same draft before review.</p>
		{/if}
	{/if}
	{#if table === 'npc_spells' || table === 'npc_spells_entries' || (table === 'npc_types' && Number(values.npc_spells_id) > 0)}
		{@const listId = table === 'npc_spells' ? values.id : values.npc_spells_id}
		<div class="row">
			<a href={href('/npc-spell-lists', { id: Number(listId) > 0 ? listId : undefined })}>NPC spell lists</a>
			{#if table === 'npc_spells' && editable && mode === 'update' && !deleted && !changed.length}
				<a href={href('/content/npc_spells_entries/row', { new: 1, npc_spells_id: listId })}>Add NPC spell entry</a>
			{/if}
		</div>
	{/if}
	{#if ['tradeskill_recipe','tradeskill_recipe_entries'].includes(table)}
		<p><a href={href('/tradeskills', { id: table === 'tradeskill_recipe' ? values.id : values.recipe_id })}>Tradeskill editor</a></p>
	{/if}
	{#if taskTables.includes(table)}
		<p><a href={href('/tasks', { id: table === 'tasks' ? values.id : values.taskid })}>Task editor</a></p>
	{/if}
	{#if playerTables.includes(table) || templateTables.includes(table)}
		{@const id = table === 'faction_list_mod' ? values.faction_id : table === 'faction_base_data' ? values.client_faction_id : table === 'npc_faction_entries' ? values.npc_faction_id : values.id}
		<p><a href={href('/factions', { mode: playerTables.includes(table) ? 'player' : 'npc', id })}>Faction editor</a></p>
	{/if}
	{#if lootTables.includes(table)}
		{@const tableId = table === 'loottable' ? values.id : values.loottable_id}
		{@const dropId = table === 'lootdrop' ? values.id : values.lootdrop_id}
		<p><a href={href('/loot', tableId ? { id: tableId } : { drop: dropId })}>Loot editor</a></p>
		{#if legacyLoot}
			<p class="notice">This published loot row is read-only. Check for a missing linked record or invalid stored values.</p>
		{/if}
		{#if table === 'loottable' && mode === 'insert'}
			<p>Suggested IDs use published rows and are not reserved.</p>
		{:else if table === 'lootdrop_entries'}
			{@const itemColumn = t.columns.find(c => c.name === 'item_id')}
			<p>Use 0–32767 charges. Chance may be a weight above 100. A maximum level of zero removes the upper bound.
				Editing this drop affects all linked tables.</p>
			{#if itemColumn && !inputDisabled(itemColumn) && !busy}
				<ContentPicker table="items" label="Loot item" pick={id => setValue(itemColumn, id)} />
			{/if}
		{:else if table === 'loottable_entries' && Number(values.mindrop) > Number(values.droplimit)}
			<p class="notice">The zone raises the drop limit to the minimum.</p>
		{/if}
	{/if}
	{#if table === 'merchantlist'}
		{@const itemColumn = t.columns.find(c => c.name === 'item')}
		{@const classes = t.columns.find(c => c.name === 'classes_required')}
		<p><a href={href('/merchants', { id: mode === 'update' ? values.merchantid : undefined })}>Merchant lists</a></p>
		{#if mode === 'insert'}
			<p>Creating the first slot defines a merchant list. Suggested IDs and slots use published rows and are not reserved.
				Assign the merchant ID to an NPC separately.</p>
		{/if}
		<p>{restrictions(values)}</p>
		{#if legacySlot}<p class="notice">This legacy slot is read-only.</p>{/if}
		{#if values.probability === '0' || values.classes_required === '0'}
			<p class="notice">A zero probability or class mask hides this item.</p>
		{/if}
		{#if itemColumn && !inputDisabled(itemColumn) && !busy}
			<ContentPicker table="items" label="Merchant item" pick={id => setValue(itemColumn, id)} />
		{/if}
		{#if classes && !inputDisabled(classes)}
			<fieldset class="panel row" disabled={busy || !!problems.classes_required}>
				<legend>Eligible classes</legend>
				{#each classBits as bit}
					<label><input type="checkbox" checked={!!(Number(values.classes_required) & bit.value)}
						onchange={() => setValue(classes, String(Number(values.classes_required) ^ bit.value))} /> {bit.label}</label>
				{/each}
			</fieldset>
		{/if}
	{/if}
	{#if table === 'items' && tables.some(x => x.name === evolutionTable && x.loaded)}
		{@const evo = t.columns.find(c => c.name === 'evoid' && c.hashed && c.writable)}
		<a href={href('/evolving-items',{evoId:Number(values.evoid) > 0 ? values.evoid : undefined})}>Evolving items</a>
		{#if evo && !inputDisabled(evo)}
			<button type="button" disabled={busy} aria-expanded={choosingChain} onclick={() => choosingChain = !choosingChain}>Find evolution chain</button>
			{#if choosingChain && !busy}
				<p>This sets only the evolution ID. Verify the evolving flag, level and maximum before saving.</p>
				<EvolutionBrowser pick={id => { setValue(evo,id); choosingChain = false; }} />
			{/if}
		{/if}
	{/if}
	{#if table === evolutionTable}
		<a href={href('/evolving-items',{evoId:values.item_evo_id})}>Evolving items</a>
		{#if mode === 'insert' && query.stage}<p>Suggested IDs are unreserved. Save linked item changes in the same draft.</p>{/if}
		<p>Current goal · {stageGoal(values)}</p>
		{#if values.type === '1' && values.sub_type === '0'}<p class="muted">All EXP uses the group experience percentage for every kill.</p>{/if}
		{@const itemColumn = t.columns.find((c) => c.name === 'item_id')}
		{#if itemColumn && !inputDisabled(itemColumn)}
			<ContentPicker table="items" pick={(id) => setValue(itemColumn, id)} />
		{/if}
		{#if values.item_evo_id && !problems.item_evo_id}
			<EvolutionChain chain={values.item_evo_id} draft={draftSet} editable={editable && !deleted && mode === 'update' && !changed.length} />
		{/if}
	{:else if table === 'items' && values.evoid && Number(values.evoid) > 0 && tables.some((x) => x.name === evolutionTable && x.loaded)}
		<EvolutionChain chain={values.evoid} item={values} draft={draftSet} editable={can('changes.edit') && tables.some(x => x.name === evolutionTable && x.editable) && !deleted && !changed.length} />
	{:else if table === 'auras'}
		{@const icon = t.columns.find(c => c.name === 'icon')}
		<AuraPreview row={values} pick={icon && !inputDisabled(icon) ? id => setValue(icon, id) : undefined} />
		<div class="row">
			{#each auraReferences as ref}
				{@const column = t.columns.find((c) => c.name === ref.field)}
				{#if column && !inputDisabled(column)}
					<ContentPicker table={ref.table} label={ref.label} pick={(id) => setValue(column, id)} />
				{/if}
			{/each}
		</div>
	{:else if table === 'npc_spells_entries'}
		<p>Levels are inclusive. Maximum HP 0 has no upper bound. Mana −1 uses spell cost and −2 casts instantly for free.
			Recast −1 uses spell timing, 0–9999 overrides it in seconds. Resist adjustment 0 uses the spell value.</p>
		{#if Number(values.type) > 16384}<p class="notice">The NPC casting switch has no handler for this spell type.</p>{/if}
		{@const spellColumn = t.columns.find(c => c.name === 'spellid')}
		{#if spellColumn && !inputDisabled(spellColumn)}
			<ContentPicker table="spells_new" pick={id => setValue(spellColumn, id)} />
			<button type="button" disabled={busy || suggesting || !values.spellid || !!problems.spellid} onclick={suggestType}>Suggest spell type</button>
			{#if suggestionNotice}<p role="status">{suggestionNotice}</p>{/if}
		{/if}
	{:else if table === 'bot_spells_entries'}
		<a href={href('/bot-spell-lists',{id:botLists[values.npc_spells_id ?? ''] ? values.npc_spells_id : undefined})}>Bot spell lists</a>
		{#if mode === 'insert' && query.entry}<p class="muted">The suggested entry ID is unreserved. Verify it before saving to the selected draft.</p>{/if}
		<p class="muted">Level bounds are inclusive. Maximum HP 0 means unrestricted. Mana −1 uses the spell cost and −2 is free.
			Negative recast uses the spell timer. Overrides from 0 to 9999 are seconds. Larger values are ignored. Resist 0 uses the spell value.
			A bucket gate needs both a name and a value.</p>
		<p class="notice">List {values.npc_spells_id} · {botLists[values.npc_spells_id ?? ''] ?? 'Custom list'}.
			Newly loaded bots use published entries after the spell reload. Respawn existing bots to verify changes.</p>
		{#if values.npc_spells_id}
			<a href={href('/content/npc_spells/row', { key: keyParam({ id: values.npc_spells_id }) })}>Open list header</a>
		{/if}
		{@const spellColumn = t.columns.find((c) => c.name === 'spell_id')}
		{#if spellColumn && !inputDisabled(spellColumn)}
			<ContentPicker table="spells_new" pick={(id) => setValue(spellColumn, id)} />
			<button type="button" disabled={busy || suggesting || !values.spell_id || !!problems.spell_id} onclick={suggestType}>Suggest spell type</button>
			{#if suggestionNotice}<p role="status">{suggestionNotice}</p>{/if}
		{/if}
	{:else if table === 'npc_spells' && values.id && !changed.length && !deleted && tables.some((x) => x.name === 'bot_spells_entries' && x.loaded)}
		{#if botLists[values.id] || refs?.refs.some((g) => g.table === 'bot_spells_entries')}
			<a href={href('/bot-spell-lists',{id:botLists[values.id] ? values.id : undefined})}>Bot spell lists</a>
			<BotSpellPreview list={values.id} parent={values.parent_list ?? '0'} draft={draftSet} {editable} />
		{:else}
			<a href={href('/content/bot_spells_entries', { npc_spells_id: values.id })}>View bot spells for list #{values.id}</a>
		{/if}
	{:else if table === 'tradeskill_recipe'}
		<p class="notice">An enabled recipe needs a container and 1–10 components. Non-quest recipes also need a success product.
			Save the recipe first, then add entries to the same draft.</p>
		{#if mode === 'update' && changed.length}
			<p class="notice">Save the recipe changes before opening its entries.</p>
		{:else if mode === 'update' && values.id}
			<RecipeEntries recipe={values.id} draft={draftSet} editable={editable && !deleted} />
		{/if}
	{:else if table === 'tradeskill_recipe_entries'}
		<p>Use an item ID or, for a world container, its type code (0–255). Containers have zero quantities.
			An item can have multiple roles.</p>
		{#if values.recipe_id}
			<p><a href={href('/content/tradeskill_recipe/row', { key: keyParam({ id: values.recipe_id }) })}>Open recipe #{values.recipe_id}</a></p>
		{/if}
		{@const itemColumn = t.columns.find((c) => c.name === 'item_id')}
		{#if itemColumn && !inputDisabled(itemColumn)}
			<ContentPicker table="items" pick={(id) => setValue(itemColumn, id)} />
		{/if}
	{:else if table === 'alternate_currency' && values.id}
		<div class="panel">
			<h2>Published uses</h2>
			<div class="row">
				<a href={href('/content/npc_types', { alt_currency_id: values.id })}>NPCs accepting this currency</a>
				<a href={href('/content/tasks', { reward_point_type: values.id })}>Tasks awarding this currency</a>
			</div>
		</div>
	{/if}
	{#if table === 'alternate_currency' && stored?.key.id && can('content.read') && can('players.read') && can('logs.read')}
		{#key stored.key.id}
			<CurrencyHolders currency={stored.key.id} item={stored.row.item_id ?? ''} />
			<CurrencyReplacement currency={stored.key.id} />
		{/key}
	{/if}
	{#if (table === 'db_str' || table === 'spells_new') && mode === 'update' && stored && editable &&
		can('changes.publish') && can('content.read') && !busy && !conflict && !deleted && !changed.length}
		<ClientImport table={t} current={values} apply={(next) => {
			values = next;
			serverProblems = {};
			error = message = '';
		}} />
	{/if}
	{#if buffNote(t)}<p class="notice" data-testid="buff-note">{buffNote(t)}</p>{/if}
	{#if !t.editable}<p class="notice">Read-only: {t.read_only_why}</p>{/if}
	{#if draftRow && draftSet}
		<p class="notice">
			Change set <a href={'#/changesets/' + draftSet.id}>#{draftSet.id}</a> {draftRow.op === 'delete' ? 'deletes' : draftRow.op === 'insert' ? 'inserts' : 'changes'} this row.
			{#if editable}<button class="link" onclick={unset} disabled={busy}>take it out of the draft</button>{/if}
		</p>
	{:else if stored && draftSet}
		<p class="muted">Saving adds this row to change set #{draftSet.id}.</p>
	{/if}

	{#if t.document}
		<div class="panel">
			<p class="muted">A document row: edited whole by the quest data editors or <span class="mono">hsctl cs doc</span>.</p>
			<pre>{stored?.row.document ?? ''}</pre>
		</div>
	{:else}
		{#if table === 'spells_new'}<SpellSlots row={values} />{/if}
		{#if table === 'aa_ability' && values.first_rank_id && mode === 'update'}
			<AaRankChain firstRankId={values.first_rank_id} />
		{/if}
		{#if table === 'items'}<ItemPreview row={values} />{/if}
		<form class="form" onsubmit={(e) => { e.preventDefault(); void save(); }}>
			{#each groups as g (g.title)}
				<fieldset class="panel">
					<legend>{g.title}</legend>
					<details class="section" open={!g.collapsed || g.columns.some((c) => !!problems[c.name] || changed.includes(c.name))}>
					<summary class:hidden={!g.collapsed}>{g.columns.length} columns</summary>
					<div class="fields">
						{#each g.columns as c (c.name)}
							{@const v = g.readOnly ? (stored?.row[c.name] ?? null) : (values[c.name] ?? null)}
							{@const flag = (table === 'tradeskill_recipe' && ['enabled', 'quest', 'nofail', 'replace_container'].includes(c.name))
								|| (table === 'tradeskill_recipe_entries' && c.name === 'iscontainer')}
							{@const botType = table === 'bot_spells_entries' && c.name === 'type'}
							{@const evolutionKind = table === evolutionTable && c.name === 'sub_type' &&
								(values.type === '3' ? 'race' : values.type === '4' ? 'zone' : null)}
							{@const comparison = (table === 'bot_spells_entries' || table === 'merchantlist') && c.name === 'bucket_comparison'}
							{@const multiline = isLongText(c) || (table === 'db_str' && c.name === 'value')}
							{@const options = table === evolutionTable && c.name === 'sub_type' && values.type === '1' ? experienceTypes : table === 'auras' ? auraChoices[c.name] : comparison ? comparisons : !g.readOnly && flag ? ['No', 'Yes'] : table === 'npc_emotes' && !g.readOnly ? choices(c.name) : null}
							{@const p = g.readOnly ? '' : (problems[c.name] ?? '')}
							{@const field = layouts[table]?.fields[c.name]}
							{@const widget = g.readOnly || v === null ? undefined : field?.widget}
							<div class="field" class:changed={!g.readOnly && changed.includes(c.name) && mode === 'update'} class:clash={clashes.includes(c.name)} class:long={multiline || !!evolutionKind}>
								<label for={'f-' + c.name}>
									{#if field?.label}<strong>{field.label}</strong> {/if}<span class="mono">{c.name}</span>
									<span class="muted hint">{table === evolutionTable ? evolutionHint(c.name, values.type) ?? describe(c) : table === 'auras' ? auraHints[c.name] ?? describe(c) : comparison ? 'Bucket comparison' : field?.hint ? field.hint : flag ? '' : options ? (c.name === 'event_' ? 'Event' : 'Delivery') : describe(c)}</span>
								</label>
								{#if widget?.kind === 'select'}
									<select id={'f-' + c.name} value={v ?? ''} disabled={inputDisabled(c, g.readOnly)} onchange={(e) => setValue(c, e.currentTarget.value)}>
										{#if !(v !== null && v in widget.options)}<option value={v ?? ''}>{v ? 'Other value ' + v : 'Choose a value'}</option>{/if}
										{#each Object.entries(widget.options) as [id, label] (id)}<option value={id}>{label} ({id})</option>{/each}
									</select>
								{:else if widget?.kind === 'toggle' && (v === '0' || v === '1')}
									<label class="null"><input id={'f-' + c.name} type="checkbox" checked={v === '1'} disabled={inputDisabled(c, g.readOnly)} onchange={(e) => setValue(c, e.currentTarget.checked ? '1' : '0')} /> On</label>
								{:else if widget?.kind === 'flags'}
									<input id={'f-' + c.name} inputmode="numeric" value={v ?? ''} disabled={inputDisabled(c, g.readOnly)} aria-invalid={p ? 'true' : undefined} oninput={(e) => setValue(c, e.currentTarget.value)} />
									<div class="flags">
										{#each widget.bits as bit (bit.value)}
											<label><input type="checkbox" checked={hasFlag(v ?? '', bit.value)} disabled={inputDisabled(c, g.readOnly) || toggleFlag(v ?? '', bit.value, true) === null}
												onchange={(e) => { const next = toggleFlag(v ?? '', bit.value, e.currentTarget.checked); if (next !== null) setValue(c, next); }} /> {bit.label}</label>
										{/each}
									</div>
								{:else if table === 'db_str' && c.name === 'type'}
									<StringType value={v ?? ''} disabled={inputDisabled(c, g.readOnly)} change={(next) => setValue(c, next)} />
								{:else if table === evolutionTable && c.name === 'type'}
									<select id="f-type" value={v ?? ''} disabled={inputDisabled(c, g.readOnly)} onchange={(e) => setValue(c, e.currentTarget.value)}>
										{#if !evolutionTypes[v ?? '']}<option value={v ?? ''}>Unknown type {v}</option>{/if}
										{#each Object.entries(evolutionTypes) as [id, label]}<option value={id}>{label}</option>{/each}
									</select>
								{:else if table === 'npc_spells_entries' && c.name === 'type'}
									<select id="f-type" value={v ?? ''} disabled={inputDisabled(c, g.readOnly)} onchange={(e) => setValue(c, e.currentTarget.value)}>
										{#if !npcSpellTypes[v ?? '']}<option value={v ?? ''}>Unknown type {v}</option>{/if}
										{#each Object.entries(npcSpellTypes) as [id, label]}<option value={id}>{label} ({id})</option>{/each}
									</select>
								{:else if botType}
									<select id="f-type" value={v ?? ''} disabled={inputDisabled(c, g.readOnly)} onchange={(e) => setValue(c, e.currentTarget.value)}>
										{#if !botTypes[v ?? '']}<option value={v ?? ''}>Unknown type {v}</option>{/if}
										{#each Object.entries(botTypes) as [id, label]}<option value={id}>{label} ({id})</option>{/each}
									</select>
								{:else if table === 'tradeskill_recipe' && c.name === 'tradeskill'}
									<select id="f-tradeskill" value={v ?? ''} disabled={inputDisabled(c, g.readOnly)} onchange={(e) => setValue(c, e.currentTarget.value)}>
										{#if !skills[v ?? '']}<option value={v ?? ''}>{v ? 'Skill ' + v : 'Choose skill'}</option>{/if}
										{#each Object.entries(skills) as [id, label]}<option value={id}>{label}</option>{/each}
									</select>
								{:else if options}
									<select id={'f-' + c.name} value={v ?? ''} disabled={inputDisabled(c, g.readOnly)} onchange={(e) => setValue(c, e.currentTarget.value)}>
										{#if v === null || v === '' || !options[Number(v)]}<option value={v ?? ''} disabled>Choose a value</option>{/if}
										{#each options as label, i (label)}<option value={String(i)}>{label}</option>{/each}
									</select>
								{:else if c.data_type === 'enum' && !g.readOnly}
									<select id={'f-' + c.name} value={v ?? ''} disabled={inputDisabled(c, g.readOnly) || v === null} onchange={(e) => setValue(c, e.currentTarget.value)}>
										{#each c.values ?? [] as m (m)}<option value={m}>{m}</option>{/each}
									</select>
								{:else if multiline}
									<textarea id={'f-' + c.name} rows="4" value={v ?? ''} disabled={inputDisabled(c, g.readOnly) || v === null} oninput={(e) => setValue(c, e.currentTarget.value)}></textarea>
								{:else}
									<input id={'f-' + c.name} value={v ?? ''} placeholder={v === null ? 'NULL' : ''} disabled={inputDisabled(c, g.readOnly) || v === null} aria-invalid={p ? 'true' : undefined} oninput={(e) => setValue(c, e.currentTarget.value)} />
								{/if}
								{#if c.nullable && !g.readOnly}
									<label class="null"><input type="checkbox" checked={v === null} disabled={inputDisabled(c, g.readOnly)} onchange={(e) => setValue(c, e.currentTarget.checked ? null : '')} /> NULL</label>
								{/if}
								{#if link(c)}<a class="ref" href={link(c)}>open {refOf(t, c.name)?.table}</a>{/if}
								{#if p}<span class="bad problem" role="alert">{p}</span>{/if}
								{#if evolutionKind && v !== null}
									{#key evolutionKind}
										<EvolutionOptions kind={evolutionKind} value={v} disabled={busy || inputDisabled(c, g.readOnly)}
											change={(next) => setValue(c, next)} />
									{/key}
								{/if}
							</div>
						{/each}
					</div>
					</details>
				</fieldset>
			{/each}

			{#if editable}
				<div class="row">
					{#if !deleted}
						<button type="submit" class="primary" disabled={busy || stringBlocked || Object.keys(problems).length > 0 || (mode === 'update' && changed.length === 0)}>
							{app.draft ? `Save to draft #${app.draft}` : 'Save to a new draft'}
						</button>
					{/if}
					{#if conflict}<button type="button" onclick={rebase}>Rebase my edits</button>{/if}
					{#if mode === 'update' && stored && !deleted}
						<button type="button" class="danger" onclick={remove} disabled={busy}>Delete in the draft</button>
						<button type="button" onclick={() => go(`/content/${table}/row`, { new: 1, like: keyParam(stored!.key) })}>Copy as a new row</button>
					{/if}
					{#if mode === 'update'}<span class="muted">{changed.length} column(s) changed</span>{/if}
				</div>
			{/if}
		</form>
	{/if}

	{#if refs && (table !== 'db_str' || refs.refs.length) && !['npc_emotes', 'tradeskill_recipe', 'alternate_currency'].includes(table)}
		<h2>Refers to this row</h2>
		{#each refs.refs as g (g.table + '.' + g.column)}
			<div class="panel">
				<p><span class="mono">{g.table}.{g.column} = {g.value}</span>: {g.count}{g.at_least ? ' or more' : ''} row(s)
					{#if g.count > g.items.length}(<a href={href('/content/' + g.table, { [g.column]: g.value })}>all</a>){/if}</p>
				<ul>
					{#each g.items as it (keyParam(it.key))}
						<li><a href={href(`/content/${g.table}/row`, { key: keyParam(it.key) })}>{keyText(it.key)}</a> {it.label ?? ''}{it.zone ? ` (${it.zone})` : ''}</li>
					{/each}
				</ul>
			</div>
		{:else}
			<p class="muted">Nothing refers to it.</p>
		{/each}
	{/if}
{/if}

<style>
	.section > summary.hidden { display: none; }
	.flags { display: flex; flex-wrap: wrap; gap: .25rem .75rem; }
	.flags label { display: inline-flex; align-items: center; gap: .25rem; }
	.flags input { width: auto; }
	.field strong { margin-right: .35rem; }
	.db-text { max-height: 14rem; overflow: auto; }
</style>
