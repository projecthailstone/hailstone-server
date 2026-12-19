<script lang="ts">
	import { onMount } from 'svelte';
	import { api, app, sessions, socket } from '../lib/state.svelte';
	import { go } from '../lib/router';
	import { errorText, when } from '../lib/format';
	import type { Enrollment, Me } from '../lib/api-types';

	let me = $state<Me | null>(null);
	let error = $state('');
	let message = $state('');
	let oldPw = $state('');
	let newPw = $state('');
	let newPw2 = $state('');
	let enroll = $state<Enrollment | null>(null);
	let code = $state('');
	let codes = $state<string[] | null>(null);

	async function load() {
		try {
			me = await api.me();
		} catch (e) {
			error = errorText(e);
		}
	}
	onMount(load);

	async function changePassword(e: Event) {
		e.preventDefault();
		error = '';
		message = '';
		if (newPw !== newPw2) {
			error = 'The two new passwords differ.';
			return;
		}
		try {
			await api.changePassword(oldPw, newPw);
			oldPw = newPw = newPw2 = '';
			message = 'Password changed. Your other sessions were ended.';
			sessions.update({ must_change_password: false, admin: { ...app.session!.admin, must_change_password: false } });
			await load();
			if (app.route.name === 'account' && !app.session?.must_change_password) socket.start();
		} catch (err) {
			error = errorText(err);
		}
	}

	async function startEnroll() {
		error = '';
		try {
			enroll = await api.totpEnroll();
		} catch (e) {
			error = errorText(e);
		}
	}

	async function confirm(e: Event) {
		e.preventDefault();
		try {
			const r = await api.totpConfirm(code.trim());
			codes = r.recovery_codes;
			enroll = null;
			code = '';
			message = 'The new authenticator is active; the old one no longer works.';
			await load();
		} catch (err) {
			error = errorText(err);
		}
	}

	async function logout() {
		socket.stop();
		try {
			await api.logout();
		} finally {
			go('/login');
		}
	}
</script>

<h1>Account</h1>
{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if message}<p class="notice">{message}</p>{/if}
{#if app.session?.must_change_password}
	<p class="notice">This account has a temporary password: choose your own before anything else.</p>
{/if}

{#if me}
	<div class="panel">
		<table>
			<tbody>
				<tr><th>Name</th><td>{me.name}</td></tr>
				<tr><th>Role</th><td>{me.role}</td></tr>
				<tr><th>Permissions</th><td class="mono">{me.permissions.join(', ')}</td></tr>
				{#if me.account}
					<tr><th>Last login</th><td>{when(me.account.last_login_at)}</td></tr>
					<tr><th>Two-factor</th><td>{me.account.totp_enrolled ? 'enrolled' : 'not enrolled'}</td></tr>
				{/if}
				{#if me.recovery_codes_left !== undefined}<tr><th>Recovery codes left</th><td>{me.recovery_codes_left}</td></tr>{/if}
			</tbody>
		</table>
	</div>
{/if}

<form class="panel form" onsubmit={changePassword}>
	<h2>Change password</h2>
	<label>Current password <input type="password" bind:value={oldPw} autocomplete="current-password" required /></label>
	<label>New password <input type="password" bind:value={newPw} autocomplete="new-password" required minlength="12" /></label>
	<label>New password again <input type="password" bind:value={newPw2} autocomplete="new-password" required /></label>
	<button class="primary" type="submit">Change password</button>
</form>

{#if !app.session?.must_change_password}
	<div class="panel form">
		<h2>Two-factor login</h2>
		{#if codes}
			<p>Your new recovery codes (shown once):</p>
			<ul class="codes">{#each codes as c (c)}<li>{c}</li>{/each}</ul>
			<button onclick={() => (codes = null)}>I have saved them</button>
		{:else if enroll}
			<p>Add this secret to your authenticator app, then enter the code it shows. Until then the old one still works.</p>
			<p class="mono">{enroll.secret}</p>
			<details><summary>otpauth URI</summary><p class="mono">{enroll.otpauth}</p></details>
			<form onsubmit={confirm}>
				<label>Code <input bind:value={code} inputmode="numeric" autocomplete="one-time-code" required /></label>
				<button class="primary" type="submit">Confirm</button>
				<button type="button" onclick={() => (enroll = null)}>Cancel</button>
			</form>
		{:else}
			<button onclick={startEnroll}>Move to a new authenticator</button>
		{/if}
	</div>
{/if}

<button onclick={logout}>Log out</button>
