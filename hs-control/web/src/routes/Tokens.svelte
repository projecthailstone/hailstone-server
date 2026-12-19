<script lang="ts">
	import { onMount } from 'svelte';
	import { api, app } from '../lib/state.svelte';
	import { errorText, when } from '../lib/format';
	import type { Role, Token } from '../lib/api-types';

	const roles: Role[] = ['owner', 'admin', 'gm', 'content_developer', 'read_only'];
	let items = $state<Token[]>([]);
	let error = $state('');
	let name = $state('');
	let role = $state('');
	let expires = $state('30d');
	let made = $state<Token | null>(null);
	let showRevoked = $state(false);

	async function load() {
		try {
			items = (await api.tokens()).items;
			error = '';
		} catch (e) {
			error = errorText(e);
		}
	}
	onMount(load);

	async function create(e: Event) {
		e.preventDefault();
		error = '';
		try {
			made = await api.createToken(name.trim(), expires.trim(), role || undefined);
			name = '';
			await load();
		} catch (err) {
			error = errorText(err);
		}
	}

	async function revoke(t: Token) {
		if (!confirm(`Revoke token "${t.name}"? Scripts using it stop working at once.`)) return;
		try {
			await api.revokeToken(t.id);
			await load();
		} catch (e) {
			error = errorText(e);
		}
	}

	const now = $derived(Date.now() / 1000);
	const shown = $derived(items.filter((t) => showRevoked || (!t.revoked_at && (t.expires_at ?? 0) > now)));
</script>

<h1>API tokens</h1>
<p class="muted">
	Tokens let hsctl and scripts call the API without a login. A token's role is at most yours; it expires after at most
	90 days (30 for owner and admin tokens).
</p>
{#if error}<p class="error" role="alert">{error}</p>{/if}

{#if made?.token}
	<div class="notice">
		<p>The token "{made.name}" (shown once, copy it now):</p>
		<p class="mono" data-testid="new-token">{made.token}</p>
		<button onclick={() => (made = null)}>Done</button>
	</div>
{/if}

{#if app.session && !app.session.admin.via_token}
	<form class="row panel" onsubmit={create}>
		<input placeholder="name" bind:value={name} required maxlength="64" />
		<select bind:value={role} aria-label="role">
			<option value="">my role</option>
			{#each roles as r (r)}<option value={r}>{r}</option>{/each}
		</select>
		<input placeholder="expires (30d, 12h)" bind:value={expires} size="8" />
		<button class="primary" type="submit">New token</button>
	</form>
{/if}

<label><input type="checkbox" bind:checked={showRevoked} /> show revoked and expired</label>
<table>
	<thead>
		<tr><th>Name</th><th>Role</th><th>Created</th><th>Last used</th><th>Expires</th><th></th></tr>
	</thead>
	<tbody>
		{#each shown as t (t.id)}
			<tr>
				<td>{t.name}</td>
				<td>{t.role}</td>
				<td>{when(t.created_at)}</td>
				<td>{when(t.last_used_at)}</td>
				<td>{when(t.expires_at)}</td>
				<td>
					{#if t.revoked_at}<span class="muted">revoked {when(t.revoked_at)}</span>
					{:else}<button class="danger" onclick={() => revoke(t)}>Revoke</button>{/if}
				</td>
			</tr>
		{:else}
			<tr><td colspan="6" class="muted">No tokens.</td></tr>
		{/each}
	</tbody>
</table>
