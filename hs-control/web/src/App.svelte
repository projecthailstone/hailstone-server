<script lang="ts">
	import { onMount } from 'svelte';
	import { app, api, can, socket } from './lib/state.svelte';
	import { go, parseHash, checkLeave } from './lib/router';
	import Login from './routes/Login.svelte';
	import Status from './routes/Status.svelte';
	import QuestApi from './components/QuestApi.svelte';
	import Quests from './routes/Quests.svelte';
	import QuestEdit from './routes/QuestEdit.svelte';
	import ChangeSets from './routes/ChangeSets.svelte';
	import ChangeSet from './routes/ChangeSet.svelte';
	import Audit from './routes/Audit.svelte';
	import Account from './routes/Account.svelte';
	import Tokens from './routes/Tokens.svelte';
	import Definitions from './routes/Definitions.svelte';
	import Content from './routes/Content.svelte';
	import Table from './routes/Table.svelte';
	import Row from './routes/Row.svelte';
	import Policy from './routes/Policy.svelte';
	import Admins from './routes/Admins.svelte';
	import QuestData from './routes/QuestData.svelte';
	import QuestDataEdit from './routes/QuestDataEdit.svelte';
	import Tools from './routes/Tools.svelte';
	import Chat from './routes/Chat.svelte';
	import Guilds from './routes/Guilds.svelte';
	import Storage from './routes/Storage.svelte';
	import QuestState from './routes/QuestState.svelte';
	import Configuration from './routes/Configuration.svelte';
	import ClientFiles from './routes/ClientFiles.svelte';
	import AssetViewer from './routes/AssetViewer.svelte';
	import ItemIcons from './routes/ItemIcons.svelte';
	import ZoneMap from './routes/ZoneMap.svelte';
	import NpcSearch from './routes/NpcSearch.svelte';
	import EvolutionBrowser from './components/EvolutionBrowser.svelte';
	import BotSpellLists from './routes/BotSpellLists.svelte';
	import NpcSpellLists from './routes/NpcSpellLists.svelte';
	import Merchants from './routes/Merchants.svelte';
	import Loot from './routes/Loot.svelte';
	import Tradeskills from './routes/Tradeskills.svelte';
	import Tasks from './routes/Tasks.svelte';
	import Factions from './routes/Factions.svelte';
	import SpawnEditor from './routes/SpawnEditor.svelte';
	import Crashes from './routes/Crashes.svelte';
	import Support from './routes/Support.svelte';
	import PlayerEvents from './routes/PlayerEvents.svelte';
	import Operations from './routes/Operations.svelte';
	import LiveOps from './routes/LiveOps.svelte';
	import Cluster from './routes/Cluster.svelte';
	import Crest from './components/Crest.svelte';
	import { navIcons } from './lib/navIcons';
	import { pickTheme, readTheme, themes } from './lib/theme';
	import NavSearch from './components/NavSearch.svelte';
	import Deploy from './routes/Deploy.svelte';
	import DraftPicker from './components/DraftPicker.svelte';

	onMount(() => {
		type Nav = { currentEntry: { index: number } | null };
		const nav = (window as Window & { navigation?: Nav }).navigation;
		const nativeIndex = (): number | undefined => {
			const i = nav?.currentEntry?.index;
			return i !== undefined && i >= 0 ? i : undefined;
		};
		const stamp = (navIdx: number) => history.replaceState({ ...history.state, navIdx }, '');

		let index: number = nativeIndex() ?? history.state?.navIdx ?? 0;
		let from = index; // position before the latest popstate
		let fresh = false; // latest popstate reached an unstamped entry
		let undoing: number | null = null; // navIdx targeted by the undo of a declined navigation
		stamp(index);
		app.route = parseHash(location.hash); // initial load: no guard check

		// Fires before hashchange, and alone for same-URL traversals and same-hash link clicks.
		const onPop = () => {
			from = index;
			const stored: number | undefined = history.state?.navIdx;
			fresh = stored === undefined;
			index = nativeIndex() ?? stored ?? index;
			if (stored !== index) stamp(index);
		};
		const onHash = (event: HashChangeEvent) => {
			// Without the native index, an unstamped entry with a new hash is the next one.
			const next: number = nativeIndex() ?? (fresh ? from + 1 : index);
			if (history.state?.navIdx !== next) stamp(next);
			index = next;
			if (next === undoing) { // undo completed
				undoing = null;
				return;
			}
			if (!checkLeave(location.hash)) {
				index = from;
				if (next !== from) {
					undoing = from;
					history.go(from - next);
				} else history.replaceState(history.state, '', event.oldURL);
				return;
			}
			app.route = parseHash(location.hash);
		};
		window.addEventListener('popstate', onPop);
		window.addEventListener('hashchange', onHash);
		return () => {
			window.removeEventListener('popstate', onPop);
			window.removeEventListener('hashchange', onHash);
		};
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

	const groups = $derived(
		[
			{ title: 'Server', items: [
				{ path: '/status', label: 'Status', show: can('status.read'), names: ['status'] },
				{ path: '/live', label: 'Live ops', show: can('cluster.read'), names: ['live'] },
				{ path: '/cluster', label: 'Cluster', show: can('cluster.read'), names: ['cluster'] },
				{ path: '/deploy', label: 'Deploy', show: can('deploy.read'), names: ['deploy'] },
			] },
			{ title: 'Players', items: [
				{ path: '/players', label: 'Players', show: can('players.read'), names: ['players'] },
				{ path: '/accounts', label: 'Game accounts', show: can('accounts.read'), names: ['accounts'] },
				{ path: '/guilds', label: 'Guilds', show: can('players.read'), names: ['guilds'] },
				{ path: '/storage', label: 'Player storage', show: can('players.read') && can('logs.read'), names: ['storage'] },
				{ path: '/quest-state', label: 'Quest state', show: can('players.read') && can('logs.read') && can('quests.edit'), names: ['quest-state'] },
				{ path: '/support', label: 'Support', show: can('players.read') && can('logs.read'), names: ['support'] },
				{ path: '/chat', label: 'Chat', show: can('players.read') && can('logs.read'), names: ['chat'] },
			] },
			{ title: 'World', items: [
				{ path: '/content', label: 'Content', show: can('content.read'), names: ['content', 'table', 'row', 'titles', 'flags', 'npc-search', 'npc-spell-lists', 'bot-spell-lists', 'evolving-items', 'spawn-editor', 'merchants', 'loot', 'factions', 'tasks', 'tradeskills'] },
				{ path: '/zone-map', label: 'Zone map', show: can('content.read'), names: ['zone-map'] },
				{ path: '/quests', label: 'Quests', show: can('quests.read'), names: ['quests', 'quest', 'quest-api'] },
				{ path: '/questdata', label: 'Quest data', show: can('content.read'), names: ['questdata', 'questdataedit'] },
				{ path: '/rules', label: 'Rules', show: can('rules.read'), names: ['rules'] },
				{ path: '/policy', label: 'Policy', show: can('content.read'), names: ['policy'] },
				{ path: '/tools', label: 'Tools', show: can('content.read'), names: ['tools'] },
			] },
			{ title: 'Changes', items: [
				{ path: '/changesets', label: 'Change sets', show: can('changes.read'), names: ['changesets', 'changeset'] },
				{ path: '/audit', label: 'Audit', show: can('audit.read'), names: ['audit'] },
			] },
			{ title: 'Client', items: [
				{ path: '/asset-viewer', label: 'Asset viewer', show: can('content.read'), names: ['asset-viewer'] },
				{ path: '/item-icons', label: 'Item icons', show: can('content.read'), names: ['item-icons'] },
				{ path: '/client-files', label: 'Client files', show: can('content.read') && can('changes.publish'), names: ['client-files'] },
			] },
			{ title: 'System', items: [
				{ path: '/logs', label: 'Logs', show: can('logs.read'), names: ['logs', 'local-logs', 'server-logs', 'player-events'] },
				{ path: '/crashes', label: 'Crashes', show: can('logs.read') && can('cluster.read'), names: ['crashes'] },
				{ path: '/configuration', label: 'Configuration', show: can('admins.manage') && can('logs.read'), names: ['configuration'] },
				{ path: '/admins', label: 'Admins', show: can('admins.manage'), names: ['admins'] },
			] },
			{ title: 'You', items: [
				{ path: '/account', label: 'Account', show: true, names: ['account'] },
				{ path: '/tokens', label: 'Tokens', show: true, names: ['tokens'] },
				{ path: '/guide', label: 'Guide', show: true, names: ['guide'] },
			] },
		]
			.map((g) => ({ ...g, items: g.items.filter((n) => n.show) }))
			.filter((g) => g.items.length),
	);
	const nav = $derived(groups.flatMap((g) => g.items));
	const current = $derived(nav.find((n) => n.names.includes(app.route.name)));

	let theme = $state(readTheme());
	let menu = $state(false); // the sidebar on a narrow screen
	$effect(() => {
		app.route; // a page was opened: the sidebar makes way
		menu = false;
	});
	$effect(() => {
		document.title = current ? `${current.label} · HS Control` : 'HS Control';
	});
</script>

{#if app.session && !app.session.must_change_password}
	<aside class="side" class:open={menu} id="side">
		<a class="brand" href="#/status"><Crest /> HS Control</a>
		<nav aria-label="Pages">
			{#each groups as g (g.title)}
				<h2>{g.title}</h2>
				{#each g.items as n (n.path)}
					<a href={'#' + n.path} class:active={n === current} aria-current={n === current ? 'page' : undefined}>
						<svg viewBox="0 0 24 24" aria-hidden="true"><path d={navIcons[n.path]} /></svg>{n.label}</a>
				{/each}
			{/each}
		</nav>
	</aside>
	{#if menu}<button class="side-shade" aria-label="Close the menu" onclick={() => (menu = false)}></button>{/if}
	<header class="top">
		<button class="menu" aria-expanded={menu} aria-controls="side" onclick={() => (menu = !menu)}>Menu</button>
		<NavSearch items={nav} />
		{#if can('changes.edit')}<DraftPicker />{/if}
		<span class="who">
			<label class="theme">
				<span>Theme</span>
				<select bind:value={theme} onchange={() => pickTheme(theme)}>
					{#each themes as t (t.id)}<option value={t.id}>{t.label}</option>{/each}
				</select>
			</label>
			<span class="live" class:on={app.socket === 'open'} title={'live updates: ' + app.socket}></span>
			<span>{app.session.admin.name} <span class="muted">({app.session.role})</span></span>
			<button onclick={logout}>Log out</button>
		</span>
	</header>
{/if}

<main class:framed={app.session && !app.session.must_change_password}>
	{#if app.notice}
		<p class="notice">{app.notice} <button class="link" onclick={() => (app.notice = '')}>dismiss</button></p>
	{/if}
	{#if app.route.name === 'login' || !app.session}
		<Login />
	{:else if app.route.name === 'account'}
		<Account />
	{:else if app.session.must_change_password}
		<p>Change your temporary password first.</p>
	{:else if app.route.name === 'crashes'}
		{#if can('logs.read') && can('cluster.read')}
			<Crashes />
		{:else}
			<p class="error">This page requires logs.read and cluster.read.</p>
		{/if}
	{:else if app.route.name === 'guide'}
		{#await import('./routes/Guide.svelte')}
			<p>Loading operator guide…</p>
		{:then module}
			<module.default slug={app.route.query.topic ?? ''} />
		{:catch}
			<p role="alert">The operator guide could not be loaded. Refresh the dashboard and retry.</p>
		{/await}
	{:else if app.route.name === 'status'}
		<Status />
	{:else if app.route.name === 'spawn-editor'}
		{#if can('content.read')}
			{#key app.route.query}
				<SpawnEditor query={app.route.query} />
			{/key}
		{:else}
			<p class="error">This page requires content.read.</p>
		{/if}
	{:else if app.route.name === 'tradeskills'}
		{#if can('content.read')}
			{#key app.route.query}
				<Tradeskills query={app.route.query} />
			{/key}
		{:else}
			<p class="error">This page requires content.read.</p>
		{/if}
	{:else if app.route.name === 'tasks'}
		{#if can('content.read')}
			{#key app.route.query}
				<Tasks query={app.route.query} />
			{/key}
		{:else}
			<p class="error">This page requires content.read.</p>
		{/if}
	{:else if app.route.name === 'factions'}
		{#if can('content.read')}
			{#key app.route.query}
				<Factions query={app.route.query} />
			{/key}
		{:else}
			<p class="error">This page requires content.read.</p>
		{/if}
	{:else if app.route.name === 'loot'}
		{#if can('content.read')}
			{#key app.route.query}
				<Loot query={app.route.query} />
			{/key}
		{:else}
			<p class="error">This page requires content.read.</p>
		{/if}
	{:else if app.route.name === 'merchants'}
		{#if can('content.read')}
			{#key app.route.query}
				<Merchants query={app.route.query} />
			{/key}
		{:else}
			<p class="error">This page requires content.read.</p>
		{/if}
	{:else if app.route.name === 'evolving-items'}
		{#if can('content.read')}
			<a href="#/content">Content</a> / <a href="#/content/items_evolving_details">All stages</a>
			<h1>Evolving items</h1>
			{#key app.route.query}
				<EvolutionBrowser query={app.route.query} />
			{/key}
		{:else}
			<p class="error">This page requires content.read.</p>
		{/if}
	{:else if app.route.name === 'bot-spell-lists'}
		{#if can('content.read')}
			{#key app.route.query}
				<BotSpellLists query={app.route.query} />
			{/key}
		{:else}
			<p class="error">This page requires content.read.</p>
		{/if}
	{:else if app.route.name === 'npc-spell-lists'}
		{#if can('content.read')}
			{#key app.route.query}
				<NpcSpellLists query={app.route.query} />
			{/key}
		{:else}
			<p class="error">This page requires content.read.</p>
		{/if}
	{:else if app.route.name === 'npc-search'}
		{#if can('content.read')}
			{#key app.route.query}
				<NpcSearch query={app.route.query} />
			{/key}
		{:else}
			<p class="error">This page requires content.read.</p>
		{/if}
	{:else if app.route.name === 'zone-map'}
		{#if can('content.read')}
			{#key app.route.query}
				<ZoneMap query={app.route.query} />
			{/key}
		{:else}
			<p class="error">This page requires content.read.</p>
		{/if}
	{:else if app.route.name === 'asset-viewer'}
		{#if can('content.read')}
			<AssetViewer />
		{:else}
			<p class="error">This page requires content.read.</p>
		{/if}
	{:else if app.route.name === 'item-icons'}
		{#if can('content.read')}
			<ItemIcons />
		{:else}
			<p class="error">This page requires content.read.</p>
		{/if}
	{:else if app.route.name === 'client-files'}
		{#if can('content.read') && can('changes.publish')}
			<ClientFiles />
		{:else}
			<p class="error">This page requires content.read and changes.publish.</p>
		{/if}
	{:else if app.route.name === 'configuration'}
		{#if can('admins.manage') && can('logs.read')}
			<Configuration />
		{:else}
			<p class="error">This page requires admins.manage and logs.read.</p>
		{/if}
	{:else if app.route.name === 'quest-state'}
		{#if can('quests.edit') && can('logs.read') && can('players.read')}
			<QuestState />
		{:else}
			<p class="error">This page requires quests.edit, logs.read and players.read.</p>
		{/if}
	{:else if app.route.name === 'quest-api'}
		{#if can('quests.read')}
			<h1>Lua quest API</h1>
			<p>Generated from this dashboard build’s Hailstone bindings. Parameter types are hints.
				An ellipsis indicates unspecified arguments. Availability depends on the script context and zone build.</p>
			{#await import('virtual:quest-api')}
				<p>Loading reference…</p>
			{:then reference}
				<QuestApi entries={reference.default} />
			{:catch}
				<p class="error">The reference could not be loaded. Refresh the dashboard and retry.</p>
			{/await}
		{:else}
			<p class="error">This page requires quests.read.</p>
		{/if}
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
	{:else if ['content', 'row', 'table'].includes(app.route.name) && !can('content.read')}
		<p class="error">This page requires content.read.</p>
	{:else if app.route.name === 'content'}
		<Content />
	{:else if app.route.name === 'titles' || app.route.name === 'flags'}
		{#if can('content.read')}
			{#key app.route.name}
				<Definitions kind={app.route.name} />
			{/key}
		{:else}
			<p class="error">Viewing titles and flags requires content.read.</p>
		{/if}
	{:else if app.route.name === 'table'}
		{#key app.route.params.table + (['items', 'spells_new'].includes(app.route.params.table) ? JSON.stringify(app.route.query) : '')}
			<Table table={app.route.params.table} query={app.route.query} />
		{/key}
	{:else if app.route.name === 'row'}
		{#key app.route.params.table + '|' + (app.route.query.key ?? '') + '|' + (app.route.query.new ?? '') + '|' + (app.route.query.like ?? '')}
			<Row table={app.route.params.table} query={app.route.query} />
		{/key}
	{:else if app.route.name === 'tools'}
		{#if can('content.read')}<Tools />{:else}<p class="error">This page requires content.read.</p>{/if}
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
	{:else if app.route.name === 'storage' || app.route.name === 'chat' || app.route.name === 'support'}
		{#if can('logs.read') && can('players.read')}
			{#if app.route.name === 'storage'}
				<Storage />
			{:else if app.route.name === 'chat'}
				{#key app.route}
					<Chat />
				{/key}
			{:else}
				<Support />
			{/if}
		{:else}
			<p class="error">This page requires logs.read and players.read.</p>
		{/if}
	{:else if app.route.name === 'server-logs'}
		{#if can('logs.read') && can('logs.files')}
			{#await import('./routes/ServerLogs.svelte')}
				<p>Loading log viewer…</p>
			{:then module}
				<module.default />
			{:catch}
				<p role="alert">Unable to open the server log viewer.</p>
			{/await}
		{:else}
			<p class="error">This page requires logs.read and logs.files.</p>
		{/if}
	{:else if app.route.name === 'local-logs'}
		{#if can('logs.read')}
			{#await import('./routes/LocalLogs.svelte')}
				<p>Loading log viewer…</p>
			{:then module}
				<module.default />
			{:catch}
				<p role="alert">Unable to open the local log viewer.</p>
			{/await}
		{:else}
			<p class="error">This page requires logs.read.</p>
		{/if}
	{:else if app.route.name === 'player-events'}
		{#if can('logs.read') && can('players.read')}
			<PlayerEvents />
		{:else}
			<p class="error">This page requires logs.read and players.read.</p>
		{/if}
	{:else if app.route.name === 'guilds'}
		{#if can('players.read')}<Guilds />{:else}<p class="error">This page requires players.read.</p>{/if}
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
