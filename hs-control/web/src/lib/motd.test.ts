import { expect, it } from 'vitest';
import { motdChange, motdProblem } from './motd';
import { validReason } from './definitions';

it('accepts line feeds, tabs and 512 UTF-8 bytes but rejects forbidden controls', () => {
	expect(motdProblem('')).toBe('');
	expect(motdProblem('é'.repeat(255) + '\t\n')).toBe('');
	expect(motdProblem('é'.repeat(256) + 'a')).toBeTruthy();
	for (const control of ['\0', '\r', '\b', '\x0b', '\x1f', '\x7f'])
		expect(motdProblem('Hello' + control + 'world')).toBeTruthy();
});

it('uses the original stored MOTD for concurrent edit detection even with a rule override', () => {
	const snapshot = { id: 8, stored: 'Old', rule: 'Live', effective: 'Live', variable: 'Cached', available: true };
	expect(motdChange(snapshot, ' New\nmessage ', '  update  ')).toEqual({
		id: 8, before: 'Old', value: ' New\nmessage ', reason: 'update',
	});
	const missing = { ...snapshot, id: 0, stored: '', available: false };
	expect(motdChange(missing, 'Hello', 'create')).toEqual({ id: 0, before: '', value: 'Hello', reason: 'create' });
});

it('requires a short single-line audit reason for server reloads and MOTD writes', () => {
	expect(validReason('   ')).toBe(false);
	expect(validReason('First\nsecond')).toBe(false);
	expect(validReason('a\tb')).toBe(false);
	expect(validReason('é'.repeat(100))).toBe(true);
	expect(validReason('é'.repeat(101))).toBe(false);
});
