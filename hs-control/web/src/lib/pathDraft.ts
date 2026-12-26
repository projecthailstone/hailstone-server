import type { Api } from './api';
import type { PutRow, RowValues, ZonePaths, ZoneSummary } from './api-types';
import { paceBatch } from './drafts';
import { spawnId } from './spawnEditor';
import { zoneMatches } from './zoneMap';

export type PathPlan = { title: string; rows: PutRow[] };
export type PathOperation = 'create' | 'edit' | 'delete' | 'assign';

export interface WaypointDraft {
	x: string;
	y: string;
	z: string;
	heading: string;
	pause: string;
	centerpoint: string;
}

export interface StoredWaypoint extends WaypointDraft {
	number: string;
}

export interface LoadedPath {
	zoneid: string;
	gridId: string;
	grid: RowValues;
	entries: StoredWaypoint[];
	complete: boolean;
}

export const MAX_WAYPOINTS = 500;
const MAX_PAUSE = 2147483; // INT32_MAX / 1000 (GridEntryCheckRow)
const MAX_PATH_PAGES = 20;

export const WANDER_TYPES = [
	'Circular',
	'Random 10',
	'Random',
	'Patrol',
	'One-way repop',
	'Random 5 LoS',
	'One-way depop',
	'Center point',
	'Random center point',
	'Random path',
] as const;

export const PAUSE_TYPES = ['Random half', 'Full', 'Random'] as const;

function nonNegInt(value: string | null | undefined, max: number): boolean {
	return !!value && /^(?:0|[1-9]\d*)$/.test(value) && Number(value) <= max;
}

function finiteNumber(value: string | null | undefined): boolean {
	return !!value && /^-?(?:\d+\.?\d*|\.\d+)$/.test(value) && Number.isFinite(Number(value));
}

function checkGridHeader(zoneid: string, gridId: string, type: string, type2: string) {
	if (!spawnId(zoneid)) throw new Error('Zone number must be a positive 32-bit integer.');
	if (!spawnId(gridId)) throw new Error('Path ID must be a positive integer (1–2147483647).');
	if (!nonNegInt(type, 9)) throw new Error('Wander type must be an integer from 0 to 9.');
	if (!nonNegInt(type2, 2)) throw new Error('Pause type must be an integer from 0 to 2.');
}

function checkWaypoint(wp: WaypointDraft, index: number) {
	const label = `Waypoint #${index + 1}`;
	for (const axis of ['x', 'y', 'z'] as const) {
		if (!finiteNumber(wp[axis])) throw new Error(`${label}: ${axis.toUpperCase()} must be a finite number.`);
	}
	if (!finiteNumber(wp.heading) || Number(wp.heading) < -1 || Number(wp.heading) > 512) {
		throw new Error(`${label}: heading must be a number from -1 to 512.`);
	}
	if (!wp.pause || !/^(?:-1|0|[1-9]\d*)$/.test(wp.pause) || Number(wp.pause) > MAX_PAUSE) {
		throw new Error(`${label}: pause must be an integer from -1 to ${MAX_PAUSE}.`);
	}
	if (wp.centerpoint !== '0' && wp.centerpoint !== '1') {
		throw new Error(`${label}: centerpoint must be 0 or 1.`);
	}
}

export function parseWaypoints(text: string): WaypointDraft[] {
	const lines = text.split(/\r?\n/).map(line => line.trim()).filter(Boolean);
	if (!lines.length) throw new Error('Paste at least one waypoint line: x y z [heading] [pause].');
	if (lines.length > MAX_WAYPOINTS) throw new Error(`At most ${MAX_WAYPOINTS} waypoints are allowed.`);
	return lines.map((line, i) => {
		const parts = line.split(/\s+/);
		if (parts.length < 3 || parts.length > 5) {
			throw new Error(`Line ${i + 1}: expected "x y z [heading] [pause]".`);
		}
		const wp: WaypointDraft = {
			x: parts[0],
			y: parts[1],
			z: parts[2],
			heading: parts[3] ?? '0',
			pause: parts[4] ?? '0',
			centerpoint: '0',
		};
		checkWaypoint(wp, i);
		return wp;
	});
}

