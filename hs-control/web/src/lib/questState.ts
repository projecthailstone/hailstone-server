import { utf8Bytes } from './columns';

export const questSources = [
	{ mode: 'player', label: 'Player buckets' },
	{ mode: 'runtime', label: 'Runtime buckets' },
	{ mode: 'globals', label: 'Quest globals' },
] as const;

export type QuestSource = typeof questSources[number]['mode'];
export const questScopes = ['global', 'account', 'character', 'npc', 'bot', 'zone', 'instance', 'composite'];
export const questStates = ['active', 'permanent', 'expiring', 'expired'];

export function keyProblem(text: string) {
	if (/[\x00-\x1f\x7f]/.test(text)) return 'Remove control characters from the search.';
	if (utf8Bytes(text) > 128) return 'Enter up to 128 UTF-8 bytes.';
	return '';
}

export function questExpiry(seconds: string) {
	// A zero timestamp on a quest global is expired. Only an empty string means permanent.
	if (seconds === '') return 'Permanent';
	const date = new Date(Number(seconds) * 1000);
	return Number.isFinite(date.getTime()) ? date.toISOString().slice(0, 19).replace('T', ' ') : 'Unknown';
}

export function toLocal(seconds: string) {
	if (!seconds || seconds === '0') return '';
	const d = new Date(Number(seconds) * 1000);
	const p = (v: number) => String(v).padStart(2, '0');
	return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())}T${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`;
}

export function fromLocal(text: string) {
	const m = /^(\d{4})-(\d\d)-(\d\d)T(\d\d):(\d\d)(?::(\d\d)(?:\.0+)?)?$/.exec(text);
	if (!m) return '';
	const [y, mo, d, h, mi, s] = m.slice(1).map((v) => Number(v ?? 0));
	const date = new Date(y, mo - 1, d, h, mi, s);
	if (date.getFullYear() !== y || date.getMonth() !== mo - 1 || date.getDate() !== d ||
		date.getHours() !== h || date.getMinutes() !== mi) return '';
	const n = date.getTime() / 1000;
	return n > 0 && n <= 4294967295 ? String(n) : '';
}

export function expiryProblem(expires: string | null) {
	if (expires === null || expires === '0') return '';
	if (!expires || Number(expires) > 4294967295) return 'Enter a valid local time (no later than 2106-02-07 UTC) or choose Permanent.';
	return Number(expires) * 1000 > Date.now() ? '' : 'Expiry must be in the future.';
}
