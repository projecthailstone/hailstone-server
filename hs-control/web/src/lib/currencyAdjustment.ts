import { validId } from './storage';

export type BalanceOperation = 'add' | 'subtract' | 'set';

function validAmount(value: string) {
	return value === '0' || validId(value);
}

// Both operands are unsigned 32-bit integers, so even their sum is exact in JS.
export function adjustedBalance(before: string, operation: BalanceOperation, amount: string): string | null {
	if (!validAmount(before) || !validAmount(amount)) return null;
	const current = Number(before);
	const units = Number(amount);
	const next = operation === 'set' ? units : operation === 'add' ? current + units : current - units;
	return next !== current && next >= 0 && next <= 4294967295 ? String(next) : null;
}

export type BalanceAccount = { currency: string; character: string; name: string; item: string; amount: string };

export function sameAccount(account: BalanceAccount, currency: string, item: string, query: string) {
	return account.currency === currency && account.item === item && validId(item) && validId(account.character) &&
		/^[A-Za-z]{1,64}$/.test(account.name) && validAmount(account.amount) && (validId(query)
			? query === account.character : query.toLowerCase() === account.name.toLowerCase());
}

export function validAdjustmentReason(reason: string) {
	const length = new TextEncoder().encode(reason.trim()).length;
	return length >= 8 && length <= 240 && !Array.from(reason).some(c => c.charCodeAt(0) < 32 || c.charCodeAt(0) === 127);
}

export type AdjustmentRequest = {
	currency: string; character: string; item: string; name: string; expected: string;
	operation: BalanceOperation; amount: string; reason: string; request: string;
};

// randomUUID requires a secure context. getRandomValues also works on HTTP.
export function requestId(random: Pick<Crypto, 'getRandomValues'> & Partial<Pick<Crypto, 'randomUUID'>> = globalThis.crypto) {
	if (random.randomUUID) return random.randomUUID().toLowerCase();
	const bytes = random.getRandomValues(new Uint8Array(16));
	bytes[6] = (bytes[6] & 0x0f) | 0x40;
	bytes[8] = (bytes[8] & 0x3f) | 0x80;
	const hex = Array.from(bytes, b => b.toString(16).padStart(2, '0')).join('');
	return [hex.slice(0, 8), hex.slice(8, 12), hex.slice(12, 16), hex.slice(16, 20), hex.slice(20)].join('-');
}

export function validReceipt(result: { id: string; state: string } | null) {
	return !!result && typeof result.id === 'string' && /^[1-9]\d*$/.test(result.id) &&
		['pending', 'applied', 'expired', 'stale'].includes(result.state);
}
