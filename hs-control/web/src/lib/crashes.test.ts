import { expect, it } from 'vitest';
import { cause, crashChange, crashQuery, occurrences, stackDisplay } from './crashes';
import type { CrashRow } from './api-types';

const row: CrashRow = {
	id: '9007199254740993', at: '1600000000', node: 'dev', process: 'zonehost-1', kind: 'zone',
	pid: '34', exitCode: '', signal: '11', zone: '7', release: 'dev1', revision: '0',
	state: 'open', actor: '', reason: '', changedAt: '',
};

it('counts repeats across PIDs, separating zone, process, release and cause', () => {
	const counts = occurrences([row, { ...row, id: '2', pid: '35', state: 'resolved' },
		{ ...row, id: '3', zone: '8' }, { ...row, id: '4', process: 'zonehost-2' },
		{ ...row, id: '5', release: 'dev2' }, { ...row, id: '6', signal: '9' }]);
	expect([...counts.values()]).toEqual([2, 2, 1, 1, 1, 1]);
	expect(cause(row)).toBe('Signal 11');
	expect(cause({ ...row, signal: '0', exitCode: '0' })).toBe('Exit 0');
	expect(cause({ ...row, signal: '' })).toBe('Unknown');
});

it('preserves the selected revision and allows only the opposite state', () => {
	expect(crashChange(row, '  Fixed  ')).toEqual({ before: row, action: 'resolve', reason: 'Fixed' });
	const prior: CrashRow = { ...row, revision: '1', state: 'resolved', actor: 'tester', reason: 'Fixed' };
	expect(crashChange(prior, 'Again')).toEqual({ before: prior, action: 'reopen', reason: 'Again' });
});

it('requires a control-free reason up to 200 UTF-8 bytes', () => {
	expect(crashChange(row, 'é'.repeat(100))).toBeTruthy();
	for (const reason of ['  ', 'é'.repeat(101), 'one\ntwo', 'bad\x7f', 'bad\x80']) {
		expect(crashChange(row, reason)).toBeNull();
	}
});

it('keeps exact release pages independent of prefix, state and process filters', () => {
	const search = { q: 'world', state: 'open', release: 'aaaa' };
	const exact = 'a'.repeat(40) + '-dev-Build-42';
	expect(crashQuery(search, 0)).toEqual({ ...search, offset: 0 });
	expect(crashQuery({ ...search, exact }, 50)).toEqual({ exact_release: exact, offset: 50 });
	expect(crashQuery({ ...search, exact: '' }, 100)).toEqual({ exact_release: 'unknown', offset: 100 });
});

it('formats the stack share with a floored percentage only for canonical counts', () => {
	expect(stackDisplay('3', '5')).toBe('3 / 5 (60%)');
	expect(stackDisplay('0', '5')).toBe('0 / 5 (0%)');
	expect(stackDisplay('1', '3')).toBe('1 / 3 (33%)');
	expect(stackDisplay('5', '5')).toBe('5 / 5 (100%)');
	// Exact bounded BigInt floor math, including the top of the safe-integer range.
	expect(stackDisplay('4503599627370496', '9007199254740991')).toBe('4503599627370496 / 9007199254740991 (50%)');
	expect(stackDisplay('2', '3')).toBe('2 / 3 (66%)');
	expect(stackDisplay('199', '200')).toBe('199 / 200 (99%)');
	expect(stackDisplay('29', '100')).toBe('29 / 100 (29%)');
	expect(stackDisplay('8917127262193581', '9007199254740991')).toBe('8917127262193581 / 9007199254740991 (98%)');
});

it('keeps the empty release readable and hides anything that is not a count pair', () => {
	expect(stackDisplay('0', '0')).toBe('0 / 0');
	for (const bad of [undefined, null, '', '+1', '-1', '01', '00', '1.0', '1e3', ' 1', '1 ', '1\n', '0x10', '1_0', 'NaN', '1,000', 5, {}]) {
		expect(stackDisplay(bad, '5')).toBe('—');
		expect(stackDisplay('1', bad)).toBe('—');
	}
	// Resolved can never exceed total, and unsafe integers are not usable counts.
	expect(stackDisplay('6', '5')).toBe('—');
	expect(stackDisplay('9007199254740992', '9007199254740992')).toBe('—');
	expect(stackDisplay('0', '9007199254740992')).toBe('—');
});
