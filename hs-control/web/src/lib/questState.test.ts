import { expect, it } from 'vitest';
import { keyProblem, questExpiry } from './questState';

it('allows literal substring punctuation and validates UTF-8 size and control characters', () => {
	for (const text of ['', ' %_ ', '雪'.repeat(42), 'é'.repeat(64)]) expect(keyProblem(text)).toBe('');
	for (const text of ['é'.repeat(65), 'key\tname', 'key\x7f', 'key\0']) expect(keyProblem(text)).toBeTruthy();
});

it('distinguishes permanent expiry from the Unix epoch and formats UTC times', () => {
	expect(questExpiry('')).toBe('Permanent');
	expect(questExpiry('0')).toBe('1970-01-01 00:00:00');
	expect(questExpiry('1700000000')).toBe('2023-11-14 22:13:20');
	expect(questExpiry('bad')).toBe('Unknown');
});
