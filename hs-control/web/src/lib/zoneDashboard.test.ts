import { describe, expect, it } from 'vitest';
import type { ClusterHost } from './api-types';
import {
	currentSamples, describePlayer, duration, filterZones, hostPercent, hostRate, hostUsage,
	loadRoster, nodeSystems, processCounts, samples, zoneDashboard, type NodeTable
} from './zoneDashboard';

const zone = { id: 1, short_name: 'vale', long_name:'Hidden Vale', zone_id: 7, instance: 1, players: 2, port: 7000, booting: false };
const instance = { ...zone, id: 2, instance: 2, players: 0 };
const host = { host: 'alpha', node: 'n', process: 'zone', connected: true, pid: 123,
	zones: [{ zone_id: 7, instance_id: 1, port: 7000, static: true }] } as ClusterHost;
const player = { id: 10, name: 'Aster', level: 32, zone: 7, instance: 1, state: 'in zone' };
const proc = { name: 'zone', kind: 'zone', release: 'a', pid: 123, state: 'running', uptime_s: 86401, memory: { cpu_pct: 143, rss_kb: 1024 } };
const node = { node: 'n', connected: true, compatible: true, metrics_at: 1234, processes: [proc] };
const metrics = currentSamples(samples({nodes: [node]}), 1234);

