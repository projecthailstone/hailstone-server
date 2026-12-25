import type { Status } from './api-types';
import { duration } from './zoneDashboard';

function count(value?: number) {
	return value != null && Number.isSafeInteger(value) && value >= 0 ? value : undefined;
}

// World counts clients at character select and during transfers, too.
// Never substitute the zone sum for the world count or link age for uptime.
export function statusSummary(status: Status | null, stale: boolean) {
	const connected = !!status?.world.connected && !stale;
	const zones = connected ? status?.zones : undefined;
	const players = zones?.every(z => count(z.players) != null)
		? count(zones.reduce((total, z) => total + z.players, 0)) : undefined;
	return {
		connected,
		online: connected ? count(status?.online_clients) : undefined,
		uptime: duration(connected ? count(status?.world_uptime_s) : undefined),
		zones, players
	};
}

// Preserve the dashboard's optional roster and process snapshots when a
// lightweight status poll only updated the online count or world clock.
export function sameZones(previous: Status | null, next: Status) {
	const before = previous?.zones;
	return !!before && before.length === next.zones?.length && next.zones.every((z, i) => {
		const old = before[i];
		return old.id === z.id && old.zone_id === z.zone_id && old.instance === z.instance &&
			old.players === z.players && old.port === z.port && old.booting === z.booting &&
			old.short_name === z.short_name && old.long_name === z.long_name;
	});
}
