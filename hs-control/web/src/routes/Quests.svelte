<script lang="ts">
	import { untrack } from 'svelte';
	import { api, can } from '../lib/state.svelte';
	import { go, href } from '../lib/router';
	import { bytes, errorText, when } from '../lib/format';
	import type { QuestItem } from '../lib/api-types';

	let { query }: { query: Record<string, string> } = $props();

	let q = $state(untrack(() => query.q ?? '')); // the page's first search; typed here after
	let items = $state<QuestItem[]>([]);
	let next = $state<string | null>(null);
	let error = $state('');
	let loading = $state(false);
	let newPath = $state('');
	let open = $state<Record<string, boolean>>({});

	async function load(more = false) {
		loading = true;
		error = '';
		try {
			const page = await api.quests({ q: q.trim() || undefined, after: more ? (next ?? undefined) : undefined, limit: 2000 });
			items = more ? [...items, ...page.items] : page.items;
			next = page.next;
		} catch (e) {
			error = errorText(e);
		} finally {
			loading = false;
		}
	}

	$effect(() => {
		void q;
		const t = setTimeout(() => load(), 300);
		return () => clearTimeout(t);
	});

	// the tree: folder (the zone) -> scripts
	const tree = $derived.by(() => {
		const m = new Map<string, QuestItem[]>();
		for (const it of items) {
			const slash = it.path.indexOf('/');
			const dir = slash < 0 ? '(top)' : it.path.slice(0, slash);
			if (!m.has(dir)) m.set(dir, []);
			m.get(dir)!.push(it);
		}
		return [...m.entries()];
	});

	function create(e: Event) {
		e.preventDefault();
		const p = newPath.trim();
		if (p) go('/quests/edit', { path: p, new: 1 });
	}
</script>

<h1>Quests</h1>
{#if can('quests.read')}<p><a href="#/quest-api">Browse Lua quest API</a></p>{/if}
<div class="row">
	<input class="grow" placeholder="Search paths and script text" bind:value={q} aria-label="search" />
	<span class="muted">{items.length}{next ? '+' : ''} scripts</span>
</div>
{#if can('quests.edit')}
	<form class="row" onsubmit={create}>
		<input placeholder="new script path, e.g. qeynos2/Guard_Bob.lua" bind:value={newPath} class="grow" />
		<button type="submit">New script</button>
	</form>
{/if}
{#if error}<p class="error">{error}</p>{/if}

<ul class="tree panel">
	{#each tree as [dir, list] (dir)}
		<li>
			<button class="link" onclick={() => (open[dir] = !(open[dir] ?? q !== ''))}>
				{(open[dir] ?? q !== '') ? '▾' : '▸'} {dir}
			</button>
			<span class="muted">({list.length})</span>
			{#if open[dir] ?? q !== ''}
				<table>
					<thead><tr><th>Script</th><th>Attaches to</th><th>Size</th><th>Updated</th><th>By</th></tr></thead>
					<tbody>
						{#each list as it (it.path)}
							<tr>
								<td><a href={href('/quests/edit', { path: it.path })}>{it.path}</a></td>
								<td class="mono">{it.attach ?? '(stale header)'}</td>
								<td>{bytes(it.bytes)}</td>
								<td>{when(it.updated_at)}</td>
								<td>{it.updated_by ?? ''}</td>
							</tr>
						{/each}
					</tbody>
				</table>
			{/if}
		</li>
	{:else}
		<li class="muted">{loading ? 'Loading...' : 'No scripts.'}</li>
	{/each}
</ul>
{#if next}<button onclick={() => load(true)} disabled={loading}>More</button>{/if}
