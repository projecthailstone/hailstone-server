import { expect, it } from 'vitest';
import { adjustedBalance, sameAccount, validAdjustmentReason, requestId, validReceipt } from './currencyAdjustment';

it('previews exact adjustments and rejects uint32 overflow and underflow', () => {
	expect(adjustedBalance('4294967294', 'add', '1')).toBe('4294967295');
	expect(adjustedBalance('4294967295', 'add', '1')).toBeNull();
	expect(adjustedBalance('4294967295', 'subtract', '4294967295')).toBe('0');
	expect(adjustedBalance('0', 'subtract', '1')).toBeNull();
	expect(adjustedBalance('0', 'set', '4294967295')).toBe('4294967295');
	expect(adjustedBalance('99', 'set', '0')).toBe('0');
});

it('refuses unchanged amounts and malformed operands', () => {
	expect(adjustedBalance('12', 'add', '0')).toBeNull();
	expect(adjustedBalance('12', 'subtract', '0')).toBeNull();
	expect(adjustedBalance('12', 'set', '12')).toBeNull();
	for (const value of ['', '1.0', '1e2', ' 1', '01', '-1', '+1', '4294967296']) {
		expect(adjustedBalance('0', 'set', value)).toBeNull();
		expect(adjustedBalance(value, 'add', '1')).toBeNull();
	}
});

it('pins the currency, token and character for both existing and new holders', () => {
	const account = { currency: '91', item: '503', character: '41', name: 'Finch', amount: '0' };
	expect(sameAccount(account, '91', '503', '41')).toBe(true);
	expect(sameAccount(account, '91', '503', 'finch')).toBe(true);
	expect(sameAccount(account, '91', '504', 'Finch')).toBe(false);
	expect(sameAccount(account, '92', '503', '41')).toBe(false);
	expect(sameAccount(account, '91', '503', '42')).toBe(false);
	expect(sameAccount({ ...account, amount: '-1' }, '91', '503', '41')).toBe(false);
});

it('bounds the UTF-8 adjustment reason and rejects control characters', () => {
	for (const reason of ['     ', 'abcd ', 'étest', 'hello\n', 'bad\tdata', 'a'.repeat(241)])
		expect(validAdjustmentReason(reason)).toBe(false);
	expect(validAdjustmentReason('award 🎁')).toBe(true);
	expect(validAdjustmentReason('a'.repeat(240))).toBe(true);
});

it('uses native UUIDs when present and formats random bytes on HTTP', () => {
	const fallback = { getRandomValues: globalThis.crypto.getRandomValues.bind(globalThis.crypto) };
	expect(requestId({ ...fallback, randomUUID: () => 'ABCDEF01-2345-4678-ABCD-123456789ABC' }))
		.toBe('abcdef01-2345-4678-abcd-123456789abc');
	const first = requestId(fallback);
	expect(first).toMatch(/^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/);
	expect(requestId(fallback)).not.toBe(first);
});

it('accepts a receipt after delivery but treats a missing or invalid response as ambiguous', () => {
	for (const state of ['pending', 'applied', 'expired', 'stale']) {
		expect(validReceipt({ id: '9007199254740993', state })).toBe(true);
	}
	expect(validReceipt(null)).toBe(false);
	expect(validReceipt({ id: '', state: 'pending' })).toBe(false);
	expect(validReceipt({ id: '12', state: 'other' })).toBe(false);
});
