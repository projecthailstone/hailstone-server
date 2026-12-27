<script lang="ts">
	import LogCategories from '../components/LogCategories.svelte';
	import Motd from '../components/Motd.svelte';
	import RulesetManager from '../components/RulesetManager.svelte';
	import StoredRules from '../components/StoredRules.svelte';
	import CharacterGuildLink from '../components/CharacterGuildLink.svelte';
	import RepairZoneAccess from '../components/RepairZoneAccess.svelte';
	import RepairCharacter from '../components/RepairCharacter.svelte';
	import { positiveId } from '../lib/playerSupport';
	import RuleFilters from '../components/RuleFilters.svelte';
	import { onMount } from 'svelte';
	import { api, app, can } from '../lib/state.svelte';
	import { href } from '../lib/router';
	import { when, errorText } from '../lib/format';
	import { expectedMoveItemId, generalBagChildIndex, generalBagChildSlot, generalBagParentSlot, playerInventoryEditSlot, playerInventoryItemEditable, PLAYER_CURSOR_SLOT } from '../lib/liveInventory';

	type Section = 'players' | 'rules' | 'logs' | 'accounts';
	type Player = {
		id: number; name: string; zone: number; instance: number; level: number; state: string; selection: string;
		class_id?: number; class_name?: string; race?: number; race_name?: string;
		guild_id?: number; guild_name?: string; client_version?: number; client_name?: string;
	};
	type LiveItem = { index:number; slot:number; bag_slot:number; parent_index:number; item_id:number; name:string; icon:number; charges:number; attuned:boolean; tint:number; bag_slots:number; augments:number[] };
	type Inspection = { status:string; kind:number; editable:boolean; truncated:boolean; cursor_locked:boolean; possessions_mask:string; coin:{platinum:number;gold:number;silver:number;copper:number}; items:LiveItem[] };
	type Account = { id: number; name: string; status: string; action: 'ban' | 'unban' | '' };
	type Event = { id: string; at: string; node: string; process: string; kind: string; pid: string; exit: string; signal: string; zone: string };
	type ZoneRule = { zone: string; zone_id: number; instance_id: number; ruleset_id: number | null; age_s: number };
	import type { RuntimeRules as Rules } from '../lib/api-types';
	import { validReason } from '../lib/definitions';
	import { editableType, ruleChange, ruleFilters, ruleNames, ruleProblem } from '../lib/runtimeRules';
	let { page }: {page: Section} = $props();
	const titles = { players: 'Online players', rules: 'Runtime rules', logs: 'Process logs', accounts: 'Game accounts' };
	let filter = $state(app.route.query.q || '');
	const selectedCharacter = $derived(page === 'players' ? positiveId(app.route.query.character) : 0);
	let hours = $state(24);
	let offset = $state(0);
	let more = $state(false);
	let error = $state('');
	let note = $state('');
	let busy = $state(false);
	let filters = $derived(ruleFilters(app.route.query));
	let players = $state<Player[]>([]);
	let inspection = $state<{id:number; data:Inspection} | undefined>();
	let accounts = $state<Account[]>([]);
	let events = $state<Event[]>([]);
	let rules = $state<Rules>();
	let zoneRules = $state<ZoneRule[] | undefined>();
	let editing = $state('');
	let ruleValue = $state('');
	let reason = $state('');
	const manageRules = $derived(can('rules.read') && can('cluster.manage'));
	const ruleType = $derived(rules && editableType(rules, editing));
	const problem = $derived(ruleType ? ruleProblem(ruleType, ruleValue) : '');
	const allowSave = $derived(manageRules && ruleType && !busy && !problem && validReason(reason) && rules?.stored[editing] !== ruleValue);

	function editRule(name: string) {
		editing = name;
		reason = note = error = '';
		ruleValue = rules?.stored[name] ?? rules?.values[name] ?? '';
		if (ruleType === 'bool') {
			if (ruleValue === '1') ruleValue = 'true';
			if (ruleValue === '0') ruleValue = 'false';
		}
	}

	async function saveRule() {
		if (!rules || !allowSave || !confirm(`Store ${editing} = ${ruleValue} in ruleset ${rules.name}? Reload rules separately to apply this change.`)) return;
		busy = true;
		error = note = '';
		try {
			const body = ruleChange(rules, editing, ruleValue, reason);
			const result = await api.call<{message: string}>('POST rules', {body});
			editing = reason = '';
			note = result.message;
		} catch (e) { error = errorText(e); return; }
		finally { busy = false; }
		await load();
	}
	const names = $derived(rules ? ruleNames(rules, filters, editing) : []);

	async function load(start = 0, keepBusy = false) {
		if (busy && !keepBusy) return;
		busy = true;
		error = '';
		more = false;
		offset = start;
		const query = { q: filter.trim(), offset };
		players = []; inspection = undefined; accounts = []; events = []; rules = undefined; zoneRules = undefined;
		try {
			if (page === 'players') {
				const result = await api.call<{rows: Player[]; total: number}>('GET players', {query});
				players = result.rows;
				more = start + 50 < result.total;
			} else if (page === 'accounts') {
				const result = await api.call<{rows: Account[]; more: boolean}>('GET accounts', {query});
				accounts = result.rows;
				more = result.more;
			} else if (page === 'logs') {
				const result = await api.call<{rows: Event[]; more: boolean}>('GET logs', {query: {...query, hours}});
				events = result.rows;
				more = result.more;
			} else {
				rules = await api.call<Rules>('GET rules');
				try { zoneRules = (await api.call<{zones: ZoneRule[]}>('GET rule-zones')).zones; }
				catch { zoneRules = undefined; }
			}
		} catch (e) { error = errorText(e); }
		finally { if (!keepBusy) busy = false; }
	}

	async function act(row: Player | Account, action: string) {
		if (busy) return;
		let position: {x:number; y:number; z:number} | undefined;
		if (action === 'teleport' || action === 'summon') {
			if (!('selection' in row)) return;
			const read = (axis: string) => prompt(`Same-zone ${action} for ${row.name}: enter destination ${axis}.`);
			const values = [read('X'), read('Y'), read('Z')];
			if (values.some(value => value === null || !value.trim())) return;
			const numbers = values.map(Number);
			if (numbers.some(value => !Number.isFinite(value) || Math.abs(value) > 100000)) {
				error = 'Coordinates are outside the allowed numeric range.';
				return;
			}
			position = {x:numbers[0], y:numbers[1], z:numbers[2]};
		}
		const message = action === 'message' ? prompt('Message for ' + row.name + ' (up to 200 bytes)')?.trim() : '';
		const reason = action === 'ban' ? prompt('Permanent ban reason for ' + row.name + ' (1–200 bytes)')?.trim() : '';
		const confirmation = (action === 'teleport' || action === 'summon') && position
			? `${action === 'summon' ? 'Summon' : 'Teleport'} ${row.name} (#${row.id}) within its current zone to X ${position.x}, Y ${position.y}, Z ${position.z}? Its current heading will be preserved.`
			: action === 'kill'
				? `Kill ${row.name} (#${row.id})? This is a real death, which can leave a corpse and cost experience.`
			: action === 'ban'
				? `Permanently ban ${row.name} (#${row.id}) for: ${reason}? This blocks future logins and disconnects the current session.`
			: action + ' ' + row.name + ' (#' + row.id + ')?';
		if (action === 'message' ? !message : action === 'ban' ? !reason || reason.length > 200 || /[\x00-\x1f\x7f]/.test(reason) || !confirm(confirmation) : !confirm(confirmation)) return;
		busy = true;
		error = note = '';
		try {
			const result = 'selection' in row
				? await api.call<{message: string}>(action === 'heal' ? 'POST players/heal' : action === 'teleport' ? 'POST players/teleport' : action === 'summon' ? 'POST players/summon' : action === 'kill' ? 'POST players/kill' : action === 'ban' ? 'POST players/ban' : 'POST players/action', {body: {id:row.id, selection:row.selection, action, ...(message ? {message} : {}), ...(reason ? {reason} : {}), ...(position ? {position} : {})}})
				: await api.call<{message: string}>('POST accounts/moderate', {body: {id:row.id, action}});
			note = row.name + ' — ' + result.message;
		} catch (e) { error = errorText(e); return; }
		finally { busy = false; }
		await load(offset);
	}
	async function inspect(row: Player) {
		if (busy || !row.selection) return;
		busy = true;
		error = note = '';
		inspection = undefined;
		try {
			const data = await api.call<Inspection>('POST players/inspect', {body: {id:row.id, selection:row.selection}});
			inspection = {id:row.id, data};
		} catch (e) { error = errorText(e); }
		finally { busy = false; }
	}
	async function moveLiveItem(row: Player, item: LiveItem) {
		const fromSlot = itemSlot(item);
		if (busy || !inspection?.data.editable || fromSlot === undefined ||
			!playerInventoryItemEditable(fromSlot, inspection.data.cursor_locked, item.bag_slots > 0, inspection.data.possessions_mask)) return;
		const raw = prompt(`Move ${item.name} (item ${item.item_id}) from slot ${fromSlot}. Enter destination slot (equipment/carried 0–32, empty cursor 33, general bag child 251–350).`);
		if (raw === null) return;
		const toSlot = Number(raw.trim());
		if (!Number.isInteger(toSlot) || toSlot === fromSlot || !playerInventoryEditSlot(toSlot, inspection.data.possessions_mask)) {
			error = 'Choose a different enabled equipment, carried, cursor or general bag child slot.';
			return;
		}
		const expectedTo = expectedMoveItemId(inspection.data.items, toSlot, inspection.data.truncated);
		if (expectedTo === undefined) {
			error = 'The inventory snapshot is truncated, so this destination cannot be confirmed. Inspect the player after reducing the inventory size before moving items.';
			return;
		}
		if (expectedTo && (toSlot === PLAYER_CURSOR_SLOT || fromSlot === PLAYER_CURSOR_SLOT)) {
			error = 'Cursor moves need an empty destination.';
			return;
		}
		if (expectedTo && fromSlot <= 22 && toSlot > 22) {
			error = 'To swap with a worn item, move the replacement onto the equipment slot.';
			return;
		}
		if (!confirm(`Move item ${item.item_id} from slot ${fromSlot} to slot ${toSlot}${expectedTo ? `, swapping with item ${expectedTo}` : ''}? The server will reject it if either slot changed.`)) return;
		busy = true;
		error = note = '';
		try {
			const roster = await api.call<{rows:Player[];total:number}>('GET players', {query: {q: filter.trim(), offset}});
			players = roster.rows;
			const current = roster.rows.find(player => player.id === row.id);
			if (!current?.selection) throw new Error('Player session changed or is no longer selectable. Refresh before retrying.');
			const result = await api.call<{message:string}>('POST players/inventory/move', {body: {
				id: current.id, selection: current.selection, action: 'move_item', from_slot: fromSlot, to_slot: toSlot,
				expected_from_item_id: item.item_id, expected_to_item_id: expectedTo,
			}});
			note = `${current.name}: ${result.message}`;
		} catch (e) {
			const failure = `Move outcome may be unknown: ${errorText(e)} Refresh the player inventory before retrying.`;
			await load(offset, true);
			error = failure;
			return;
		}
		finally { busy = false; }
		await load(offset);
		const refreshed = players.find(player => player.id === row.id);
		if (refreshed) await inspect(refreshed);
	}
	async function removeLiveItem(row: Player, item: LiveItem) {
		const slot = itemSlot(item);
		if (busy || !inspection?.data.editable || slot === undefined ||
			!playerInventoryItemEditable(slot, inspection.data.cursor_locked, item.bag_slots > 0, inspection.data.possessions_mask)) return;
		const inventory = inspection.data.items;
		const hasContents = inventory.some(candidate => candidate.parent_index === item.index);
		const forceEmpty = item.bag_slots > 0 && (hasContents || inspection.data.truncated);
		const confirmation = forceEmpty
			? `This bag contains ${hasContents ? 'items' : 'possibly hidden items'}. Delete ${item.name} and everything inside it from ${row.name}'s slot ${slot}? This permanently destroys the bag contents.`
			: `Remove ${item.name} (item ${item.item_id}) from ${row.name}'s inventory slot ${slot}? This destroys the item.`;
		if (!confirm(`${confirmation} The server will reject the request if the slot changed.`)) return;
		busy = true;
		error = note = '';
		try {
			const roster = await api.call<{rows:Player[];total:number}>('GET players', {query: {q: filter.trim(), offset}});
			players = roster.rows;
			const current = roster.rows.find(player => player.id === row.id);
			if (!current?.selection) throw new Error('Player session changed or is no longer selectable. Refresh before retrying.');
			const result = await api.call<{message:string}>('POST players/inventory/remove', {body: {
				id: current.id, selection: current.selection, action: 'remove_item', slot, expected_item_id: item.item_id, force_empty: forceEmpty,
			}});
			note = `${current.name}: ${result.message}`;
		} catch (e) {
			const failure = `Removal outcome may be unknown: ${errorText(e)} Refresh the player inventory before retrying.`;
			await load(offset, true);
			error = failure;
			return;
		}
		finally { busy = false; }
		await load(offset);
		const refreshed = players.find(player => player.id === row.id);
		if (refreshed) await inspect(refreshed);
	}
	async function setLiveCoin(row: Player) {
		if (busy || !inspection?.data.editable) return;
		const currentCoin = inspection.data.coin;
		const raw = prompt('Set carried coin as platinum, gold, silver, copper (comma separated).',
			`${currentCoin.platinum}, ${currentCoin.gold}, ${currentCoin.silver}, ${currentCoin.copper}`);
		if (raw === null) return;
		const values = raw.split(',').map(value => value.trim());
		const amounts = values.map(value => /^\d+$/.test(value) ? Number(value) : NaN);
		if (amounts.length !== 4 || amounts.some(value => !Number.isSafeInteger(value) || value < 0 || value > 2_000_000_000)) {
			error = 'Enter four whole coin amounts from 0 to 2,000,000,000.';
			return;
		}
		if (!confirm(`Set ${row.name}'s carried coin to ${amounts[0]} pp, ${amounts[1]} gp, ${amounts[2]} sp, ${amounts[3]} cp?`)) return;
		busy = true;
		error = note = '';
		try {
			const roster = await api.call<{rows:Player[];total:number}>('GET players', {query: {q: filter.trim(), offset}});
			players = roster.rows;
			const current = roster.rows.find(player => player.id === row.id);
			if (!current?.selection) throw new Error('Player session changed or is no longer selectable. Refresh before retrying.');
			const [platinum, gold, silver, copper] = amounts;
			const result = await api.call<{message:string}>('POST players/inventory/coin', {body: {
				id: current.id, selection: current.selection, action: 'set_coin', platinum, gold, silver, copper,
			}});
			note = `${current.name}: ${result.message}`;
		} catch (e) {
			const failure = `Coin update outcome may be unknown: ${errorText(e)} Refresh the player inventory before retrying.`;
			await load(offset, true);
			error = failure;
			return;
		} finally { busy = false; }
		await load(offset);
		const refreshed = players.find(player => player.id === row.id);
		if (refreshed) await inspect(refreshed);
	}
	function itemSlot(item: LiveItem): number | undefined {
		if (item.parent_index < 0) return item.slot;
		if (item.slot === PLAYER_CURSOR_SLOT) return undefined;
		return generalBagChildSlot(item.slot, item.bag_slot);
	}
	function parseEditNumber(raw: string, allowNegative = false): number | undefined {
		const value = Number(raw.trim());
		return Number.isInteger(value) && (allowNegative || value >= 0) && value <= 0xffffffff ? value : undefined;
	}
	async function editLiveItem(row: Player, existing?: LiveItem, update = false) {
		if (busy || !inspection?.data.editable) return;
		let slot: number;
		let expectedItem = 0;
		let selectedCurrent = existing;
		if (existing) {
			const resolved = itemSlot(existing);
			if (resolved === undefined) { error = 'Cursor bag contents cannot be edited.'; return; }
			slot = resolved;
			expectedItem = existing.item_id;
		} else {
			const rawSlot = prompt('RoF2 inventory slot ID (equipment/carried 0–32, cursor 33, general bag child slots 251–350)');
			if (rawSlot === null) return;
			const parsedSlot = parseEditNumber(rawSlot);
			if (parsedSlot === undefined || !playerInventoryEditSlot(parsedSlot, inspection.data.possessions_mask)) { error = 'Choose an enabled equipment, carried, cursor-front, or general bag slot.'; return; }
			slot = parsedSlot;
			const current = inspection.data.items.find(item => itemSlot(item) === slot);
			selectedCurrent = current;
			if (!current && inspection.data.truncated) { error = 'The inventory snapshot is truncated, so this slot cannot be confirmed empty. Refresh with a smaller inventory before placing an item.'; return; }
			if (current) expectedItem = current.item_id;
		}
		const bagParentSlot = generalBagParentSlot(slot);
		if (bagParentSlot !== undefined) {
			const parent = inspection.data.items.find(item => item.parent_index === -1 && item.slot === bagParentSlot && item.bag_slots > 0);
			const bagIndex = generalBagChildIndex(slot);
			if (!parent || bagIndex === undefined || bagIndex >= parent.bag_slots) {
				error = 'That bag child slot is outside the current bag capacity. Refresh the inventory before editing.';
				return;
			}
		}
		if (!playerInventoryItemEditable(slot, inspection.data.cursor_locked, (selectedCurrent?.bag_slots ?? 0) > 0, inspection.data.possessions_mask)) {
			error = inspection.data.cursor_locked ? 'The cursor queue is locked; refresh after the cursor queue is clear.' : 'Cursor bags cannot be edited.';
			return;
		}
		if (update && !existing) return;
		const body: Record<string, unknown> = {
			id: row.id, selection: row.selection, action: update ? 'update_item' : 'set_item', slot,
			expected_item_id: expectedItem,
		};
		if (update && existing) {
			const charges = prompt('Charges (blank keeps current; -1 only retains an existing unlimited item)', String(existing.charges));
			if (charges === null) return;
			if (charges.trim()) {
				const value = parseEditNumber(charges, true);
				if (value === undefined || (value !== -1 && (value < 0 || value > 32766))) { error = 'Charges must be -1 or 0–32766.'; return; }
				body.charges = value;
			}
			const attuned = prompt('Attuned? Enter yes/no, or leave blank to keep current.', existing.attuned ? 'yes' : 'no');
			if (attuned === null) return;
			if (attuned.trim()) {
				if (!/^(yes|no|true|false)$/i.test(attuned.trim())) { error = 'Attuned must be yes or no.'; return; }
				body.attuned = /^(yes|true)$/i.test(attuned.trim());
			}
			const color = prompt('Tint as decimal or 0x hex (blank keeps current).', String(existing.tint));
			if (color === null) return;
			if (color.trim()) {
				const value = Number(color.trim());
				if (!Number.isInteger(value) || value < 0 || value > 0xffffffff) { error = 'Tint must be an unsigned 32-bit value.'; return; }
				body.color = value;
			}
			const augments = prompt('Augment IDs in socket order, comma-separated; blank keeps current, "clear" removes all.', existing.augments.join(','));
			if (augments === null) return;
			if (augments.trim()) {
				if (augments.trim().toLowerCase() === 'clear') body.augments = [];
				else {
					const values = augments.split(',').map(value => parseEditNumber(value));
					if (values.length > 6 || values.some(value => value === undefined)) { error = 'Enter at most six nonnegative augment IDs.'; return; }
					body.augments = values;
				}
			}
		} else {
			const itemIdRaw = prompt('Item ID to place.', '');
			if (itemIdRaw === null) return;
			const itemId = parseEditNumber(itemIdRaw);
			if (itemId === undefined || itemId === 0) { error = 'Enter a positive item ID.'; return; }
			const chargesRaw = prompt('Charges (0–32766; stack quantity must be at least 1 and within stack size).', '1');
			if (chargesRaw === null) return;
			const charges = parseEditNumber(chargesRaw);
			if (charges === undefined || charges > 32766) { error = 'Charges must be between 0 and 32766.'; return; }
			const attuned = prompt('Attuned? Enter yes or no.', 'no');
			if (attuned === null) return;
			if (!/^(yes|no|true|false)$/i.test(attuned.trim())) { error = 'Attuned must be yes or no.'; return; }
			body.item_id = itemId;
			body.charges = charges;
			body.attuned = /^(yes|true)$/i.test(attuned.trim());
		}
		const verb = update ? 'Update' : 'Set item in';
		if (!confirm(`${verb} ${existing?.name ?? 'inventory slot'} ${slot} for ${row.name}? The server will reject stale item IDs.`)) return;
		busy = true;
		error = note = '';
		try {
			const roster = await api.call<{rows:Player[];total:number}>('GET players', {query: {q: filter.trim(), offset}});
			players = roster.rows;
			const current = roster.rows.find(player => player.id === row.id);
			if (!current?.selection) throw new Error('Player session changed or is no longer selectable. Refresh before retrying.');
			body.id = current.id;
			body.selection = current.selection;
			const result = await api.call<{message:string}>('POST players/inventory/item', {body});
			note = `${current.name}: ${result.message}`;
		} catch (e) {
			const failure = `Item edit outcome may be unknown: ${errorText(e)} Refresh the player inventory before retrying.`;
			await load(offset, true);
			error = failure;
			return;
		} finally { busy = false; }
		await load(offset);
		const refreshed = players.find(player => player.id === row.id);
		if (refreshed) await inspect(refreshed);
	}
	function liveSlot(item: LiveItem) {
		if (item.parent_index >= 0) return item.slot < 0 ? `Cursor item ${item.parent_index} / bag ${item.bag_slot}` : `${item.slot} / bag ${item.bag_slot}`;
		return item.slot < 0 ? `Cursor item ${item.index}` : String(item.slot);
	}
	onMount(() => { void load(); });
