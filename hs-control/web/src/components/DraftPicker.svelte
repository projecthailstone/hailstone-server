<script lang="ts">
	// The header's draft selector (management.md, "The GUI's Content pages"): which open change set the Content and
	// Policy pages add rows to. None: the first edit makes a new one.
	import { onMount } from 'svelte';
	import { api, app, setDraft, socket, who } from '../lib/state.svelte';
	import { openDrafts, reloadForDraft } from '../lib/drafts';
	import type { ChangeSet } from '../lib/api-types';

	let drafts = $state<ChangeSet[]>([]);
	let loaded = $state(false);
	let askedFor: number | null = null; // the draft the effect below last reloaded for (not reactive)

	async function load() {
		const asked = app.draft; // a draft chosen while this load runs is judged by the next one
		try {
			const pages = await Promise.all(['draft', 'rejected', 'failed'].map((st) => api.changesets(st)));
			drafts = openDrafts(pages.flatMap((p) => p.items), who()).sort((a, b) => b.id - a.id);
			loaded = true;
			// a draft published, abandoned or submitted elsewhere is no longer the current one
			if (asked && app.draft === asked && !drafts.some((d) => d.id === asked)) setDraft(null);
		} catch {
			// the list stays as it was (a new array would wake the effect below): the next 'changesets' event or a
			// newly chosen draft loads again
		}
	}

	onMount(() => {
		void load();
		return socket.subscribe('changesets', () => void load());
	});

	// a draft made by a page (the first edit) joins the list: one load per such draft (drafts.ts reloadForDraft)
	$effect(() => {
		if (reloadForDraft(loaded, app.draft, drafts, askedFor)) {
			askedFor = app.draft;
			void load();
		}
	});

	function pick(e: Event) {
		const v = (e.currentTarget as HTMLSelectElement).value;
		setDraft(v ? Number(v) : null);
	}
</script>

<label class="draft-picker" title="The change set the Content and Policy pages add rows to">
	Draft
	<select aria-label="current draft" value={app.draft ? String(app.draft) : ''} onchange={pick}>
		<option value="">a new one at the first edit</option>
		{#each drafts as d (d.id)}
			<option value={String(d.id)}>#{d.id} {d.title} ({d.state})</option>
		{/each}
	</select>
	{#if app.draft}<a href={'#/changesets/' + app.draft}>open</a>{/if}
</label>
