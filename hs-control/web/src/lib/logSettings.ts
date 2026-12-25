import type { LogCategory, WebhookRow } from './api-types';

export const outputs = [
	{ field: 'log_to_console', label: 'Console' },
	{ field: 'log_to_file', label: 'File' },
	{ field: 'log_to_gmsay', label: 'GM say' },
	{ field: 'log_to_discord', label: 'Discord' },
] as const;
export const levels: Record<string, string> = { 0: 'Off', 1: 'General', 2: 'Detail' };

function validDestination(id: string, webhooks: WebhookRow[]) {
	if (!/^(0|[1-9]\d*)$/.test(id)) return false;
	const numeric = Number(id);
	if (!Number.isSafeInteger(numeric) || numeric >= 300) return false;
	if (id === '0') return true;
	const hook = webhooks.find(row => row.id === id);
	return !!hook && !hook.missing && hook.inRange && !hook.deleted && hook.configured;
}

export function levelLabel(value: string) {
	return value === '3' ? 'Detail (legacy 3)' : levels[value] ?? 'Unknown';
}

export function validLogChange(before: LogCategory, edited: LogCategory, webhooks: WebhookRow[] = []) {
	const changed = outputs.some(({ field }) => before[field] !== edited[field]) ||
		before.discord_webhook_id !== edited.discord_webhook_id;
	const levelsValid = outputs.every(({ field }) =>
		Object.hasOwn(levels, edited[field]) || (before[field] === '3' && edited[field] === '3'));
	const discordChanged = before.log_to_discord !== edited.log_to_discord ||
		before.discord_webhook_id !== edited.discord_webhook_id;
	const discordValid = !discordChanged ||
		(edited.discord_webhook_id === '0'
			? edited.log_to_discord === '0'
			: validDestination(edited.discord_webhook_id, webhooks));
	return changed && levelsValid && discordValid;
}

export function logChange(original: LogCategory, edited: LogCategory, reason: string, webhooks: WebhookRow[] = []) {
	if (!validLogChange(original, edited, webhooks)) throw new Error('Check the logging levels and configured webhook.');
	const before: LogCategory = {
		log_category_id: original.log_category_id,
		log_category_description: original.log_category_description,
		log_to_console: original.log_to_console,
		log_to_file: original.log_to_file,
		log_to_gmsay: original.log_to_gmsay,
		log_to_discord: original.log_to_discord,
		discord_webhook_id: original.discord_webhook_id,
	};
	const row: LogCategory = {
		...before,
		log_to_console: edited.log_to_console,
		log_to_file: edited.log_to_file,
		log_to_gmsay: edited.log_to_gmsay,
		log_to_discord: edited.log_to_discord,
		discord_webhook_id: edited.discord_webhook_id,
	};
	return { before, row, reason: reason.trim() };
}

export function webhookLabel(id: string, webhooks: WebhookRow[]) {
	if (id === '0') return 'None';
	const hook = webhooks.find(row => row.id === id);
	if (!hook || hook.missing) return `Missing webhook #${id}`;
	const name = hook.name || '(unnamed)';
	if (hook.deleted) return `${name} (#${id}) — deleted`;
	if (!hook.configured) return `${name} (#${id}) — destination not configured`;
	return `${name} (#${id})`;
}
