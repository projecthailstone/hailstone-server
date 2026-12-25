import { describe, expect, it } from 'vitest';
import type { ClusterAnswer, ClusterHost } from './api-types';
import { canRestartDynamicZone, clusterPollIntervalMs, clusterTile, drainText, hostSummary, zoneText } from './cluster';

function host(over: Partial<ClusterHost>): ClusterHost {
	return {
		host: '1', process: 'zonehost-1', node: 'hst', machine: 'hst', connected: true, state: 'up', isolation: false,
		accepting: true, max_zones: 20, max_busy_zones: 2, zones: [], load: 0, free_slots: 20, busy_zones: 0,
		drain_left_s: 0, build: 'b', pid: 1, ports: { low: 7000, high: 7024 }, resume_port: 7000, rss_kb: 0, threads: 0,
		metrics_at: null, metrics_age_s: null, since: 0, ...over,
	};
}

describe('cluster.ts', () => {
	it('offers dynamic restart only for a confirmed empty active base with a token', () => {
		const eligible = { instance_id: 0, token: 'boot-token', status: 'ok', active: true, occupied: false, static: false };
		expect(canRestartDynamicZone(eligible)).toBe(true);
		for (const change of [
			{ instance_id: 2 }, { token: '' }, { token: '   ' }, { status: 'stale' },
			{ active: false }, { occupied: true }, { occupied: undefined }, { static: true }, { static: undefined },
		]) expect(canRestartDynamicZone({ ...eligible, ...change })).toBe(false);
	});
	it('names zones and instances', () => {
		expect(zoneText({ zone: 'qeynos2', zone_id: 2, instance_id: 0 })).toBe('qeynos2');
		expect(zoneText({ zone: 'qeynos2', zone_id: 2, instance_id: 5 })).toBe('qeynos2@5');
		expect(zoneText({ zone: '', zone_id: 29, instance_id: 0 })).toBe('#29');
	});
	it('says how long a drain has left', () => {
		expect(drainText(0)).toBe('draining (deadline passed)');
		expect(drainText(45)).toBe('draining, 45 s left');
		expect(drainText(600)).toBe('draining, 10 min left');
	});
	it('sums a host up', () => {
		const z = { zone: 'qeynos', zone_id: 1, instance_id: 0, players: 3, weight: 1.3, busy: false, static: false };
		expect(hostSummary(host({ zones: [z], load: 1.3, rss_kb: 2048 }))).toBe('1 of 20 zones, load 1.3, 2 MB');
		expect(hostSummary(host({ connected: false }))).toBe('0 of 20 zones, load 0.0, not connected');
	});
	it('counts the Status tile', () => {
		const z = { zone: 'qeynos', zone_id: 1, instance_id: 0, players: 0, weight: 1, busy: false, static: false };
		const c: ClusterAnswer = {
			at: 0, loaded: true, rules: {}, isolation_hosts: [], rebalance: { move: null, note: '' },
			hosts: [host({ zones: [z, z] }), host({ host: '2', state: 'draining' }), host({ host: '3', state: 'down', connected: false })],
			placement: [
				{ zone: 'qeynos', zone_id: 1, instance_id: 0, primary: '3', backup: '', pinned: false, static: false, weight: 1, moved_at: null, isolated: true },
			],
		};
		expect(clusterTile(c)).toEqual({ hosts: 3, up: 1, draining: 1, down: 1, zones: 2, isolated: 1 });
	});
	it('backs polling off using the beta zone-count thresholds', () => {
		expect([0, 100, 101, 500, 501, 1000, 1001].map(clusterPollIntervalMs))
			.toEqual([1000, 1000, 5000, 5000, 10000, 10000, 30000]);
	});
});
