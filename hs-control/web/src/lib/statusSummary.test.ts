import { describe, expect, it } from 'vitest';
import { sameZones, statusSummary } from './statusSummary';

const zone = { id:1, zone_id:3, short_name:'vale', instance:0, players:2, port:7000, booting:false };
const snapshot = { build:'test', spire_running:false, world:{connected:true, since:100},
	zones:[zone], online_clients:3, world_uptime_s:90061 };

describe('status summary', () => {
	it('distinguishes online clients, in-zone players and world uptime', () => {
		expect(statusSummary(snapshot,false)).toMatchObject({online:3, players:2, uptime:'1d 01:01:01'});
		expect(statusSummary({...snapshot, zones:[], online_clients:0, world_uptime_s:0},false))
			.toMatchObject({online:0, players:0, uptime:'00:00:00'});
	});
	it('handles older worlds and invalid fields without assuming a zero count or using link age', () => {
		for (const value of [undefined,-1,0.5,NaN,Number.MAX_SAFE_INTEGER+1]) {
			expect(statusSummary({...snapshot, online_clients:value, world_uptime_s:value},false))
				.toMatchObject({online:undefined, players:2, uptime:'—'});
		}
		expect(statusSummary({...snapshot,zones:undefined},false).players).toBeUndefined();
	});
	it('hides cached totals, uptime and zone rows after disconnection or a failed refresh', () => {
		for (const result of [statusSummary(null,false), statusSummary(snapshot,true),
			statusSummary({...snapshot,world:{connected:false}},false)]) {
			expect(result).toEqual({connected:false, online:undefined, players:undefined, zones:undefined, uptime:'—'});
		}
	});
	it('keeps dashboard pagination stable on clock changes and catches changed zone reports', () => {
		expect(sameZones(snapshot, {...snapshot, world_uptime_s:42, zones:[{...zone}]})).toBe(true);
		for (const diff of [{players:1}, {instance:2}, {port:7001}, {long_name:'New Vale'}, {booting:true}])
			expect(sameZones(snapshot, {...snapshot, zones:[{...zone,...diff}]})).toBe(false);
		expect(sameZones(snapshot, {...snapshot,zones:[]})).toBe(false);
	});
});
