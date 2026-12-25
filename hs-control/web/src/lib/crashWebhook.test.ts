import { expect, it } from 'vitest';
import { validCrashWebhookUrl } from './crashWebhook';

const url = (id = '123456789012345678', token = 'a'.repeat(16)) =>
	`https://discord.com/api/webhooks/${id}/${token}`;

it('accepts canonical Discord webhook URLs within the segment limits', () => {
	expect(validCrashWebhookUrl(url())).toBe(true);
	expect(validCrashWebhookUrl(url('1', 'a'.repeat(256)))).toBe(true);
	expect(validCrashWebhookUrl(url('9'.repeat(24), 'AZaz09_.-'.repeat(28) + 'AZaz'))).toBe(true);
});

it('rejects altered origins, suffixes, whitespace, Unicode, and invalid segments', () => {
	for (const value of [
		'', 'http://discord.com/api/webhooks/1/' + 'a'.repeat(16),
		'https://Discord.com/api/webhooks/1/' + 'a'.repeat(16),
		'https://discord.com.evil/api/webhooks/1/' + 'a'.repeat(16),
		url() + '/', url() + '?x=1', url() + '#x', url() + '\n',
		url('0'.repeat(25)), url('1', 'a'.repeat(15)), url('1', 'a'.repeat(257)),
		url('１'), url('1', 'a'.repeat(15) + '>'), url() + ' ',
	]) expect(validCrashWebhookUrl(value)).toBe(false);
});
