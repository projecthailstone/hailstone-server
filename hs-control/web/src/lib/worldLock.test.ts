import { describe, expect, it } from 'vitest';
import { lockRequest, readLock } from './worldLock';

describe('runtime world lock', () => {
	it('sends the exact previous state, explicit opposite target and reason', () => {
		expect(lockRequest(readLock({ locked: true }), '  reopen  ')).toEqual({before:true, locked:false, reason:'reopen'});
		expect(lockRequest(readLock({ locked: false }), 'restart')).toEqual({before:false, locked:true, reason:'restart'});
	});
	it('blocks unknown states, empty or multiline reasons and reasons over 200 UTF-8 bytes', () => {
		expect(lockRequest(null, 'restart')).toBeNull();
		for (const reason of ['', '  ', '\trestart', 'a\nb', 'x\x7f', 'é'.repeat(101)])
			expect(lockRequest(true, reason)).toBeNull();
		expect(lockRequest(true, 'é'.repeat(100))).not.toBeNull();
	});
	it('checks the response before showing the next action', () => {
		for (const reply of [null, {}, {locked: 'true'}, {locked: 0}, {locked:false}])
			expect(() => readLock(reply, true)).toThrow();
		expect(readLock({locked:false}, false)).toBe(false);
	});
});
