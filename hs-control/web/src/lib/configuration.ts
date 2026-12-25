import type { StartupConfig, WebhookRow } from './api-types';

function enabled(flag: boolean) {
	return flag === true ? 'Enabled' : flag === false ? 'Disabled' : 'Unknown';
}

function number(value: number, suffix = '') {
	return Number.isInteger(value) ? String(value) + suffix : 'Unknown';
}

// Only list public startup fields. Both sentinels bypass the login capacity check in world/login_server.cpp.
export function startupFields(config: StartupConfig) {
	const configured = (v?: boolean) => v === true ? 'Configured' : v === false ? 'Not configured' : 'Unknown';
	const max = config.maxClients;
	return [
		['World lock', enabled(config.locked)],
		['World address', configured(config.worldAddressSet)],
		['Local address', configured(config.localAddressSet)],
		['Maximum clients', max === -1 || max === 255 ? 'Unlimited (' + max + ')' : number(max)],
		['Telnet', enabled(config.telnet)],
		['World HTTP', enabled(config.worldHttp)],
		['Zone ports', number(config.zoneLow) + '–' + number(config.zoneHigh)],
		['Default zone status', number(config.defaultStatus)],
		['Automatic database updates', enabled(config.autoUpdates)],
		['Migrate at boot', enabled(config.migrateAtBoot)],
		['Migration batch', number(config.migrationBatch, ' rows')],
		['Reload history', number(config.reloadHistory, ' generations')],
	];
}

function ids(values: string[]) {
	return values.map(value => /^-?\d+$/.test(value) ? value : 'Unknown').join(', ') || '—';
}

export function webhookFields(row: WebhookRow) {
	return {
		id: ids([row.id]),
		name: row.missing ? '—' : row.name || '(unnamed)',
		destination: row.missing ? 'Missing destination' : row.configured ? 'Configured' : 'Not configured',
		record: row.missing ? 'Orphan reference' : row.deleted ? 'Deleted' : 'Active',
		range: row.inRange ? 'In range' : 'Out of range',
		categories: ids(row.categories),
		events: ids(row.events),
	};
}

export function validWebhookName(name: string) {
	return new TextEncoder().encode(name).length <= 100 && !/[\u0000-\u001f\u007f-\u009f]/.test(name);
}

export function validWebhookUrl(url: string) {
	if (!url) return true;
	return new TextEncoder().encode(url).length <= 255 && !/[\u0000-\u0020\u007f-\u009f]/.test(url) &&
		(/^https:\/\/discord\.com\/api\/webhooks\/.+/.test(url) ||
		 /^https:\/\/discordapp\.com\/api\/webhooks\/.+/.test(url));
}
