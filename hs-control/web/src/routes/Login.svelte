<script lang="ts">
	import Crest from '../components/Crest.svelte';
	import { api, app, sessions } from '../lib/state.svelte';
	import { go } from '../lib/router';
	import { errorText } from '../lib/format';
	import type { LoginStage } from '../lib/api-types';
	import type { Session } from '../lib/session';

	let name = $state('');
	let password = $state('');
	let code = $state('');
	let stage = $state<LoginStage | null>(null);
	let busy = $state(false);
	let error = $state('');
	let recovery = $state<string[] | null>(null);
	let after = $state<'status' | 'account'>('status');
	let pending: Session | null = null; // held until the recovery codes were seen

	async function submitPassword(e: Event) {
		e.preventDefault();
		error = '';
		busy = true;
		try {
			stage = await api.login(name, password);
			password = '';
		} catch (err) {
			error = errorText(err);
		} finally {
			busy = false;
		}
	}

	async function submitCode(e: Event) {
		e.preventDefault();
		if (!stage) return;
		error = '';
		busy = true;
		try {
			const done = await api.totp(stage.ticket, code.trim());
			const session = {
				token: done.token,
				expires: done.expires,
				admin: done.admin,
				role: done.role,
				must_change_password: done.must_change_password,
			};
			after = done.must_change_password ? 'account' : 'status';
			app.notice = '';
			if (done.recovery_codes?.length) {
				// shown once: the account's new recovery codes (first login after enrollment); the session starts after
				pending = session;
				recovery = done.recovery_codes;
			} else {
				sessions.set(session);
				go('/' + after);
			}
		} catch (err) {
			error = errorText(err);
			const voided = (err as { body?: { error?: { ticket_void?: boolean } } }).body?.error?.ticket_void;
			if (voided) {
				stage = null;
				error += ' Log in again.';
			}
		} finally {
			code = '';
			busy = false;
		}
	}
</script>

<div class="login panel">
	<h1 class="brand"><Crest /> HS Control</h1>
	{#if error}<p class="error" role="alert">{error}</p>{/if}

	{#if recovery}
		<h2>Your recovery codes</h2>
		<p>Each code works once in place of a TOTP code. Keep them somewhere safe: they are not shown again.</p>
		<ul class="codes">
			{#each recovery as c (c)}<li>{c}</li>{/each}
		</ul>
		<button class="primary" onclick={() => { if (pending) sessions.set(pending); pending = null; recovery = null; go('/' + after); }}>I have saved them</button>
	{:else if !stage}
		<form onsubmit={submitPassword}>
			<label>Name <input bind:value={name} autocomplete="username" required /></label>
			<label>Password <input type="password" bind:value={password} autocomplete="current-password" required /></label>
			<button class="primary" type="submit" disabled={busy}>Log in</button>
		</form>
	{:else}
		{#if stage.stage === 'enroll'}
			<h2>Set up two-factor login</h2>
			<p>Add this secret to your authenticator app (TOTP, 6 digits, 30 seconds), then enter the code it shows.</p>
			<p class="mono" data-testid="totp-secret">{stage.secret}</p>
			<details><summary>otpauth URI</summary><p class="mono">{stage.otpauth}</p></details>
		{:else}
			<p>Enter the 6-digit code from your authenticator app, or a recovery code.</p>
		{/if}
		<form onsubmit={submitCode}>
			<label>Code <input bind:value={code} autocomplete="one-time-code" inputmode="numeric" required /></label>
			<div class="row">
				<button class="primary" type="submit" disabled={busy}>Continue</button>
				<button type="button" onclick={() => { stage = null; error = ''; }}>Back</button>
			</div>
		</form>
	{/if}
</div>