export function createPathPlan(
	zoneid: string,
	gridId: string,
	type: string,
	type2: string,
	waypoints: WaypointDraft[],
): PathPlan {
	checkGridHeader(zoneid, gridId, type, type2);
	if (!waypoints.length) throw new Error('Add at least one waypoint.');
	if (waypoints.length > MAX_WAYPOINTS) throw new Error(`At most ${MAX_WAYPOINTS} waypoints are allowed.`);
	const rows: PutRow[] = [
		{
			table: 'grid',
			op: 'insert',
			partial: true,
			key: { zoneid, id: gridId },
			row: { zoneid, id: gridId, type, type2 },
		},
	];
	for (let i = 0; i < waypoints.length; i++) {
		const wp = waypoints[i];
		checkWaypoint(wp, i);
		const number = String(i + 1);
		rows.push({
			table: 'grid_entries',
			op: 'insert',
			partial: true,
			key: { zoneid, gridid: gridId, number },
			row: {
				zoneid,
				gridid: gridId,
				number,
				x: wp.x,
				y: wp.y,
				z: wp.z,
				heading: wp.heading,
				pause: wp.pause,
				centerpoint: wp.centerpoint,
			},
		});
	}
	return { title: `Create path #${gridId} in zone #${zoneid}`, rows };
}

export function editPathPlan(
	existing: LoadedPath,
	type: string,
	type2: string,
	waypoints: WaypointDraft[],
): PathPlan {
	if (!existing.complete) throw new Error('Cannot edit path: waypoints may be incomplete.');
	const { zoneid, gridId } = existing;
	checkGridHeader(zoneid, gridId, type, type2);
	if (waypoints.length > MAX_WAYPOINTS) throw new Error(`At most ${MAX_WAYPOINTS} waypoints are allowed.`);

	const rows: PutRow[] = [];
	const gridPatch: RowValues = {};
	if (type !== (existing.grid.type ?? '')) gridPatch.type = type;
	if (type2 !== (existing.grid.type2 ?? '')) gridPatch.type2 = type2;
	if (Object.keys(gridPatch).length) {
		rows.push({ table: 'grid', op: 'update', partial: true, key: { zoneid, id: gridId }, row: gridPatch });
	}

	const byNumber = new Map<string, StoredWaypoint>();
	for (const entry of existing.entries) byNumber.set(entry.number, entry);

	const kept = new Set<string>();
	for (let i = 0; i < waypoints.length; i++) {
		const wp = waypoints[i];
		checkWaypoint(wp, i);
		const number = String(i + 1);
		kept.add(number);
		const prev = byNumber.get(number);
		if (prev) {
			const patch: RowValues = {};
			for (const col of ['x', 'y', 'z', 'heading', 'pause', 'centerpoint'] as const) {
				if (wp[col] !== prev[col]) patch[col] = wp[col];
			}
			if (Object.keys(patch).length) {
				rows.push({
					table: 'grid_entries',
					op: 'update',
					partial: true,
					key: { zoneid, gridid: gridId, number },
					row: patch,
				});
			}
		} else {
			rows.push({
				table: 'grid_entries',
				op: 'insert',
				partial: true,
				key: { zoneid, gridid: gridId, number },
				row: {
					zoneid,
					gridid: gridId,
					number,
					x: wp.x,
					y: wp.y,
					z: wp.z,
					heading: wp.heading,
					pause: wp.pause,
					centerpoint: wp.centerpoint,
				},
			});
		}
	}

	const removed = [...existing.entries]
		.filter(entry => !kept.has(entry.number))
		.sort((a, b) => Number(a.number) - Number(b.number));
	for (const entry of removed) {
		rows.push({
			table: 'grid_entries',
			op: 'delete',
			key: { zoneid, gridid: gridId, number: entry.number },
		});
	}

	if (!rows.length) throw new Error('No changes to stage.');
	return { title: `Edit path #${gridId} in zone #${zoneid}`, rows };
}

