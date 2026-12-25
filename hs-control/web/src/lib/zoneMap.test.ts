import { expect, it } from 'vitest';
import { centerView, gridPoints, gridSegments, home, plot, pointLink, pointProblem, safePoint, zoneMatches, zoneProblem, zoom, type MapPoint } from './zoneMap';
import type { Waypoint, ZoneSummary } from './api-types';

const zone: ZoneSummary = { id: '100', short: 'test', long: 'Test zone', version: '0', number: '9', x: '0', y: '0', z: '5',
	expansion: '0', min: '1', max: '60', bind: '1', combat: '0', type: '4', outdoor: '1', hotzone: '0', levitate: '1' };
const safe = safePoint(zone);
const spawn: MapPoint = { ...safe, kind: 'spawn', id: '801', x: '200', y: '120', z: '30' };

it('keeps numeric filters bounded and matches the exact zone version and identity', () => {
	expect(zoneProblem('é'.repeat(40), '-1')).toBe('');
	expect(zoneProblem('é'.repeat(41), '127')).toBeTruthy();
	expect(zoneProblem('9', '128')).toBeTruthy();
	expect(zoneMatches(zone, { ...zone, version: '1' })).toBe(false);
	expect(zoneMatches(zone, { ...zone, id: '101' })).toBe(false);
	expect(zoneMatches(zone, zone)).toBe(true);
});

it('validates beta zone type and minimum-level filters', () => {
	expect(zoneProblem('', '', '0', '0')).toBe('');
	expect(zoneProblem('', '', '255', '5')).toBe('');
	for (const level of ['256', '-1', '01', '1.5']) expect(zoneProblem('', '', level, '')).toBeTruthy();
	for (const type of ['6', '-1', '01']) expect(zoneProblem('', '', '', type)).toBeTruthy();
});

it('excludes wildcards and invalid coordinates from the extent and fits a single point', () => {
	expect(plot([safe], false)[0]).toMatchObject({ x: 450, y: 210 });
	for (const x of ['999999', '-999999.00', 'NaN', '', 'Infinity']) {
		const invalid = { ...spawn, x };
		expect(pointProblem(invalid)).toBeTruthy();
		expect(plot([safe, invalid], false)).toEqual(plot([safe], false));
	}
});

it('projects Z in tilted mode, bounds zoom and anchors it at the cursor', () => {
	const high = { ...spawn, z: '130' };
	const flat = plot([spawn, high], false);
	const tilted = plot([spawn, high], true);
	expect(flat[0].y).toBe(flat[1].y);
	expect(tilted[1].y).toBeLessThan(tilted[0].y);
	expect(zoom(home, 2, 40, 70)).toEqual({ x: -40, y: -70, scale: 2 });
	expect(zoom(home, 1000).scale).toBe(64);
});

it('centers Go To and Follow targets without changing camera scale', () => {
	const view = { scale: 2.5, x: -10, y: 14 };
	const target = { x: 123, y: 287 };
	const centered = centerView(view, target);
	expect(centered.scale).toBe(view.scale);
	expect(centered.x + target.x * centered.scale).toBe(450);
	expect(centered.y + target.y * centered.scale).toBe(210);
});

it('keeps the published map projection fixed while live actors move', () => {
	const actor: MapPoint = { ...spawn, kind: 'player', id: '42', x: '90000', y: '-70000' };
	const base = plot([safe, spawn], false);
	const live = plot([safe, spawn, actor], false, [safe, spawn]);
	expect(live.filter(p => p.point.kind !== 'player')).toEqual(base);
	const singleAnchor = plot([safe, actor], false, [safe]);
	expect(singleAnchor.every(p => p.x >= 0 && p.x <= 900 && p.y >= 0 && p.y <= 420)).toBe(true);
});

it('links actual content IDs and never maps safe points to content records', () => {
	expect(pointLink(safe)).toBe('');
	expect(pointLink(spawn)).toBe('#/content/spawn2/row?key=' + encodeURIComponent('{"id":"801"}'));
	expect(pointLink({ ...spawn, kind: 'exit' })).toContain('/zone_points/row?');
});

it('joins numeric grid sequence independently of depth, splitting lines at gaps', () => {
	const row: Waypoint = { grid: '71', number: '1', x: '10', y: '12', z: '20', heading: '0', pause: '5', center: '1' };
	const sequence = gridPoints([{ ...row, number: '10', z: '0' }, { ...row, number: '2', z: '5' }, row, { ...row, grid: '72' }], '71');
	expect(sequence.map(p => p.id)).toEqual(['1', '2', '10']);
	const markers = plot(sequence, true);
	expect(gridSegments(sequence, markers)).toEqual([markers.slice().reverse().map(m => m.x + ',' + m.y).join(' ')]);
	expect(gridSegments(sequence, markers.filter(m => m.point.id !== '2'))).toEqual([]);
});
