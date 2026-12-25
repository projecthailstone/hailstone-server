import { expect, it } from 'vitest';
import type { WebhookRow } from './api-types';
import { levelLabel, logChange, validLogChange, webhookLabel } from './logSettings';

const original = { log_category_id: '17', log_category_description: 'Example',
	log_to_console: '1', log_to_file: '3', log_to_gmsay: '0', log_to_discord: '0', discord_webhook_id: '0' };
const active: WebhookRow = { id: '8', name: 'General', fingerprint: 'f'.repeat(64), configured: true,
	deleted: false, missing: false, inRange: true, categories: [], events: [] };
const unconfigured: WebhookRow = { ...active, id: '9', name: 'No destination', configured: false };
const deleted: WebhookRow = { ...active, id: '10', name: 'Removed', deleted: true };
const missing: WebhookRow = { ...active, id: '77', name: '', configured: false, missing: true, inRange: true };
const webhooks = [active, unconfigured, deleted, missing];

it('preserves unchanged legacy detail and validates every output level', () => {
	expect(['0','1','2','3'].map(levelLabel)).toEqual(['Off', 'General', 'Detail', 'Detail (legacy 3)']);
	expect(validLogChange(original, original)).toBe(false);
	expect(validLogChange(original, { ...original, log_to_console: '2' })).toBe(true);
	expect(validLogChange(original, { ...original, log_to_file: '2' })).toBe(true);
	for (const log_to_gmsay of ['3', '4', '-1', '', '02'])
		expect(() => logChange(original, { ...original, log_to_gmsay }, 'test')).toThrow();
	expect(validLogChange(original, { ...original, log_to_file: '2' }, webhooks)).toBe(true);
});

it('requires a configured in-range webhook for changed Discord routing', () => {
	expect(validLogChange(original, { ...original, log_to_discord: '1' }, webhooks)).toBe(false);
	expect(validLogChange(original, { ...original, discord_webhook_id: '8' }, webhooks)).toBe(true);
	expect(validLogChange(original, { ...original, log_to_discord: '1', discord_webhook_id: '8' }, webhooks)).toBe(true);
	for (const discord_webhook_id of ['08', '300', '301', '77', '9', '10']) {
		expect(validLogChange(original, { ...original, discord_webhook_id }, webhooks)).toBe(false);
	}
	expect(validLogChange(original, { ...original, log_to_discord: '1', discord_webhook_id: '9' }, webhooks)).toBe(false);
	const enabled = { ...original, log_to_discord: '1', discord_webhook_id: '8' };
	expect(validLogChange(enabled, { ...enabled, log_to_discord: '0', discord_webhook_id: '0' }, webhooks)).toBe(true);
	expect(validLogChange(original, { ...original, log_to_discord: '3', discord_webhook_id: '8' }, webhooks)).toBe(false);
});

it('repairs a stale Discord route only by disabling it', () => {
	for (const stale of ['10', '77']) {
		const broken = { ...original, log_to_discord: '1', discord_webhook_id: stale };
		expect(validLogChange(broken, { ...broken, log_to_discord: '0', discord_webhook_id: '0' }, webhooks)).toBe(true);
		expect(validLogChange(broken, { ...broken, discord_webhook_id: '0' }, webhooks)).toBe(false);
	}
});

it('pins the original category and includes the full Discord-aware snapshot', () => {
	const input = { ...original, extra: 'ignored' };
	const edited = { ...input, log_category_id: '18', log_category_description: 'Other', log_to_console: '0',
		log_to_discord: '1', discord_webhook_id: '8' };
	expect(logChange(input, edited, ' edit ', webhooks)).toEqual({
		before: original,
		row: { ...original, log_to_console: '0', log_to_discord: '1', discord_webhook_id: '8' },
		reason: 'edit',
	});
	expect(input.log_to_console).toBe('1');
});

it('labels only redacted webhook metadata', () => {
	expect(webhookLabel('0', webhooks)).toBe('None');
	expect(webhookLabel('8', webhooks)).toBe('General (#8)');
	expect(webhookLabel('9', webhooks)).toBe('No destination (#9) — destination not configured');
	expect(webhookLabel('10', webhooks)).toBe('Removed (#10) — deleted');
	expect(webhookLabel('77', webhooks)).toBe('Missing webhook #77');
	expect(webhookLabel('78', webhooks)).toBe('Missing webhook #78');
});
