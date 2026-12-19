<script lang="ts">
	import { onMount } from 'svelte';
	import { app, api, can, socket } from './lib/state.svelte';
	import { go, parseHash } from './lib/router';
	import Login from './routes/Login.svelte';
	import Status from './routes/Status.svelte';
	import Quests from './routes/Quests.svelte';
	import QuestEdit from './routes/QuestEdit.svelte';
	import ChangeSets from './routes/ChangeSets.svelte';
	import ChangeSet from './routes/ChangeSet.svelte';
	import Audit from './routes/Audit.svelte';
	import Account from './routes/Account.svelte';
	import Tokens from './routes/Tokens.svelte';
	import Content from './routes/Content.svelte';
	import Table from './routes/Table.svelte';
	import Row from './routes/Row.svelte';
	import Policy from './routes/Policy.svelte';
	import Admins from './routes/Admins.svelte';
	import QuestData from './routes/QuestData.svelte';
	import QuestDataEdit from './routes/QuestDataEdit.svelte';
	import Operations from './routes/Operations.svelte';
	import LiveOps from './routes/LiveOps.svelte';
	import Cluster from './routes/Cluster.svelte';
	import Deploy from './routes/Deploy.svelte';
	import DraftPicker from './components/DraftPicker.svelte';

	onMount(() => {
		const onHash = () => (app.route = parseHash(location.hash));
		window.addEventListener('hashchange', onHash);
		onHash();
		return () => window.removeEventListener('hashchange', onHash);
	});

	// the gate: no session, only the login page; a password to change, only the account page
	$effect(() => {
		const s = app.session;
		const name = app.route.name;
		if (!s && name !== 'login') go('/login');
		else if (s && s.must_change_password && name !== 'account') go('/account');
		else if (s && name === 'login') go('/status');
	});

	// the WebSocket runs while logged in (and the password is changed)
	$effect(() => {
		if (app.session && !app.session.must_change_password) socket.start();
		else socket.stop();
	});

	async function logout() {
		socket.stop();
		try {
			await api.logout();
		} catch {
			// the session is cleared either way
		}
		go('/login');
	}

	const nav = $derived(
		[
			{ path: '/status', label: 'Status', show: can('status.read'), names: ['status'] },
			{ path: '/live', label: 'Live ops', show: can('cluster.read'), names: ['live'] },
			{ path: '/players', label: 'Players', show: can('players.read'), names: ['players'] },
			{ path: '/rules', label: 'Rules', show: can('rules.read'), names: ['rules'] },
			{ path: '/logs', label: 'Logs', show: can('logs.read'), names: ['logs'] },
			{ path: '/accounts', label: 'Game accounts', show: can('accounts.read'), names: ['accounts'] },
			{ path: '/cluster', label: 'Cluster', show: can('cluster.read'), names: ['cluster'] },
			{ path: '/deploy', label: 'Deploy', show: can('deploy.read'), names: ['deploy'] },
			{ path: '/quests', label: 'Quests', show: can('quests.read'), names: ['quests', 'quest'] },
			{ path: '/questdata', label: 'Quest data', show: can('content.read'), names: ['questdata', 'questdataedit'] },
			{ path: '/content', label: 'Content', show: can('content.read'), names: ['content', 'table', 'row'] },
			{ path: '/policy', label: 'Policy', show: can('content.read'), names: ['policy'] },
			{ path: '/changesets', label: 'Change sets', show: can('changes.read'), names: ['changesets', 'changeset'] },
			{ path: '/audit', label: 'Audit', show: can('audit.read'), names: ['audit'] },
			{ path: '/admins', label: 'Admins', show: can('admins.manage'), names: ['admins'] },
			{ path: '/tokens', label: 'Tokens', show: true, names: ['tokens'] },
			{ path: '/account', label: 'Account', show: true, names: ['account'] },
		].filter((n) => n.show),
	);
</script>

{#if app.session && !app.session.must_change_password}
	<header class="top">
		<span class="brand">hs-control</span>
		<nav>
			{#each nav as n (n.path)}
				<a href={'#' + n.path} class:active={n.names.includes(app.route.name)}>{n.label}</a>
			{/each}
		</nav>
		{#if can('changes.edit')}<DraftPicker />{/if}
		<span class="who">
			<span class="live" class:on={app.socket === 'open'} title={'live updates: ' + app.socket}></span>
			{app.session.admin.name} ({app.session.role})
			<button class="link" onclick={logout}>Log out</button>
		</span>
	</header>
{/if}

<main>
	{#if app.notice}
		<p class="notice">{app.notice} <button class="link" onclick={() => (app.notice = '')}>dismiss</button></p>
	{/if}
	{#if app.route.name === 'login' || !app.session}
		<Login />
	{:else if app.route.name === 'account'}
		<Account />
	{:else if app.session.must_change_password}
		<p>Change your temporary password first.</p>
	{:else if app.route.name === 'status'}
		<Status />
	{:else if app.route.name === 'quests'}
		<Quests query={app.route.query} />
	{:else if app.route.name === 'quest'}
		{#key app.route.query.path + '|' + (app.route.query.changeset ?? '')}
			<QuestEdit path={app.route.query.path ?? ''} changeset={app.route.query.changeset} data={app.route.query.data} />
		{/key}
	{:else if app.route.name === 'changesets'}
		<ChangeSets query={app.route.query} />
	{:else if app.route.name === 'changeset'}
		{#key app.route.params.id}
			<ChangeSet id={Number(app.route.params.id)} />
		{/key}
	{:else if app.route.name === 'audit'}
		<Audit />
	{:else if app.route.name === 'tokens'}
		<Tokens />
	{:else if app.route.name === 'content'}
		<Content />
	{:else if app.route.name === 'table'}
		{#key app.route.params.table}
			<Table table={app.route.params.table} query={app.route.query} />
		{/key}
	{:else if app.route.name === 'row'}
		{#key app.route.params.table + '|' + (app.route.query.key ?? '') + '|' + (app.route.query.new ?? '') + '|' + (app.route.query.like ?? '')}
			<Row table={app.route.params.table} query={app.route.query} />
		{/key}
	{:else if app.route.name === 'policy'}
		<Policy query={app.route.query} />
	{:else if app.route.name === 'admins'}
		<Admins />
	{:else if app.route.name === 'questdata'}
		<QuestData query={app.route.query} />
	{:else if app.route.name === 'questdataedit'}
		{#key (app.route.query.name ?? '') + '|' + (app.route.query.new ?? '')}
			<QuestDataEdit name={app.route.query.name ?? ''} query={app.route.query} />
		{/key}
	{:else if app.route.name === 'players' || app.route.name === 'accounts' || app.route.name === 'rules' || app.route.name === 'logs'}
		{#if can(app.route.name + '.read')}
			{#key app.route.name}
				<Operations page={app.route.name} />
			{/key}
		{:else}
			<p class="error">This page requires {app.route.name}.read.</p>
		{/if}
	{:else if app.route.name === 'live'}
		{#if can('cluster.read')}
			<LiveOps />
		{:else}
			<p class="error">Live ops requires cluster.read.</p>
		{/if}
	{:else if app.route.name === 'cluster'}
		<Cluster />
	{:else if app.route.name === 'deploy'}
		<Deploy />
	{:else}
		<h1>Not found</h1>
		<p><a href="#/status">Status</a></p>
	{/if}
</main>
