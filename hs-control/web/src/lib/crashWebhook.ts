/** Accept only the canonical Discord crash webhook URL form. */
export function validCrashWebhookUrl(value: string): boolean {
	if (typeof value !== 'string' || value.length === 0 || value.length > 512) return false;
	// ASCII-only input makes the character count equal the UTF-8 byte count.
	if (/[^\x21-\x7e]/.test(value)) return false;
	return /^https:\/\/discord\.com\/api\/webhooks\/[0-9]{1,24}\/[A-Za-z0-9_.-]{16,256}$/.test(value);
}
