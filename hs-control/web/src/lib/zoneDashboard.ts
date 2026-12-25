import type { ClusterHost, ClusterZone, ZoneServer } from './api-types';

export type Occupant = { id: number; name: string; zone: number; instance: number; state: string; level: number;
	class_name?: string; race_name?: string; guild_name?: string; client_name?: string };

export function describePlayer(p: Occupant) {
	return [p.name + ' (level ' + p.level + ')', p.race_name, p.class_name, p.guild_name, p.client_name].filter(Boolean).join(' · ');
}
type Process = {
	name: string; kind: string; pid: number; state: string; release: string; uptime_s?: number;
	memory?: { cpu_pct?: number; rss_kb?: number } | null;
};
type NodeSystem = {
	os: string; kernel?: string; arch?: string; uptime_s?: number; cpu_count?: number;
	platform?: string; platform_version?: string; process_count?: number;
	cpu_pct?: number; cpu_cores?: (number | null)[]; memory_pct?: number;
	disk_read_bps?: number; disk_write_bps?: number; net_rx_bps?: number; net_tx_bps?: number;
};
export type NodeTable = { nodes: {
	system?: NodeSystem | null;
	node: string; connected: boolean; compatible: boolean; metrics_at: number | null; processes: Process[];
}[] };

function measure(value: number | null | undefined, max = Number.MAX_SAFE_INTEGER) {
	return value != null && Number.isFinite(value) && value >= 0 && value <= max ? value : undefined;
}

function utilization(s: NodeSystem) {
	const values = {
		cpu: measure(s.cpu_pct, 100), memory: measure(s.memory_pct, 100),
		read: measure(s.disk_read_bps), write: measure(s.disk_write_bps),
		receive: measure(s.net_rx_bps), send: measure(s.net_tx_bps)
	};
	// Keep unavailable slots in place so CPU indexes don't shift.
	const cores = Array.isArray(s.cpu_cores) ? s.cpu_cores.slice(0, 1024).map(v => measure(v, 100)) : [];
	if (cores.length || Object.values(values).some(v => v != null)) return { ...values, cores };
}

export function hostPercent(value?: number) {
	return value == null ? '—' : Number(value.toFixed(1)) + '%';
}

export function hostRate(bps?: number) {
	if (bps == null) return '—';
	const units = ['B/s', 'KiB/s', 'MiB/s', 'GiB/s', 'TiB/s'];
	let i = 0;
	while (bps >= 1024 && i < units.length - 1) {
		bps /= 1024;
		i++;
	}
	return (i ? bps.toFixed(1) : Number(bps.toFixed(1))) + ' ' + units[i];
}

// GET processes also includes launch details, addresses and exit history.
// Retain only the fields actually used in these two tables.
export function nodeSystems(table: NodeTable) {
	return table.nodes.flatMap(n => {
		if (!n.connected || !n.compatible || !n.system) return [];
		const { os, kernel, arch, uptime_s, cpu_count } = n.system;
		const platform = typeof n.system.platform === 'string' && /^[A-Za-z0-9._-]{1,64}$/.test(n.system.platform)
			? n.system.platform : undefined;
		const platform_version = typeof n.system.platform_version === 'string' && /^[A-Za-z0-9._+-]{1,64}$/.test(n.system.platform_version)
			? n.system.platform_version : undefined;
		const process_count = measure(n.system.process_count, 1 << 20);
		return [{ node: n.node, at: n.metrics_at, os, kernel, arch, uptime_s, cpu_count, platform, platform_version,
			process_count, usage: utilization(n.system) }];
	});
}

export function samples(table: NodeTable) {
	return table.nodes.filter(n => n.connected && n.compatible).flatMap(n =>
		n.processes.map(p => ({
			node: n.node, at: n.metrics_at, name: p.name, kind: p.kind, state: p.state, release: p.release, pid: p.pid,
			cpu: p.memory?.cpu_pct, rss: p.memory?.rss_kb, uptime: p.uptime_s
		})));
}

type Report = ReturnType<typeof samples>[number];

export function sampleAge(at: number | null, now: number) {
	if (at == null || !Number.isFinite(at) || at <= 0) return 'Awaiting metrics';
	return Math.abs(now - at) > 30 ? 'Stale' : '';
}

export function hostUsage(nodes: ReturnType<typeof nodeSystems>, now: number) {
	return nodes.flatMap(({ node, at, usage }) => {
		if (!usage) return [];
		const issue = sampleAge(at, now);
		return [{ node, issue, usage: issue ? undefined : usage }];
	});
}

// When a process starts, the node timestamp may still belong to its predecessor.
// A valid PID without memory counters must wait for the next metrics event.
export function currentSamples(rows: Report[], now: number) {
	return rows.map(row => {
		const running = row.pid > 0 && row.state === 'running';
		const complete = row.cpu != null && Number.isFinite(row.cpu) && row.cpu >= 0 &&
			row.rss != null && Number.isFinite(row.rss) && row.rss > 0 &&
			row.uptime != null && Number.isFinite(row.uptime) && row.uptime >= 0;
		const issue = !running ? 'Not running' : sampleAge(row.at, now) || (complete ? '' : 'Awaiting metrics');
		return issue ? { ...row, issue, cpu: undefined, rss: undefined, uptime: undefined } : { ...row, issue };
	});
}

