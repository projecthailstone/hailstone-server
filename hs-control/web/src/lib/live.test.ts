import { describe, expect, it } from 'vitest';
import { population, reconnects } from './live';
import { parseHash } from './router';
import type { ClusterResume } from './api-types';

type Report = ClusterResume['zones'][number];
function report(over: Partial<Report> = {}, count = 4): Report {
	return {
		zone_server_id: 3, zone: 'qeynos', zone_id: 1, instance_id: 5, since: 10, at: 30,
		received: 31, age_s: 35,
		counters: {
			format: 1, offers: {}, hellos: { total: 12 + count, dropped: 0, flags: {} },
			accepted: { total: 12 }, refused: { total: count, loading: count - 1, superseded: 1, other: 0 },
			resyncs: {}, holds: { started: 0, ran_out: 0 }, buffer: { overflows: 0, trims: 0 },
			silence_to_resync_end: { count: 0, min_ms: 0, max_ms: 0, mean_ms: 0, p50_ms: 0, p99_ms: 0 }
		},
		...over
	};
}

describe('Live ops', () => {
	it('routes the bookmarked page', () => expect(parseHash('#/live').name).toBe('live'));
	it('orders by population without merging zones during a handover', () => {
		const zone = {zone: 'test', zone_id: 1, instance_id: 5, players: 2, weight: 1, busy: false, static: false};
		const rows = population([{host:'a', connected:false, zones:[zone]},
			{host:'b', connected:true, zones:[{...zone, players:10}]}]);
		expect(rows.map(r => [r.name, r.host, r.connected])).toEqual([['test@5','b',true],['test@5','a',false]]);
	});
	it('counts retries once and flags reports past 35 seconds', () => {
		const [row] = reconnects([report()], [report({at: 20}, 2)]);
		expect(row).toMatchObject({change: 2, refused: 4, reasons:'loading 3, superseded 1', stale:false});
		expect(reconnects([report({age_s: 36})], [])[0]).toMatchObject({change:null, stale:true});
	});
	it('does not compare repeated, reversed, reset or unrelated samples', () => {
		for (const old of [{at:30}, {at:40}, {since:9}, {instance_id:0}, {zone_id:2}, {zone_server_id:4}]) {
			expect(reconnects([report()], [report({at:20, ...old}, 2)])[0].change).toBeNull();
		}
		expect(reconnects([report()], [report({at:20}, 5)])[0].change).toBeNull();
		expect(reconnects([report()], [report({at:20})])[0].change).toBe(0);
	});
});
