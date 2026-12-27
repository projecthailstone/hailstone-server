<script lang="ts">
	import { onMount, onDestroy } from 'svelte';
	import { api, can, socket } from '../lib/state.svelte';
	import type { TableDesc, LiveLootSnapshot, ZoneDetail, ZonePage, ZoneSummary, ZonePaths } from '../lib/api-types';
	import { errorText } from '../lib/format';
	import { zoneNpcs } from '../lib/npcSearch';
	import { liveLootChargeEdit } from '../lib/liveLoot';
	import { applyLiveFrame, npcActionRequest } from '../lib/liveMap';
	import LiveTerrain from '../lib/LiveTerrain.svelte';
	import PlacementEditor from '../components/PlacementEditor.svelte';
	import PathEditor from '../components/PathEditor.svelte';
	import ZoneCopy from '../components/ZoneCopy.svelte';
	import { zoneRowLink } from '../lib/zoneCopy';
	import {
		pointKey, pointName, pointLink, pointKinds, pointProblem, safePoint, plot, centerView, zoom,
		width, height, home, gridPoints, gridSegments, zoneMatches, zoneProblem, type MapPoint,
	} from '../lib/zoneMap';

	const read = $derived(can('content.read'));
	const editable = $derived(can('changes.edit'));
	let { query = {} }: { query?: Record<string, string> } = $props();
	const empty = { q: '', expansion: '', bind: '', combat: '', min_level: '', zone_type: '', outdoor: '', hotzone: '' };
	let filters = $state({ ...empty });
	let applied = $state({ ...empty });
	let offset = $state(0);
	let page = $state.raw<ZonePage | null>(null);
	let detail = $state.raw<ZoneDetail | null>(null);
	let tables = $state.raw<TableDesc[]>([]);
	let placementTerrain = $state(false);
	let terrainTarget = $state('');
	let terrainPick = $state.raw<{ x: number; y: number; z: number } | null>(null);
	let busy = $state(false);
	let error = $state('');
	const problem = $derived(zoneProblem(filters.q, filters.expansion, filters.min_level, filters.zone_type));
	const dirty = $derived(Object.keys(empty).some(k => filters[k as keyof typeof empty] !== applied[k as keyof typeof empty]));
	let kind = $state('');
	let minimum = $state<number | undefined>();
	let maximum = $state<number | undefined>();
	let term = $state('');
	let tilted = $state(false);
	let view = $state({ ...home });
	let start = $state(0);
	let selected = $state.raw<MapPoint | null>(null);
	let liveRows = $state.raw<Map<number, MapPoint>>(new Map());
	let liveSeq = 0;
	let liveError = $state('');
	let liveState = $state('');
	let playState = $state('');
	let followingId = $state<number | null>(null);
	let followStatus = $state('');
	let liveBusy = $state(false);
	let liveRequest = 0;
	let liveHost = $state('');
	let lootSnapshot = $state.raw<LiveLootSnapshot | null>(null);
	let lootSnapshotKey = $state('');
	let lootBusy = $state(false);
	let lootError = $state('');
	let lootMutationBusy = $state(false);
	let lootMutationStatus = $state('');
	let lootItemId = $state('');
	let lootCharges = $state('0');
	let lootEquip = $state(false);
	let lootAugments = $state('');
	let lootCoin = $state({ platinum: '0', gold: '0', silver: '0', copper: '0' });
	let lootDrafts = $state<Record<number, { itemId: string; charges: string; equip: string; augments: string }>>({});
	let npcActionBusy = $state(false);
	let npcActionStatus = $state('');
	let npcMoveTarget = $state({x: '', y: '', z: ''});
	let liveToken = $state('');
	let liveUnsubscribe = $state<(() => void) | null>(null);
	let playUnsubscribe = $state<(() => void) | null>(null);
	let play = $state(false);
	let paths = $state.raw<ZonePaths | null>(null);
	let grid = $state('');
	let pathError = $state('');
	let pathBusy = $state(false);
	let pathRequest = 0;
	const grids = $derived([...new Set(paths?.paths.map(row => row.grid))].sort((a, b) => Number(a) - Number(b)));
	const selectedLootKey = $derived(selected?.version === 'Live' && selected.live?.token && liveHost && detail
		? `${liveHost}/${detail.zone.short}/0/${selected.live.rawKind}/${selected.id}/${selected.live.token}` : '');
	const sequence = $derived(paths ? gridPoints(paths.paths, grid) : []);
	const points = $derived<MapPoint[]>(detail ? [safePoint(detail.zone), ...sequence, ...detail.points, ...liveRows.values()] : []);
	const mapFrame = $derived(detail ? [safePoint(detail.zone), ...sequence, ...detail.points] : []);
	const invalidRange = $derived(minimum !== undefined && maximum !== undefined && minimum > maximum);
	const visible = $derived.by(() => {
		const query = term.trim().toLowerCase();
		return points.filter(p => (!kind || p.kind === kind) &&
			(minimum === undefined || Number(p.z) >= minimum) && (maximum === undefined || Number(p.z) <= maximum) &&
			(!query || (p.id + ' ' + p.label).toLowerCase().includes(query)));
	});
	const markers = $derived(plot(visible, tilted, mapFrame));
	const segments = $derived(gridSegments(sequence, markers));
	const selectedMarker = $derived(markers.find(m => m.point === selected));

	async function list(criteria = filters, first = 0) {
		if (!read || busy || zoneProblem(criteria.q, criteria.expansion, criteria.min_level, criteria.zone_type)) return;
		busy = true;
		error = '';
		page = detail = null;
		offset = first;
		applied = { ...criteria };
		filters = { ...criteria };
		try {
			page = await api.call<ZonePage>('GET zone-map', { query: { ...criteria, offset: String(offset) } });
		} catch (e) { error = errorText(e); }
		finally { busy = false; }
	}

	function resetView() {
		followingId = null;
		followStatus = '';
		start = 0;
		selected = null;
		view = { ...home };
	}

	function resetPoints() {
		kind = term = '';
		minimum = maximum = undefined;
		resetView();
	}

	function hidePaths() {
		pathRequest++;
		paths = null;
		pathError = grid = '';
		pathBusy = false;
		resetPoints();
	}

	function disconnectLive() {
		liveRequest++;
		liveBusy = false;
		playUnsubscribe?.();
		liveUnsubscribe?.();
		playUnsubscribe = liveUnsubscribe = null;
		liveRows = new Map();
		liveSeq = 0;
		liveHost = liveToken = '';
		liveState = '';
		playState = '';
		followingId = null;
		followStatus = '';
		play = false;
		if (selected?.version === 'Live') selected = null;
	}

	function centerLive(point: MapPoint) {
		const marker = plot([point], tilted, mapFrame)[0];
		if (!marker) return false;
		view = centerView(view, marker);
		return true;
	}

	function goToLive() {
		if (!selected || selected.version !== 'Live' || !centerLive(selected)) return;
		followStatus = `Centered on ${pointName(selected)}`;
	}

	function toggleFollow() {
		if (!selected || selected.version !== 'Live') return;
		const id = Number(selected.id);
		if (followingId === id) {
			followingId = null;
			followStatus = 'Stopped following';
			return;
		}
		if (!centerLive(selected)) return;
		followingId = id;
		followStatus = `Following ${pointName(selected)}`;
	}

	async function inspectLiveLoot() {
		const actor = selected;
		const actorDetails = actor?.live;
		if (!actor || !actorDetails?.token || !liveHost || !detail) return;
		const key = `${liveHost}/${detail.zone.short}/0/${actorDetails.rawKind}/${actor.id}/${actorDetails.token}`;
		lootBusy = true;
		lootError = '';
		lootSnapshot = null;
		lootSnapshotKey = '';
		try {
			const snapshot = await api.call<LiveLootSnapshot>('GET live/inspect', {query: {
				host: liveHost, zone: detail.zone.short, instance_id: 0, id: actor.id,
				kind: actorDetails.rawKind, token: actorDetails.token, name: actorDetails.name,
			}});
			if (selectedLootKey === key) {
				lootSnapshot = snapshot;
				lootSnapshotKey = key;
				lootCoin = {
					platinum: String(snapshot.coin.platinum), gold: String(snapshot.coin.gold),
					silver: String(snapshot.coin.silver), copper: String(snapshot.coin.copper),
				};
				lootDrafts = Object.fromEntries(snapshot.items.map(item => [item.index, {
					itemId: String(item.item_id), charges: String(item.charges), equip: 'keep', augments: '',
				}]));
			}
		} catch (e) {
			if (selectedLootKey === key) lootError = errorText(e);
		} finally {
			lootBusy = false;
		}
	}

	function lootAugmentList(text: string): number[] | undefined {
		if (!text.trim()) return undefined;
		const values = text.split(',').map(value => Number(value.trim()));
		if (values.length > 6 || values.some(value => !Number.isInteger(value) || value < 0 || value > 0xffffffff)) return undefined;
		return values;
	}

	async function submitLiveLoot(edit: Record<string, unknown>, label: string, confirmText = '') {
		const actor = selected;
		if (!actor?.live || !lootSnapshot?.revision || !lootSnapshot.editable || !can('live.actions.manage') ||
		    !liveHost || !detail || lootMutationBusy || lootBusy) return;
		if (confirmText && !confirm(confirmText)) return;
		lootMutationBusy = true;
		lootMutationStatus = '';
		try {
			await api.call<{ revision: string }>('POST live/loot', { body: {
				host: liveHost, zone: detail.zone.short, instance_id: 0, id: actor.id,
				kind: actor.live.rawKind, token: actor.live.token, name: actor.live.name,
				revision: lootSnapshot.revision, ...edit,
			} });
			lootMutationStatus = `${label} completed. Loot snapshot refreshed.`;
			await inspectLiveLoot();
		} catch (e) {
			lootMutationStatus = errorText(e);
		} finally {
			lootMutationBusy = false;
		}
	}

	function addLiveLoot() {
		const itemId = Number(lootItemId);
		const charges = Number(lootCharges);
		const augments = lootAugmentList(lootAugments);
		if (!Number.isInteger(itemId) || itemId < 1 || itemId > 0xffffffff || !Number.isInteger(charges) || charges < 0 || charges > 32766 ||
		    (lootAugments.trim() && !augments)) {
			lootMutationStatus = 'Enter a positive item ID, charges from 0 to 32766, and up to six comma-separated augment IDs.';
			return;
		}
		void submitLiveLoot({ op: 'add', item_id: itemId, charges, equip: lootEquip, ...(augments ? { augments } : {}) }, 'Item added');
	}

	function updateLiveLoot(item: LiveLootSnapshot['items'][number]) {
		const draft = lootDrafts[item.index];
		if (!draft) return;
		const itemId = Number(draft.itemId);
		const chargeEdit = liveLootChargeEdit(draft.charges, item.charges);
		const augments = lootAugmentList(draft.augments);
		if (!Number.isInteger(itemId) || itemId < 1 || itemId > 0xffffffff ||
		    !chargeEdit.valid ||
		    (draft.augments.trim() && !augments)) {
			lootMutationStatus = 'Enter a positive item ID, optional edited charges from 0 to 32766, and up to six comma-separated augment IDs.';
			return;
		}
		void submitLiveLoot({ op: 'update', index: item.index, expected_item_id: item.item_id, item_id: itemId,
			...(chargeEdit.charges !== undefined ? { charges: chargeEdit.charges } : {}),
			...(draft.equip === 'keep' ? {} : { equip: draft.equip === 'on' }), ...(augments ? { augments } : {}) }, 'Item updated');
	}

	function setLiveLootCoin() {
		const amounts = Object.fromEntries(Object.entries(lootCoin).map(([key, value]) => [key, Number(value)]));
		if (Object.values(amounts).some(value => !Number.isInteger(value) || value < 0 || value > 100000000)) {
			lootMutationStatus = 'Each coin denomination must be an integer from 0 to 100000000.';
			return;
		}
		void submitLiveLoot({ op: 'coin', ...amounts }, 'Coin updated', 'Replace this actor’s four coin denominations?');
	}

	async function actOnSelectedNpc(action: 'heal' | 'kill' | 'depop' | 'move' | 'remove', pickedPosition?: {x: number; y: number; z: number}) {
		const actor = selected;
		const actorId = actor?.version === 'Live' ? Number(actor.id) : 0;
		const actorToken = actor?.version === 'Live' ? actor.live?.token : undefined;
		const target = action === 'move' ? pickedPosition ?? {x: Number(npcMoveTarget.x), y: Number(npcMoveTarget.y), z: Number(npcMoveTarget.z)} : undefined;
		if (action === 'move' && ((!pickedPosition && !Object.values(npcMoveTarget).every(value => String(value ?? '').trim() !== '')) || !target ||
		    ![target.x, target.y, target.z].every(value => Number.isFinite(value) && Math.abs(value) <= 100000))) {
			npcActionStatus = 'Enter finite X, Y and Z values within ±100000.';
			return;
		}
		const request = npcActionRequest(actor, liveHost, detail?.zone.short ?? '', action, target);
		if (!request || npcActionBusy) return;
		const who = `${request.zone} · ${request.name} (#${request.id})`;
		const actorLabel = actor?.version === 'Live' && actor.live?.rawKind === 3 ? 'NPC corpse' :
			actor?.version === 'Live' && actor.live?.rawKind === 2 ? 'pet' : 'NPC';
		const prompt = action === 'remove'
			? `Remove live NPC corpse ${request.name} (#${request.id}) in ${request.zone}?`
			: action === 'depop'
			? `Depop live NPC ${request.name} (#${request.id}) in ${request.zone}? Its existing spawn timer will handle any respawn.`
			: action === 'move'
				? `Move live ${actorLabel} ${request.name} (#${request.id}) in ${request.zone} to X ${target?.x}, Y ${target?.y}, Z ${target?.z}? The server will snap Z to collision ground.`
				: `${action === 'kill' ? 'Kill' : 'Heal'} live ${actorLabel} ${request.name} (#${request.id}) in ${request.zone}?`;
		if (!confirm(prompt)) return;
		npcActionBusy = true;
		npcActionStatus = '';
		try {
			const result = await api.call<{message:string;position?:number[]}>('POST live/action', {body: request});
			const message = result.position?.length === 3 ? `${result.message} Landed at X ${result.position[0]}, Y ${result.position[1]}, Z ${result.position[2]}.` : result.message;
			npcActionStatus = `${who}: ${message}`;
			if (result.position?.length === 3 && actorId > 0 && actorToken !== undefined) {
				const current = liveRows.get(actorId);
				if (current?.version === 'Live' && current.live?.token === actorToken) {
					const moved: MapPoint = {...current, x: String(result.position[0]), y: String(result.position[1]), z: String(result.position[2])};
					liveRows = new Map(liveRows).set(actorId, moved);
					if (selected?.version === 'Live' && Number(selected.id) === actorId && selected.live?.token === actorToken) {
						selected = moved;
						centerLive(moved);
					}
				}
			}
		} catch (e) { npcActionStatus = `${who}: ${errorText(e)}`; }
		finally { npcActionBusy = false; }
	}

	function stopFollowing(message = '') {
		followingId = null;
		followStatus = message;
	}

	function livePointVisible(point: MapPoint) {
		const query = term.trim().toLowerCase();
		return (!kind || point.kind === kind) &&
			(minimum === undefined || Number(point.z) >= minimum) &&
			(maximum === undefined || Number(point.z) <= maximum) &&
			(!query || (point.id + ' ' + point.label).toLowerCase().includes(query));
	}

	function releasePlay() {
		playUnsubscribe?.();
		playUnsubscribe = null;
		play = false;
		playState = '';
	}

	async function connectLive() {
		if (!detail || !can('live.positions.read') || !can('cluster.read') || liveUnsubscribe || liveBusy) return;
		const request = ++liveRequest;
		liveBusy = true;
		liveError = '';
		try {
			const selectedZone = detail.zone;
			if (selectedZone.version !== '0') throw new Error('Live view currently follows only the base zone (version 0).');
			const cluster = await api.cluster();
			if (request !== liveRequest || detail?.zone !== selectedZone) return;
			const matches = cluster.hosts.flatMap((host) => host.zones
				.filter((zone) => zone.zone === selectedZone.short && zone.instance_id === 0)
				.map(() => host.host));
			if (matches.length !== 1) throw new Error(matches.length ? 'More than one active base zone matched; inspect Cluster.' : 'This base zone is not currently running.');
			const host = matches[0];
			liveHost = host;
			if (can('cluster.manage')) {
				try {
					const status = await api.zoneControlStatus(host, selectedZone.short);
					if (request !== liveRequest || detail?.zone !== selectedZone) return;
					liveToken = status.status === 'ok' && status.active && !status.static && typeof status.token === 'string' ? status.token : '';
				} catch (e) {
					if (request !== liveRequest || detail?.zone !== selectedZone) return;
					liveToken = '';
					liveError = `Live view can continue, but Play control is unavailable: ${errorText(e)}`;
				}
			} else liveToken = '';
			const topic = `live/positions/${host}/${selectedZone.short}/0`;
			const unsubscribe = socket.subscribe(topic, (value) => {
				if (value && typeof value === 'object' && 'status' in value && (value as {status?: unknown}).status !== 'ok') {
					liveState = String((value as {status: unknown}).status);
					releasePlay();
					liveToken = '';
					liveRows = new Map();
					liveSeq = 0;
					if (selected?.version === 'Live') selected = null;
					return;
				}
				const next = applyLiveFrame(liveRows, liveSeq, value);
				if (!next) {
					liveError = 'Live update was invalid or out of order. Reconnect to request a new baseline.';
					disconnectLive();
					return;
				}
				liveSeq = next.seq;
				liveRows = next.rows;
				if (selected?.version === 'Live') selected = next.rows.get(Number(selected.id)) ?? null;
				if (followingId !== null) {
					const target = next.rows.get(followingId);
					if (!target) {
						followingId = null;
						followStatus = 'Follow target left the live zone';
					} else if (!livePointVisible(target) || !centerLive(target)) {
						followingId = null;
						followStatus = 'Follow stopped because the target is hidden or cannot be plotted';
					} else followStatus = `Following ${pointName(target)}`;
				}
				liveState = 'ok';
			}, { onLost: (why) => { liveError = `Live feed ended: ${why}`; disconnectLive(); } });
			if (request !== liveRequest || detail?.zone !== selectedZone) {
				unsubscribe();
				return;
			}
			liveUnsubscribe = unsubscribe;
			liveState = 'connecting';
		} catch (e) {
			if (request === liveRequest) liveError = errorText(e);
		} finally {
			if (request === liveRequest) liveBusy = false;
		}
	}

	function togglePlay() {
		if (!liveHost || !liveToken || !can('cluster.manage') || !liveUnsubscribe || !detail) return;
		if (playUnsubscribe) {
			playUnsubscribe();
			playUnsubscribe = null;
			play = false;
			playState = 'released';
			return;
		}
		const topic = `live/play/${liveHost}/${detail.zone.short}/${liveToken}`;
		playState = 'requesting lease…';
		playUnsubscribe = socket.subscribe(topic, (value) => {
			const data = value as { status?: unknown; remaining_ms?: unknown } | null;
				if (data?.status === 'active' && typeof data.remaining_ms === 'number') playState = `active · ${Math.ceil(data.remaining_ms / 1000)}s lease`;
			else if (typeof data?.status === 'string') {
				playState = `Play ${data.status}`;
				if (data.status === 'stale') {
					releasePlay();
					liveToken = '';
				}
			}
		}, { onLost: (why) => { playUnsubscribe = null; play = false; liveToken = ''; playState = `Play ended: ${why}`; } });
		play = true;
	}

	onDestroy(() => { pathRequest++; disconnectLive(); });

	async function loadPaths() {
		if (!detail || !read || pathBusy) return;
		const zone = detail.zone;
		const request = ++pathRequest;
		pathBusy = true;
		pathError = '';
		try {
			const last = paths?.paths.at(-1);
			const after = last ? last.grid + ':' + last.number : '';
			const data = await api.call<ZonePaths>('GET zone-paths', { query: { id: zone.id, after } });
			if (request !== pathRequest || detail?.zone !== zone) return;
			if (!zoneMatches(zone, data.zone)) throw new Error('Zone selection changed. Refresh the list.');
			if (last && paths) {
				const first = data.paths[0];
				if (first && (Number(first.grid) < Number(last.grid) ||
					(first.grid === last.grid && Number(first.number) <= Number(last.number))))
					throw new Error('Unexpected waypoint order. Reload paths.');
				paths = { ...data, paths: [...paths.paths, ...data.paths] };
			} else {
				paths = data;
				grid = grids[0] ?? '';
			}
			resetPoints();
		} catch (e) {
			if (request === pathRequest) pathError = errorText(e);
		} finally {
			if (request === pathRequest) pathBusy = false;
		}
	}

	async function open(zone: ZoneSummary, spawn?: string) {
		if (!read || busy || dirty) return;
		busy = true;
		error = '';
		liveError = '';
		resetPoints();
		tilted = false;
		try {
			const result = await api.call<ZoneDetail>('GET zone-map', { query: { id: zone.id } });
			if (!zoneMatches(zone, result.zone)) throw new Error('Zone selection changed. Refresh the list.');
			detail = result;
			terrainPick = null;
			terrainTarget = '';
			placementTerrain = false;
			try { tables = (await api.contentTables()).tables; } catch { tables = []; }
			if (spawn) {
				const point = result.points.find(p => p.kind === 'spawn' && p.id === spawn);
				if (point) pick(point);
				else error = 'The requested spawn point is absent from this map page.';
			}
		} catch (e) { error = errorText(e); }
		finally { busy = false; }
	}

	function pick(point: MapPoint) {
		if (followingId !== null && (point.kind !== 'player' || Number(point.id) !== followingId)) stopFollowing('Stopped following after selecting another point');
		selected = point;
		start = Math.floor(visible.indexOf(point) / 50) * 50;
		const marker = markers.find(m => m.point === point);
		if (!marker) return;
		const x = marker.x * view.scale + view.x, y = marker.y * view.scale + view.y;
		if (x < 0 || x > width || y < 0 || y > height)
			view = { scale: view.scale, x: width / 2 - marker.x * view.scale, y: height / 2 - marker.y * view.scale };
	}

	function interact(svg: SVGSVGElement) {
		let drag: { id: number; origin: DOMPoint; camera: typeof home; target: string | undefined; moved: boolean } | null = null;
		const position = (e: MouseEvent) => new DOMPoint(e.clientX, e.clientY).matrixTransform(svg.getScreenCTM()!.inverse());
		function down(e: PointerEvent) {
			if (e.button !== 0 || drag) return;
			const target = e.target instanceof SVGElement ? e.target.dataset.key : undefined;
			drag = { id: e.pointerId, origin: position(e), camera: { ...view }, target, moved: false };
			svg.setPointerCapture(e.pointerId);
		}
		function move(e: PointerEvent) {
			if (!drag || e.pointerId !== drag.id) return;
			const p = position(e);
			const dx = p.x - drag.origin.x, dy = p.y - drag.origin.y;
			if (!drag.moved && Math.hypot(dx, dy) < 3) return;
			drag.moved = true;
			if (followingId !== null) {
				followingId = null;
				followStatus = 'Stopped following after manual pan';
			}
			view = { scale: drag.camera.scale, x: drag.camera.x + dx, y: drag.camera.y + dy };
		}
		function end(e: PointerEvent) {
			if (!drag || e.pointerId !== drag.id) return;
			const { target, moved } = drag;
			drag = null;
			if (e.type === 'pointerup' && !moved) {
				const point = visible.find(p => pointKey(p) === target);
				if (point) pick(point);
				else selected = null;
			}
		}
		function wheel(e: WheelEvent) {
			if (e.ctrlKey || e.metaKey) return;
			e.preventDefault();
			if (followingId !== null) stopFollowing('Stopped following after manual zoom');
			const p = position(e);
			view = zoom(view, e.deltaY < 0 ? 1.25 : .8, p.x, p.y);
		}
		const controller = new AbortController();
		const signal = controller.signal;
		svg.addEventListener('pointerdown', down, { signal });
		svg.addEventListener('pointermove', move, { signal });
		svg.addEventListener('pointerup', end, { signal });
		svg.addEventListener('lostpointercapture', end, { signal });
		svg.addEventListener('pointercancel', end, { signal });
		svg.addEventListener('wheel', wheel, { signal, passive: false });
		return { destroy: () => controller.abort() };
	}

	onMount(async () => {
		const q = query.q ?? '';
		filters.q = q;
		await list({ ...empty, q });
		if (!page || !q || !query.spawn) return;
		const version = query.version === '-1' ? '0' : query.version;
		const matches = page.rows.filter(z => z.short.toLowerCase() === q.toLowerCase() && z.version === version);
		if (matches.length === 1) await open(matches[0], query.spawn);
		else error = 'Choose the correct zone version to inspect the spawn point.';
	});
