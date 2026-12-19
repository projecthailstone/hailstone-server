<script lang="ts">
	// hs-control's admin accounts (admins.manage; slice M8): list, create with a temporary password, role, disable,
	// reset (a new temporary password and TOTP enrollment at the next login), and clearing a stored grant.
	import { onMount } from 'svelte';
	import { api, app } from '../lib/state.svelte';
	import { errorText, when } from '../lib/format';
	import { accountOffer, assignable, nameProblem } from '../lib/admins';
	import type { Account, Role } from '../lib/api-types';

	let items = $state<Account[]>([]);
	let error = $state('');
	let message = $state('');
	let name = $state('');
	let role = $state<Role>('content_developer');
	let secret = $state<{ name: string; password: string } | null>(null);
	let busy = $state(false);

	const me = $derived(app.session ? { id: app.session.admin.id, role: app.session.role } : { id: 0, role: 'read_only' as Role });
	const roles = $derived(assignable(me.role));

	async function load() {
		try {
			items = (await api.admins()).items;
			error = '';
		} catch (e) {
			error = errorText(e);
		}
	}
	onMount(load);

	async function act<T>(what: () => Promise<T>, done: string): Promise<T | null> {
		busy = true;
		error = '';
		message = '';
		try {
			const r = await what();
			message = done;
			await load();
			return r;
		} catch (e) {
			error = errorText(e);
			return null;
		} finally {
			busy = false;
		}
	}

	async function create(e: Event) {
		e.preventDefault();
		const why = nameProblem(name.trim());
		if (why) {
			error = why;
			return;
		}
		const r = await act(() => api.createAdmin(name.trim(), role), `Account ${name.trim()} made.`);
		if (r) {
			secret = { name: r.name, password: r.temporary_password };
			name = '';
		}
	}

	function changeRole(a: Account, to: string) {
		if (to === a.role) return;
		if (!confirm(`Make ${a.name} ${to}?`)) {
			void load();
			return;
		}
		void act(() => api.changeAdmin(a.id, { role: to as Role }), `${a.name} is now ${to}.`);
	}

	function toggle(a: Account) {
		const verb = a.disabled ? 'Enable' : 'Disable';
		if (!confirm(`${verb} ${a.name}?${a.disabled ? '' : ' Its sessions end and its API tokens are revoked.'}`)) return;
		void act(() => api.changeAdmin(a.id, { disabled: !a.disabled }), `${a.name} ${a.disabled ? 'enabled' : 'disabled'}.`);
	}

	async function reset(a: Account) {
		if (!confirm(`Reset ${a.name}? A new temporary password; TOTP is enrolled again at the next login.`)) return;
		const r = await act(() => api.resetAdmin(a.id), `${a.name} reset.`);
		if (r) secret = { name: a.name, password: r.temporary_password };
	}
</script>

<h1>Admins</h1>
<p class="muted">
	hs-control's own accounts (game GM status grants nothing here). {me.role === 'owner'
		? 'As owner you manage every account.'
		: 'As admin you manage gm, content developer and read-only accounts.'}
	Creating or resetting an account shows a temporary password once; the account changes it and enrolls TOTP at its
	first login.
</p>
{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p class="notice">{message}</p>{/if}

{#if secret}
	<div class="notice" data-testid="temporary-password">
		Temporary password for <strong>{secret.name}</strong> (shown once, give it to them now):
		<span class="mono">{secret.password}</span>
		<button class="link" onclick={() => (secret = null)}>done</button>
	</div>
{/if}

<form class="row panel" onsubmit={create}>
	<input placeholder="name" bind:value={name} aria-label="new account name" maxlength="64" required />
	<select bind:value={role} aria-label="new account role">
		{#each roles as r (r)}<option value={r}>{r}</option>{/each}
	</select>
	<button type="submit" disabled={busy}>New account</button>
</form>

<table>
	<thead>
		<tr><th>Name</th><th>Role</th><th>State</th><th>TOTP</th><th>Last login</th><th>Created</th><th></th></tr>
	</thead>
	<tbody>
		{#each items as a (a.id)}
			{@const o = accountOffer(me, a)}
			<tr class:muted={a.disabled}>
				<td>{a.name}{#if a.id === me.id} <span class="muted">(you)</span>{/if}</td>
				<td>
					{#if o.manage}
						<select value={a.role} aria-label={'role of ' + a.name} disabled={busy} onchange={(e) => changeRole(a, e.currentTarget.value)}>
							{#each o.roles as r (r)}<option value={r}>{r}</option>{/each}
						</select>
					{:else}
						{a.role}
					{/if}
					{#if a.grants.length}
						<span class="badge" title="stored grants add nothing before step 5">{a.grants.join(', ')}</span>
						{#if me.role === 'owner' && o.manage}
							<button class="link" onclick={() => act(() => api.changeAdmin(a.id, { grants: [] }), `${a.name}'s grants cleared.`)} disabled={busy}>clear</button>
						{/if}
					{/if}
				</td>
				<td>
					{a.disabled ? 'disabled' : 'enabled'}
					{#if a.must_change_password}<span class="badge">temporary password</span>{/if}
					{#if a.locked_until && a.locked_until > Date.now() / 1000}<span class="badge warn">locked until {when(a.locked_until)}</span>{/if}
				</td>
				<td>{a.totp_enrolled ? 'enrolled' : 'at next login'}</td>
				<td>{when(a.last_login_at)}</td>
				<td>{when(a.created_at)} {a.created_by ? `by ${a.created_by}` : ''}</td>
				<td>
					{#if o.manage}
						<button onclick={() => toggle(a)} disabled={busy}>{a.disabled ? 'Enable' : 'Disable'}</button>
						<button onclick={() => reset(a)} disabled={busy}>Reset</button>
					{:else}
						<span class="muted">{o.why}</span>
					{/if}
				</td>
			</tr>
		{:else}
			<tr><td colspan="7" class="muted">None.</td></tr>
		{/each}
	</tbody>
</table>
