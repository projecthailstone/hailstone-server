import { expect, it } from 'vitest';
import { startupFields, validWebhookName, validWebhookUrl, webhookFields } from './configuration';

const config = {
	locked: true, maxClients: -1, telnet: false, worldHttp: true, zoneLow: 7000, zoneHigh: 7100, defaultStatus: 0,
	autoUpdates: true, migrateAtBoot: false, migrationBatch: 5000, reloadHistory: 256,
	crashWebhookConfigured: false, crashWebhookManagementEnabled: false, extra: 'hidden',
};
it('shows only address presence and distinguishes an older server', () => {
	const values = Object.fromEntries(startupFields({ ...config, worldAddressSet: true, localAddressSet: false }));
	expect(values['World address']).toBe('Configured');
	expect(values['Local address']).toBe('Not configured');
	expect(Object.fromEntries(startupFields(config))['World address']).toBe('Unknown');
});

const hook = {
	id: '1', name: 'General', fingerprint: 'a'.repeat(64), configured: true, deleted: false, missing: false,
	inRange: true, categories: ['2', '5'], events: ['17'], extra: 'hidden',
};

it('keeps startup fields explicit, including both unlimited client settings', () => {
	const values = Object.fromEntries(startupFields(config));
	expect(Object.values(values)).not.toContain('hidden');
	expect(values['Zone ports']).toBe('7000–7100');
	expect(values['World lock']).toBe('Enabled');
	for (const maxClients of [-1, 255, 0, 500]) {
		expect(Object.fromEntries(startupFields({ ...config, maxClients }))['Maximum clients'])
			.toBe([-1, 255].includes(maxClients) ? 'Unlimited (' + maxClients + ')' : String(maxClients));
	}
});

it('shows names, redacted destinations and numeric routes across missing, deleted and unconfigured rows', () => {
	expect(webhookFields(hook)).toEqual({ id: '1', name: 'General', destination: 'Configured', record: 'Active', range: 'In range', categories: '2, 5', events: '17' });
	expect(webhookFields({ ...hook, missing: true, inRange: false })).toMatchObject({
		name: '—', destination: 'Missing destination', record: 'Orphan reference', range: 'Out of range',
	});
	expect(webhookFields({ ...hook, deleted: true }).record).toBe('Deleted');
	expect(webhookFields({ ...hook, configured: false, events: ['hidden'] })).toMatchObject({ destination: 'Not configured', events: 'Unknown' });
});

it('validates webhook names and bounded Discord destinations without exposing their tokens', () => {
	expect(validWebhookName('café alerts')).toBe(true);
	expect(validWebhookName('x'.repeat(100))).toBe(true);
	expect(validWebhookName('x'.repeat(101))).toBe(false);
	expect(validWebhookName('alert\nname')).toBe(false);
	expect(validWebhookUrl('')).toBe(true);
	expect(validWebhookUrl('https://discord.com/api/webhooks/1/synthetic-token')).toBe(true);
	expect(validWebhookUrl('https://discordapp.com/api/webhooks/1/synthetic-token')).toBe(true);
	expect(validWebhookUrl('https://discord.com/api/webhooks/')).toBe(false);
	expect(validWebhookUrl('https://example.invalid/webhooks/1/token')).toBe(false);
	expect(validWebhookUrl('https://discord.com/api/webhooks/1/' + 'x'.repeat(250))).toBe(false);
});