</script>

<h1>{titles[page]}</h1>
{#if selectedCharacter}
	{#key selectedCharacter}
		<CharacterGuildLink character={selectedCharacter} />
		<RepairCharacter character={selectedCharacter} />
		<RepairZoneAccess character={selectedCharacter} />
		{#if can('logs.read')}<p><a href={href('/storage', {character: selectedCharacter})}>Player storage and repairs</a></p>{/if}
	{/key}
{/if}
{#if page === 'logs' && can('logs.read') && can('players.read')}<p><a href="#/player-events">Player event logs</a></p>{/if}
{#if page === 'logs' && can('logs.read') && can('logs.files')}<p><a href="#/server-logs">Server logs</a></p>{/if}
{#if page === 'logs' && can('logs.read')}<p><a href="#/local-logs">Review local logs</a></p><LogCategories />{/if}
{#if page === 'rules' && can('rules.read')}<Motd /><RulesetManager active={rules?.id} /><StoredRules active={rules?.id} />{/if}
<form class="row" onsubmit={(e) => { e.preventDefault(); note = ''; void load(); }}>
	{#if page === 'rules'}
		<RuleFilters {filters} disabled={busy || !!editing} apply={next => filters = next} />
	{:else}
		<label>{page === 'logs' ? 'Process' : 'Name'}
			<input type="search" maxlength="64" bind:value={filter} disabled={busy} />
		</label>
	{/if}
	{#if page === 'logs'}
		<label>Window <select bind:value={hours} disabled={busy}>
			<option value={1}>Last hour</option><option value={24}>Last day</option>
			<option value={168}>Last week</option><option value={720}>Last 30 days</option>
		</select></label>
	{/if}
	<button disabled={busy || !!editing}>{busy ? 'Loading…' : 'Search / refresh'}</button>
</form>
{#if error}<p class="error" role="alert">{error}</p>{/if}
{#if note}<p class="notice" role="status">{note}</p>{/if}
{#if page === 'players'}
	<p class="muted">Refresh before acting. Only ordinary players with an active session can receive a message, be kicked, or use audited same-zone player movement when live actions are enabled. Summon uses operator-entered coordinates; it is not a 3D Play Mode camera control.</p>
	<table><thead><tr><th>Character</th><th>Level</th><th>Class</th><th>Race</th><th>Guild</th><th>Client</th><th>Zone ID</th><th>Instance</th><th>State</th><th>Actions</th></tr></thead>
	<tbody>{#each players as p}
		<tr><td>{p.name} (#{p.id})</td><td>{p.level}</td>
			<td>{p.class_name || p.class_id || '—'}</td><td>{p.race_name || p.race || '—'}</td>
			<td>{#if p.guild_id && p.guild_id !== 4294967295}<a href={href('/guilds', {id: p.guild_id})}>{p.guild_name || p.guild_id}</a>{:else}Unguilded{/if}</td>
			<td>{p.client_name || p.client_version || '—'}</td><td>{p.zone}</td><td>{p.instance}</td><td>{p.state}</td>
			<td>{#if can('players.inspect') && p.selection}
				<button disabled={busy} onclick={() => inspect(p)}>Inspect</button>
			{/if}{#if can('players.manage') && p.selection}
				<button disabled={busy} onclick={() => act(p,'message')}>Message</button>
				<button disabled={busy} onclick={() => act(p,'kick')}>Kick</button>
			{/if}{#if can('live.actions.manage') && p.selection}
				<button disabled={busy} onclick={() => act(p,'heal')}>Restore health</button>
				<button disabled={busy} onclick={() => act(p,'teleport')}>Teleport in zone</button>
				<button disabled={busy} onclick={() => act(p,'summon')}>Summon to coordinates</button>
				<button disabled={busy} onclick={() => act(p,'kill')}>Kill player</button>
				<button disabled={busy} onclick={() => act(p,'ban')}>Permanently ban</button>
			{/if}</td></tr>
		{#if inspection?.id === p.id}
			<tr><td colspan="10">
				<h2>Live inventory for {p.name}</h2>
				<p class="muted">Live snapshot · carried coin: {inspection.data.coin.platinum} pp, {inspection.data.coin.gold} gp, {inspection.data.coin.silver} sp, {inspection.data.coin.copper} cp. {inspection.data.editable ? 'Whole-item moves, swaps and confirmed removals are available for equipment and top-level carried slots. Item set/update supports equipment, carried slots and general bag children; cursor edits require an unlocked cursor.' : 'Read-only player inspection.'}{inspection.data.cursor_locked ? ' Cursor queue is locked.' : ''}</p>
				{#if inspection.data.editable}<button disabled={busy} onclick={() => setLiveCoin(p)}>Set carried coin</button> <button disabled={busy} onclick={() => editLiveItem(p)}>Set item in slot…</button>{/if}
				{#if inspection.data.truncated}<p class="muted">Inventory display is truncated at the safety limit.</p>{/if}
				<table><thead><tr><th>Slot</th><th>Item</th><th>ID</th><th>Charges</th><th>Attuned</th><th>Tint</th><th>Augments</th>{#if inspection.data.editable}<th>Action</th>{/if}</tr></thead>
				<tbody>{#each inspection.data.items as item}
					<tr><td>{liveSlot(item)}</td>
						<td>{item.name}</td><td>{item.item_id}</td><td>{item.charges}</td><td>{item.attuned ? 'Yes' : 'No'}</td><td>{item.tint}</td>
						<td>{item.augments.filter(id => id > 0).join(', ') || '—'}</td>
						{#if inspection.data.editable}<td>
							{#if playerInventoryItemEditable(itemSlot(item) ?? -1, inspection.data.cursor_locked, item.bag_slots > 0, inspection.data.possessions_mask)}
								<button disabled={busy} onclick={() => editLiveItem(p, item, true)}>Update</button>
								<button disabled={busy} onclick={() => editLiveItem(p, item)}>Set / replace</button>
							{/if}
							{#if playerInventoryItemEditable(itemSlot(item) ?? -1, inspection.data.cursor_locked, item.bag_slots > 0, inspection.data.possessions_mask)}
								<button disabled={busy} onclick={() => moveLiveItem(p, item)}>Move / swap</button>
							{/if}
							{#if playerInventoryItemEditable(itemSlot(item) ?? -1, inspection.data.cursor_locked, item.bag_slots > 0, inspection.data.possessions_mask)}
								<button disabled={busy} onclick={() => removeLiveItem(p, item)}>Remove</button>
							{/if}
						</td>{/if}</tr>
				{/each}</tbody></table>
			</td></tr>
		{/if}
	{/each}</tbody></table>
{:else if page === 'accounts'}
	<p class="muted">Bans block future logins. To end a current session, use Players. Staff and linked accounts are protected.</p>
	<table><thead><tr><th>ID</th><th>Account</th><th>Status</th><th>Actions</th></tr></thead>
	<tbody>{#each accounts as a}
		<tr><td>{a.id}</td><td>{a.name}</td><td>{a.status}</td><td>
			{#if can('accounts.manage') && a.action}
				<button disabled={busy} onclick={() => act(a,a.action)}>{a.action === 'ban' ? 'Ban' : 'Unban'}</button>
			{/if}
		</td></tr>
	{/each}</tbody></table>
{:else if page === 'logs'}
	<p class="muted">Process lifecycle events, newest first. Raw log messages and command arguments are excluded.</p>
	<table><thead><tr><th>Time</th><th>Node</th><th>Process</th><th>PID</th><th>Event</th><th>Exit</th><th>Signal</th><th>Zone</th></tr></thead>
	<tbody>{#each events as e}
		<tr><td>{when(Number(e.at))}</td><td>{e.node}</td><td>{e.process}</td><td>{e.pid}</td><td>{e.kind}</td><td>{e.exit}</td><td>{e.signal}</td><td>{e.zone}</td></tr>
	{/each}</tbody></table>
{:else if rules}
	<p>World ruleset {rules.name} (#{rules.id}) · <span role="status">{names.length} of {Object.keys(rules.values).length} rules shown</span></p>
	<section aria-labelledby="zone-rules-heading">
		<h2 id="zone-rules-heading">Zone active ruleset IDs</h2>
		<p class="muted">IDs identify the ruleset selected in each reporting zone; they do not confirm that its effective values match the database. Reports refresh at most every five seconds after a change and at least every 30 seconds. Older zones or unsupported Worlds may not report.</p>
		{#if zoneRules === undefined}<p class="muted">Per-zone reports are unavailable from this World.</p>
		{:else if zoneRules.length === 0}<p class="muted">No zone reports are available.</p>
		{:else}
		<table><thead><tr><th>Zone</th><th>Zone ID</th><th>Instance</th><th>Active ruleset ID</th><th>Report age</th></tr></thead>
		<tbody>{#each zoneRules as z}
			<tr><td>{z.zone || 'Unreported'}</td><td>{z.zone_id}</td><td>{z.instance_id}</td><td>{z.ruleset_id ?? 'Unreported'}</td><td>{z.age_s}s</td></tr>
		{/each}</tbody></table>
		{/if}
	</section>
	<p class="muted">Saving a rule writes an audited override. {#if can('cluster.read')}Use <a href="#/cluster">Cluster → Server reloads</a> to dispatch a rules reload.{/if} Stored text may differ in formatting. Reload rules on each affected process after changes and verify any startup-only settings after restart.</p>
	<table><thead><tr><th>Rule</th><th>Type</th><th>World now</th><th>Stored override</th><th>Compiled description</th><th>Actions</th></tr></thead>
	<tbody>{#each names as name}
		<tr><td>{name}</td><td>{editableType(rules, name) ?? 'Unknown'}</td>
			<td class="any">{editableType(rules, name) === 'string' ? 'String value is not returned by World' : rules.values[name]}</td>
			<td class="any" class:warn={rules.stored[name] !== undefined && rules.stored[name] !== rules.values[name]}>{rules.stored[name] ?? 'Inherited or default'}</td>
			<td>{rules.notes?.[name] || '—'}</td>
			<td>{#if manageRules && editableType(rules, name)}
				<button aria-label={'Edit ' + name} disabled={busy || !!editing} onclick={() => editRule(name)}>Edit</button>
			{/if}</td>
		</tr>
		{#if editing === name && ruleType && manageRules}
			<tr><td colspan="6">
				<form class="row" onsubmit={(event) => { event.preventDefault(); void saveRule(); }}>
					<label>New override ({ruleType})
						{#if ruleType === 'bool'}
							<select id="rule-value" bind:value={ruleValue} disabled={busy}>
								<option value="true">true</option><option value="false">false</option>
							</select>
						{:else if ruleType === 'string'}
							<textarea id="rule-value" bind:value={ruleValue} maxlength="65535" rows="4" disabled={busy}></textarea>
						{:else}
							<input id="rule-value" bind:value={ruleValue} disabled={busy} />
						{/if}
					</label>
					<label>Reason (1–200 bytes) <input id="rule-reason" bind:value={reason} disabled={busy} /></label>
					<button disabled={!allowSave}>Save rule</button>
					<button type="button" disabled={busy} onclick={() => editRule('')}>Close editor</button>
				</form>
				{#if problem}<p class="error">{problem}</p>{/if}
			</td></tr>
		{/if}
	{/each}</tbody></table>
{/if}
{#if !busy && !error && !(players.length || accounts.length || events.length || names.length)}<p>No matching records.</p>{/if}
{#if page !== 'rules'}
	<div class="row">
		<button disabled={busy || !offset} onclick={() => load(offset-50)}>Previous</button>
		Page {offset / 50 + 1}
		<button disabled={busy || !more} onclick={() => load(offset+50)}>Next</button>
	</div>
{/if}
