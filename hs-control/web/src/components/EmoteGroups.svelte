<script lang="ts">
	import { api, can } from '../lib/state.svelte';
	import { ApiError } from '../lib/api';
	import { href } from '../lib/router';
	import { keyParam } from '../lib/rowform';
	import { errorText } from '../lib/format';
	import { emoteGroups } from '../lib/emotes';
	import type { RowValues, ContentPage } from '../lib/api-types';

	let { before, after }: { before?: RowValues | null; after?: RowValues | null } = $props();
	type NpcPage = { total: string; more: boolean; rows: { id: string; name: string; zones: string[] }[] };
	const groups = $derived(emoteGroups(before, after));
	const pageSize = 25;
	let preview = $state.raw<{
		group: string;
		lines: Promise<ContentPage>;
		npcs: ReturnType<typeof loadNpcs>;
		offset: number;
	}>();

	$effect(() => {
		if (preview && !groups.includes(preview.group)) preview = undefined;
	});

	async function loadNpcs(group: string, offset: number) {
		try {
			const result = await api.call<NpcPage>('GET emote-groups', { query: { group, offset } });
			return { ...result, legacy: false };
		} catch (e) {
			// Older controllers expose the group through content search only.
			if (!(e instanceof ApiError) || e.status !== 404) throw e;
			const page = await api.contentSearch('npc_types', { filters: { emoteid: group }, limit: 10 });
			return {
				legacy: true, total: String(page.items.length) + (page.next ? '+' : ''), more: false,
				rows: page.items.map(item => ({ id: item.key.id ?? '', name: item.label ?? '', zones: [] as string[] })),
			};
		}
	}

	function inspect(group: string) {
		preview = {
			group, offset: 0,
			lines: api.contentSearch('npc_emotes', { filters: { emoteid: group }, limit: 10 }),
			npcs: loadNpcs(group, 0),
		};
	}

	function showPage(offset: number) {
		if (preview) preview = { ...preview, offset, npcs: loadNpcs(preview.group, offset) };
	}
</script>

{#if can('content.read')}
	{#each groups as emoteid (emoteid)}
		<div class="panel">
			<button type="button" onclick={() => inspect(emoteid)}>Check published group {emoteid}</button>
			{#if preview?.group === emoteid}
				{@const offset = preview.offset}
				<section aria-label={'Published group ' + emoteid}>
					<p class="muted">Published records only. Draft changes are excluded.</p>
					{#await preview.lines}
						<p>Loading lines…</p>
					{:then page}
						<p><a href={href('/content/npc_emotes', { emoteid })}>Published lines</a>
							({page.items.length}{page.next ? '+' : ''})</p>
						<ul>
							{#each page.items as item}
								<li>#{item.key.id} {item.label}</li>
							{/each}
						</ul>
					{:catch error}
						<p class="error" role="alert">{errorText(error)}</p>
					{/await}
					{#await preview.npcs}
						<p>Loading NPCs…</p>
					{:then page}
						<h3><a href={href('/content/npc_types', { emoteid })}>NPCs using this group</a> ({page.total})</h3>
						{#if page.legacy}
							<p>Spawn zones unavailable on this controller. Open the NPC list to see all matches.</p>
						{:else}
							<p class="muted">Zones reflect stored spawn points. NPCs may also spawn through quests.</p>
						{/if}
						<ul>
							{#each page.rows as npc (npc.id)}
								<li>
									<a href={href('/content/npc_types/row', { key: keyParam({ id: npc.id }) })}>#{npc.id} {npc.name}</a>
									{#if !page.legacy} — {npc.zones.join(', ') || 'No spawn zones'}{/if}
								</li>
							{/each}
						</ul>
						{#if !page.legacy && (offset || page.more)}
							<div class="row">
								<button type="button" disabled={!offset} onclick={() => showPage(offset - pageSize)}>Previous NPCs</button>
								Page {offset / pageSize + 1}
								<button type="button" disabled={!page.more} onclick={() => showPage(offset + pageSize)}>Next NPCs</button>
							</div>
						{/if}
					{:catch error}
						<p class="error" role="alert">{errorText(error)}</p>
						<a href={href('/content/npc_types', { emoteid })}>NPCs using this group</a>
						<button type="button" onclick={() => showPage(offset)}>Retry NPCs</button>
					{/await}
				</section>
			{/if}
		</div>
	{/each}
{/if}
