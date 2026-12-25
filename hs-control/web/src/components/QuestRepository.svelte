<script lang="ts">
	import { onMount, onDestroy } from 'svelte';

	type RefType = 'branch' | 'tag';
	import { api } from '../lib/state.svelte';


	let { kind, begin }: {
		kind: 'definitions' | 'examples';
		begin: () => (items: unknown[], label: string) => Promise<boolean>;
	} = $props();

	let busy = $state(false);
	let error = $state<{ message: string } | null>(null);
	let refreshStatus = $state('');
	let unmounted = false;

	onDestroy(() => { unmounted = true; });

	async function refresh(): Promise<void> {
		if (busy || !valid || unmounted) return;
		busy = true;
		error = null;
		refreshStatus = 'Refreshing…';

		try {
			const selected = { kind, repo, ref: fullRef(refType, refName), legacy: windows1252 };
			const apply = begin();
			const init = await api.call<{ ticket: number }>('POST quests/source', { body: selected });
			if (unmounted) return;
			const ticket = init.ticket;
			if (!Number.isSafeInteger(ticket) || ticket <= 0) throw new Error('Invalid ticket');

			for (let attempt = 0; attempt < 220; attempt++) {
				await new Promise<void>((resolve) => setTimeout(resolve, 1000));
				if (unmounted) return;

				const poll = await api.call<{ ticket?: number; items?: unknown[] }>('GET quests/source', {
					query: { ticket }
				});
				if (unmounted) return;
				if (poll.ticket !== undefined && poll.ticket !== ticket) throw new Error('Invalid ticket');
				if (poll.items === undefined) {
					if (poll.ticket !== ticket) throw new Error('Missing ticket');
					continue;
				}
				if (!Array.isArray(poll.items)) throw new Error('Invalid items');

				if (
					kind !== selected.kind || repo !== selected.repo ||
					fullRef(refType, refName) !== selected.ref || windows1252 !== selected.legacy
				) {
					refreshStatus = 'Selection changed. Refresh discarded.';
					return;
				}
				const applied = await apply(poll.items, `${selected.repo}@${selected.ref}`);
				if (!unmounted) refreshStatus = applied ? 'Source refreshed.' : 'Refresh superseded.';
				return;
			}
			throw new Error('Timed out');
		} catch {
			if (!unmounted) {
				refreshStatus = '';
				error = { message: 'Refresh failed. The previous source has been kept.' };
			}
		} finally {
			if (!unmounted) busy = false;
		}
	}

	const title = $derived(kind === 'definitions' ? 'Definitions repository' : 'Examples repository');
	const storageKey = $derived(`quest-repository:${kind}`);
	let windows1252 = $state(false);
	let repo = $state('');
	let refType = $state<RefType>('branch');
	let refName = $state('');

	const segment = /^[A-Za-z0-9][A-Za-z0-9._-]{0,99}$/;
	const fullRef = (type: RefType, name: string): string =>
		`refs/${type === 'branch' ? 'heads' : 'tags'}/${name}`;

	function isValid(repository: string, type: RefType, name: string): boolean {
		const parts = repository.split('/');
		return parts.length === 2 && parts.every((part) => segment.test(part))
			&& name.split('/').every((part) => segment.test(part))
			&& !name.includes('..') && !name.endsWith('.') && !name.split('/').some(part => part.endsWith('.lock'))
			&& fullRef(type, name).length <= 200;
	}

	const valid = $derived(isValid(repo, refType, refName));
	const command = $derived(valid
		? `python3 utils/control/quest_sources.py ${kind} ${repo} ${fullRef(refType, refName)}${kind === 'examples' && windows1252 ? ' --windows-1252' : ''}`
		: '');

	onMount(() => {
		try {
			const data: unknown = JSON.parse(localStorage.getItem(storageKey) ?? 'null');
			if (typeof data !== 'object' || data === null) return;
			const { repo: r, refType: t, refName: n } = data as Record<string, unknown>;
			if (typeof r !== 'string' || typeof n !== 'string') return;
			if ((t !== 'branch' && t !== 'tag') || !isValid(r, t, n)) return;
			repo = r;
			refType = t;
			refName = n;
		} catch { /* Storage is optional. */ }
	});

	function remember(): void {
		if (!valid) return;
		try {
			localStorage.setItem(storageKey, JSON.stringify({ repo, refType, refName }));
		} catch { /* Storage is optional. */ }
	}

	function forget(): void {
		try {
			localStorage.removeItem(storageKey);
		} catch { /* Storage is optional. */ }
	}
</script>

<details>
	<summary>GitHub {kind}</summary>
	<label>{title} <input bind:value={repo} placeholder="octocat/Hello-World" /></label>
	<label>Branch or Tag
		<select bind:value={refType}>
			<option value="branch">Branch</option>
			<option value="tag">Tag</option>
		</select>
	</label>
	<label>Name of branch or tag <input bind:value={refName} placeholder="main" /></label>
	{#if kind === 'examples'}
		<label>
			<input type="checkbox" bind:checked={windows1252} />
			Convert Windows-1252 files to UTF-8
		</label>
	{/if}
	<button type="button" onclick={refresh} disabled={busy || !valid}>Refresh from GitHub</button>
	<p role="status">{refreshStatus}</p>
	{#if error}
		<p role="alert">{error.message}</p>
	{/if}
	{#if valid}<pre>{command}</pre>{/if}
	<p>Refresh uses public GitHub through the configured server helper. For a manual import, run the command in a trusted Hailstone checkout.</p>
	<p>Then {kind === 'definitions' ? 'load the returned reference.json' : 'select the returned examples folder'}.
		No source changes until imported.</p>
	<button type="button" disabled={!valid} onclick={remember}>Remember selection on this device</button>
	<button type="button" onclick={forget}>Forget</button>
</details>