</script>

<h1>Zone map</h1>
{#if error}<p role="alert" class="error">{error}</p>{/if}
{#if !read}
	<p>Content read permission required.</p>
{:else if !detail}
	<form class="panel row" onsubmit={(e) => { e.preventDefault(); void list(); }}>
		<label>Zone name or number <input type="search" bind:value={filters.q} disabled={busy} /></label>
		<label>Expansion <input size="5" placeholder="-1–127" bind:value={filters.expansion} disabled={busy} /></label>
		<label>Zone type <select bind:value={filters.zone_type} disabled={busy}>
			<option value="">Any</option><option value="0">Standard (0)</option><option value="1">Instanced (1)</option>
			<option value="2">Hybrid (2)</option><option value="3">Raid (3)</option><option value="4">City (4)</option>
			<option value="5">Ocean/Water (5)</option>
		</select></label>
		<label>Minimum level <input type="number" min="0" max="255" step="1" bind:value={filters.min_level} disabled={busy} /></label>
		<label>Bind <select bind:value={filters.bind} disabled={busy}>
			<option value="">Any</option><option value="1">Allowed</option><option value="0">Blocked</option>
		</select></label>
		<label>Combat <select bind:value={filters.combat} disabled={busy}>
			<option value="">Any</option><option value="1">Allowed</option><option value="0">Blocked</option>
		</select></label>
		<label>Cast outdoors <select bind:value={filters.outdoor} disabled={busy}>
			<option value="">Any</option><option value="1">Allowed</option><option value="0">Blocked</option>
		</select></label>
		<label>Hotzone <select bind:value={filters.hotzone} disabled={busy}>
			<option value="">Any</option><option value="1">Yes</option><option value="0">No</option>
		</select></label>
		<button disabled={busy || !!problem}>Search</button>
		<button type="button" disabled={busy} onclick={() => list(empty)}>Reset filters</button>
	</form>
	{#if problem}<p role="alert" class="error">{problem}</p>
	{:else if dirty}<p class="notice">Search to apply changed filters.</p>{/if}
	{#if busy}<p role="status">Loading zone data…</p>{/if}
	{#if page}
		<div class="results">
			<table>
				<thead><tr><th>Zone number</th><th>Version</th><th>Short name</th><th>Long name</th><th>Expansion</th><th>Type</th><th>Levels</th><th>Bind</th><th>Combat</th><th>Levitate</th><th>Outdoors</th><th>Hotzone</th><th>Action</th></tr></thead>
				<tbody>
					{#each page.rows as zone (zone.id)}
						<tr>
							<td>{zone.number}</td><td>{zone.version}</td><td>{zone.short}</td><td>{zone.long}</td>
							<td>{zone.expansion}</td><td>{zone.type}</td><td>{zone.min}–{zone.max}</td><td>{zone.bind}</td><td>{zone.combat}</td><td>{zone.levitate}</td>
							<td>{zone.outdoor}</td><td>{zone.hotzone}</td>
							<td><button disabled={busy || dirty} onclick={() => open(zone)}>Open map</button>
								<a href={zoneNpcs(zone.short, zone.version)}>Zone NPCs</a></td>
						</tr>
					{:else}
						<tr><td colspan="13">No matching zones.</td></tr>
					{/each}
				</tbody>
			</table>
		</div>
		<div class="row">
			<button disabled={busy || dirty || !offset} onclick={() => list(applied, offset - 50)}>Previous</button>
			Page {offset / 50 + 1}
			<button disabled={busy || dirty || !page.more} onclick={() => list(applied, offset + 50)}>Next</button>
		</div>
	{/if}
{:else}
	<div class="row">
		<button onclick={() => { disconnectLive(); liveError = ''; detail = null; hidePaths(); }}>Back to zones</button>
		<h2>{detail.zone.long} · {detail.zone.short} #{detail.zone.number} · Version {detail.zone.version}</h2>
		<a href={zoneNpcs(detail.zone.short, detail.zone.version)}>Zone NPCs</a>
		<a href={zoneRowLink(detail.zone.id)}>{editable ? 'Edit zone row' : 'Zone row'}</a>
	</div>
	{#if editable}
		{#key detail.zone.id}
			<ZoneCopy {detail} {tables} />
		{/key}
	{/if}
	{#if can('live.positions.read') && can('cluster.read')}
		<div class="row panel" aria-label="Live zone view">
			{#if liveUnsubscribe}
				<button onclick={disconnectLive}>Disconnect live view</button>
				<span>Live {detail.zone.short} · {liveState || 'waiting'} · {liveRows.size} actors{playState ? ` · ${playState}` : ''}</span>
				{#if liveToken && can('cluster.manage')}
					<button aria-pressed={play} onclick={togglePlay}>{play ? 'Release Play lease' : 'Keep active · Play lease'}</button>
				{/if}
			{:else}
				<button disabled={liveBusy} onclick={connectLive}>{liveBusy ? 'Connecting…' : 'Connect live view'}</button>
				<span class="muted">Reads the active base zone. Play requires cluster management permission.</span>
			{/if}
		</div>
		{#if liveError}<p role="alert" class="error">{liveError}</p>{/if}
		{#if liveUnsubscribe && play && can('live.positions.read') && liveHost}
			{#key `${liveHost}/${detail.zone.short}/0`}
				<label><input type="checkbox" bind:checked={placementTerrain} /> Pick placement height on terrain</label>
				<LiveTerrain host={liveHost} zone={detail.zone.short}
					canPlace={placementTerrain ? !!terrainTarget && editable : !!selected && selected.version === 'Live' && (selected.live?.rawKind === 3 || (selected.live?.rawKind === 1 && selected.live.engaged === false)) && can('live.actions.manage')}
					placementMode={placementTerrain}
					actionBusy={npcActionBusy}
					placeKey={placementTerrain ? terrainTarget : selected?.version === 'Live' ? `${selected.id}/${selected.live?.token ?? 0}` : ''}
					onPlace={position => { if (placementTerrain) terrainPick = position; else void actOnSelectedNpc('move', position); }} />
			{/key}
		{/if}
		{#if liveUnsubscribe && !can('cluster.manage')}<p class="muted">Play lease requires cluster management permission.</p>{/if}
		{#if liveUnsubscribe && can('cluster.manage') && !liveToken}<p class="muted">No current dynamic boot token is available, so Play retention is unavailable.</p>{/if}
	{/if}
	<p class="muted">Published coordinates only. Version −1 records are shared. Content flags and live spawn conditions are not evaluated.</p>
	{#if liveRows.size}<p class="muted">Live markers show current players, NPCs, pets and corpses. Their server coordinates can change independently of published spawn points.</p>{/if}
	{#if detail.more}<p class="notice">Only the first 5,000 records are available. Filters apply to this partial map.</p>{/if}
	{#if !detail.points.length}<p>No zone records for spawns, doors, traps or exits.</p>{/if}
	<div class="row">
		{#if paths}
			{#if grids.length}
				<label>Path grid
					<select bind:value={grid} onchange={resetPoints}>
						{#each grids as id}<option value={id}>Grid {id}</option>{/each}
					</select>
				</label>
				<span>{sequence.length} waypoints · Stored sequence across all zone versions. Actual NPC movement can differ.</span>
			{:else}
				<span>No stored paths for this zone number.</span>
			{/if}
			{#if paths.more}
				<button disabled={pathBusy} onclick={loadPaths}>{pathBusy ? 'Loading paths…' : 'Load more waypoints'}</button>
			{/if}
			<button onclick={hidePaths}>Hide paths</button>
		{:else}
			<button disabled={pathBusy} onclick={loadPaths}>{pathBusy ? 'Loading paths…' : 'Load paths'}</button>
			<span class="muted">NPC waypoints are shared by all versions of zone #{detail.zone.number}.</span>
		{/if}
	</div>
	{#if pathError}<p class="error" role="alert">{pathError}</p>{/if}
	{#if paths?.more}<p class="notice">{paths.paths.length} waypoints loaded. Some paths may be incomplete.</p>{/if}
	{#key detail.zone.id}
		<PlacementEditor zone={detail.zone} {tables} frame={mapFrame} {selected} {terrainPick} bind:terrainTarget />
	{/key}
	{#if editable}
		{#key detail.zone.id}
			<PathEditor zone={detail.zone} {grids} selectedSpawnId={selected?.kind === 'spawn' ? selected.id : ''} />
		{/key}
	{/if}
	<div class="row">
		<label>Point kind <select bind:value={kind} onchange={resetView}>
			<option value="">All points</option>
			{#each Object.entries(pointKinds) as [value, option]}
				{#if value !== 'waypoint' || sequence.length}<option {value}>{option.title}</option>{/if}
			{/each}
		</select></label>
		<label>ID or label <input type="search" size="14" bind:value={term} oninput={resetView} /></label>
		<label>Minimum Z <input type="number" step="any" bind:value={minimum} oninput={resetView} /></label>
		<label>Maximum Z <input type="number" step="any" bind:value={maximum} oninput={resetView} /></label>
		<button onclick={resetPoints}>Reset points</button>
	</div>
	{#if invalidRange}<p class="error" role="alert">Minimum Z exceeds maximum Z.</p>{/if}
	<div class="row">
		<button aria-pressed={!tilted} onclick={() => { if (followingId !== null) stopFollowing('Stopped following after changing map view'); tilted = false; view = { ...home }; }}>Top down</button>
		<button aria-pressed={tilted} onclick={() => { if (followingId !== null) stopFollowing('Stopped following after changing map view'); tilted = true; view = { ...home }; }}>Tilted</button>
		<button onclick={() => view = zoom(view, 1.5)}>Zoom in</button>
		<button onclick={() => view = zoom(view, 1 / 1.5)}>Zoom out</button>
		<button onclick={() => view = { ...home }}>Fit map</button>
		{Math.round(view.scale * 100)}% · {markers.length} plotted of {visible.length} matches
	</div>
	<div class="board">
		<div class="legend">
			{#each Object.entries(pointKinds) as [key, option]}
				{#if key !== 'waypoint' || sequence.length}<span><b style:color={option.color}>●</b> {option.title}</span>{/if}
			{/each}
		</div>
		<svg role="img" aria-label="Zone map" viewBox={'0 0 ' + width + ' ' + height} use:interact>
			<g transform={'translate(' + view.x + ' ' + view.y + ') scale(' + view.scale + ')'}>
				{#each segments as line}
					<polyline data-grid={grid} points={line} fill="none" stroke={pointKinds.waypoint.color} stroke-width={1.8 / view.scale} pointer-events="none" />
				{/each}
				{#each markers as marker (pointKey(marker.point))}
					{@const p = marker.point}
					<circle data-key={pointKey(p)} data-kind={p.kind} data-id={p.id} cx={marker.x} cy={marker.y}
						r={(p.kind === 'safe' ? 8 : 5) / view.scale} fill={pointKinds[p.kind].color} stroke="#080b11" stroke-width={1 / view.scale}>
						<title>{pointName(p)} · {p.x}, {p.y}, {p.z}</title>
					</circle>
				{/each}
				{#if selectedMarker}
					<circle cx={selectedMarker.x} cy={selectedMarker.y} r={11 / view.scale} fill="none" stroke="white" stroke-width={2 / view.scale} pointer-events="none" />
				{/if}
			</g>
		</svg>
		<div class="legend">{tilted ? 'Tilted view · elevation increases upward' : '+X left · +Y up'} · Drag to pan · Scroll to zoom · Select a marker or row</div>
	</div>
	{#if visible.length > markers.length}<p class="notice">Wildcard (±999999) and invalid coordinates are listed but cannot be plotted.</p>{/if}
	{#if npcActionStatus}<p role="status">{npcActionStatus}</p>{/if}
	{#if selected}
		{@const info = pointKinds[selected.kind]}
		<section class="panel" aria-label="Selected point">
			<h3>{pointName(selected)}</h3>
			<p>{info.label ? info.label + ' ' + selected.label + ' · ' : ''}Version {selected.version} · X {selected.x} · Y {selected.y} · Z {selected.z}{selected.heading ? ' · Heading ' + selected.heading : ''}</p>
			{#if selected.live}
				<dl class="actor-details" aria-label="Live actor details">
					{#if selected.live.npcTypeId}<div><dt>NPC type</dt><dd>{selected.live.npcTypeId}</dd></div>{/if}
					{#if selected.live.spawnId}<div><dt>Spawn point</dt><dd>{selected.live.spawnId}</dd></div>{/if}
					<div><dt>Level</dt><dd>{selected.live.level}</dd></div>
					<div><dt>Race</dt><dd>{selected.live.race}</dd></div>
					<div><dt>Gender</dt><dd>{selected.live.gender}</dd></div>
					<div><dt>Texture</dt><dd>{selected.live.texture}</dd></div>
					<div><dt>Size</dt><dd>{selected.live.size}</dd></div>
					<div><dt>Z offset</dt><dd>{selected.live.zOffset}</dd></div>
					{#if selected.live.health}<div><dt>Health</dt><dd>{selected.live.health.current} / {selected.live.health.maximum}</dd></div>{/if}
					{#if selected.live.engaged !== undefined}
						<div><dt>Combat</dt><dd>{selected.live.engaged ? 'Engaged' : 'Not engaged'}</dd></div>
					{/if}
				</dl>
			{/if}
			{#if selected.version === 'Live' && selected.kind === 'player' && !pointProblem(selected)}
				<div class="row">
					<button onclick={goToLive}>Go to player</button>
					<button aria-pressed={followingId === Number(selected.id)} onclick={toggleFollow}>{followingId === Number(selected.id) ? 'Stop following' : 'Follow player'}</button>
				</div>
				{#if followStatus}<p role="status">{followStatus}</p>{/if}
			{/if}
			{#if selectedLootKey && can('live.inspect.read') && [1, 2, 3].includes(selected.live?.rawKind ?? 0)}
				<button onclick={inspectLiveLoot} disabled={lootBusy}>{lootBusy ? 'Loading actual loot…' : 'Inspect actual loot'}</button>
				{#if lootError}<p class="warn" role="alert">{lootError}</p>{/if}
				{#if lootSnapshot && lootSnapshotKey === selectedLootKey}
					<dl class="actor-details" aria-label="Live actual loot">
						<div><dt>Platinum</dt><dd>{lootSnapshot.coin.platinum}</dd></div>
						<div><dt>Gold</dt><dd>{lootSnapshot.coin.gold}</dd></div>
						<div><dt>Silver</dt><dd>{lootSnapshot.coin.silver}</dd></div>
						<div><dt>Copper</dt><dd>{lootSnapshot.coin.copper}</dd></div>
					</dl>
					{#if lootSnapshot.editable && can('live.actions.manage')}
						<section aria-label="Edit live loot">
							<h3>Manage live loot</h3>
							<div class="row">
								<label>Item ID <input type="number" min="1" max="4294967295" bind:value={lootItemId} /></label>
								<label>Charges <input type="number" min="0" max="32766" bind:value={lootCharges} /></label>
								<label><input type="checkbox" bind:checked={lootEquip} /> Equip item</label>
								<label>Augments <input type="text" maxlength="72" placeholder="IDs separated by commas" bind:value={lootAugments} /></label>
								<button onclick={addLiveLoot} disabled={lootMutationBusy || lootBusy}>Add item</button>
							</div>
							<div class="row" aria-label="Set live loot coin">
								{#each ['platinum', 'gold', 'silver', 'copper'] as denomination}
									<label>{denomination}<input type="number" min="0" max="100000000" bind:value={lootCoin[denomination as keyof typeof lootCoin]} /></label>
								{/each}
								<button onclick={setLiveLootCoin} disabled={lootMutationBusy || lootBusy}>Set coin</button>
								<button class="danger" onclick={() => submitLiveLoot({ op: 'clear' }, 'Loot cleared', 'Remove every item from this NPC or NPC corpse?')} disabled={lootMutationBusy || lootBusy}>Clear items</button>
							</div>
							{#if lootMutationStatus}<p role="status">{lootMutationStatus}</p>{/if}
						</section>
					{/if}
					{#if lootSnapshot.items.length}
						<ul aria-label="Actual loot items">
							{#each lootSnapshot.items as item (`${item.index}/${item.item_id}`)}
								<li>
									{item.name} (item {item.item_id}){item.charges > 1 ? ` ×${item.charges}` : ''}
									{#if lootSnapshot.editable && can('live.actions.manage')}
										<div class="row">
											<label>Replace with ID <input type="number" min="1" max="4294967295" bind:value={lootDrafts[item.index].itemId} /></label>
							<label>Charges <input type="number" min="0" max="32766" bind:value={lootDrafts[item.index].charges} /></label>
											<label>Equip <select bind:value={lootDrafts[item.index].equip}><option value="keep">Keep</option><option value="on">Yes</option><option value="off">No</option></select></label>
											<label>Augments <input type="text" maxlength="72" placeholder="blank keeps current" bind:value={lootDrafts[item.index].augments} /></label>
											<button onclick={() => updateLiveLoot(item)} disabled={lootMutationBusy || lootBusy}>Update</button>
											<button class="danger" onclick={() => submitLiveLoot({ op: 'remove', index: item.index, item_id: item.item_id }, 'Item removed', `Remove ${item.name} (item ${item.item_id})?`)} disabled={lootMutationBusy || lootBusy}>Remove</button>
										</div>
									{/if}
								</li>
							{/each}
						</ul>
					{:else}<p>No items on this actor.</p>{/if}
				{/if}
			{/if}
			{#if npcActionRequest(selected, liveHost, detail?.zone.short ?? '', 'heal') && can('live.actions.manage')}
				<button onclick={() => actOnSelectedNpc('heal')} disabled={npcActionBusy}>{npcActionBusy ? 'Working…' : `Heal ${selected.live?.rawKind === 2 ? 'Pet' : 'NPC'}`}</button>
				{#if selected.live?.rawKind === 1}
					<button class="danger" onclick={() => actOnSelectedNpc('kill')} disabled={npcActionBusy}>{npcActionBusy ? 'Working…' : 'Kill NPC'}</button>
					<button class="danger" onclick={() => actOnSelectedNpc('depop')} disabled={npcActionBusy}>{npcActionBusy ? 'Working…' : 'Depop NPC'}</button>
				{/if}
			{/if}
			{#if selected?.version === 'Live' && (selected.live?.rawKind === 3 || (selected.live?.rawKind === 1 && selected.live.engaged === false)) && can('live.actions.manage')}
				<div class="row" aria-label="Move live actor">
					<label>X <input type="number" step="any" bind:value={npcMoveTarget.x} /></label>
					<label>Y <input type="number" step="any" bind:value={npcMoveTarget.y} /></label>
					<label>Z <input type="number" step="any" bind:value={npcMoveTarget.z} /></label>
					<button onclick={() => actOnSelectedNpc('move')} disabled={npcActionBusy}>Move {selected.live.rawKind === 3 ? 'NPC corpse' : 'NPC'} to coordinates</button>
				</div>
			{/if}
			{#if npcActionRequest(selected, liveHost, detail?.zone.short ?? '', 'remove') && can('live.actions.manage')}
				<button class="danger" onclick={() => actOnSelectedNpc('remove')} disabled={npcActionBusy}>{npcActionBusy ? 'Working…' : 'Remove NPC corpse'}</button>
			{/if}
			{#if pointProblem(selected)}<p class="warn">{pointProblem(selected)}</p>{/if}
			{#if info.table}
				<a href={pointLink(selected)}>Open {info.table}</a>
				{#if selected.kind === 'spawn'}<a href={'#/spawn-editor?group=' + encodeURIComponent(selected.label)}>Inspect spawn group</a>{/if}
				{#if !tables.find(t => t.name === info.table)?.editable}<span class="muted"> (read-only)</span>{/if}
			{/if}
		</section>
	{/if}
	<div class="results">
		<table>
			<thead><tr><th>Point</th><th>Label</th><th>Version</th><th>X</th><th>Y</th><th>Z</th><th>Heading</th><th>Action</th></tr></thead>
			<tbody>
				{#each visible.slice(start, start + 50) as p (pointKey(p))}
					<tr class:chosen={selected === p}>
						<td>{pointName(p)} <span class="warn">{pointProblem(p)}</span></td>
						<td>{p.label || '—'}</td><td>{p.version}</td><td>{p.x}</td><td>{p.y}</td><td>{p.z}</td><td>{p.heading || '—'}</td>
						<td><button aria-label={p.kind === 'safe' ? 'Select safe point' : 'Select ' + p.kind + ' #' + p.id} onclick={() => pick(p)}>Select</button></td>
					</tr>
				{:else}
					<tr><td colspan="8">No matching points.</td></tr>
				{/each}
			</tbody>
		</table>
	</div>
	{#if visible.length > 50}
		<div class="row">
			<button disabled={!start} onclick={() => start -= 50}>Previous points</button>
			Page {start / 50 + 1}
			<button disabled={start + 50 >= visible.length} onclick={() => start += 50}>Next points</button>
		</div>
	{/if}
{/if}

<style>
	.results { overflow-x: auto; }
	.actor-details { display: flex; gap: .4rem 1.2rem; flex-wrap: wrap; margin: .6rem 0; }
	.actor-details div { display: flex; gap: .35rem; }
	.actor-details dt { font-weight: 600; }
	.actor-details dd { margin: 0; }
	input[type="number"] { width: 7rem; }
	.board { background: var(--map); color: var(--map-text); border: 1px solid var(--line); border-radius: 8px; overflow: hidden; margin-bottom: 1rem; }
	.legend { padding: .7rem 1rem; display: flex; gap: 1rem; flex-wrap: wrap; }
	svg { width: 100%; display: block; cursor: grab; touch-action: none; background: var(--map); }
	svg:active { cursor: grabbing; }
	circle { cursor: pointer; }
	.chosen { background: var(--selected); }
	h2, h3 { margin: 0; }
</style>