export type Sample = ReturnType<typeof currentSamples>[number];
export function processCounts(rows: Sample[]) {
	const kinds = new Map<string, number>();
	for (const row of rows) {
		if (row.pid > 0 && row.state === 'running') kinds.set(row.kind, (kinds.get(row.kind) ?? 0) + 1);
	}
	return [...kinds].map(([kind, count]) => count + ' ' + kind).join(' · ');
}

export function duration(seconds?: number) {
	if (seconds == null) return '—';
	const days = Math.floor(seconds / 86400);
	return (days ? days + 'd ' : '') + [Math.floor(seconds / 3600) % 24, Math.floor(seconds / 60) % 60, seconds % 60]
		.map(n => String(n).padStart(2, '0')).join(':');
}

export function zoneDashboard(zones: ZoneServer[], hosts: ClusterHost[], roster: Occupant[], processes: Sample[]) {
	const byZone = new Map<string, { host: ClusterHost; zone: ClusterZone; sample?: Sample }[]>();
	for (const host of hosts) {
		if (!host.connected) continue;
		const sample = processes.find(p => p.pid > 0 && p.node === host.node && p.name === host.process && p.pid === host.pid);
		for (const zone of host.zones) {
			const key = zone.zone_id + '@' + zone.instance_id;
			const matches = byZone.get(key) ?? [];
			matches.push({ host, zone, sample });
			byZone.set(key, matches);
		}
	}

	const instances = new Map<string, Occupant[] | null>();
	const names = new Map<string, number>();
	const rows = zones.map(z => {
		const key = z.zone_id + '@' + z.instance;
		const matches = z.zone_id ? byZone.get(key)?.filter(m => !m.zone.port || !z.port || m.zone.port === z.port) : [];
		const link = matches?.length === 1 ? matches[0] : undefined;
		const occupants: Occupant[] = [];
		if (z.zone_id) instances.set(key, instances.has(key) ? null : occupants);
		if (z.zone_id && z.short_name) names.set(z.short_name, (names.get(z.short_name) ?? 0) + 1);
		const mode = link?.zone.static == null ? '' : link.zone.static ? 'static' : 'dynamic';
		const activity = z.players ? 'occupied' : z.zone_id ? 'sleeping' : 'ready';
		return { ...z, occupants, mode, activity, host: link?.host, sample: link?.sample };
	});
	const unmatched = roster.filter(p => {
		const occupants = instances.get(p.zone + '@' + p.instance);
		if (!occupants || p.state !== 'in zone') return true;
		occupants.push(p);
		return false;
	});
	const duplicates = [...names].filter(([, n]) => n > 1);
	const peaks = { cpu: -1, rss: -1, uptime: -1 };
	const byHost = new Map<string, number>();
	for (const { sample, host } of rows) {
		if (host) byHost.set(host.host, (byHost.get(host.host) ?? 0) + 1);
		if (!sample || sample.issue) continue;
		peaks.cpu = Math.max(peaks.cpu, sample.cpu ?? -1);
		peaks.rss = Math.max(peaks.rss, sample.rss ?? -1);
		peaks.uptime = Math.max(peaks.uptime, sample.uptime ?? -1);
	}
	return { rows, duplicates, unmatched, peaks, byHost: [...byHost] };
}

type ZoneRow = ReturnType<typeof zoneDashboard>['rows'][number];
export function inGroup(row: ZoneRow, filter: string) {
	return filter === 'booting' ? row.booting : !filter || row.mode === filter || row.activity === filter;
}
export function filterZones(rows: ZoneRow[], text: string, filter: string, sort: string) {
	const q = text.trim().toLowerCase();
	return rows.filter(z => inGroup(z, filter) &&
		(!q || [z.short_name, z.long_name, String(z.port), z.short_name + '@' + z.instance, '#' + z.zone_id, z.host?.host, z.host?.process,
			...z.occupants.map(p => p.name)].some(s => s?.toLowerCase().includes(q))))
		.sort((a,b) => {
			if (sort === 'name') return a.short_name.localeCompare(b.short_name) || a.instance - b.instance;
			if (sort === 'cpu' || sort === 'rss' || sort === 'uptime')
				return (b.sample?.[sort] ?? -1) - (a.sample?.[sort] ?? -1) || a.id - b.id;
			if (a.players !== b.players) return b.players - a.players;
			if (!a.zone_id || !b.zone_id) return Number(!a.zone_id) - Number(!b.zone_id);
			// Beta uses ordinal short names and retains report order for equal names.
			return a.short_name < b.short_name ? -1 : a.short_name > b.short_name ? 1 : 0;
		});
}

type RosterPage = { rows: Occupant[]; total: number };

// Bound automatic refreshes even when an operator has paged through a large world.
// GET players has no cancellation token. Stop requesting pages when superseded.
export async function loadRoster(
	offset: number, previous: Occupant[], depth: number, read: (offset: number) => Promise<RosterPage>, active: () => boolean,
	replace = false
) {
	const unique = new Map((replace ? [] : previous).map(r => [r.id, r]));
	let total = 0;
	for (let i = 0; i < Math.max(1, Math.min(depth, 4)); i++) {
		if (!active()) return;
		const page = await read(offset);
		if (!active()) return;
		// Never retain the player action selection in dashboard state.
		for (const { id, name, level, zone, instance, state, class_name, race_name, guild_name, client_name } of page.rows)
			unique.set(id, { id, name, level, zone, instance, state, class_name, race_name, guild_name, client_name });
		total = page.total;
		offset += 50;
		if (offset >= total) break;
	}
	return { rows: [...unique.values()], offset, total };
}