export function deletePathPlan(existing: LoadedPath): PathPlan {
	if (!existing.complete) throw new Error('Cannot delete path: waypoints may be incomplete.');
	const { zoneid, gridId } = existing;
	if (!spawnId(zoneid) || !spawnId(gridId)) throw new Error('Reload the selected path.');
	const rows: PutRow[] = [...existing.entries]
		.sort((a, b) => Number(a.number) - Number(b.number))
		.map(entry => ({
			table: 'grid_entries',
			op: 'delete',
			key: { zoneid, gridid: gridId, number: entry.number },
		}));
	rows.push({ table: 'grid', op: 'delete', key: { zoneid, id: gridId } });
	return { title: `Delete path #${gridId} in zone #${zoneid}`, rows };
}

export function assignPathPlan(spawn2Id: string, pathgrid: string): PathPlan {
	if (!spawnId(spawn2Id)) throw new Error('Spawn point ID must be a positive integer (1–2147483647).');
	if (pathgrid !== '0' && !spawnId(pathgrid)) {
		throw new Error('Path ID must be 0 (to clear) or a positive integer (1–2147483647).');
	}
	return {
		title: pathgrid === '0' ? `Clear path on spawn #${spawn2Id}` : `Assign path #${pathgrid} to spawn #${spawn2Id}`,
		rows: [{ table: 'spawn2', op: 'update', partial: true, key: { id: spawn2Id }, row: { pathgrid } }],
	};
}

export async function loadPath(
	api: Pick<Api, 'call' | 'contentRow'>,
	zone: ZoneSummary,
	gridId: string,
): Promise<LoadedPath> {
	if (!spawnId(zone.number)) throw new Error('Zone number must be a positive 32-bit integer.');
	if (!spawnId(gridId)) throw new Error('Path ID must be a positive integer (1–2147483647).');
	const gridRow = await api.contentRow('grid', { zoneid: zone.number, id: gridId });
	if (!gridRow.editable) throw new Error('Grid table is read-only.');

	const target = Number(gridId);
	const entries: StoredWaypoint[] = [];
	let after = '';
	let complete = false;
	let lastGrid = -Infinity;
	let lastNum = -Infinity;

	for (let page = 0; page < MAX_PATH_PAGES; page++) {
		await paceBatch(page);
		const data = await api.call<ZonePaths>('GET zone-paths', { query: { id: zone.id, after } });
		if (!zoneMatches(zone, data.zone)) throw new Error('Zone selection changed. Refresh the list.');
		for (const row of data.paths) {
			const g = Number(row.grid);
			const n = Number(row.number);
			if (g < lastGrid || (g === lastGrid && n <= lastNum)) {
				throw new Error('Unexpected waypoint order. Reload paths.');
			}
			lastGrid = g;
			lastNum = n;
			if (row.grid === gridId) {
				entries.push({
					number: row.number,
					x: row.x,
					y: row.y,
					z: row.z,
					heading: row.heading,
					pause: row.pause,
					centerpoint: row.center,
				});
			}
		}
		const last = data.paths.at(-1);
		if (!data.more || !last || Number(last.grid) > target) {
			complete = true;
			break;
		}
		after = `${last.grid}:${last.number}`;
	}

	entries.sort((a, b) => Number(a.number) - Number(b.number));
	return { zoneid: zone.number, gridId, grid: gridRow.row, entries, complete };
}

export async function stagePath(
	api: Pick<Api, 'contentRow' | 'createChangeset' | 'putRow'>,
	plan: PathPlan,
	progress: (id: number, count: number) => void,
) {
	const rows = plan.rows.map(row => ({ ...row }));
	let checked = 0;
	for (const put of rows) {
		if (put.op === 'insert') continue;
		await paceBatch(checked++);
		const stored = await api.contentRow(put.table, put.key);
		if (!stored.editable) throw new Error(`Row in ${put.table} is read-only.`);
		put.base_hash = stored.base_hash;
	}
	const { id } = await api.createChangeset(plan.title, 'Path editor');
	let staged = 0;
	progress(id, staged);
	for (const put of rows) {
		await paceBatch(staged);
		const answer = await api.putRow(id, put);
		progress(id, ++staged);
		if (answer.problems?.length) throw new Error('Resolve row problems in the draft before continuing.');
	}
}
