import { utf8Bytes } from './columns';

export function lockRequest(before: boolean | null, reason: string) {
	if (before === null || !reason.trim() || utf8Bytes(reason) > 200 || /[\x00-\x1f\x7f]/.test(reason)) return null;
	return { before, locked: !before, reason: reason.trim() };
}

// An invalid or contradictory response must never make the next action available.
export function readLock(response: unknown, expected?: boolean) {
	if (!response || typeof response !== 'object' || !('locked' in response) ||
		typeof response.locked !== 'boolean' || (expected !== undefined && response.locked !== expected))
		throw new Error('World did not confirm the lock state.');
	return response.locked;
}
