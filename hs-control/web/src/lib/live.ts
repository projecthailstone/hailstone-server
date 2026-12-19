import type { ClusterHost, ClusterResume } from './api-types';
import { zoneText } from './cluster';

type Report = ClusterResume['zones'][number];

export function population(hosts: Pick<ClusterHost, 'host' | 'connected' | 'zones'>[]) {
	return hosts.flatMap(h => h.zones.map(z => ({
		name: zoneText(z), host: h.host, connected: h.connected, players: z.players,
		busy: z.busy, backup: z.backup
	}))).sort((a, b) => b.players - a.players || a.name.localeCompare(b.name));
}

// Counts include retries. Compare only successive reports from the same zone boot.
export function reconnects(reports: Report[], previous: Report[]) {
	const before = new Map(previous.map(r => [r.zone_server_id, r]));
	return reports.map(r => {
		const old = before.get(r.zone_server_id);
		const group = r.counters.refused;
		const comparable = old && old.since === r.since && old.zone_id === r.zone_id &&
			old.instance_id === r.instance_id && old.at < r.at && old.counters.refused.total <= group.total;
		return {
			id: r.zone_server_id, name: zoneText(r), age: r.age_s, stale: r.age_s > 35,
			accepted: r.counters.accepted.total, refused: group.total,
			change: comparable ? group.total - old.counters.refused.total : null,
			reasons: Object.entries(group).filter(([key, n]) => key !== 'total' && n > 0)
				.sort((a, b) => b[1] - a[1]).map(([key, n]) => key.replaceAll('_', ' ') + ' ' + n).join(', ')
		};
	}).sort((a, b) => (b.change ?? 0) - (a.change ?? 0) || b.refused - a.refused || a.name.localeCompare(b.name));
}
