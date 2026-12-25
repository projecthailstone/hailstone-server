import type { Waypoint, ZonePoint, ZoneSummary } from './api-types';
import { utf8Bytes } from './columns';
import { href } from './router';
import { keyParam } from './rowform';

export const pointKinds = {
	player: { title: 'Player', color: '#ffdf61', table: '', label: '' },
	npc: { title: 'NPC', color: '#ff6961', table: '', label: '' },
	pet: { title: 'Pet', color: '#c995ff', table: '', label: '' },
	corpse: { title: 'Corpse', color: '#aab4bf', table: '', label: '' },
	waypoint: { title: 'Waypoint', color: '#f8fbff', table: '', label: 'Grid' },
	safe: { title: 'Safe point', color: '#f9e382', table: '', label: '' },
	spawn: { title: 'Spawn', color: '#65ddb1', table: 'spawn2', label: 'Spawn group' },
	door: { title: 'Door', color: '#89b9ff', table: 'doors', label: 'Name' },
	trap: { title: 'Trap', color: '#ff926e', table: 'traps', label: 'Effect' },
	exit: { title: 'Exit', color: '#efa2ff', table: 'zone_points', label: 'Target zone' },
};

export interface LiveActorDetails {
	rawKind: number;
	name: string;
	npcTypeId: number;
	spawnId: number;
	race: number;
	gender: number;
	texture: number;
	size: number;
	zOffset: number;
	level: number;
	token?: number;
	engaged?: boolean;
	health?: { current: number; maximum: number };
}

export type MapPoint = Omit<ZonePoint, 'kind'> & { kind: keyof typeof pointKinds; live?: LiveActorDetails };
export const pointKey = (p: MapPoint) => p.kind + ':' + p.id;
export const pointName = (p: MapPoint) => pointKinds[p.kind].title + (p.kind === 'safe' ? '' : ' #' + p.id);

export function safePoint(zone: ZoneSummary): MapPoint {
	return { kind: 'safe', id: zone.id, x: zone.x, y: zone.y, z: zone.z, version: zone.version, label: '', heading: '' };
}

export function zoneMatches(a: ZoneSummary, b: ZoneSummary) {
	return a.id === b.id && a.number === b.number && a.short === b.short && a.version === b.version;
}

export function zoneProblem(q: string, expansion: string, minLevel = '', zoneType = '') {
	if (utf8Bytes(q) > 80 || /[\x00-\x1f\x7f]/.test(q)) return 'Use up to 80 UTF-8 bytes without control characters.';
	if (expansion && (!/^(-1|0|[1-9]\d{0,2})$/.test(expansion) || Number(expansion) > 127))
		return 'Expansion must be an integer from -1 to 127.';
	if (minLevel && (!/^(0|[1-9]\d{0,2})$/.test(minLevel) || Number(minLevel) > 255))
		return 'Minimum level must be an integer from 0 to 255.';
	if (zoneType && !/^[0-5]$/.test(zoneType)) return 'Zone type must be an integer from 0 to 5.';
	return '';
}

export function pointLink(point: MapPoint) {
	const table = pointKinds[point.kind].table;
	return table ? href('/content/' + table + '/row', { key: keyParam({ id: point.id }) }) : '';
}

export function pointProblem(point: MapPoint) {
	const coords = [point.x, point.y, point.z];
	if (coords.some(value => !value.trim() || !Number.isFinite(Number(value)))) return 'Invalid coordinates';
	if (coords.some(value => Math.abs(Number(value)) === 999999)) return 'Wildcard';
	return '';
}

export const width = 900, height = 420;
export const home = { scale: 1, x: 0, y: 0 };

export function centerView(view: typeof home, point: { x: number; y: number }) {
	return { scale: view.scale, x: width / 2 - point.x * view.scale, y: height / 2 - point.y * view.scale };
}

export function zoom(view: typeof home, factor: number, x = width / 2, y = height / 2) {
	const scale = Math.max(.25, Math.min(64, view.scale * factor));
	return { scale, x: x - (x - view.x) * scale / view.scale, y: y - (y - view.y) * scale / view.scale };
}

// Orthographic projection with west (+X) on the left and north (+Y) up.
// In tilted mode rotate in XY, then tilt 45 degrees to include altitude.
export function plot(points: MapPoint[], tilted: boolean, frame: MapPoint[] = points) {
	const project = (point: MapPoint) => {
		const x = Number(point.x), y = Number(point.y), z = Number(point.z);
		if (!tilted) return { point, u: -x, v: -y, depth: z };
		return { point, u: (y - x) * Math.SQRT1_2, v: -(x + y) / 2 - z * Math.SQRT1_2, depth: z * Math.SQRT1_2 - (x + y) / 2 };
	};
	const rows = points.filter(p => !pointProblem(p)).map(project);
	const frameBounds = frame.filter(p => !pointProblem(p)).map(project);
	const bounds = frameBounds.length > 1 ? frameBounds : (rows.length > frameBounds.length ? rows : frameBounds);
	if (!rows.length || !bounds.length) return [];
	const us = bounds.map(row => row.u), vs = bounds.map(row => row.v);
	const left = Math.min(...us), right = Math.max(...us), top = Math.min(...vs), bottom = Math.max(...vs);
	const ratio = Math.min((width - 64) / Math.max(1, right - left), (height - 64) / Math.max(1, bottom - top));
	return rows.sort((a,b) => a.depth - b.depth).map(({ point, u, v }) => ({
		point, x: width / 2 + (u - (left + right) / 2) * ratio,
		y: height / 2 + (v - (top + bottom) / 2) * ratio,
	}));
}

export function gridPoints(paths: Waypoint[], grid: string): MapPoint[] {
	return paths.filter(row => row.grid === grid)
		.sort((a, b) => Number(a.number) - Number(b.number))
		.map(row => ({
			kind: 'waypoint', id: row.number, version: 'All', x: row.x, y: row.y, z: row.z, heading: row.heading,
			label: row.grid + ' · Pause ' + row.pause + ' · Center ' + row.center,
		}));
}

// Projected markers are depth-sorted. Draw in stored waypoint order, without
// inventing a connection across a filtered or unplottable waypoint.
export function gridSegments(sequence: MapPoint[], markers: ReturnType<typeof plot>) {
	const positions = new Map(markers.map(m => [m.point, m.x + ',' + m.y]));
	const lines: string[] = [];
	let line: string[] = [];
	for (const point of sequence) {
		const xy = positions.get(point);
		if (xy) line.push(xy);
		else {
			if (line.length > 1) lines.push(line.join(' '));
			line = [];
		}
	}
	if (line.length > 1) lines.push(line.join(' '));
	return lines;
}
