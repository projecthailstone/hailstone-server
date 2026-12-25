<script lang="ts">
	// The Content section's start page (slice M8): every table descriptor, by section.
	import { onMount } from 'svelte';
	import { can, contentTables } from '../lib/state.svelte';
	import { errorText } from '../lib/format';
	import type { TableDesc } from '../lib/api-types';

	let tables = $state<TableDesc[]>([]);
	let error = $state('');

	onMount(async () => {
		try {
			tables = await contentTables();
		} catch (e) {
			error = errorText(e);
		}
	});

	const SECTIONS: Record<string, string> = {
		npcs: 'NPCs',
		bots: 'Bot spells',
		auras: 'Auras',
		tradeskills: 'Tradeskills',
		currencies: 'Alternate currencies',
		spells: 'Spells',
		characters: 'Character data',
		gathering: 'Fishing and forage',
		skills: 'Skill caps',
		strings: 'Strings database',
		items: 'Items',
		aas: 'AAs',
		achievements: 'Achievements',
		fellowship: 'Fellowship',
		loot: 'Loot',
		merchants: 'Merchants',
		factions: 'Factions',
		tasks: 'Tasks',
		spawns: 'Spawns',
		zones: 'Zones',
		policy: 'Client policy',
		quests: 'Quests',
	};
	const sections = $derived.by(() => {
		const out = new Map<string, TableDesc[]>();
		for (const t of tables) {
			if (t.name === 'quest_scripts') continue; // the Quests page edits scripts
			const list = out.get(t.section) ?? [];
			list.push(t);
			out.set(t.section, list);
		}
		return [...out.entries()];
	});
</script>

<h1>Content</h1>
{#if can('content.read')}
	<div class="panel">
		<h2>Direct changes</h2>
		<p><a href="#/titles">Titles</a> and <a href="#/flags">Content flags</a> use audited writes outside drafts. Reload separately.</p>
	</div>
{/if}
<h2>Change sets</h2>
<p class="muted">
	Edits go into the current draft (the selector at the top). A change set is validated and published as one content
	version{can('changes.publish') ? '' : '; yours are submitted for review'}.
	The client policy has its own page: <a href="#/policy">Policy</a>.
</p>
{#if error}<p class="error" role="alert">{error}</p>{/if}

{#each sections as [section, list] (section)}
	<div class="panel">
		<h2>{SECTIONS[section] ?? section}</h2>
		{#if section === 'merchants' && can('content.read')}<p><a href="#/merchants">Merchant lists</a></p>{/if}
		{#if section === 'loot' && can('content.read')}<p><a href="#/loot">Loot editor</a></p>{/if}
		{#if section === 'tradeskills' && can('content.read')}<p><a href="#/tradeskills">Tradeskill editor</a></p>{/if}
		{#if section === 'items' && can('content.read')}<p><a href="#/evolving-items">Evolving items</a></p>{/if}
		{#if section === 'bots' && can('content.read')}<p><a href="#/bot-spell-lists">Bot spell lists</a></p>{/if}
		{#if section === 'tasks' && can('content.read')}<p><a href="#/tasks">Task editor</a></p>{/if}
		{#if section === 'factions' && can('content.read')}<p><a href="#/factions">Faction editor</a></p>{/if}
		<table>
			<tbody>
				{#each list as t (t.name)}
					<tr>
						<td class="mono">
							{#if t.loaded && !t.document}<a href={'#/content/' + t.name}>{t.name}</a>{:else}{t.name}{/if}
						</td>
						<td>
							{#if !t.loaded}<span class="muted">not in this database</span>
							{:else if t.document}<span class="muted">documents (quest data editors, hsctl cs doc)</span>
							{:else if !t.editable}<span class="badge">read-only</span> <span class="muted">{t.read_only_why ?? ''}</span>
							{:else}<span class="muted">{t.columns.length} columns</span>{/if}
							{#if t.name === 'spells_new'}<span class="badge warn" title="buffs already running keep the data they were cast with">affects running buffs</span>{/if}
						</td>
					</tr>
				{/each}
			</tbody>
		</table>
	</div>
{/each}