describe('zone dashboard', () => {
	it('breaks population ties by ordinal short name, retaining instance order and putting idle slots last', () => {
		const idle = { ...instance, id: 3, zone_id: 0, short_name: '' };
		const { rows } = zoneDashboard([
			idle, instance, zone,
			{ ...zone, id: 9, instance: 4, short_name: 'arch' },
			{ ...zone, id: 8, instance: 3, short_name: 'arch' },
			{ ...instance, id: 6, short_name: 'Amber' },
			{ ...instance, id: 5, short_name: 'arch' },
			{ ...idle, id: 4 }
		], [], [], []);
		expect(filterZones(rows, '', '', 'players').map(z => z.id)).toEqual([9, 8, 1, 6, 5, 2, 3, 4]);
		expect(filterZones(rows, '', 'sleeping', 'players').map(z => z.id)).toEqual([6, 5, 2]);
	});
	it('matches exact instances and searches loaded player names', () => {
		const { rows, duplicates, unmatched, peaks, byHost } = zoneDashboard([instance, zone], [host], [
			player, {...player, state:'zoning'}, {...player, instance:3}
		], metrics);
		expect(peaks).toEqual({cpu:143, rss:1024, uptime:86401});
		expect(byHost).toEqual([['alpha',1]]);
		expect(filterZones(rows, 'hidden', '', 'players')).toHaveLength(2);
		expect(filterZones(rows, '7000', '', 'players')).toHaveLength(2);
		expect(duplicates).toEqual([['vale',2]]);
		expect(unmatched).toHaveLength(2);
		expect(filterZones(rows, ' AST ', '', 'players').map(r => r.id)).toEqual([1]);
		expect(filterZones(rows, '@2', 'sleeping', 'name').map(r => r.id)).toEqual([2]);
		expect(filterZones(rows, '#7', 'static', 'players')[0].sample?.cpu).toEqual(143);
		expect(filterZones(rows, '', '', 'rss').map(r => r.id)).toEqual([1,2]);
		expect(describePlayer(player)).toEqual('Aster (level 32)');
		expect(describePlayer({...player, guild_name:'Stars', race_name:'Elf', class_name:'Druid', client_name:'RoF2'}))
			.toBe('Aster (level 32) · Elf · Druid · Stars · RoF2');
	});
	it('does not associate ambiguous, disconnected or mismatching reports', () => {
		for (const hosts of [[host, host], [{...host, connected:false}]]) {
			expect(zoneDashboard([zone], hosts, [], metrics).rows[0].host).toBeUndefined();
		}
		expect(zoneDashboard([{...zone, port:7001}], [host], [], metrics).rows[0].host).toBeUndefined();
		for (const diff of [{node:'other'}, {pid:124}, {process:'other'}])
			expect(zoneDashboard([zone], [{...host,...diff}], [], metrics).rows[0].sample).toBeUndefined();
		expect(zoneDashboard([zone, zone], [], [player], []).unmatched).toEqual([player]);
	});
	it('counts empty servers by zone assignment and tracks booting independently', () => {
		const { rows } = zoneDashboard([instance, {...instance, zone_id:0}, {...instance, booting:true}], [], [], []);
		expect(rows.map(z => z.activity)).toEqual(['sleeping', 'ready', 'sleeping']);
		expect(filterZones(rows, '', 'booting', 'name')).toHaveLength(1);
	});
	it('drops offline and incompatible nodes and suppresses old metrics after exit', () => {
		const rows = currentSamples(samples({nodes:[{...node, connected:false}, {...node,compatible:false},
			{...node, processes:[proc, {...proc, pid:0}]}]}), 1234);
		expect(rows).toHaveLength(2);
		expect(processCounts(rows)).toEqual('1 zone');
		expect(rows[1].cpu).toBeUndefined();
		expect(duration(rows[1].uptime)).toEqual('—');
		expect(duration(rows[0].uptime)).toEqual('1d 00:00:01');
	});
	it('keeps only display fields on systems and processes', () => {
		const source = {...node, machine:'private', exits:['private'], system: { os:'Linux', hostname:'private' },
			processes:[{...proc, bin:'private', detail:'private'}]};
		const table = {nodes:[source, {...source, compatible:false}, {...source, connected:false}]};
		expect(nodeSystems(table)).toEqual([{node:'n', os:'Linux', at:1234}]);
		expect(JSON.stringify([nodeSystems(table), samples(table)])).not.toContain('private');
	});
	it('shows the bounded platform and visible process count without host identifiers', () => {
		const wire = {nodes:[{...node, machine:'private-host', system:{ os:'Linux', platform:'ubuntu',
			platform_version:'24.04', process_count:38, hostname:'private-host', platform_name:'private' }}]};
		const systems = nodeSystems(wire as unknown as NodeTable);
		expect(systems).toEqual([{node:'n', at:1234, os:'Linux', kernel:undefined, arch:undefined, uptime_s:undefined,
			cpu_count:undefined, platform:'ubuntu', platform_version:'24.04', process_count:38, usage:undefined}]);
		expect(JSON.stringify(systems)).not.toContain('private-host');
		const invalid = nodeSystems({nodes:[{...node, system:{ os:'Linux', platform:'Ubuntu Linux', platform_version:'24.04 LTS',
			process_count:1 << 21 }}]});
		expect(invalid[0]).toMatchObject({platform:undefined, platform_version:undefined, process_count:undefined});
	});
	it('supports old nodes, missing counters and zero utilization without exposing stale readings', () => {
		const system = {
			os:'Linux', cpu_pct:0, memory_pct:37.25, cpu_cores:[0, null, 100], disk_read_bps:1024, net_tx_bps:0,
			hostname:'private', interface:'private'
		};
		const nodes = nodeSystems({nodes:[node, {...node, system:{os:'Linux'}}, {...node, system}]});
		expect(hostUsage(nodes, 1264)).toEqual([{ node:'n', issue:'', usage:{
			cpu:0, memory:37.25, read:1024, send:0, cores:[0, undefined, 100]
		}}]);
		expect(hostUsage(nodes, 1265)).toEqual([{node:'n', issue:'Stale', usage:undefined}]);
		expect(hostUsage(nodes.map(n => ({ ...n, at:null })), 1234)[0].issue).toBe('Awaiting metrics');
		expect(JSON.stringify(nodes)).not.toContain('private');
	});
	it('bounds logical CPU data and drops impossible percentages and byte rates', () => {
		const system = { os:'Linux', cpu_pct:130, memory_pct:-1, disk_read_bps:Infinity, net_rx_bps:-1,
			cpu_cores:[50, -1, NaN, 180, ...Array(1100).fill(0)] };
		const usage = nodeSystems({nodes:[{...node, system}]})[0].usage!;
		expect(usage.cores).toHaveLength(1024);
		expect(usage.cores.slice(0,4)).toEqual([50,undefined,undefined,undefined]);
		expect([usage.cpu, usage.memory, usage.read, usage.receive]).toEqual(Array(4).fill(undefined));
	});
	it('labels rates as bytes per second using binary units and rounds percentages', () => {
		expect([undefined,0,1.25,1024,2**20,2**30].map(hostRate))
			.toEqual(['—','0 B/s','1.3 B/s','1.0 KiB/s','1.0 MiB/s','1.0 GiB/s']);
		expect([undefined,0,56.25,100].map(hostPercent)).toEqual(['—','0%','56.3%','100%']);
	});
	it('ages reports out of peaks, including skewed clocks, unmeasured replacement processes and stopped PIDs', () => {
		const fresh = samples({ nodes: [node] });
		expect(currentSamples(fresh, 1264)[0].cpu).toBe(143);
		for (const now of [1265,1203]) {
			const aged = currentSamples(fresh, now);
			expect(aged[0].issue).toBe('Stale');
			expect(aged[0].cpu).toBeUndefined();
			expect(zoneDashboard([zone], [host], [], aged).peaks).toEqual({cpu:-1,rss:-1,uptime:-1});
		}
		const rows = currentSamples(samples({nodes:[
			{...node, processes:[{...proc, memory:null, uptime_s:0}, {...proc,state:'stopping'}]},
			{...node, metrics_at:null}
		]}), 1235);
		expect(rows.map(r => r.issue)).toEqual(['Awaiting metrics','Not running','Awaiting metrics']);
		expect(rows.every(r => r.cpu == null && r.rss == null && r.uptime == null)).toBe(true);
		expect(zoneDashboard([zone], [host], [], rows).peaks.uptime).toBe(-1);
		expect(processCounts(rows)).toBe('2 zone');
	});
	it('restores loaded roster pages, deduplicates moving rows and keeps action selections out', async () => {
		const offsets: number[] = [];
		const result = await loadRoster(0, [], 3, async offset => {
			offsets.push(offset);
			return {total:75, rows:[{...player, selection:'private', zone:offset + 1}]};
		}, () => true);
		expect(offsets).toEqual([0,50]);
		expect(result?.rows).toEqual([{...player, zone:51}]);
		expect(result?.offset).toBe(100);
	});
	it('caps automatic reads and abandons superseded requests', async () => {
		let count = 0;
		const read = async () => ({rows: [], total: 1000 + count++});
		expect((await loadRoster(0, [], 99, read, () => true))?.offset).toBe(200);
		expect(count).toBe(4);
		expect(await loadRoster(0, [], 4, read, () => count < 5)).toBeUndefined();
		expect(count).toBe(5);
	});
	it('replaces a loaded roster from page zero without retaining departed rows', async () => {
		const departed = {...player, id:11, name:'Departed'};
		const kept = {...player, id:12, name:'StillHere'};
		const refreshed = await loadRoster(0, [departed, kept], 2, async offset => ({
			total: 75,
			rows: offset === 0 ? [{...player, id:12, name:'StillHere', state:'in zone'}] : [{...kept, zone:8}]
		}), () => true, true);
		expect(refreshed?.rows.map(row => row.id)).toEqual([12]);
		expect(refreshed?.rows[0].zone).toBe(8);
	});
});
