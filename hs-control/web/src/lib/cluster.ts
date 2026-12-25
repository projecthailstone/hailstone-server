// The Cluster page's text (slice H5-7, zone-hosts.md 7.4): zones, drains and a host's one-line summary.
import type { ClusterAnswer, ClusterHost } from './api-types';

/** "qeynos2", "qeynos2@5"; "#29" when the name is not known */
export function zoneText(z: { zone: string; zone_id: number; instance_id: number }): string {
	const name = z.zone || `#${z.zone_id}`;
	return z.instance_id ? `${name}@${z.instance_id}` : name;
}

export type DynamicZoneStatus = {
	instance_id: number;
	token?: string;
	status: string;
	active?: boolean;
	occupied?: boolean;
	static?: boolean;
};

/** A restart is safe to offer only for a confirmed, empty dynamic base zone. */
export function canRestartDynamicZone(z: DynamicZoneStatus): boolean {
	return z.instance_id === 0 && z.status === 'ok' && z.active === true && z.occupied === false &&
		z.static === false && typeof z.token === 'string' && z.token.trim().length > 0;
}

/** A drain's time left */
export function drainText(left_s: number): string {
	if (left_s <= 0) return 'draining (deadline passed)';
	if (left_s < 120) return `draining, ${left_s} s left`;
	return `draining, ${Math.ceil(left_s / 60)} min left`;
}

/** "3 of 20 zones, load 4.2, 1 of 2 busy, 512 MB" */
export function hostSummary(h: ClusterHost): string {
	const parts = [`${h.zones.length} of ${h.max_zones} zones`, `load ${h.load.toFixed(1)}`];
	if (h.busy_zones) parts.push(`${h.busy_zones} of ${h.max_busy_zones} busy`);
	if (h.rss_kb) parts.push(`${Math.round(h.rss_kb / 1024)} MB`);
	if (!h.connected) parts.push('not connected');
	return parts.join(', ');
}

/** The Status page's tile: hosts up, draining and down, zones, isolated zones */
export function clusterTile(c: ClusterAnswer): { hosts: number; up: number; draining: number; down: number; zones: number; isolated: number } {
	const t = { hosts: c.hosts.length, up: 0, draining: 0, down: 0, zones: 0, isolated: 0 };
	for (const h of c.hosts) {
		if (h.state === 'up') t.up++;
		else if (h.state === 'draining') t.draining++;
		else t.down++;
		t.zones += h.zones.length;
	}
	t.isolated = c.placement.filter((p) => p.isolated).length;
	return t;
}

/** Match Spire's visible zone-list polling cadence while backing off on large clusters. */
export function clusterPollIntervalMs(zones: number): number {
	if (zones > 1000) return 30_000;
	if (zones > 500) return 10_000;
	if (zones > 100) return 5_000;
	return 1_000;
}
